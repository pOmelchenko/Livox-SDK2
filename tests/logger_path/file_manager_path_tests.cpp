// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Pavel Omelchenko.

#include "logger_handler/directory_creation_plan.h"
#include "logger_handler/file_manager.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#ifndef WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;

using livox::lidar::detail::DirectoryCreationPlan;
using livox::lidar::detail::DirectoryPathStyle;

int failures = 0;

void Expect(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAILED: " << message << std::endl;
    ++failures;
  }
}

void ExpectPlan(const std::string& label, const std::string& input,
                DirectoryPathStyle style,
                const std::string& expected_normalized,
                const std::string& expected_required_root,
                const std::string& expected_creation_prefix,
                const std::vector<std::string>& expected_components) {
  DirectoryCreationPlan plan;
  Expect(livox::lidar::detail::BuildDirectoryCreationPlan(
             input, style, &plan),
         label + " should produce a plan");
  Expect(plan.normalized_path == expected_normalized,
         label + " normalized path");
  Expect(plan.required_existing_root == expected_required_root,
         label + " required root");
  Expect(plan.creation_prefix == expected_creation_prefix,
         label + " creation prefix");
  Expect(plan.components == expected_components, label + " components");
}

void TestPathPlans() {
  ExpectPlan("Windows drive rooted", "C:\\logs\\nested",
             DirectoryPathStyle::kWindows, "C:/logs/nested", "",
             "C:/", {"logs", "nested"});
  ExpectPlan("Windows drive relative", "C:logs\\nested",
             DirectoryPathStyle::kWindows, "C:logs/nested", "",
             "C:", {"logs", "nested"});
  ExpectPlan("Windows current drive rooted", "\\logs\\nested",
             DirectoryPathStyle::kWindows, "/logs/nested", "",
             "/", {"logs", "nested"});
  ExpectPlan("Windows UNC", "\\\\server\\share\\logs\\nested",
             DirectoryPathStyle::kWindows, "//server/share/logs/nested",
             "//server/share", "//server/share", {"logs", "nested"});
  ExpectPlan("Unix literal backslash", "/tmp/logs\\2026",
             DirectoryPathStyle::kUnix, "/tmp/logs\\2026", "",
             "/", {"tmp", "logs\\2026"});

  DirectoryCreationPlan invalid_plan;
  Expect(!livox::lidar::detail::BuildDirectoryCreationPlan(
             "\\\\server", DirectoryPathStyle::kWindows, &invalid_plan),
         "UNC path without a share should be rejected");
}

void TestPlanStorageIsLinear() {
  constexpr std::size_t kComponentCount = 5000;
  std::string path;
  path.reserve(kComponentCount * 2);
  for (std::size_t index = 0; index < kComponentCount; ++index) {
    if (!path.empty()) {
      path.push_back('/');
    }
    path.push_back('a');
  }

  DirectoryCreationPlan plan;
  Expect(livox::lidar::detail::BuildDirectoryCreationPlan(
             path, DirectoryPathStyle::kUnix, &plan),
         "many-component path should produce a plan");
  std::size_t stored_component_bytes = 0;
  for (const auto& component : plan.components) {
    stored_component_bytes += component.size();
  }
  Expect(plan.components.size() == kComponentCount,
         "many-component plan should retain every component");
  Expect(stored_component_bytes == kComponentCount,
         "many-component plan storage should be linear in input size");
}

