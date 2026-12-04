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

#ifndef LIVOX_LOGGER_HANDLER_
#define LIVOX_LOGGER_HANDLER_

#include <string>
#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <queue>
#include <mutex>
#include <thread>
#include <stdio.h>

#include "base/io_thread.h"
#include "base/noncopyable.h"

#include "command_handler/command_impl.h"
#include "comm/comm_port.h"
#include "comm/define.h"
#include "logger_handler/logger_resource_budget.h"

namespace livox {
namespace lidar {

class LoggerHandler {
 public:
  struct CurrentFileInfo {
    uint8_t flag {0};
    uint8_t file_index {0};
    uint32_t trans_index {0};
    uint64_t disk_bytes {0};
    std::FILE* fp {nullptr};
    std::string file_name {""};
  };

  struct WriteBuffer {
    uint8_t log_type {0};
    uint8_t flag {0};
    uint8_t file_index {0};
    uint16_t data_length {0};
    uint32_t trans_index {0};
    uint64_t queue_bytes {0};
    bool file_reserved {false};
    std::shared_ptr<uint8_t> data_ptr {nullptr};
  };

public:
  explicit LoggerHandler(
      std::string log_root_path, std::string serial_num, uint32_t handle,
      std::shared_ptr<LoggerResourceBudget> resource_budget = nullptr,
      std::function<void()> cleanup_callback = std::function<void()>()) :
    log_root_path_(log_root_path),
    serial_num_(detail::SafeDiagnosticFileComponent(serial_num)),
    handle_(handle),
    resource_budget_(resource_budget),
    cleanup_callback_(cleanup_callback),
    local_queue_budget_(8ULL * 1024 * 1024),
    local_rate_limiter_(16ULL * 1024 * 1024, 16ULL * 1024 * 1024),
    accepting_(true),
    is_stop_write_(false),
    thread_ptr_(nullptr) {
  };

  ~LoggerHandler() {
    Destory();
  }

  void Init();
  void Destory();

  bool StoreLogBag(DeviceLoggerFilePushRequest* req, uint8_t flag);
  bool TakeCleanupRequest() {
    return cleanup_requested_.exchange(false);
  }
  void CreateFile(const WriteBuffer& write_buff);
  void WriteFile(const WriteBuffer& write_buff);
  void StopFile(const WriteBuffer& write_buff);

  void Write();
  void SaveToFile();
private:
  void DropQueuedData();
  void FinalizeFile(uint8_t log_type);
  bool WritePayload(const WriteBuffer& write_buff, std::FILE* file);
  void ReleaseAdmission(const WriteBuffer& write_buff,
                        bool release_disk);
  bool ReserveDisk(uint8_t log_type, uint64_t bytes);
  void ReleaseDisk(uint8_t log_type, uint64_t bytes);
  bool ReserveFile(uint8_t log_type);
  void ReleaseFile(uint8_t log_type);

  std::string log_root_path_;
  std::map <uint8_t, std::string> log_branch_path_;
  std::string serial_num_;
  uint32_t handle_;
  uint64_t file_sequence_ {0};
  std::map <uint8_t, CurrentFileInfo> current_files_;

  std::shared_ptr<LoggerResourceBudget> resource_budget_;
  std::function<void()> cleanup_callback_;
  detail::DiagnosticByteBudget local_queue_budget_;
  detail::DiagnosticRateLimiter local_rate_limiter_;
  std::atomic<bool> accepting_;
  std::atomic<bool> cleanup_requested_ {false};

  std::mutex queue_mutex_;
  std::queue<WriteBuffer> queue_;
  std::atomic<bool> is_stop_write_;
  std::shared_ptr<std::thread> thread_ptr_;
};

} // namespace lidar
}  // namespace livox

#endif  // LIVOX_LOGGER_HANDLER_
