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

#include "logger_handler.h"

#include <iostream>
#include <new>
#include <sstream>
#include <iomanip>
#ifdef WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "base/logging.h"
#include "command_handler/command_impl.h"
#include "device_manager.h"
#include "livox_lidar_def.h"
#include "file_manager.h"

namespace livox {
namespace lidar {

std::string GetCurFormatTime() {
  std::time_t t = std::time(nullptr);
  std::stringstream format_time;
  format_time << std::put_time(std::localtime(&t), "%Y-%m-%d_%H-%M-%S");
  return format_time.str();
}

void LoggerHandler::Init() {
  accepting_.store(true);
  is_stop_write_.store(false);
  thread_ptr_ = std::make_shared<std::thread>(&LoggerHandler::SaveToFile, this);
}

void LoggerHandler::Destory() {
  if (thread_ptr_) {
    is_stop_write_.store(true);
    thread_ptr_->join();
    thread_ptr_ = nullptr;
  }

  DropQueuedData();
  for (auto& file : current_files_) {
    FinalizeFile(file.first);
  }
}

void LoggerHandler::SaveToFile() {
  while (!is_stop_write_.load()) {
    Write();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

bool LoggerHandler::StoreLogBag(DeviceLoggerFilePushRequest* req, uint8_t flag) {
  if (!req || !resource_budget_ || !accepting_.load() ||
      !IsSupportedLogType(req->log_type)) {
    return false;
  }

  const uint64_t queue_bytes = sizeof(WriteBuffer) + req->data_length;
  if (!local_rate_limiter_.Consume(queue_bytes)) {
    return false;
  }
  if (!resource_budget_->ConsumeRate(queue_bytes)) {
    local_rate_limiter_.Refund(queue_bytes);
    return false;
  }
  if (!local_queue_budget_.Reserve(queue_bytes)) {
    local_rate_limiter_.Refund(queue_bytes);
    resource_budget_->RefundRate(queue_bytes);
    return false;
  }
  if (!resource_budget_->ReserveQueue(queue_bytes)) {
    local_queue_budget_.Release(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    resource_budget_->RefundRate(queue_bytes);
    return false;
  }
  if (!ReserveDisk(req->log_type, req->data_length)) {
    cleanup_requested_.store(true);
    local_queue_budget_.Release(queue_bytes);
    resource_budget_->ReleaseQueue(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    resource_budget_->RefundRate(queue_bytes);
    return false;
  }
  const bool reserve_file =
      flag == static_cast<uint8_t>(Flag::kCreateFile);
  if (reserve_file && !ReserveFile(req->log_type)) {
    cleanup_requested_.store(true);
    ReleaseDisk(req->log_type, req->data_length);
    local_queue_budget_.Release(queue_bytes);
    resource_budget_->ReleaseQueue(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    resource_budget_->RefundRate(queue_bytes);
    return false;
  }

  LOG_INFO("Transform Data Length : {}", req->data_length);
  WriteBuffer write_buff {};
  write_buff.log_type = req->log_type;
  write_buff.flag = flag;
  write_buff.file_index = req->file_index;
  write_buff.data_length = req->data_length;
  write_buff.trans_index = req->trans_index;
  write_buff.queue_bytes = queue_bytes;
  write_buff.file_reserved = reserve_file;

  try {
    if (write_buff.data_length != 0) {
      write_buff.data_ptr.reset(
          new uint8_t[write_buff.data_length],
          [] (uint8_t* buff) { delete[] buff; });
      memcpy(write_buff.data_ptr.get(), req->data, write_buff.data_length);
    }
    std::lock_guard<std::mutex> lock(queue_mutex_);
    queue_.push(std::move(write_buff));
  } catch (const std::bad_alloc&) {
    ReleaseDisk(req->log_type, req->data_length);
    if (reserve_file) {
      ReleaseFile(req->log_type);
    }
    local_queue_budget_.Release(queue_bytes);
    resource_budget_->ReleaseQueue(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    resource_budget_->RefundRate(queue_bytes);
    return false;
  }
  return true;
}

bool LoggerHandler::ReserveDisk(uint8_t log_type, uint64_t bytes) {
  return resource_budget_->ReserveDisk(handle_, log_type, bytes);
}

void LoggerHandler::ReleaseDisk(uint8_t log_type, uint64_t bytes) {
  resource_budget_->ReleaseDisk(handle_, log_type, bytes);
}

bool LoggerHandler::ReserveFile(uint8_t log_type) {
  return resource_budget_->ReserveFile(handle_, log_type);
}

void LoggerHandler::ReleaseFile(uint8_t log_type) {
  resource_budget_->ReleaseFile(handle_, log_type);
}

void LoggerHandler::ReleaseAdmission(const WriteBuffer& write_buff,
                                     bool release_disk) {
  local_queue_budget_.Release(write_buff.queue_bytes);
  if (resource_budget_) {
    resource_budget_->ReleaseQueue(write_buff.queue_bytes);
    if (release_disk) {
      ReleaseDisk(write_buff.log_type, write_buff.data_length);
      if (write_buff.file_reserved) {
        ReleaseFile(write_buff.log_type);
      }
    }
  }
}

void LoggerHandler::DropQueuedData() {
  std::queue<WriteBuffer> queue;
  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    queue.swap(queue_);
  }
  while (!queue.empty()) {
    ReleaseAdmission(queue.front(), true);
    queue.pop();
  }
}

void LoggerHandler::FinalizeFile(uint8_t log_type) {
  CurrentFileInfo& current_file = current_files_[log_type];
  if (current_file.fp) {
    std::fclose(current_file.fp);
    current_file.fp = nullptr;
  }
  if (!current_file.file_name.empty() &&
      current_file.file_name.front() == '.') {
    const std::string completed_name = current_file.file_name.substr(1);
    resource_budget_->RegisterCompletedFile(
        completed_name, handle_, log_type, current_file.disk_bytes);
    if (!ChangeCurrentFileName(log_branch_path_[log_type],
                               current_file.file_name)) {
      resource_budget_->ForgetCompletedFile(completed_name);
    }
    current_file.file_name.clear();
    current_file.disk_bytes = 0;
    if (cleanup_callback_) {
      cleanup_callback_();
    }
  }
}

bool LoggerHandler::WritePayload(const WriteBuffer& write_buff,
                                 std::FILE* file) {
  if (write_buff.data_length == 0) {
    return true;
  }
  const std::size_t written = std::fwrite(
      write_buff.data_ptr.get(), 1, write_buff.data_length, file);
  current_files_[write_buff.log_type].disk_bytes += written;
  if (written != write_buff.data_length) {
    ReleaseDisk(write_buff.log_type, write_buff.data_length - written);
    accepting_.store(false);
    return false;
  }
  if (std::fflush(file) != 0) {
    accepting_.store(false);
    return false;
  }
#ifdef WIN32
  const int sync_result = _commit(_fileno(file));
#else
  const int sync_result = fsync(fileno(file));
#endif
  if (sync_result != 0) {
    accepting_.store(false);
    return false;
  }
  return true;
}

void LoggerHandler::CreateFile(const WriteBuffer& write_buff) {
  std::string current_time_str = GetCurFormatTime();
  uint8_t log_type = write_buff.log_type;
  log_branch_path_[log_type] = log_root_path_ + (log_root_path_.back() == '/' ? "" : "/") + "type_" + std::to_string(log_type);
  if (!IsDirectoryExits(log_branch_path_[log_type])) {
    if (!MakeDirecotory(log_branch_path_[log_type])) {
      LOG_ERROR("Can't Create Dir {}", log_branch_path_[log_type]);
      ReleaseDisk(log_type, write_buff.data_length);
      ReleaseFile(log_type);
      accepting_.store(false);
      return;
    }
  }

  // The handling of the four given scenarios has already been included.
  if (current_files_[log_type].fp) {
    if ((current_files_[log_type].trans_index + 1) != write_buff.trans_index) {
      LOG_WARN("The terminal command to end the {}rd log file has been lost.", current_files_[log_type].file_index);
    }
    FinalizeFile(log_type);
  }

  current_files_[log_type].disk_bytes = 0;
  current_files_[log_type].file_name = "." + current_time_str + "_" +
      serial_num_ + "_" + std::to_string(handle_) + "_" +
      std::to_string(log_type) + "_" +
      std::to_string(write_buff.file_index) + "_" +
      std::to_string(file_sequence_++) + ".dat";
  std::string file_path = log_branch_path_[log_type] + "/" +
                          current_files_[log_type].file_name;
  LOG_INFO("file path : {}", file_path);
  current_files_[log_type].fp = std::fopen(file_path.c_str(), "ab");
  if (current_files_[log_type].fp) {
    if (!WritePayload(write_buff, current_files_[log_type].fp)) {
      FinalizeFile(log_type);
    }
  } else {
    ReleaseDisk(log_type, write_buff.data_length);
    ReleaseFile(log_type);
    current_files_[log_type].file_name.clear();
    accepting_.store(false);
  }
  current_files_[log_type].flag = write_buff.flag;
  current_files_[log_type].file_index = write_buff.file_index;
  current_files_[log_type].trans_index = write_buff.trans_index;
  LOG_INFO("Create File index: {}", (int)write_buff.file_index);
}

void LoggerHandler::WriteFile(const WriteBuffer& write_buff) {
  uint8_t log_type = write_buff.log_type;

  //check file index is equal
  if (current_files_[log_type].file_index != write_buff.file_index) {
    LOG_WARN("Log Type: {}, File Index error: last file index: {}, current file index: {}",
            (int)log_type,
            current_files_[log_type].file_index,
            write_buff.file_index);
    ReleaseDisk(log_type, write_buff.data_length);
    return;
  }
  
  if (current_files_[log_type].trans_index + 1 != write_buff.trans_index && write_buff.trans_index != 1) {
    LOG_WARN("Log Type: {}, Trans Index error: last trans index: {}, current trans index: {}",
            (int)log_type,
            current_files_[log_type].trans_index,
            write_buff.trans_index);
  }

  if (current_files_[log_type].fp) {
    if (!WritePayload(write_buff, current_files_[log_type].fp)) {
      FinalizeFile(log_type);
    }
  } else {
    LOG_ERROR("There is an issue with the lidar firmware, the starting file command is not sent from lidar. trans_index: {}", write_buff.trans_index);
    ReleaseDisk(log_type, write_buff.data_length);
  }
  current_files_[log_type].flag = write_buff.flag;
  current_files_[log_type].trans_index = write_buff.trans_index;
}

void LoggerHandler::StopFile(const WriteBuffer& write_buff) {
  uint8_t log_type = write_buff.log_type;

  if (current_files_[log_type].flag == static_cast<uint8_t>(Flag::kEndFile) &&
      current_files_[log_type].trans_index + 1 != write_buff.trans_index) {
    LOG_ERROR("There is an issue with the lidar firmware. Multiple terminal commands to close the log files with discontinuous trans_index.");
  }

  ReleaseDisk(log_type, write_buff.data_length);
  FinalizeFile(log_type);
  current_files_[log_type].flag = write_buff.flag;
  current_files_[log_type].trans_index = write_buff.trans_index;
}

void LoggerHandler::Write() {
  std::queue<WriteBuffer> queue;
  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    queue.swap(queue_);
  }

  while (!queue.empty()) {
    WriteBuffer& write_buff = queue.front();

    if (write_buff.trans_index < current_files_[write_buff.log_type].trans_index &&
        write_buff.flag != static_cast<uint8_t>(Flag::kCreateFile)) {
      ReleaseAdmission(write_buff, true);
      queue.pop();
      continue;
    }

    if(write_buff.flag == static_cast<uint8_t>(Flag::kCreateFile)) {
      CreateFile(write_buff);
    }

    if(write_buff.flag == static_cast<uint8_t>(Flag::kEndFile)) {
      StopFile(write_buff);
    }

    if(write_buff.flag == static_cast<uint8_t>(Flag::kTransferData)) {
      WriteFile(write_buff);
    }

    ReleaseAdmission(write_buff, false);
    queue.pop();
  }
}

} // namespace lidar
}  // namespace livox
