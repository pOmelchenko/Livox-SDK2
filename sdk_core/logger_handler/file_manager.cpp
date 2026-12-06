//
// The MIT License (MIT)
//
// Copyright (c) 2022 Livox. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//

#include "file_manager.h"
#include "logger_handler/directory_creation_plan.h"

#ifdef WIN32
  #include <direct.h>
  #include <sys/stat.h>
#else
  #include <dirent.h>
  #include <fcntl.h>
  #include <sys/stat.h>
  #include <sys/types.h>
  #include <unistd.h>
#endif

#include <cerrno>
#include <map>
#include <string>

#include "base/logging.h"

namespace livox {
namespace lidar {

constexpr uint16_t kLengthOfTimeInFilename = 19;
constexpr bool kFOk = 0;

namespace {

#ifdef WIN32
uint64_t CombineFileSize(DWORD high, DWORD low) {
  return (static_cast<uint64_t>(high) << 32) | low;
}

bool IsDirectory(const std::string& path) {
  struct _stat status = {};
  return _stat(path.c_str(), &status) == 0 &&
         (status.st_mode & _S_IFDIR) != 0;
}

bool CreateDirectoryComponent(const std::string& path) {
  if (IsDirectory(path)) {
    return true;
  }
  const int result = mkdir(path.c_str());
  return result == 0 || (errno == EEXIST && IsDirectory(path));
}
#else
constexpr mode_t kPrivateDirectoryMode = S_IRWXU;
constexpr mode_t kPrivateFileMode = S_IRUSR | S_IWUSR;

class ScopedDescriptor {
 public:
  explicit ScopedDescriptor(int descriptor = -1)
      : descriptor_(descriptor) {}

  ~ScopedDescriptor() {
    Reset();
  }

  ScopedDescriptor(const ScopedDescriptor&) = delete;
  ScopedDescriptor& operator=(const ScopedDescriptor&) = delete;

  int get() const {
    return descriptor_;
  }

  int Release() {
    const int descriptor = descriptor_;
    descriptor_ = -1;
    return descriptor;
  }

  void Reset(int descriptor = -1) {
    if (descriptor_ >= 0) {
      close(descriptor_);
    }
    descriptor_ = descriptor;
  }

 private:
  int descriptor_;
};

int OpenDirectoryAt(int parent, const std::string& component,
                    bool for_restriction = false) {
  // Traversal only needs search permission, not permission to list entries.
#if defined(O_PATH)
  const int search_mode = O_PATH;
#elif defined(O_SEARCH)
  const int search_mode = O_SEARCH;
#else
  const int search_mode = O_RDONLY;
#endif
  // O_PATH descriptors cannot be passed to fchmod. Open directories whose
  // permissions we must restrict with the same readable mode used previously.
  const int access_mode = for_restriction ? O_RDONLY : search_mode;
  return openat(parent, component.c_str(),
                access_mode | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

bool RestrictDirectory(int descriptor) {
  struct stat status = {};
  return fstat(descriptor, &status) == 0 && S_ISDIR(status.st_mode) &&
         status.st_uid == geteuid() &&
         fchmod(descriptor, kPrivateDirectoryMode) == 0;
}

bool OpenDirectoryComponents(const detail::DirectoryCreationPlan& plan,
                             std::size_t component_count,
                             bool create_missing,
                             bool restrict_last,
                             ScopedDescriptor* result) {
  if (result == nullptr || component_count > plan.components.size()) {
    return false;
  }

  ScopedDescriptor current(OpenDirectoryAt(
      AT_FDCWD, plan.creation_prefix.empty() ? "." : "/"));
  if (current.get() < 0) {
    return false;
  }

  for (std::size_t index = 0; index < component_count; ++index) {
    const std::string& component = plan.components[index];
    const bool restrict_existing =
        restrict_last && index + 1 == component_count;
    int next = OpenDirectoryAt(current.get(), component, restrict_existing);
    bool require_private_component = false;
    if (next < 0 && create_missing && errno == ENOENT) {
      require_private_component = true;
      const int create_result =
          mkdirat(current.get(), component.c_str(), kPrivateDirectoryMode);
      if (create_result != 0 && errno != EEXIST) {
        return false;
      }
      next = OpenDirectoryAt(current.get(), component, true);
    }
    if (next < 0) {
      return false;
    }
    current.Reset(next);

    if ((require_private_component || restrict_existing) &&
        !RestrictDirectory(current.get())) {
      return false;
    }
  }

  result->Reset(current.Release());
  return true;
}

bool IsDirectory(const std::string& path) {
  struct stat status = {};
  return lstat(path.c_str(), &status) == 0 && S_ISDIR(status.st_mode);
}
#endif

}  // namespace

bool GetRegularFileSize(const std::string& path, uint64_t& size) {
#ifdef WIN32
  WIN32_FILE_ATTRIBUTE_DATA data = {};
  if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data) ||
      (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY |
                                FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
    return false;
  }
  size = CombineFileSize(data.nFileSizeHigh, data.nFileSizeLow);
#else
  struct stat status = {};
  if (lstat(path.c_str(), &status) != 0 || !S_ISREG(status.st_mode)) {
    return false;
  }
  size = static_cast<uint64_t>(status.st_size);
#endif
  return true;
}

#ifdef WIN32
uint64_t GetDirTotalSize(const std::string& dir_name) {
  uint64_t total_size = 0;
  WIN32_FIND_DATAA data;
  HANDLE sh = NULL;

  sh = FindFirstFileA((dir_name +"\\*").c_str(), &data);
  if (sh == INVALID_HANDLE_VALUE ) {
    LOG_ERROR("get directory stat error");
    return 0;
  }

  do {
    // skip current and parent
    if (std::string(data.cFileName).compare(".") != 0 && std::string(data.cFileName).compare("..") != 0)
    {
      // if found object is ...
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY) {
        // directory, then search it recursievly
        total_size += GetDirTotalSize(dir_name +"\\"+ data.cFileName);
      } else {
        // otherwise get object size and add it to directory size
        total_size += CombineFileSize(data.nFileSizeHigh, data.nFileSizeLow);
      }
    }
  } while (FindNextFileA(sh, &data));

