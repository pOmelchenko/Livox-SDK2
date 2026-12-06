#include <algorithm>
#include <cstdio>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "command_handler/command_impl.h"
#include "upgrade/livox_lidar_upgrader.h"

using namespace livox::lidar;

namespace {

const uint32_t kHandle = 0x010200c0;  // 192.0.2.1, no device traffic.

enum class PendingCommand {
  kNone,
  kStart,
  kTransfer,
  kCompleteTransfer,
  kProgress,
  kReboot
};

struct ProgressEvent {
  uint32_t handle;
  LivoxLidarUpgradeState state;
};

std::mutex pending_mutex;
std::condition_variable pending_cv;
PendingCommand pending_command = PendingCommand::kNone;
std::shared_ptr<CommandCallback> pending_callback;
bool duplicate_pending_callback = false;
bool report_first_start_failure_inline = false;
bool reject_transfer = false;
int failures = 0;

void Check(bool condition, const char* message) {
  if (!condition) {
    std::cerr << message << '\n';
    ++failures;
  }
}

class ScopedFirmwareFile {
 public:
  explicit ScopedFirmwareFile(const char* name)
      : path_(std::string("livox_firmware_parser_") + name + ".bin") {
    std::remove(path_.c_str());
  }

  ~ScopedFirmwareFile() {
    std::remove(path_.c_str());
  }

  const std::string& path() const {
    return path_;
  }

  bool Write(uint32_t declared_length, const std::vector<uint8_t>& payload,
             std::size_t tail_length, std::size_t trailing_length = 0) {
    LivoxEncryptFirmwareHeader header = {};
    header.file_version = kEnlFileVersionV2;
    header.firmware_length = declared_length;
    FastCRC16 crc16;
    header.header_checksum = crc16.mcrf4xx(
        reinterpret_cast<const uint8_t*>(&header),
        kLivoxFirmwareHeaderChecksumOffset);

    LivoxEncryptFirmwareTail tail = {};
    std::ofstream output(path_.c_str(), std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(&header), sizeof(header));
    if (!payload.empty()) {
      output.write(reinterpret_cast<const char*>(payload.data()),
                   static_cast<std::streamsize>(payload.size()));
    }
    output.write(reinterpret_cast<const char*>(&tail),
                 static_cast<std::streamsize>(tail_length));
    for (std::size_t i = 0; i < trailing_length; ++i) {
      output.put('\0');
    }
    output.close();
    return output.good();
  }

 private:
  std::string path_;
};

void CheckFirmwarePackageValidation() {
  const std::vector<uint8_t> payload = {0x10u, 0x20u, 0x30u};
  ScopedFirmwareFile valid("valid");
  Check(valid.Write(static_cast<uint32_t>(payload.size()), payload,
                    sizeof(LivoxEncryptFirmwareTail)),
        "valid firmware fixture is written");

  Firmware firmware;
  Check(firmware.Open(valid.path().c_str()),
        "an exact nonempty firmware package is accepted");
  Check(firmware.header_.firmware_length == payload.size() &&
            firmware.data_ != nullptr &&
            std::memcmp(firmware.data_, payload.data(), payload.size()) == 0,
        "accepted firmware preserves every payload byte");

  ScopedFirmwareFile oversized("oversized");
  Check(oversized.Write(kMaxFirmwarePayloadSize + 1u,
                        std::vector<uint8_t>(1u, 0u),
                        sizeof(LivoxEncryptFirmwareTail)),
        "oversized firmware fixture is written");
  Check(!firmware.Open(oversized.path().c_str()),
        "an oversized declared payload is rejected");
  Check(firmware.data_ == nullptr && firmware.file_size_ == 0 &&
            firmware.header_.firmware_length == 0,
        "failed replacement clears the previously accepted payload");

  ScopedFirmwareFile truncated_payload("truncated_payload");
  Check(truncated_payload.Write(3u, std::vector<uint8_t>(2u, 0u),
                                sizeof(LivoxEncryptFirmwareTail)),
        "truncated payload fixture is written");
  Check(!firmware.Open(truncated_payload.path().c_str()) &&
            firmware.data_ == nullptr,
        "a one-byte payload truncation is rejected without exposed data");

  ScopedFirmwareFile truncated_tail("truncated_tail");
  Check(truncated_tail.Write(3u, payload,
                             sizeof(LivoxEncryptFirmwareTail) - 1u),
        "truncated tail fixture is written");
  Check(!firmware.Open(truncated_tail.path().c_str()) &&
            firmware.data_ == nullptr,
        "a one-byte tail truncation is rejected without exposed data");

  ScopedFirmwareFile trailing("trailing");
  Check(trailing.Write(3u, payload, sizeof(LivoxEncryptFirmwareTail), 1u),
        "trailing-byte firmware fixture is written");
  Check(!firmware.Open(trailing.path().c_str()) && firmware.data_ == nullptr,
        "a package with trailing bytes is rejected");

  ScopedFirmwareFile empty("empty");
  Check(empty.Write(0u, std::vector<uint8_t>(1u, 0u),
                    sizeof(LivoxEncryptFirmwareTail)),
        "empty firmware fixture is written");
  Check(!firmware.Open(empty.path().c_str()) && firmware.data_ == nullptr,
        "a zero-length declared payload is rejected");

  Check(firmware.Open(valid.path().c_str()),
        "a valid package remains accepted after rejected replacements");
  Check(firmware.data_ != nullptr &&
            std::memcmp(firmware.data_, payload.data(), payload.size()) == 0,
        "reopened valid firmware preserves every payload byte");
}

void QueueCallback(PendingCommand command,
                   const std::shared_ptr<CommandCallback>& callback) {
  std::lock_guard<std::mutex> lock(pending_mutex);
  if (pending_callback) {
    duplicate_pending_callback = true;
  }
  pending_command = command;
  pending_callback = callback;
  pending_cv.notify_all();
}

std::shared_ptr<CommandCallback> TakeCallback(PendingCommand expected) {
  std::unique_lock<std::mutex> lock(pending_mutex);
  pending_cv.wait(lock, []() { return pending_callback != nullptr; });
  Check(pending_command == expected, "upgrade queued the expected command");
  std::shared_ptr<CommandCallback> callback = pending_callback;
  pending_callback.reset();
  pending_command = PendingCommand::kNone;
  return callback;
}

template <typename Response>
void Deliver(const std::shared_ptr<CommandCallback>& callback,
             Response* response) {
  (*callback)(kLivoxLidarStatusSuccess, kHandle, response);
}

}  // namespace

