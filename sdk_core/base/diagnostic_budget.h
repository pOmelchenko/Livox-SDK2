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

#ifndef LIVOX_DIAGNOSTIC_BUDGET_H_
#define LIVOX_DIAGNOSTIC_BUDGET_H_

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <mutex>
#include <string>

namespace livox {
namespace lidar {
namespace detail {

inline std::string SafeDiagnosticFileComponent(const std::string& value) {
  std::string safe;
  safe.reserve(value.size());
  for (const unsigned char character : value) {
    if (std::isalnum(character) || character == '-' || character == '_' ||
        character == '.') {
      safe.push_back(static_cast<char>(character));
    } else {
      safe.push_back('_');
    }
  }
  return safe.empty() ? "unknown" : safe;
}

class DiagnosticByteBudget {
 public:
  explicit DiagnosticByteBudget(uint64_t limit, uint64_t initial_usage = 0)
      : limit_(limit), usage_(initial_usage) {}

  bool Reserve(uint64_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (usage_ > limit_ || bytes > limit_ - usage_) {
      return false;
    }
    usage_ += bytes;
    return true;
  }

  void Release(uint64_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    usage_ = bytes >= usage_ ? 0 : usage_ - bytes;
  }

  uint64_t usage() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return usage_;
  }

 private:
  const uint64_t limit_;
  uint64_t usage_;
  mutable std::mutex mutex_;
};

class DiagnosticRateLimiter {
 public:
  DiagnosticRateLimiter(uint64_t bytes_per_second, uint64_t burst_bytes)
      : bytes_per_second_(bytes_per_second),
        burst_bytes_(burst_bytes),
        available_bytes_(static_cast<double>(burst_bytes)),
        last_refill_(std::chrono::steady_clock::now()) {}

  bool Consume(uint64_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    Refill();
    if (static_cast<double>(bytes) > available_bytes_) {
      return false;
    }
    available_bytes_ -= static_cast<double>(bytes);
    return true;
  }

  void Refund(uint64_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    Refill();
    available_bytes_ = (std::min)(
        static_cast<double>(burst_bytes_),
        available_bytes_ + static_cast<double>(bytes));
  }

 private:
  void Refill() {
    const auto now = std::chrono::steady_clock::now();
    const std::chrono::duration<double> elapsed = now - last_refill_;
    available_bytes_ = (std::min)(
        static_cast<double>(burst_bytes_),
        available_bytes_ + elapsed.count() *
            static_cast<double>(bytes_per_second_));
    last_refill_ = now;
  }

  const uint64_t bytes_per_second_;
  const uint64_t burst_bytes_;
  double available_bytes_;
  std::chrono::steady_clock::time_point last_refill_;
  std::mutex mutex_;
};

}  // namespace detail
}  // namespace lidar
}  // namespace livox

#endif  // LIVOX_DIAGNOSTIC_BUDGET_H_