  FindClose(sh);
  return total_size;
}

bool GetFileNames(const std::string& dir_name, std::multimap<std::string, std::string> &filenames) {
  uint64_t total_size = 0;
  WIN32_FIND_DATAA data;
  HANDLE sh = NULL;

  sh = FindFirstFileA((dir_name +"\\*").c_str(), &data);
  if (sh == INVALID_HANDLE_VALUE ) {
    LOG_ERROR("get directory stat error");
    return false;
  }

  do {
    // skip current and parent
    if (std::string(data.cFileName).compare(".") == 0 || std::string(data.cFileName).compare("..") == 0) {
      continue;
    }
    // if found object is ...
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY) {
      // directory, then search it recursievly
      GetFileNames(dir_name +"\\"+ data.cFileName, filenames);
    } else {
      // Active logger files use a leading dot and must never be reclaimed.
      if (data.cFileName[0] == '.') {
        continue;
      }
      // otherwise get file name and add it to std::map<std::string, std::string> &filenames
      if(!StoreFileName(data.cFileName, filenames)) {
        LOG_ERROR("StoreFileName {} failed", data.cFileName);
      }
    }
  } while (FindNextFileA(sh, &data));

  FindClose(sh);
  return true;
}

bool ChangeHiddenFiles(const std::string& dir_name) {
  uint64_t total_size = 0;
  WIN32_FIND_DATAA data;
  HANDLE sh = NULL;

  sh = FindFirstFileA((dir_name +"\\*").c_str(), &data);
  if (sh == INVALID_HANDLE_VALUE ) {
    LOG_ERROR("get directory stat error");
    return 0;
  }

  do {
    // skip current and parent
    if (std::string(data.cFileName).compare(".") != 0 && std::string(data.cFileName).compare("..") != 0)
    {
      // if found object is ...
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY) {
        // directory, then search it recursievly
        ChangeHiddenFiles(dir_name +"\\"+ data.cFileName);
      } else {
        // otherwise get file name and change it to normal file name
        char first_element = '.';
        if (data.cFileName[0] != first_element) {
          continue;
        }
        std::string filename(data.cFileName);
        if (filename.empty()) {
          continue;
        }
        if(access((dir_name + "\\" + filename).c_str(), kFOk) != 0) {
          LOG_WARN("The file to be renamed : {} does not exist ", filename);
          continue;
        }
        std::string file_name_cut = filename.substr(1);
        if(access((dir_name + "\\" + file_name_cut).c_str(), kFOk) == 0) {
          if (remove((dir_name + "\\" + file_name_cut).c_str()) != 0) {
            LOG_WARN("Failed to remove the existing file: {}. errno: {}", file_name_cut, errno);
          }
        }
        if (rename((dir_name + "\\" + filename).c_str(), (dir_name + "\\" + file_name_cut).c_str()) != 0) {
          LOG_WARN("Rename hidden file {} failed. errno: {}", filename, errno);
        }
      }
    }
  } while (FindNextFileA(sh, &data));

  FindClose(sh);
  return true;
}

