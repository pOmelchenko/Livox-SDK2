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

#ifndef LIVOX_LIDAR_UPGRADER_H_
#define LIVOX_LIDAR_UPGRADER_H_

#include <chrono>
#include <condition_variable>
#include <fstream>
#include <functional>
#include <ios>
#include <memory>
#include <mutex>
#include <thread>

#include "firmware.h"
#include "../comm/define.h"
#include "livox_lidar_def.h"

namespace livox {
namespace lidar {

static const uint8_t EraseFirmware = 0x34;

class LivoxLidarUpgrader {
 public:  
  using Clock = std::chrono::steady_clock;
  using ClockNow = std::function<Clock::time_point()>;
  using UpgradeProgressCallback = std::function<void(uint32_t handle, LivoxLidarUpgradeState state)>;

  LivoxLidarUpgrader(const Firmware& firmware, const uint32_t handle);
  LivoxLidarUpgrader(const Firmware& firmware, const uint32_t handle,
      const ClockNow& clock_now);
  ~LivoxLidarUpgrader();
  LivoxLidarUpgrader(const LivoxLidarUpgrader&) = delete;
  LivoxLidarUpgrader& operator=(const LivoxLidarUpgrader&) = delete;

  void AddUpgradeProgressObserver(UpgradeProgressCallback observer);
  bool StartUpgradeLivoxLidar();
  bool StartUpgradeLivoxLidar(std::thread (*launch_worker)(LivoxLidarUpgrader*));

  livox_status StartUpgrade();
  livox_status XferFirmware();
  livox_status CompleteXferFirmware();
  livox_status GetUpgradeProgress();
  livox_status UpgradeComplete();

  static void StartUpgradeResponseHandler(livox_status status, uint32_t handle,
      LivoxLidarStartUpgradeResponse* response, void* client_data);
  static void XferFirmwareResponseHandler(livox_status status, uint32_t handle,
      LivoxLidarXferFirmwareResponse* response, void* client_data);
  static void CompleteXferFirmwareResponseHandler(livox_status status, uint32_t handle,
      LivoxLidarCompleteXferFirmwareResponse* response, void* client_data);
  static void GetProgressResponseHandler(livox_status status, uint32_t handle,
      LivoxLidarGetUpgradeProgressResponse* response, void* client_data);
  static void UpgradeCompleteResponseHandler(livox_status status, uint32_t handle,
      LivoxLidarRebootResponse* response, void* client_data);

  int32_t LivoxLidarFsmStateChange(LivoxLidarFsmEvent event);
  void FsmEventHandler(LivoxLidarFsmEvent event, uint8_t progress);

  bool IsUpgradeComplete();
  bool IsUpgradeError();

 private:
  struct CallbackContext;
  class CallbackOperationGuard;

  enum CompletionState {
    kUpgradeNotStarted,
    kUpgradeRunning,
    kUpgradeFinishing,
    kUpgradeSucceeded,
    kUpgradeFailed
  };

  void WaitForUpgradeCompletion();
  void PublishTerminalState(CompletionState result);
  void StopCallbacks();
  Clock::time_point CalculateUpgradeDeadline(Clock::time_point started_at) const;

  const Firmware& firmware_;
  uint32_t read_offset_;
  uint32_t read_length_;
  uint32_t handle_;
  uint32_t fsm_state_;

  uint32_t upgrade_error_;
  uint8_t highest_progress_;

  uint32_t try_count_;
  uint32_t nonterminal_start_count_;
  std::thread upgrade_thread_;
  UpgradeProgressCallback observer_;
  std::mutex completion_mutex_;
  std::condition_variable completion_cv_;
  CompletionState completion_state_;
  ClockNow clock_now_;
  Clock::time_point upgrade_deadline_;
  Clock::time_point progress_stall_deadline_;
  std::shared_ptr<CallbackContext> callback_context_;
};

} // namespace comm
} // namespace LIVOX_LIDAR_UPGRADER_H_

#endif
