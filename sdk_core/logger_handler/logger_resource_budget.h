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

#ifndef LIVOX_LOGGER_RESOURCE_BUDGET_H_
#define LIVOX_LOGGER_RESOURCE_BUDGET_H_

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

#include "base/diagnostic_budget.h"

namespace livox {
namespace lidar {

inline bool IsSupportedLogType(uint8_t log_type) {
  return log_type == 0 || log_type == 1;
}

class LoggerResourceBudget {
 public:
  LoggerResourceBudget(uint64_t realtime_limit, uint64_t exception_limit,
                       uint64_t realtime_usage, uint64_t exception_usage,
                       uint64_t realtime_files = 0,
                       uint64_t exception_files = 0)
      : realtime_limit_(realtime_limit),
        exception_limit_(exception_limit),
        realtime_usage_(realtime_usage),
        exception_usage_(exception_usage),
        realtime_files_(realtime_files),
        exception_files_(exception_files),
        queue_budget_(32ULL * 1024 * 1024),
        rate_limiter_(64ULL * 1024 * 1024, 64ULL * 1024 * 1024) {}

  bool ReserveQueue(uint64_t bytes) {
    return queue_budget_.Reserve(bytes);
  }

  void ReleaseQueue(uint64_t bytes) {
    queue_budget_.Release(bytes);
  }

  bool ConsumeRate(uint64_t bytes) {
    return rate_limiter_.Consume(bytes);
  }

  void RefundRate(uint64_t bytes) {
    rate_limiter_.Refund(bytes);
  }

  bool ReserveDisk(uint32_t owner, uint8_t log_type, uint64_t bytes) {
    std::lock_guard<std::mutex> lock(disk_mutex_);
    uint64_t* global_usage = GlobalUsage(log_type);
    uint64_t* device_usage = DeviceUsageFor(owner, log_type);
    const uint64_t type_limit = DiskLimit(log_type);
    const uint64_t total_limit = realtime_limit_ + exception_limit_;
    const uint64_t total_usage = realtime_usage_ + exception_usage_;
    if (!global_usage || !device_usage || *global_usage > type_limit ||
        bytes > type_limit - *global_usage || *device_usage > type_limit ||
        bytes > type_limit - *device_usage || total_usage > total_limit ||
        bytes > total_limit - total_usage) {
      if (global_usage && bytes <= type_limit) {
        uint64_t& headroom = log_type == 0 ? realtime_headroom_
                                          : exception_headroom_;
        headroom = (std::max)(headroom, bytes);
      }
      return false;
    }
    *global_usage += bytes;
    *device_usage += bytes;
    return true;
  }

  bool NeedsCleanup(uint8_t log_type) {
    std::lock_guard<std::mutex> lock(disk_mutex_);
    const uint64_t* usage = GlobalUsage(log_type);
    const uint64_t limit = DiskLimit(log_type);
    const uint64_t* files = GlobalFiles(log_type);
    if (!usage || !files) {
      return false;
    }
    if (limit == 0) {
      return *usage != 0 || *files != 0;
    }
    uint64_t& headroom = log_type == 0 ? realtime_headroom_
                                      : exception_headroom_;
    if (*usage >= limit || headroom > limit - *usage) {
      return true;
    }
    headroom = 0;
    return *files >= FileLimit(limit);
  }

  void ReleaseDisk(uint32_t owner, uint8_t log_type, uint64_t bytes) {
    std::lock_guard<std::mutex> lock(disk_mutex_);
    uint64_t* global_usage = GlobalUsage(log_type);
    uint64_t* device_usage = DeviceUsageFor(owner, log_type);
    if (!global_usage || !device_usage) {
      return;
    }
    SaturatingRelease(global_usage, bytes);
    SaturatingRelease(device_usage, bytes);
  }

  bool ReserveFile(uint32_t owner, uint8_t log_type) {
    std::lock_guard<std::mutex> lock(disk_mutex_);
    uint64_t* global_files = GlobalFiles(log_type);
    uint64_t* device_files = DeviceFilesFor(owner, log_type);
    const uint64_t type_limit = FileLimit(DiskLimit(log_type));
    const uint64_t total_limit = FileLimit(realtime_limit_) +
                                 FileLimit(exception_limit_);
    if (!global_files || !device_files || *global_files >= type_limit ||
        *device_files >= type_limit ||
        realtime_files_ + exception_files_ >= total_limit) {
      return false;
    }
    ++(*global_files);
    ++(*device_files);
    return true;
  }