#else
uint64_t GetDirTotalSize(const std::string& dir_name) {
  struct stat dir_stat;
  if (stat(dir_name.c_str(), &dir_stat) != EXIT_SUCCESS) {
      LOG_ERROR("get directory stat error");
      return 0;
  }  
  if (S_ISREG(dir_stat.st_mode)) {
    return dir_stat.st_size;
  }  
  if (!S_ISDIR(dir_stat.st_mode)) {
    LOG_WARN("unknown directory type: {}", dir_name);
    return 0;
  }

  uint64_t total_size = 0;
  DIR *dirp = opendir(dir_name.c_str());
  if (!dirp) {
    LOG_ERROR("opendir: {} failed", dir_name);
    return 0;
  }
  struct dirent *dp = nullptr;
  while ((dp = readdir(dirp)) != nullptr) {
    // ignore . and ..
    if (strcmp(".", dp -> d_name) == EXIT_SUCCESS || strcmp("..", dp -> d_name) == EXIT_SUCCESS) {
        continue;
    }    
    std::string sub_dir_name = dir_name;
    sub_dir_name.append("/").append(dp -> d_name);
    total_size += GetDirTotalSize(sub_dir_name.c_str());
  }
  closedir(dirp);
  
  return total_size;
}

bool GetFileNames(const std::string& dir_name, std::multimap<std::string, std::string> &filenames) {
  DIR *dirp = opendir(dir_name.c_str());
  if (!dirp) {
    LOG_ERROR("opendir: {} failed", dir_name);
    return false;
  }

  struct dirent *dp = nullptr;
  while ((dp = readdir(dirp)) != nullptr) {
    if (strcmp(dp->d_name, ".")   == 0 || 
        strcmp(dp->d_name, "..")  == 0 ||
        dp->d_type == DT_LNK) {
      continue;
    }
    
    if (dp->d_type == DT_REG) {
      if (dp->d_name[0] == '.') {
        continue;
      }
      if(!StoreFileName(dp->d_name, filenames)) {
        LOG_ERROR("StoreFileName {} failed", dp->d_name);
      }
    } else if (dp->d_type == DT_DIR) {
      std::string sub_dir_name = dir_name;
      sub_dir_name.append("/").append(dp -> d_name);
      GetFileNames(sub_dir_name, filenames);
    }
  }
  closedir(dirp);

  return true;
}

bool ChangeHiddenFiles(const std::string& dir_name) {
  if (dir_name.empty()) {
    return false;
  }
  DIR *dirp = opendir(dir_name.c_str());
  if (!dirp) {
    LOG_ERROR("opendir: {} failed", dir_name);
    return false;
  }

  struct dirent *dp = nullptr;
  while ((dp = readdir(dirp)) != nullptr) {
    if (strcmp(dp->d_name, ".") == 0 || strcmp(dp->d_name, "..") == 0) {
      continue;
    } else if (dp->d_type == DT_REG) {
      char first_element = '.';
      if (dp->d_name[0] != first_element) {
        continue;
      }
      std::string filename(dp->d_name);
      if (filename.empty()) {
        continue;
      }
      if(access((dir_name + "/" + filename).c_str(), kFOk) != 0) {
        LOG_WARN("The file to be renamed : {} does not exist ", filename);
        continue;
      }
      std::string file_name_cut = filename.substr(1);
      if(access((dir_name + "/" + file_name_cut).c_str(), kFOk) == 0) {
        if (remove((dir_name + "/" + file_name_cut).c_str()) != 0) {
          LOG_WARN("Failed to remove the existing file: {}. errno: {}", file_name_cut, errno);
        }
      }
      if (rename((dir_name + "/" + filename).c_str(), (dir_name + "/" + file_name_cut).c_str()) != 0) {
        LOG_WARN("Rename hidden file {} failed. errno: {}", filename, errno);
      }
    } else if (dp->d_type == DT_LNK) {
      continue;
    } else if (dp->d_type == DT_DIR) {
      std::string sub_dir_name = dir_name;
      sub_dir_name.append("/");
      sub_dir_name.append(dp -> d_name);
      ChangeHiddenFiles(sub_dir_name);
    }

  }
  closedir(dirp);

  return true;
}