void TestNativeFilesystem() {
  const auto unique =
      std::chrono::high_resolution_clock::now().time_since_epoch().count();
  const fs::path base =
      fs::canonical(fs::temp_directory_path()) /
      ("livox_sdk2_logger_path_" + std::to_string(unique));
  const fs::path nested = base / "nested" / "leaf";

  Expect(livox::lidar::MakeDirecotory(nested.string()),
         "native nested path should be created");
  Expect(fs::is_directory(nested), "native nested path should exist");

  const fs::path quota_dir = base / "quota";
  fs::create_directories(quota_dir);
  const std::string completed_name =
      "2026-01-02_03-04-05_device_0_1.dat";
  const std::string active_name = "." + completed_name;
  std::ofstream(quota_dir / completed_name).put('c');
  std::ofstream(quota_dir / active_name).put('a');
  std::multimap<std::string, std::string> completed_files;
  Expect(livox::lidar::GetFileNames(quota_dir.string(), completed_files),
         "logger quota directory should be readable");
  bool found_completed = false;
  bool found_active = false;
  for (const auto& entry : completed_files) {
    found_completed = found_completed || entry.second == completed_name;
    found_active = found_active || entry.second == active_name;
  }
  Expect(found_completed, "completed logger files should be reclaimable");
  Expect(!found_active, "active logger files should not be reclaimable");

#ifdef WIN32
  const fs::path original_current = fs::current_path();
  fs::current_path(base);
  const std::string drive_component =
      "livox_sdk2_drive_relative_" + std::to_string(unique);
  const std::string drive_relative =
      base.root_name().string() + drive_component + "\\nested";
  Expect(livox::lidar::MakeDirecotory(drive_relative),
         "Windows drive-relative path should be created");
  Expect(fs::is_directory(base / drive_component / "nested"),
         "Windows drive-relative path should stay below the drive CWD");
  fs::current_path(original_current);

  std::error_code escaped_cleanup_error;
  fs::remove_all(base.root_path() / drive_component, escaped_cleanup_error);
  Expect(!escaped_cleanup_error, "escaped drive-root cleanup");
#else
  const fs::path literal_backslash = base / "logs\\2026";
  const fs::path split_path = base / "logs" / "2026";
  Expect(livox::lidar::MakeDirecotory(literal_backslash.string()),
         "Unix literal-backslash path should be created");
  Expect(fs::is_directory(literal_backslash),
         "Unix literal-backslash directory should exist");
  Expect(!fs::exists(split_path),
         "Unix literal backslash should not create split directories");
#endif

  std::error_code cleanup_error;
  fs::remove_all(base, cleanup_error);
  Expect(!cleanup_error, "temporary directory cleanup");
}

#ifndef WIN32
mode_t Permissions(const fs::path& path) {
  struct stat status = {};
  return stat(path.c_str(), &status) == 0 ? status.st_mode & 0777 : 0;
}

void TestPrivateDiagnosticOutput() {
  const auto unique =
      std::chrono::high_resolution_clock::now().time_since_epoch().count();
  const fs::path base =
      fs::canonical(fs::temp_directory_path()) /
      ("livox_sdk2_private_diagnostics_" + std::to_string(unique));
  const fs::path diagnostic_dir = base / "diagnostics";

  const mode_t original_mask = umask(0);
  const bool directory_created =
      livox::lidar::MakeDirecotory(diagnostic_dir.string());
  umask(original_mask);
  Expect(directory_created, "diagnostic directory should be created");
  Expect(Permissions(diagnostic_dir) == 0700,
         "diagnostic directory should be private under a permissive umask");
  Expect(chmod(diagnostic_dir.c_str(), 0777) == 0,
         "test should widen the existing diagnostic directory");
  Expect(livox::lidar::MakeDirecotory(diagnostic_dir.string()),
         "owned diagnostic directory should reopen");
  Expect(Permissions(diagnostic_dir) == 0700,
         "existing diagnostic directory should be tightened to private mode");

  const fs::path diagnostic_file = diagnostic_dir / "capture.dat";
  const mode_t file_mask = umask(0);
  std::FILE* file =
      livox::lidar::OpenDiagnosticFile(diagnostic_file.string());
  umask(file_mask);
  Expect(file != nullptr, "diagnostic file should be created");
  if (file != nullptr) {
    Expect(std::fwrite("a", 1, 1, file) == 1,
           "diagnostic file should accept ordinary data");
    std::fclose(file);
  }
  Expect(Permissions(diagnostic_file) == 0600,
         "diagnostic file should be private under a permissive umask");

  Expect(chmod(diagnostic_file.c_str(), 0666) == 0,
         "test should widen the existing diagnostic file");
  file = livox::lidar::OpenDiagnosticFile(diagnostic_file.string());
  Expect(file != nullptr, "owned regular diagnostic file should reopen");
  if (file != nullptr) {
    Expect(std::fwrite("b", 1, 1, file) == 1,
           "reopened diagnostic file should preserve append behavior");
    std::fclose(file);
  }
  Expect(Permissions(diagnostic_file) == 0600,
         "reopened diagnostic file should be tightened to private mode");
  Expect(fs::file_size(diagnostic_file) == 2,
         "reopened diagnostic file should retain existing data");

  const fs::path target = diagnostic_dir / "target.dat";
  std::ofstream(target).put('x');
  const fs::path link = diagnostic_dir / "capture-link.dat";
  fs::create_symlink(target, link);
  file = livox::lidar::OpenDiagnosticFile(link.string());
  Expect(file == nullptr, "diagnostic file symlink should be rejected");
  if (file != nullptr) {
    std::fclose(file);
  }
  Expect(fs::file_size(target) == 1,
         "rejected diagnostic symlink should not modify its target");

  const fs::path hard_link = diagnostic_dir / "capture-hard-link.dat";
  fs::create_hard_link(target, hard_link);
  file = livox::lidar::OpenDiagnosticFile(hard_link.string());
  Expect(file == nullptr,
         "multiply linked diagnostic target should be rejected");
  if (file != nullptr) {
    std::fclose(file);
  }
  Expect(fs::file_size(target) == 1,
         "rejected diagnostic hard link should not modify its target");

  const fs::path linked_directory = base / "linked-diagnostics";
  fs::create_directory_symlink(diagnostic_dir, linked_directory);
  file = livox::lidar::OpenDiagnosticFile(
      (linked_directory / "through-link.dat").string());
  Expect(file == nullptr,
         "diagnostic path with a symlink component should be rejected");
  if (file != nullptr) {
    std::fclose(file);
  }

  const fs::path directory_target = diagnostic_dir / "not-a-file";
  fs::create_directory(directory_target);
  file = livox::lidar::OpenDiagnosticFile(directory_target.string());
  Expect(file == nullptr, "non-regular diagnostic target should be rejected");
  if (file != nullptr) {
    std::fclose(file);
  }

  std::error_code cleanup_error;
  fs::remove_all(base, cleanup_error);
  Expect(!cleanup_error, "private diagnostic cleanup");
}