namespace livox {
namespace lidar {

livox_status CommandImpl::LivoxLidarStartUpgrade(
    uint32_t handle, uint8_t*, uint16_t,
    const std::shared_ptr<CommandCallback>& callback) {
  if (report_first_start_failure_inline) {
    report_first_start_failure_inline = false;
    (*callback)(kLivoxLidarStatusSendFailed, handle, nullptr);
    return kLivoxLidarStatusSendFailed;
  }
  QueueCallback(PendingCommand::kStart, callback);
  return kLivoxLidarStatusSuccess;
}

livox_status CommandImpl::LivoxLidarXferFirmware(
    uint32_t, uint8_t*, uint16_t,
    const std::shared_ptr<CommandCallback>& callback) {
  if (reject_transfer) {
    return kLivoxLidarStatusSendFailed;
  }
  QueueCallback(PendingCommand::kTransfer, callback);
  return kLivoxLidarStatusSuccess;
}

livox_status CommandImpl::LivoxLidarCompleteXferFirmware(
    uint32_t, uint8_t*, uint16_t,
    const std::shared_ptr<CommandCallback>& callback) {
  QueueCallback(PendingCommand::kCompleteTransfer, callback);
  return kLivoxLidarStatusSuccess;
}

livox_status CommandImpl::LivoxLidarGetUpgradeProgress(
    uint32_t, uint8_t*, uint16_t,
    const std::shared_ptr<CommandCallback>& callback) {
  QueueCallback(PendingCommand::kProgress, callback);
  return kLivoxLidarStatusSuccess;
}

livox_status CommandImpl::LivoxLidarRequestReboot(
    uint32_t, const std::shared_ptr<CommandCallback>& callback) {
  QueueCallback(PendingCommand::kReboot, callback);
  return kLivoxLidarStatusSuccess;
}

}  // namespace lidar
}  // namespace livox