  void ReleaseFile(uint32_t owner, uint8_t log_type) {
    std::lock_guard<std::mutex> lock(disk_mutex_);
    uint64_t* global_files = GlobalFiles(log_type);
    uint64_t* device_files = DeviceFilesFor(owner, log_type);
    if (!global_files || !device_files) {
      return;
    }
    SaturatingRelease(global_files, 1);
    SaturatingRelease(device_files, 1);
  }

  void RegisterCompletedFile(const std::string& file_name, uint32_t owner,
                             uint8_t log_type, uint64_t bytes) {
    std::lock_guard<std::mutex> lock(disk_mutex_);
    completed_files_[file_name] = CompletedFile{owner, log_type, bytes};
  }

  void ForgetCompletedFile(const std::string& file_name) {
    std::lock_guard<std::mutex> lock(disk_mutex_);
    completed_files_.erase(file_name);
  }

  void ReleaseCompletedFile(uint8_t log_type, const std::string& file_name,
                            uint64_t bytes) {
    std::lock_guard<std::mutex> lock(disk_mutex_);
    uint64_t* global_usage = GlobalUsage(log_type);
    uint64_t* global_files = GlobalFiles(log_type);
    if (!global_usage || !global_files) {
      return;
    }
    const auto file = completed_files_.find(file_name);
    SaturatingRelease(global_usage,
                      file == completed_files_.end()
                          ? bytes
                          : file->second.bytes);
    SaturatingRelease(global_files, 1);
    if (file == completed_files_.end() || file->second.log_type != log_type) {
      return;
    }
    uint64_t* device_usage = DeviceUsageFor(file->second.owner, log_type);
    uint64_t* device_files = DeviceFilesFor(file->second.owner, log_type);
    SaturatingRelease(device_usage, file->second.bytes);
    SaturatingRelease(device_files, 1);
    completed_files_.erase(file);
  }

 private:
  struct DeviceUsage {
    uint64_t realtime_bytes {0};
    uint64_t exception_bytes {0};
    uint64_t realtime_files {0};
    uint64_t exception_files {0};
  };

  struct CompletedFile {
    uint32_t owner;
    uint8_t log_type;
    uint64_t bytes;
  };

  static uint64_t FileLimit(uint64_t byte_limit) {
    return byte_limit == 0
        ? 0
        : std::min<uint64_t>(
              65536, std::max<uint64_t>(1, byte_limit / 4096));
  }

  static void SaturatingRelease(uint64_t* usage, uint64_t amount) {
    if (usage) {
      *usage = amount >= *usage ? 0 : *usage - amount;
    }
  }

  uint64_t DiskLimit(uint8_t log_type) const {
    return log_type == 0 ? realtime_limit_ : exception_limit_;
  }

  uint64_t* GlobalUsage(uint8_t log_type) {
    if (log_type == 0) return &realtime_usage_;
    if (log_type == 1) return &exception_usage_;
    return nullptr;
  }

  uint64_t* GlobalFiles(uint8_t log_type) {
    if (log_type == 0) return &realtime_files_;
    if (log_type == 1) return &exception_files_;
    return nullptr;
  }

  uint64_t* DeviceUsageFor(uint32_t owner, uint8_t log_type) {
    if (log_type == 0) return &device_usage_[owner].realtime_bytes;
    if (log_type == 1) return &device_usage_[owner].exception_bytes;
    return nullptr;
  }

  uint64_t* DeviceFilesFor(uint32_t owner, uint8_t log_type) {
    if (log_type == 0) return &device_usage_[owner].realtime_files;
    if (log_type == 1) return &device_usage_[owner].exception_files;
    return nullptr;
  }

  const uint64_t realtime_limit_;
  const uint64_t exception_limit_;
  uint64_t realtime_headroom_ {0};
  uint64_t exception_headroom_ {0};
  uint64_t realtime_usage_;
  uint64_t exception_usage_;
  uint64_t realtime_files_;
  uint64_t exception_files_;
  std::map<uint32_t, DeviceUsage> device_usage_;
  std::map<std::string, CompletedFile> completed_files_;
  std::mutex disk_mutex_;
  detail::DiagnosticByteBudget queue_budget_;
  detail::DiagnosticRateLimiter rate_limiter_;
};

}  // namespace lidar
}  // namespace livox

#endif  // LIVOX_LOGGER_RESOURCE_BUDGET_H_