void TestSearchableDiagnosticAncestors() {
  if (geteuid() == 0) {
    std::cout << "SKIPPED: directory search permissions require a non-root user"
              << std::endl;
    return;
  }

  const auto unique =
      std::chrono::high_resolution_clock::now().time_since_epoch().count();
  const fs::path base = fs::canonical(fs::temp_directory_path()) /
      ("livox_sdk2_searchable_diagnostics_" + std::to_string(unique));
  const fs::path ancestor = base / "search-only";
  fs::create_directories(ancestor);
  Expect(chmod(ancestor.c_str(), 0300) == 0,
         "test ancestor should allow writing and search without reading");
  Expect(access(ancestor.c_str(), R_OK) != 0,
         "test ancestor must not be readable by the test user");

  const fs::path diagnostic_dir = ancestor / "diagnostics";
  Expect(livox::lidar::MakeDirecotory(diagnostic_dir.string()),
         "diagnostic directory should be created below a search-only ancestor");
  Expect(Permissions(diagnostic_dir) == 0700,
         "directory below a search-only ancestor should remain private");

  std::FILE* file = livox::lidar::OpenDiagnosticFile(
      (diagnostic_dir / "capture.dat").string());
  Expect(file != nullptr,
         "diagnostic file should open below a search-only ancestor");
  if (file != nullptr) {
    std::fclose(file);
  }

  const fs::path original_current = fs::current_path();
  fs::current_path(ancestor);
  Expect(livox::lidar::MakeDirecotory("relative-diagnostics"),
         "search-only current directory should allow relative diagnostics");
  fs::current_path(original_current);
  Expect(Permissions(ancestor) == 0300,
         "traversal must preserve existing ancestor permissions");

  Expect(chmod(ancestor.c_str(), 0700) == 0,
         "restore ancestor read permission for cleanup");
  std::error_code cleanup_error;
  fs::remove_all(base, cleanup_error);
  Expect(!cleanup_error, "searchable diagnostic cleanup");
}
#endif

}  // namespace

int main() {
  TestPathPlans();
  TestPlanStorageIsLinear();
  TestNativeFilesystem();
#ifndef WIN32
  TestPrivateDiagnosticOutput();
  TestSearchableDiagnosticAncestors();
#endif
  return failures == 0 ? 0 : 1;
}
