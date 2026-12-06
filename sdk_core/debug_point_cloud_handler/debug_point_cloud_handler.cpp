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

#include "debug_point_cloud_handler.h"

#include "FastCRC/FastCRC.h"
#include "logger_handler/file_manager.h"
#include "spdlog/fmt/fmt.h"

#include <algorithm>
#include <iostream>
#include <chrono>
#include <new>
#ifdef WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace livox {
namespace lidar {

DebugPointCloudHandler::DebugPointCloudHandler(
    std::uint32_t handle, std::string sn, std::uint8_t dev_type,
    std::string path,
    std::shared_ptr<detail::DiagnosticByteBudget> global_queue_budget,
    std::shared_ptr<detail::DiagnosticRateLimiter> global_rate_limiter,
    std::shared_ptr<detail::DiagnosticByteBudget> global_disk_budget,
    std::shared_ptr<detail::DiagnosticByteBudget> global_file_budget)
    : handle_(handle),
      sn_(sn),
      dev_type_(dev_type),
      file_size_(0),
      global_queue_budget_(global_queue_budget),
      global_rate_limiter_(global_rate_limiter),
      global_disk_budget_(global_disk_budget),
      global_file_budget_(global_file_budget),
      local_queue_budget_(32ULL * 1024 * 1024),
      local_rate_limiter_(64ULL * 1024 * 1024, 64ULL * 1024 * 1024) {
  if (path.size() > 1 && path.back() == '/') path.pop_back();
  file_path_ = path;
}

DebugPointCloudHandler::~DebugPointCloudHandler() {
  {
    std::lock_guard<std::mutex> lock(data_mutex_);
    if (!terminal_.load()) {
      enable_.store(false);
    }
  }
  cv_.notify_all();
  if (thread_ptr_) {
    thread_ptr_->join();
    thread_ptr_ = nullptr;
  }
  DropQueuedData();
  if (file_handle_) {
    std::fclose(file_handle_);
    file_handle_ = nullptr;
  }
  if (global_disk_budget_ && reserved_file_size_ > file_size_) {
    global_disk_budget_->Release(reserved_file_size_ - file_size_);
    reserved_file_size_ = file_size_;
  }
  if (global_file_budget_ && file_reserved_ && !file_created_) {
    global_file_budget_->Release(1);
    file_reserved_ = false;
  }
}

const std::string GetCurrentSystemTime() {
	auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
	std::tm now_tm;
  #ifdef WIN32
  localtime_s(&now_tm, &now);
  #else
  localtime_r(&now, &now_tm);
  #endif
  char buffer[128];
  strftime(buffer, sizeof(buffer), "%Y_%m_%d_%H_%M_%S", &now_tm);
	return buffer;
}

uint64_t DebugPointCloudHandler::QueueBytes(uint32_t data_size) {
  return sizeof(std::vector<uint8_t>) + data_size;
}

bool DebugPointCloudHandler::StoreData(uint8_t* buf, uint32_t buf_size) {
  if (!buf || !global_queue_budget_ || !global_rate_limiter_ ||
      !global_disk_budget_ || !global_file_budget_ || !IsAccepting()) {
    return false;
  }

  const uint64_t queue_bytes = QueueBytes(buf_size);
  if (!local_rate_limiter_.Consume(queue_bytes)) {
    return false;
  }
  if (!global_rate_limiter_->Consume(queue_bytes)) {
    local_rate_limiter_.Refund(queue_bytes);
    return false;
  }
  if (!local_queue_budget_.Reserve(queue_bytes)) {
    local_rate_limiter_.Refund(queue_bytes);
    global_rate_limiter_->Refund(queue_bytes);
    return false;
  }
  if (!global_queue_budget_->Reserve(queue_bytes)) {
    local_queue_budget_.Release(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    global_rate_limiter_->Refund(queue_bytes);
    return false;
  }

  std::unique_lock<std::mutex> lock(data_mutex_);
  if (!enable_.load() || terminal_.load()) {
    lock.unlock();
    ReleaseQueuedMemory(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    global_rate_limiter_->Refund(queue_bytes);
    return false;
  }

  const uint64_t header_bytes =
      buf_size != 0 && !header_reserved_
          ? sizeof(LivoxLidarDebugPointCloudFileHeader)
          : 0;
  const uint64_t disk_bytes = header_bytes + buf_size;
  if (reserved_file_size_ > max_file_size_ ||
      disk_bytes > max_file_size_ - reserved_file_size_) {
    StopAdmission();
    lock.unlock();
    ReleaseQueuedMemory(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    global_rate_limiter_->Refund(queue_bytes);
    return false;
  }
  const bool reserve_file = header_bytes != 0;
  if (reserve_file && !global_file_budget_->Reserve(1)) {
    StopAdmission();
    lock.unlock();
    ReleaseQueuedMemory(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    global_rate_limiter_->Refund(queue_bytes);
    return false;
  }
  if (!global_disk_budget_->Reserve(disk_bytes)) {
    if (reserve_file) {
      global_file_budget_->Release(1);
    }
    StopAdmission();
    lock.unlock();
    ReleaseQueuedMemory(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    global_rate_limiter_->Refund(queue_bytes);
    return false;
  }

  try {
    data_queue_.push(std::vector<uint8_t>(buf, buf + buf_size));
  } catch (const std::bad_alloc&) {
    global_disk_budget_->Release(disk_bytes);
    if (reserve_file) {
      global_file_budget_->Release(1);
    }
    lock.unlock();
    ReleaseQueuedMemory(queue_bytes);
    local_rate_limiter_.Refund(queue_bytes);
    global_rate_limiter_->Refund(queue_bytes);
    return false;
  }
  reserved_file_size_ += disk_bytes;
  header_reserved_ = header_reserved_ || header_bytes != 0;
  file_reserved_ = file_reserved_ || reserve_file;
  lock.unlock();
  cv_.notify_one();
  return true;
}

void DebugPointCloudHandler::ReleaseQueuedMemory(uint64_t bytes) {
  local_queue_budget_.Release(bytes);
  if (global_queue_budget_) {
    global_queue_budget_->Release(bytes);
  }
}

void DebugPointCloudHandler::DropQueuedData() {
  std::queue<std::vector<uint8_t>> queue;
  {
    std::lock_guard<std::mutex> lock(data_mutex_);
    queue.swap(data_queue_);
  }
  while (!queue.empty()) {
    ReleaseQueuedMemory(QueueBytes(
        static_cast<uint32_t>(queue.front().size())));
    queue.pop();
  }
}

void DebugPointCloudHandler::StopAdmission() {
  terminal_.store(true);
  cv_.notify_one();
}

bool DebugPointCloudHandler::WriteFileData(const void* data, std::size_t size) {
  if (size == 0) {
    return true;
  }
  const std::size_t written = std::fwrite(data, 1, size, file_handle_);
  file_size_ += written;
  return written == size;
}

bool DebugPointCloudHandler::SyncFile() {
  if (std::fflush(file_handle_) != 0) {
    return false;
  }
#ifdef WIN32
  return _commit(_fileno(file_handle_)) == 0;
#else
  return fsync(fileno(file_handle_)) == 0;
#endif
}

void DebugPointCloudHandler::WriteData() {
  while (enable_.load()) {
    std::queue<std::vector<uint8_t>> local_queue;
    {
      std::unique_lock<std::mutex> lock(data_mutex_);
      cv_.wait_for(lock, std::chrono::milliseconds(100),
                   [this] {
                     return !data_queue_.empty() || !enable_.load() ||
                            terminal_.load();
                   });
      if (!enable_.load() || (terminal_.load() && data_queue_.empty())) {
        break;
      }
      local_queue.swap(data_queue_);
    }

    const uint64_t size_before_batch = file_size_;
    bool write_success = true;
    while (write_success && !local_queue.empty()) {
      std::vector<uint8_t>& local_data = local_queue.front();
      const uint64_t queue_bytes = QueueBytes(
          static_cast<uint32_t>(local_data.size()));

      if (!local_data.empty() && !file_handle_) {
        char name_buf[256];
        snprintf(name_buf, sizeof(name_buf),
                 "lidar_%u_%s.LivoxDebugPointCloudData",
                 handle_, GetCurrentSystemTime().c_str());
        file_name_ = name_buf;
        std::string full_path = file_path_ + "/" + file_name_;
        file_handle_ = OpenDiagnosticFile(full_path);
        if (!file_handle_) {
          LOG_ERROR("Failed to open {} for writing", full_path);
          write_success = false;
        } else {
          file_created_ = true;
          FastCRC16 crc_16;
          LivoxLidarDebugPointCloudFileHeader file_header = {};
          file_header.file_ver  = {0x01};
          file_header.dev_type  = {dev_type_};
          file_header.data_type = {0x01};
          memcpy(file_header.sn, sn_.c_str(),
                 (std::min)(sizeof(file_header.sn), sn_.size()));
          file_header.crc16 = crc_16.ccitt(
              reinterpret_cast<const uint8_t*>(&file_header),
              offsetof(LivoxLidarDebugPointCloudFileHeader, crc16));
          write_success = WriteFileData(&file_header, sizeof(file_header));
        }
      }

      if (write_success && !local_data.empty()) {
        write_success = file_size_ <= max_file_size_ &&
            local_data.size() <= max_file_size_ - file_size_ &&
            WriteFileData(local_data.data(), local_data.size());
      }

      ReleaseQueuedMemory(queue_bytes);
      local_queue.pop();
    }

    if (!write_success || (file_size_ != size_before_batch && !SyncFile())) {
      {
        std::lock_guard<std::mutex> lock(data_mutex_);
        enable_.store(false);
        StopAdmission();
      }
      while (!local_queue.empty()) {
        ReleaseQueuedMemory(QueueBytes(
            static_cast<uint32_t>(local_queue.front().size())));
        local_queue.pop();
      }
      DropQueuedData();
      break;
    }
  }
}

bool DebugPointCloudHandler::Enable(bool enable) {
  if (enable) {
    if (terminal_.load()) {
      return false;
    }
    if (thread_ptr_) {
      enable_.store(false);
      cv_.notify_all();
      thread_ptr_->join();
      thread_ptr_ = nullptr;
    }
    enable_.store(true);
    thread_ptr_ = std::make_shared<std::thread>(&DebugPointCloudHandler::WriteData, this);
  } else {
    enable_.store(false);
    cv_.notify_all();
  }
  return true;
}

bool DebugPointCloudHandler::IsAccepting() const {
  return enable_.load() && !terminal_.load();
}

} // namespace lidar
}  // namespace livox