namespace {

void CheckWorkerCreationFailure(Firmware& firmware) {
  LivoxLidarUpgrader upgrader(firmware, kHandle);
  int errors = 0;
  upgrader.AddUpgradeProgressObserver([&](uint32_t handle, LivoxLidarUpgradeState state) {
    Check(handle == kHandle && state.state == kLivoxLidarEventErr,
          "worker launch failure reports an error for this device");
    Check(!upgrader.IsUpgradeError(), "worker error publishes after its observer");
    ++errors;
  });
  const bool started = upgrader.StartUpgradeLivoxLidar([](LivoxLidarUpgrader*) -> std::thread {
    throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
  });
  Check(!started && upgrader.IsUpgradeError() && errors == 1,
        "worker launch failure completes once and allows teardown");
}

void CheckCommandSubmissionFailures(Firmware& firmware) {
  // First send reports its failure inline and queues a retry. Later, the
  // transfer command returns an error without delivering any callback.
  report_first_start_failure_inline = true;
  reject_transfer = true;
  std::mutex mutex;
  std::condition_variable cv;
  std::vector<LivoxLidarFsmEvent> events;
  LivoxLidarUpgrader upgrader(firmware, kHandle);
  upgrader.AddUpgradeProgressObserver([&](uint32_t, LivoxLidarUpgradeState state) {
    std::lock_guard<std::mutex> lock(mutex);
    events.push_back(state.state);
    cv.notify_all();
  });
  Check(upgrader.StartUpgradeLivoxLidar(), "worker starts for submission failure checks");
  auto retry = TakeCallback(PendingCommand::kStart);
  {
    std::unique_lock<std::mutex> lock(mutex);
    cv.wait(lock, [&]() { return events.size() >= 2; });
    Check(std::count(events.begin(), events.end(), kLivoxLidarEventRequestUpgrade) == 2,
          "an inline send failure preserves its callback's retry");
  }
  LivoxLidarStartUpgradeResponse response = {};
  Deliver(retry, &response);
  Check(upgrader.IsUpgradeError(), "an unreported transfer submission failure completes the session");
  {
    std::lock_guard<std::mutex> lock(mutex);
    Check(std::count(events.begin(), events.end(), kLivoxLidarEventErr) == 1,
          "the observer receives exactly one terminal error");
  }
  reject_transfer = false;
}

void CheckRebootTimeoutFailure(Firmware& firmware) {
  std::mutex mutex;
  std::vector<LivoxLidarFsmEvent> events;
  LivoxLidarUpgrader upgrader(firmware, kHandle);
  upgrader.AddUpgradeProgressObserver([&](uint32_t, LivoxLidarUpgradeState state) {
    std::lock_guard<std::mutex> lock(mutex);
    events.push_back(state.state);
  });

  Check(upgrader.StartUpgradeLivoxLidar(),
        "worker starts for reboot timeout checks");
  std::shared_ptr<CommandCallback> callback =
      TakeCallback(PendingCommand::kStart);
  LivoxLidarStartUpgradeResponse start_response = {};
  Deliver(callback, &start_response);

  callback = TakeCallback(PendingCommand::kTransfer);
  LivoxLidarXferFirmwareResponse transfer_response = {};
  Deliver(callback, &transfer_response);

  callback = TakeCallback(PendingCommand::kCompleteTransfer);
  LivoxLidarCompleteXferFirmwareResponse complete_response = {};
  Deliver(callback, &complete_response);

  callback = TakeCallback(PendingCommand::kProgress);
  LivoxLidarGetUpgradeProgressResponse progress_response = {};
  progress_response.progress = 100;
  Deliver(callback, &progress_response);

  for (uint32_t attempt = 0; attempt < kGeneralTryCountLimit; ++attempt) {
    callback = TakeCallback(PendingCommand::kReboot);
    (*callback)(kLivoxLidarStatusTimeout, kHandle, nullptr);
  }

  Check(upgrader.IsUpgradeError(),
        "exhausted reboot timeouts publish terminal failure");
  Check(!upgrader.IsUpgradeComplete(),
        "exhausted reboot timeouts never publish success");
  {
    std::lock_guard<std::mutex> lock(mutex);
    Check(std::count(events.begin(), events.end(), kLivoxLidarEventTimeout) == 1,
          "timeout exhaustion reports one terminal timeout event");
    Check(std::count(events.begin(), events.end(), kLivoxLidarEventReinit) == 0,
          "timeout exhaustion never reports reinitialization");
  }
}

}  // namespace

