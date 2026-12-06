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

#include "livox_lidar_upgrader.h"
#include "../command_handler/command_impl.h"

#include <string.h>

#include <atomic>
#include <exception>

namespace livox {
namespace lidar {

namespace {

// Preserve the existing worst-case retry allowance for each progress value,
// independent of how quickly successful polling responses arrive.
const std::chrono::milliseconds kProgressStallTimeout(
    static_cast<uint64_t>(kGetProgressTryCountLimit) *
    kGetProcessTryCountLimit * KDefaultTimeOut);

}  // namespace

struct LivoxLidarUpgrader::CallbackContext {
  explicit CallbackContext(LivoxLidarUpgrader* upgrader)
      : upgrader(upgrader), active_callbacks(0), stopping(false) {}

  std::mutex mutex;
  std::condition_variable callbacks_drained;
  LivoxLidarUpgrader* upgrader;
  std::size_t active_callbacks;
  bool stopping;
};

class LivoxLidarUpgrader::CallbackOperationGuard {
 public:
  explicit CallbackOperationGuard(void* client_data)
      : context_(static_cast<CallbackContext*>(client_data)),
        upgrader_(nullptr) {
    if (!context_) {
      return;
    }
    std::lock_guard<std::mutex> lock(context_->mutex);
    if (context_->stopping || !context_->upgrader) {
      return;
    }
    ++context_->active_callbacks;
    upgrader_ = context_->upgrader;
  }

  ~CallbackOperationGuard() {
    if (!upgrader_) {
      return;
    }
    std::lock_guard<std::mutex> lock(context_->mutex);
    --context_->active_callbacks;
    if (context_->active_callbacks == 0) {
      context_->callbacks_drained.notify_all();
    }
  }

  LivoxLidarUpgrader* GetUpgrader() const {
    return upgrader_;
  }

 private:
  CallbackContext* context_;
  LivoxLidarUpgrader* upgrader_;
};

// A transport may deliver its callback before SendCommand returns an error.
// Only an error that has no callback still needs an FSM transition.
template <class Response>
class UpgradeCommandCallback final : public FunctionStatusCallback<Response> {
 public:
  using Base = FunctionStatusCallback<Response>;
  UpgradeCommandCallback(typename Base::Fn handler, const std::shared_ptr<void>& context)
      : Base(handler, context.get(), context) {}

  void operator()(livox_status status, uint32_t handle, void* data) override {
    if (!claimed_.exchange(true)) {
      Base::operator()(status, handle, data);
    }
  }

  livox_status FinishSubmission(livox_status status) {
    if (status != kLivoxLidarStatusSuccess && claimed_.exchange(true)) {
      return kLivoxLidarStatusSuccess;
    }
    return status;
  }