bool DeleteHidFiles(const std::string& dir_name) {
  DIR *dirp = opendir(dir_name.c_str());
  if (!dirp) {
    LOG_ERROR("opendir: {} failed", dir_name);
    return false;
  }

  struct dirent *dp = nullptr;
  while ((dp = readdir(dirp)) != nullptr) {
    if (strcmp(dp->d_name, ".") == 0 || strcmp(dp->d_name, "..") == 0) {
      continue;
    } else if (dp->d_type == DT_REG) {
      char first_element = '.';
      if (dp->d_name[0] != first_element) {
        continue;
      }
      std::string filename(dp->d_name);
      remove((dir_name + "/" + filename).c_str());
    } else if (dp->d_type == DT_LNK) {
      continue;
    } else if (dp->d_type == DT_DIR) {
      std::string sub_dir_name = dir_name;
      sub_dir_name.append("/");
      sub_dir_name.append(dp -> d_name);
      DeleteHidFiles(sub_dir_name);
    }

  }
  closedir(dirp);
  return true;
}
#endif

bool ChangeCurrentFileName(const std::string& dir_name, std::string file_name) {
  if (file_name.empty()) {
    return false;
  }
  if (file_name.at(0) != '.') {
    return false;
  }
  if(access((dir_name + "/" + file_name).c_str(), kFOk) != 0) {
    LOG_WARN("The file to be renamed : {} does not exist ", file_name);
    return false;
  }
  std::string file_name_cut = file_name.substr(1);
  if(access((dir_name + "/" + file_name_cut).c_str(), kFOk) == 0) {
    if (remove((dir_name + "/" + file_name_cut).c_str()) != 0) {
      LOG_WARN("Failed to remove the existing file: {}. errno: {}", file_name_cut, errno);
    }
  }
  if (rename((dir_name + "/" + file_name).c_str(), (dir_name + "/" + file_name_cut).c_str()) != 0) {
    LOG_WARN("Rename hidden file {} failed. errno: {}", file_name, errno);
    return false;
  }
  return true;
}

bool StoreFileName(const char* filename, std::multimap<std::string, std::string> &filenames) {
  std::string str_filename(filename); 
  if (str_filename.empty()) {
    return false;
  }
  std::string record_time = str_filename.substr(0, kLengthOfTimeInFilename);
  filenames.insert(std::make_pair(record_time, str_filename));
  return true;
}

bool MakeDirecotory(std::string dir) {
  detail::DirectoryCreationPlan plan;
#ifdef WIN32
  const detail::DirectoryPathStyle path_style =
      detail::DirectoryPathStyle::kWindows;
#else
  const detail::DirectoryPathStyle path_style =
      detail::DirectoryPathStyle::kUnix;
#endif
  if (!detail::BuildDirectoryCreationPlan(dir, path_style, &plan)) {
    return false;
  }

  if (!plan.required_existing_root.empty() &&
      !IsDirectory(plan.required_existing_root)) {
    return false;
  }
#ifdef WIN32
  std::string current = plan.creation_prefix;
  for (const auto& component : plan.components) {
    if (!current.empty() && current.back() != '/' &&
        !(path_style == detail::DirectoryPathStyle::kWindows &&
          current.back() == ':')) {
      current.push_back('/');
    }
    current.append(component);
    if (!CreateDirectoryComponent(current)) {
      return false;
    }
  }
  return IsDirectory(plan.normalized_path);
#else
  ScopedDescriptor directory;
  return OpenDirectoryComponents(plan, plan.components.size(), true, true,
                                 &directory);
#endif
}

std::FILE* OpenDiagnosticFile(const std::string& path) {
#ifdef WIN32
  return std::fopen(path.c_str(), "ab");
#else
  detail::DirectoryCreationPlan plan;
  if (!detail::BuildDirectoryCreationPlan(
          path, detail::DirectoryPathStyle::kUnix, &plan) ||
      plan.components.empty()) {
    return nullptr;
  }

  ScopedDescriptor directory;
  if (!OpenDirectoryComponents(plan, plan.components.size() - 1, false,
                               false, &directory)) {
    return nullptr;
  }

  const std::string& filename = plan.components.back();
  ScopedDescriptor file(openat(
      directory.get(), filename.c_str(),
      O_WRONLY | O_APPEND | O_CREAT | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC,
      kPrivateFileMode));
  if (file.get() < 0) {
    return nullptr;
  }

  struct stat status = {};
  if (fstat(file.get(), &status) != 0 || !S_ISREG(status.st_mode) ||
      status.st_uid != geteuid() || status.st_nlink != 1 ||
      fchmod(file.get(), kPrivateFileMode) != 0) {
    return nullptr;
  }

  const int descriptor = file.Release();
  std::FILE* stream = fdopen(descriptor, "ab");
  if (stream == nullptr) {
    close(descriptor);
  }
  return stream;
#endif
}

bool IsDirectoryExits(std::string dir) {
  return IsDirectory(dir);
}

} // namespace lidar
}  // namespace livox