int main() {
  CheckFirmwarePackageValidation();

  Firmware firmware;
  firmware.header_.firmware_length = 1;
  firmware.data_ = new uint8_t[1]();

  std::mutex progress_mutex;
  std::condition_variable progress_cv;
  std::vector<ProgressEvent> progress_events;

  std::mutex terminal_mutex;
  std::condition_variable terminal_cv;
  bool release_previous_observer = false;
  bool previous_observer_entered = false;
  bool terminal_observer_entered = false;
  bool release_terminal_observer = false;

  std::unique_ptr<LivoxLidarUpgrader> upgrader(
      new LivoxLidarUpgrader(firmware, kHandle));
  upgrader->AddUpgradeProgressObserver(
      [&](uint32_t handle, LivoxLidarUpgradeState state) {
        {
          std::lock_guard<std::mutex> lock(progress_mutex);
          progress_events.push_back(ProgressEvent{handle, state});
        }
        progress_cv.notify_all();

        if (state.state == kLivoxLidarEventComplete) {
          std::unique_lock<std::mutex> lock(terminal_mutex);
          previous_observer_entered = true;
          terminal_cv.notify_all();
          terminal_cv.wait(lock, [&]() { return release_previous_observer; });
        } else if (state.state == kLivoxLidarEventReinit) {
          std::unique_lock<std::mutex> lock(terminal_mutex);
          terminal_observer_entered = true;
          terminal_cv.notify_all();
          terminal_cv.wait(lock, [&]() { return release_terminal_observer; });
        }
      });

  Check(upgrader->StartUpgradeLivoxLidar(), "upgrade starts successfully");
  std::shared_ptr<CommandCallback> callback =
      TakeCallback(PendingCommand::kStart);
  {
    std::unique_lock<std::mutex> lock(progress_mutex);
    progress_cv.wait(lock, [&]() { return progress_events.size() >= 1; });
  }

  LivoxLidarStartUpgradeResponse start_response = {};
  Deliver(callback, &start_response);
  callback = TakeCallback(PendingCommand::kTransfer);

  LivoxLidarXferFirmwareResponse transfer_response = {};
  Deliver(callback, &transfer_response);
  callback = TakeCallback(PendingCommand::kCompleteTransfer);

  LivoxLidarCompleteXferFirmwareResponse complete_response = {};
  Deliver(callback, &complete_response);
  callback = TakeCallback(PendingCommand::kProgress);

  LivoxLidarGetUpgradeProgressResponse progress_response = {};
  progress_response.progress = 100;
  std::thread progress_delivery([&]() { Deliver(callback, &progress_response); });
  std::shared_ptr<CommandCallback> terminal_callback =
      TakeCallback(PendingCommand::kReboot);

  {
    std::unique_lock<std::mutex> lock(terminal_mutex);
    terminal_cv.wait(lock, [&]() { return previous_observer_entered; });
  }
  std::thread terminal_delivery([terminal_callback]() {
    LivoxLidarRebootResponse reboot_response = {};
    Deliver(terminal_callback, &reboot_response);
  });

  {
    std::unique_lock<std::mutex> lock(terminal_mutex);
    terminal_cv.wait(lock, [&]() { return terminal_observer_entered; });
    release_previous_observer = true;
  }
  terminal_cv.notify_all();
  progress_delivery.join();
  Check(!upgrader->IsUpgradeComplete(),
        "terminal state remains unpublished while observer runs");

  {
    std::lock_guard<std::mutex> lock(terminal_mutex);
    release_terminal_observer = true;
  }
  terminal_cv.notify_all();
  terminal_delivery.join();

  Check(upgrader->IsUpgradeComplete(),
        "terminal state publishes after observer returns");
  Check(!upgrader->IsUpgradeError(), "successful upgrade is not an error");

  const LivoxLidarFsmEvent expected_events[] = {
      kLivoxLidarEventRequestUpgrade,
      kLivoxLidarEventXferFirmware,
      kLivoxLidarEventCompleteXferFirmware,
      kLivoxLidarEventGetUpgradeProgress,
      kLivoxLidarEventComplete,
      kLivoxLidarEventReinit};
  {
    std::lock_guard<std::mutex> lock(progress_mutex);
    Check(progress_events.size() ==
              sizeof(expected_events) / sizeof(expected_events[0]),
          "upgrade reports every progress transition once");
    for (size_t i = 0;
         i < progress_events.size() &&
             i < sizeof(expected_events) / sizeof(expected_events[0]);
         ++i) {
      Check(progress_events[i].handle == kHandle,
            "upgrade preserves the progress callback handle");
      Check(progress_events[i].state.state == expected_events[i],
            "upgrade preserves progress callback ordering");
    }
  }

  size_t progress_count = 0;
  {
    std::lock_guard<std::mutex> lock(progress_mutex);
    progress_count = progress_events.size();
  }
  upgrader.reset();

  LivoxLidarRebootResponse late_response = {};
  Deliver(terminal_callback, &late_response);
  {
    std::lock_guard<std::mutex> lock(progress_mutex);
    Check(progress_events.size() == progress_count,
          "late terminal callback is detached after upgrader destruction");
  }
  Check(!duplicate_pending_callback,
        "upgrade keeps only one protocol callback pending");

  CheckWorkerCreationFailure(firmware);
  CheckCommandSubmissionFailures(firmware);
  CheckRebootTimeoutFailure(firmware);

  if (failures != 0) {
    std::cerr << failures << " upgrade lifecycle test(s) failed\n";
    return 1;
  }
  return 0;
}