 private:
  std::atomic<bool> claimed_{false};
};

typedef int32_t (LivoxLidarUpgrader::*FnFsmEvent)();

typedef struct {
  uint32_t state;
  uint32_t event;
  FnFsmEvent event_handler;
  uint32_t next_state;
} FsmEventTable;

const FsmEventTable upgrade_event_table[] = {
  {kLivoxLidarUpgradeIdle, kLivoxLidarEventRequestUpgrade, &LivoxLidarUpgrader::StartUpgrade, kLivoxLidarUpgradeRequest},
  {kLivoxLidarUpgradeRequest, kLivoxLidarEventRequestUpgrade, &LivoxLidarUpgrader::StartUpgrade, kLivoxLidarUpgradeRequest},
  {kLivoxLidarUpgradeRequest, kLivoxLidarEventXferFirmware, &LivoxLidarUpgrader::XferFirmware, kLivoxLidarUpgradeXferFirmware},
  {kLivoxLidarUpgradeXferFirmware, kLivoxLidarEventXferFirmware, &LivoxLidarUpgrader::XferFirmware, kLivoxLidarUpgradeXferFirmware},
  {kLivoxLidarUpgradeXferFirmware, kLivoxLidarEventCompleteXferFirmware, &LivoxLidarUpgrader::CompleteXferFirmware, kLivoxLidarUpgradeCompleteXferFirmware},
  {kLivoxLidarUpgradeCompleteXferFirmware, kLivoxLidarEventCompleteXferFirmware, &LivoxLidarUpgrader::CompleteXferFirmware, kLivoxLidarUpgradeCompleteXferFirmware},
  {kLivoxLidarUpgradeCompleteXferFirmware, kLivoxLidarEventGetUpgradeProgress, &LivoxLidarUpgrader::GetUpgradeProgress, kLivoxLidarUpgradeGetUpgradeProgress},
  {kLivoxLidarUpgradeGetUpgradeProgress, kLivoxLidarEventGetUpgradeProgress, &LivoxLidarUpgrader::GetUpgradeProgress, kLivoxLidarUpgradeGetUpgradeProgress},
  {kLivoxLidarUpgradeGetUpgradeProgress, kLivoxLidarEventComplete, &LivoxLidarUpgrader::UpgradeComplete, kLivoxLidarUpgradeComplete},
  {kLivoxLidarUpgradeComplete, kLivoxLidarEventComplete, &LivoxLidarUpgrader::UpgradeComplete, kLivoxLidarUpgradeComplete},
  {kLivoxLidarUpgradeComplete, kLivoxLidarEventReinit, nullptr, kLivoxLidarUpgradeIdle}
  // {kUpgradeRebootDevice, kLivoxLidarEventReinit, nullptr, kLivoxLidarUpgradeIdle},
};

LivoxLidarUpgrader::LivoxLidarUpgrader(const Firmware& firmware, const uint32_t handle)
    : LivoxLidarUpgrader(firmware, handle, []() { return Clock::now(); }) {}

LivoxLidarUpgrader::LivoxLidarUpgrader(const Firmware& firmware, const uint32_t handle,
    const ClockNow& clock_now)
    : firmware_(firmware), read_offset_(0), read_length_(1024), handle_(handle), fsm_state_(0),
      upgrade_error_(0), highest_progress_(0), try_count_(0),
      nonterminal_start_count_(0),
      completion_state_(kUpgradeNotStarted),
      clock_now_(clock_now),
      callback_context_(new CallbackContext(this)) {}

LivoxLidarUpgrader::~LivoxLidarUpgrader() {
  WaitForUpgradeCompletion();
  StopCallbacks();

  if (upgrade_thread_.joinable()) {
    upgrade_thread_.join();
  }

  if (IsUpgradeError()) {
    printf("LivoxLidar lidar[%u] upgrade error, try again please!\r\n", handle_);
  } else if (IsUpgradeComplete()) {
    printf("LivoxLidar lidar[%u] upgrade successfully.\r\n", handle_);
  }
}


void LivoxLidarUpgrader::AddUpgradeProgressObserver(UpgradeProgressCallback observer) {
    observer_ = observer;
    return;
}

bool LivoxLidarUpgrader::StartUpgradeLivoxLidar() {
  return StartUpgradeLivoxLidar([](LivoxLidarUpgrader* upgrader) {
    return std::thread(&LivoxLidarUpgrader::FsmEventHandler, upgrader,
                       kLivoxLidarEventRequestUpgrade, 10);
  });
}

bool LivoxLidarUpgrader::StartUpgradeLivoxLidar(
    std::thread (*launch_worker)(LivoxLidarUpgrader*)) {
  {
    std::lock_guard<std::mutex> lock(completion_mutex_);
    if (completion_state_ != kUpgradeNotStarted) {
      return false;
    }
    completion_state_ = kUpgradeRunning;
    upgrade_deadline_ = CalculateUpgradeDeadline(clock_now_());
  }
  try {
    upgrade_thread_ = launch_worker(this);
  } catch (const std::exception&) {
    FsmEventHandler(kLivoxLidarEventErr, 100);
    return false;
  }
  return true;
}

void LivoxLidarUpgrader::FsmEventHandler(LivoxLidarFsmEvent event, uint8_t progress) {
  FnFsmEvent event_handler = nullptr;
  CompletionState result = kUpgradeRunning;
  {
    std::lock_guard<std::mutex> lock(completion_mutex_);
    if (completion_state_ != kUpgradeRunning) {
      return;
    }
    if (event != kLivoxLidarEventTimeout && event != kLivoxLidarEventErr &&
        clock_now_() >= upgrade_deadline_) {
      event = kLivoxLidarEventTimeout;
      progress = 100;
    }
    if (event == kLivoxLidarEventTimeout || event == kLivoxLidarEventErr) {
      fsm_state_ = event == kLivoxLidarEventTimeout ? kLivoxLidarUpgradeTimeout : kLivoxLidarUpgradeErr;
      result = kUpgradeFailed;
    } else {
      for (const auto& transition : upgrade_event_table) {
        if (fsm_state_ == transition.state && event == transition.event) {
          fsm_state_ = transition.next_state;
          event_handler = transition.event_handler;
          if (fsm_state_ == kLivoxLidarUpgradeIdle) {
            result = kUpgradeSucceeded;
          }
          break;
        }
      }
    }
    printf("Fsm event handler, the livox_lidar[%u] State[%u] | Event[%d]\r\n", handle_, fsm_state_, event);
    if (result != kUpgradeRunning) {
      completion_state_ = kUpgradeFinishing;
    }
  }

  if (event_handler && (this->*event_handler)() != kLivoxLidarStatusSuccess) {
    FsmEventHandler(kLivoxLidarEventErr, 100);
    return;
  }
  if (observer_) {
    LivoxLidarUpgradeState upgrade_state = {event, progress};
    observer_(handle_, upgrade_state);
  }
  if (result != kUpgradeRunning) {
    PublishTerminalState(result);
  }
}

livox_status LivoxLidarUpgrader::StartUpgrade() {
  read_offset_ = 0;
  upgrade_error_ = 0;
  highest_progress_ = 0;

  uint8_t request_buf[1024] = { 0 };
  LivoxLidarStartUpgradeRequest *request = (LivoxLidarStartUpgradeRequest *)request_buf;
  request->firmware_type = firmware_.header_.firmware_type;
  request->firmware_length = firmware_.header_.firmware_length;
  request->encrypt_type = firmware_.header_.encrypt_type;
  request->dev_type = firmware_.header_.device_type;
  printf("Start upgrade, the livox_lidar[%u] device type [%d]\r\n", handle_, request->dev_type);

  uint16_t length = sizeof(LivoxLidarStartUpgradeRequest);
  if (kEnlFileVersionV3 == firmware_.FirmwarePackageVersion()) {
    LivoxLidarStartUpgradeRequestV3 *request_v3 = (LivoxLidarStartUpgradeRequestV3 *)request_buf;
    request_v3->firmware_version = firmware_.header_.firmware_version;
    request_v3->firmware_buildtime = firmware_.header_.modify_time;
    memcpy(request_v3->hw_whitelist, firmware_.header_.hw_whitelist, sizeof(request_v3->hw_whitelist));

    length = sizeof(LivoxLidarStartUpgradeRequestV3);
  }
  auto cb = std::make_shared<UpgradeCommandCallback<LivoxLidarStartUpgradeResponse>>(
      StartUpgradeResponseHandler, callback_context_);
  return cb->FinishSubmission(CommandImpl::LivoxLidarStartUpgrade(handle_, request_buf, length, cb));
}

livox_status LivoxLidarUpgrader::XferFirmware() {
  uint8_t send_bufer[2048];
  LivoxLidarXferFirmwareResquest* request = (LivoxLidarXferFirmwareResquest*)send_bufer;
  uint32_t firmware_length = firmware_.header_.firmware_length;
  uint32_t read_length = read_length_;

  if (read_offset_ < firmware_length) {
    if (read_length > (firmware_length - read_offset_)) {
      read_length = firmware_length - read_offset_;
    }
  } else {
    printf("The livox_lidar[%u] xfer firmware failed, Read_offset is err, firmware_length[%d], read_offset[%d].\r\n",
        handle_, firmware_length, read_offset_);
    return -1;
  }

  memcpy(request->data, &firmware_.data_[read_offset_], read_length);
  request->offset = read_offset_;
  request->length = read_length;
  request->encrypt_type = firmware_.header_.encrypt_type;
  // read_offset_ += read_length;
  // std::this_thread::sleep_for(std::chrono::milliseconds(5));

  printf("The livox_lidar[%u] xfer firmware read offset %d\r\n", handle_, request->offset);

  auto cb = std::make_shared<UpgradeCommandCallback<LivoxLidarXferFirmwareResponse>>(
      XferFirmwareResponseHandler, callback_context_);
  return cb->FinishSubmission(CommandImpl::LivoxLidarXferFirmware(handle_, (uint8_t *)request,
      sizeof(LivoxLidarXferFirmwareResquest) + read_length - sizeof(request->data), cb));
}

livox_status LivoxLidarUpgrader::CompleteXferFirmware() {
  uint8_t send_bufer[2048];
  LivoxLidarCompleteXferFirmwareResquest* request = (LivoxLidarCompleteXferFirmwareResquest*)send_bufer;

  request->checksum_type = firmware_.header_.checksum_type;
  request->checksum_length = firmware_.header_.checksum_length;
  memcpy(request->checksum, firmware_.header_.checksum, request->checksum_length);

  auto cb = std::make_shared<UpgradeCommandCallback<LivoxLidarCompleteXferFirmwareResponse>>(
      CompleteXferFirmwareResponseHandler, callback_context_);
  return cb->FinishSubmission(CommandImpl::LivoxLidarCompleteXferFirmware(handle_, (uint8_t *)request,
      sizeof(LivoxLidarCompleteXferFirmwareResquest) +
      request->checksum_length - sizeof(request->checksum), cb));
}

livox_status LivoxLidarUpgrader::GetUpgradeProgress() {
  auto cb = std::make_shared<UpgradeCommandCallback<LivoxLidarGetUpgradeProgressResponse>>(
      GetProgressResponseHandler, callback_context_);
  return cb->FinishSubmission(CommandImpl::LivoxLidarGetUpgradeProgress(
      handle_, nullptr, 0, cb));
}

livox_status LivoxLidarUpgrader::UpgradeComplete() {
  auto cb = std::make_shared<UpgradeCommandCallback<LivoxLidarRebootResponse>>(
      UpgradeCompleteResponseHandler, callback_context_);
  return cb->FinishSubmission(CommandImpl::LivoxLidarRequestReboot(handle_, cb));
}

bool LivoxLidarUpgrader::IsUpgradeComplete() {
  std::lock_guard<std::mutex> lock(completion_mutex_);
  return completion_state_ == kUpgradeNotStarted ||
      completion_state_ == kUpgradeSucceeded;
}

bool LivoxLidarUpgrader::IsUpgradeError() {
  std::lock_guard<std::mutex> lock(completion_mutex_);
  return completion_state_ == kUpgradeFailed;
}

void LivoxLidarUpgrader::WaitForUpgradeCompletion() {
  std::unique_lock<std::mutex> lock(completion_mutex_);
  completion_cv_.wait(lock, [this]() {
    return completion_state_ != kUpgradeRunning && completion_state_ != kUpgradeFinishing;
  });
}

void LivoxLidarUpgrader::PublishTerminalState(CompletionState result) {
  {
    std::lock_guard<std::mutex> lock(completion_mutex_);
    completion_state_ = result;
  }
  completion_cv_.notify_all();
}

void LivoxLidarUpgrader::StopCallbacks() {
  std::shared_ptr<CallbackContext> context = callback_context_;
  std::unique_lock<std::mutex> lock(context->mutex);
  context->stopping = true;
  context->upgrader = nullptr;
  context->callbacks_drained.wait(lock, [context]() {
    return context->active_callbacks == 0;
  });
}

LivoxLidarUpgrader::Clock::time_point LivoxLidarUpgrader::CalculateUpgradeDeadline(
    Clock::time_point started_at) const {
  const uint64_t transfer_commands =
      (static_cast<uint64_t>(firmware_.header_.firmware_length) + read_length_ - 1u) /
      read_length_;
  // Start can consume both transport and responsive-busy budgets; completion
  // and reboot each retain their existing general retry budget.
  const uint64_t fixed_stage_commands = 4u * kGeneralTryCountLimit;
  // Every sub-100 value retains a full elapsed-time stall allowance.
  const uint64_t progress_budget_ms = 100u * kProgressStallTimeout.count();
  const uint64_t command_budget =
      fixed_stage_commands + transfer_commands * kGeneralTryCountLimit;
  const uint64_t erase_wait_budget_ms =
      static_cast<uint64_t>(kGeneralTryCountLimit) * 1000u;
  return started_at + std::chrono::milliseconds(
      command_budget * KDefaultTimeOut + progress_budget_ms + erase_wait_budget_ms);
}

int32_t LivoxLidarUpgrader::LivoxLidarFsmStateChange(LivoxLidarFsmEvent event) {
  std::lock_guard<std::mutex> lock(completion_mutex_);
  if (event < kLivoxLidarEventUndef) {
    fsm_state_ = event;
  }
  return 0;
}

/**
 * Upgrade Callback handler
 */
void LivoxLidarUpgrader::StartUpgradeResponseHandler(livox_status status, uint32_t handle,
    LivoxLidarStartUpgradeResponse* response, void* client_data) {
  CallbackOperationGuard callback_operation(client_data);
  LivoxLidarUpgrader* upgrade = callback_operation.GetUpgrader();
  if (!upgrade) {
    return;
  }

  if (status == kLivoxLidarStatusSuccess) {
    printf("Start upgrade the livox_lidar[%u]\r\n", handle);
    if (response->ret_code) {
      if (response->ret_code == kSystemIsNotReady) {
        ++upgrade->nonterminal_start_count_;
        if (upgrade->nonterminal_start_count_ < kGeneralTryCountLimit) {
          printf("Start upgrade failed, the livox_lidar[%u] is busy, try again!\r\n", handle);
          upgrade->FsmEventHandler(kLivoxLidarEventRequestUpgrade, 10);
        } else {
          printf("Start upgrade failed, the livox_lidar[%u] remained busy! exit!\r\n", handle);
          upgrade->FsmEventHandler(kLivoxLidarEventTimeout, 100);
        }
      } else if (response->ret_code == EraseFirmware) {
        ++upgrade->nonterminal_start_count_;
        if (upgrade->nonterminal_start_count_ < kGeneralTryCountLimit) {
          std::this_thread::sleep_for(std::chrono::seconds(1));
          printf("Start upgrade, erase livox_lidar[%u] firmware!\r\n", handle);
          upgrade->FsmEventHandler(kLivoxLidarEventRequestUpgrade, 10);
        } else {
          printf("Start upgrade failed, the livox_lidar[%u] remained erasing! exit!\r\n", handle);
          upgrade->FsmEventHandler(kLivoxLidarEventTimeout, 100);
        }
      } else {
        printf("Start upgrade failed, the livox_lidar[%u] ret_code[%d], try again!\r\n", handle, response->ret_code);
        upgrade->FsmEventHandler(kLivoxLidarEventErr, 100);
      }
    } else {
      upgrade->try_count_ = 0;
      upgrade->nonterminal_start_count_ = 0;
      printf("Start upgrade succ, the livox_lidar[%u] start to xfer data!\r\n", handle);
      upgrade->FsmEventHandler(kLivoxLidarEventXferFirmware, 20);
    }
  } else {
    printf("Start upgrade failed, the livox_lidar[%u] status:%d start upgrade is timeout[%d], try again!\r\n", handle, status, upgrade->try_count_);
    ++upgrade->try_count_;
    if (upgrade->try_count_ < kGeneralTryCountLimit) {
      upgrade->FsmEventHandler(kLivoxLidarEventRequestUpgrade, 10);
    } else {
      upgrade->try_count_ = 0;
      upgrade->FsmEventHandler(kLivoxLidarEventErr, 100);
      printf("Start upgrade failed, the livox_lidar[%u] start upgrade exceed limit! exit!\r\n", handle);
    }
  }
}

void LivoxLidarUpgrader::XferFirmwareResponseHandler(livox_status status, uint32_t handle,
      LivoxLidarXferFirmwareResponse* response, void* client_data) {
  CallbackOperationGuard callback_operation(client_data);
  LivoxLidarUpgrader* upgrade = callback_operation.GetUpgrader();
  if (!upgrade) {
    return;
  }

  if (status == kLivoxLidarStatusSuccess) {
    upgrade->try_count_ = 0;
    if (response->ret_code) {
      printf("The livox_lidar[%u] Xfer firmware fail[%d]\r\n", handle, response->ret_code);
      upgrade->FsmEventHandler(kLivoxLidarEventErr, 100);
    } else {
      upgrade->read_offset_ += upgrade->read_length_;
      if (upgrade->read_offset_ < upgrade->firmware_.header_.firmware_length) {
        upgrade->FsmEventHandler(kLivoxLidarEventXferFirmware, 20);
      } else {
        printf("Xfer firmware succ, the livox_lidar[%u] last offset[%d]\r\n", handle, upgrade->read_offset_);
        upgrade->FsmEventHandler(kLivoxLidarEventCompleteXferFirmware, 40);
      }
    }
  } else {
    printf("Xfer firmware failed, the livox_lidar[%u] xfer firmware timeout, try_count:%d, try again!\r\n", handle, upgrade->try_count_);
    ++upgrade->try_count_;
    if (upgrade->try_count_ < kGeneralTryCountLimit) {
      upgrade->FsmEventHandler(kLivoxLidarEventXferFirmware, 20);
    } else {
      upgrade->try_count_ = 0;
      upgrade->FsmEventHandler(kLivoxLidarEventErr, 100);
      printf("Xfer firmware failed, the livox_lidar[%u] exceed limit! exit!\r\n", handle);
    }
  }
}

void LivoxLidarUpgrader::CompleteXferFirmwareResponseHandler(livox_status status, uint32_t handle,
      LivoxLidarCompleteXferFirmwareResponse* response, void* client_data) {
  CallbackOperationGuard callback_operation(client_data);
  LivoxLidarUpgrader* upgrade = callback_operation.GetUpgrader();
  if (!upgrade) {
    return;
  }

  if (status == kLivoxLidarStatusSuccess) {
    upgrade->try_count_ = 0;
    if (response->ret_code) {
      printf("Complete xfer failed, the livox_lidar[%u] ret_code:%d.\r\n", handle, response->ret_code);
      upgrade->FsmEventHandler(kLivoxLidarEventErr, 100);
    } else {
      printf("The livox_lidar[%u] complete xfer succ.\n", handle);
      upgrade->progress_stall_deadline_ = upgrade->clock_now_() + kProgressStallTimeout;
      upgrade->FsmEventHandler(kLivoxLidarEventGetUpgradeProgress, 50);
    }
  } else {
    printf("Complete xfer failed, the livox_lidar[%u] complete xfer is timeout, try_count:%d, try again!\r\n", handle, upgrade->try_count_);
    ++upgrade->try_count_;
    if (upgrade->try_count_ < kGeneralTryCountLimit) {
    upgrade->FsmEventHandler(kLivoxLidarEventCompleteXferFirmware, 50);
    } else {
      upgrade->try_count_ = 0;
      upgrade->FsmEventHandler(kLivoxLidarEventErr, 100);
      printf("Complete xfer failed, the livox_lidar[%u] complete xfer exceed limit! exit!\r\n", handle);
    }
  }
}

void LivoxLidarUpgrader::GetProgressResponseHandler(livox_status status, uint32_t handle,
      LivoxLidarGetUpgradeProgressResponse* response, void* client_data) {
  CallbackOperationGuard callback_operation(client_data);
  LivoxLidarUpgrader* upgrade = callback_operation.GetUpgrader();
  if (!upgrade) {
    return;
  }
  if (status == kLivoxLidarStatusSuccess) {
    upgrade->try_count_ = 0;
    if (response->ret_code) {
      printf("Get progress failed, the livox_lidar[%u] ret_code:%d.\r\n", handle, response->ret_code);
      upgrade->FsmEventHandler(kLivoxLidarEventErr, 100);
    } else {
      if (response->progress < 100) {
        const Clock::time_point now = upgrade->clock_now_();
        if (response->progress > upgrade->highest_progress_) {
          upgrade->highest_progress_ = response->progress;
          upgrade->progress_stall_deadline_ = now + kProgressStallTimeout;
        }
        printf("The livox_lidar[%u] get progress[%u]\r\n", handle, response->progress);
        if (now < upgrade->progress_stall_deadline_) {
          upgrade->FsmEventHandler(kLivoxLidarEventGetUpgradeProgress, response->progress/2 + 50);
        } else {
          printf("Get progress failed, the livox_lidar[%u] progress stalled! exit!\r\n", handle);
          upgrade->FsmEventHandler(kLivoxLidarEventTimeout, 100);
        }
      } else {
        printf("The livox_lidar[%u] Get progress[%u]\r\n", handle, response->progress);
        upgrade->FsmEventHandler(kLivoxLidarEventComplete, 100);
      }
    }
  } else {
    //printf("Get progress failed, the livox_lidar[%d] get progress timeout, try_count:%d, try again!\r\n", handle, upgrade->try_count_);
    ++upgrade->try_count_;
    if (upgrade->try_count_ < kGetProcessTryCountLimit) {
      upgrade->FsmEventHandler(kLivoxLidarEventGetUpgradeProgress, upgrade->highest_progress_/2 + 50);
    } else {
      upgrade->try_count_ = 0;
      upgrade->FsmEventHandler(kLivoxLidarEventErr, 100);
      printf("Get progress failed, the livox_lidar[%u] get progress exceed limit! exit!\r\n", handle);
    }
  }
}

void LivoxLidarUpgrader::UpgradeCompleteResponseHandler(livox_status status, uint32_t handle,
      LivoxLidarRebootResponse* response, void* client_data) {
  CallbackOperationGuard callback_operation(client_data);
  LivoxLidarUpgrader* upgrade = callback_operation.GetUpgrader();
  if (!upgrade) {
    return;
  }

  if (status == kLivoxLidarStatusSuccess) {
    upgrade->try_count_ = 0;
    if (response->ret_code) {
      printf("Upgrade complete failed, the livox_lidar[%u], ret_code[%d] reboot device fail!\r\n", handle, response->ret_code);
      upgrade->FsmEventHandler(kLivoxLidarEventErr, 100);
    } else {
      printf("The livox_lidar[%u] upgrade complete succ.\n", handle);
      upgrade->FsmEventHandler(kLivoxLidarEventReinit, 100);
    }
  } else {
    printf("Upgrade complete failed, the livox_lidar[%u] reboot device timeout, try_count:%d, try again!\r\n",
        handle, upgrade->try_count_);
    ++upgrade->try_count_;
    if (upgrade->try_count_ < kGeneralTryCountLimit) {
      upgrade->FsmEventHandler(kLivoxLidarEventComplete, 100);
    } else {
      upgrade->try_count_ = 0;
      upgrade->FsmEventHandler(kLivoxLidarEventTimeout, 100);
      printf("Upgrade complete failed, the livox_lidar[%u] reboot device exceed limit! exit!\r\n", handle);
    }
  }
}

} // namespace comm
} // namespace livox
