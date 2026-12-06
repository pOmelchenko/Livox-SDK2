#include "logger_test_stubs.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "base/logging.h"
#include "comm/comm_port.h"
#include "comm/sdk_protocol.h"
#include "logger_handler/file_manager.h"
#include "logger_handler/logger_manager.h"

namespace {

namespace fs = std::filesystem;

using livox::lidar::CommPacket;
using livox::lidar::CommPort;
using livox::lidar::DeviceLoggerFilePushRequest;
using livox::lidar::DeviceLoggerFilePushReponse;
using livox::lidar::LoggerManager;
using livox::lidar::LoggerResourceBudget;
using livox::lidar::SdkPacket;
using livox::lidar::kCommandIDLidarPushLog;
using livox::lidar::kCommandTypeAck;
using livox::lidar::kLidarSdk;
using livox::lidar::kLidarSend;

int failures = 0;

void Expect(const std::string& label, bool condition) {
  if (condition) {
    return;
  }
  std::cerr << label << " failed\n";
  ++failures;
}

std::vector<std::uint8_t> BuildRequest(std::uint16_t data_length,
                                       std::uint8_t flag = 1u,
                                       std::uint8_t log_type = 1u) {
  const std::size_t prefix_size =
      offsetof(DeviceLoggerFilePushRequest, data);
  std::vector<std::uint8_t> request(prefix_size + data_length, 0u);
  DeviceLoggerFilePushRequest* fields =
      reinterpret_cast<DeviceLoggerFilePushRequest*>(request.data());
  fields->log_type = log_type;
  fields->file_index = 7u;
  fields->flag = flag;
  fields->trans_index = 0x12345678u;
  fields->data_length = data_length;
  for (std::uint16_t i = 0; i < data_length; ++i) {
    fields->data[i] = static_cast<std::uint8_t>(0xA0u + i);
  }
  return request;
}

std::vector<std::uint8_t> BuildFrame(
    const std::vector<std::uint8_t>& request,
    std::uint16_t declared_payload_size, std::size_t extra_trailing_size) {
  CommPort port;
  std::vector<std::uint8_t> frame(256u, 0u);

  CommPacket packet = {};
  packet.protocol = kLidarSdk;
  packet.seq_num = 0x4321u;
  packet.cmd_id = kCommandIDLidarPushLog;
  packet.cmd_type = kCommandTypeAck;
  packet.sender_type = kLidarSend;
  packet.data = const_cast<std::uint8_t*>(request.data());
  packet.data_len = declared_payload_size;

  std::uint32_t packet_length = 0;
  Expect("pack logger frame",
         port.Pack(frame.data(), static_cast<std::uint32_t>(frame.size()),
                   &packet_length, packet) == 0);

  SdkPacket* sdk_packet = reinterpret_cast<SdkPacket*>(frame.data());
  const std::size_t remaining_request =
      request.size() - declared_payload_size;
  if (remaining_request != 0u) {
    memcpy(sdk_packet->data + declared_payload_size,
           request.data() + declared_payload_size, remaining_request);
  }
  frame.resize(packet_length + remaining_request + extra_trailing_size,
               0x5Au);
  return frame;
}

void Dispatch(LoggerManager* manager, std::vector<std::uint8_t>* frame) {
  manager->Handler(0x0100007Fu, 0u, frame->data(),
                   static_cast<std::uint32_t>(frame->size()));
}

void CheckValidBehavior(LoggerManager* manager) {
  const std::size_t prefix_size =
      offsetof(DeviceLoggerFilePushRequest, data);

  std::vector<std::uint8_t> request = BuildRequest(4u, 3u);
  std::vector<std::uint8_t> frame = BuildFrame(
      request, static_cast<std::uint16_t>(request.size()), 0u);
  livox::lidar::test::ResetLoggerCommandCapture();
  Dispatch(manager, &frame);
  Expect("exact logger payload sends one ACK",
         livox::lidar::test::LoggerCommandCount() == 1);
  const DeviceLoggerFilePushReponse response =
      livox::lidar::test::LastLoggerResponse();
  Expect("ACK ret_code", response.ret_code == 0u);
  Expect("ACK log_type", response.log_type == 1u);
  Expect("ACK file_index", response.file_index == 7u);
  Expect("ACK trans_index", response.trans_index == 0x12345678u);
  Expect("exact logger payload creates one handler",
         livox::lidar::test::LoggerHandlerInitCount() == 1);
  Expect("exact logger payload reaches storage once",
         livox::lidar::test::LoggerStoreCount() == 1);
  Expect("create logger payload preserves route flag",
         livox::lidar::test::LastLoggerStoreFlag() ==
             static_cast<std::uint8_t>(livox::lidar::Flag::kCreateFile));
  Expect("exact logger payload preserves data bytes",
         livox::lidar::test::LastLoggerStoreData() ==
             std::vector<std::uint8_t>({0xA0u, 0xA1u, 0xA2u, 0xA3u}));

  request = BuildRequest(0u);
  frame = BuildFrame(request, static_cast<std::uint16_t>(prefix_size), 0u);
  livox::lidar::test::ResetLoggerCommandCapture();
  Dispatch(manager, &frame);
  Expect("minimum zero-data logger payload sends one ACK",
         livox::lidar::test::LoggerCommandCount() == 1);
  Expect("minimum zero-data logger payload reaches storage once",
         livox::lidar::test::LoggerStoreCount() == 1);
  Expect("minimum zero-data logger payload stores no bytes",
         livox::lidar::test::LastLoggerStoreData().empty());

  request = BuildRequest(2u);
  request.insert(request.end(), {0x5Au, 0x5Bu, 0x5Cu});
  frame = BuildFrame(
      request, static_cast<std::uint16_t>(request.size()), 0u);
  livox::lidar::test::ResetLoggerCommandCapture();
  Dispatch(manager, &frame);
  Expect("logger payload with trailing bytes sends one ACK",
         livox::lidar::test::LoggerCommandCount() == 1);
  Expect("logger payload with trailing bytes reaches storage once",
         livox::lidar::test::LoggerStoreCount() == 1);
  Expect("logger payload trailing bytes are not stored",
         livox::lidar::test::LastLoggerStoreData() ==
             std::vector<std::uint8_t>({0xA0u, 0xA1u}));

  request = BuildRequest(4u, 3u);
  frame = BuildFrame(
      request, static_cast<std::uint16_t>(request.size()), 0u);
  livox::lidar::test::ResetLoggerCommandCapture();
  livox::lidar::test::SetLoggerStoreResult(false);
  Dispatch(manager, &frame);
  Expect("backpressured logger payload has no ACK side effect",
         livox::lidar::test::LoggerCommandCount() == 0);
  Expect("backpressured logger payload reaches admission once",
         livox::lidar::test::LoggerStoreCount() == 1);
}

void CheckMalformedBoundaries(LoggerManager* manager) {
  const std::size_t prefix_size =
      offsetof(DeviceLoggerFilePushRequest, data);

  std::vector<std::uint8_t> request = BuildRequest(0u, 3u);
  std::vector<std::uint8_t> frame = BuildFrame(request, 0u, 0u);
  livox::lidar::test::ResetLoggerCommandCapture();
  Dispatch(manager, &frame);
  Expect("empty logger payload has no ACK side effect",
         livox::lidar::test::LoggerCommandCount() == 0);
  Expect("empty logger payload has no storage side effect",
         livox::lidar::test::LoggerStoreCount() == 0);

  frame = BuildFrame(
      request, static_cast<std::uint16_t>(prefix_size - 1u), 0u);
  livox::lidar::test::ResetLoggerCommandCapture();
  Dispatch(manager, &frame);
  Expect("prefix-minus-one logger payload has no ACK side effect",
         livox::lidar::test::LoggerCommandCount() == 0);
  Expect("prefix-minus-one logger payload has no storage side effect",
         livox::lidar::test::LoggerStoreCount() == 0);

  request = BuildRequest(4u, 3u);
  frame = BuildFrame(
      request, static_cast<std::uint16_t>(prefix_size + 3u), 0u);
  livox::lidar::test::ResetLoggerCommandCapture();
  Dispatch(manager, &frame);
  Expect("data-length-over-remaining payload has no ACK side effect",
         livox::lidar::test::LoggerCommandCount() == 0);
  Expect("data-length-over-remaining payload has no storage side effect",
         livox::lidar::test::LoggerStoreCount() == 0);

  request = BuildRequest(4u, 3u, 0x7Fu);
  frame = BuildFrame(
      request, static_cast<std::uint16_t>(request.size()), 0u);
  livox::lidar::test::ResetLoggerCommandCapture();
  Dispatch(manager, &frame);
  Expect("unknown logger type has no ACK side effect",
         livox::lidar::test::LoggerCommandCount() == 0);
  Expect("unknown logger type has no storage side effect",
         livox::lidar::test::LoggerStoreCount() == 0);
}

void CheckResourceBudgets() {
  Expect("diagnostic filename removes path separators",
         livox::lidar::detail::SafeDiagnosticFileComponent(
             "../device\\name") == ".._device_name");
  LoggerResourceBudget budget(8u, 4u, 0u, 0u);
  Expect("real-time disk budget admits configured bytes",
         budget.ReserveDisk(7u, 0u, 8u));
  Expect("real-time disk budget rejects overflow",
         !budget.ReserveDisk(7u, 0u, 1u));
  budget.ReleaseDisk(7u, 0u, 8u);
  Expect("exception disk budget admits configured bytes",
         budget.ReserveDisk(7u, 1u, 4u));
  Expect("exception disk budget rejects overflow",
         !budget.ReserveDisk(7u, 1u, 1u));
  Expect("unknown type cannot reserve disk",
         !budget.ReserveDisk(7u, 2u, 1u));
  Expect("real-time file budget admits configured count",
         budget.ReserveFile(7u, 0u));
  Expect("real-time file budget rejects overflow",
         !budget.ReserveFile(7u, 0u));
  budget.ReleaseFile(7u, 0u);
  Expect("unknown type cannot reserve file",
         !budget.ReserveFile(7u, 2u));

  budget.ReleaseDisk(7u, 1u, 4u);
  Expect("completed file reserves owner bytes",
         budget.ReserveDisk(7u, 0u, 8u) &&
             budget.ReserveFile(7u, 0u));
  budget.RegisterCompletedFile("completed.dat", 7u, 0u, 8u);
  budget.ReleaseCompletedFile(0u, "completed.dat", 8u);
  Expect("completed file cleanup restores owner budget",
         budget.ReserveDisk(7u, 0u, 8u) &&
             budget.ReserveFile(7u, 0u));

  constexpr std::uint64_t kGlobalQueueLimit = 32ULL * 1024 * 1024;
  Expect("global queue budget admits configured bytes",
         budget.ReserveQueue(kGlobalQueueLimit));
  Expect("global queue budget rejects overflow",
         !budget.ReserveQueue(1u));
  budget.ReleaseQueue(kGlobalQueueLimit);
}

void CheckCleanupHeadroom(const fs::path& base) {
  const fs::path cached_log = base / "previous-run.log";
  {
    std::ofstream file(cached_log, std::ios::binary);
    file << std::string(9999, 'x');
  }
  std::uint64_t cached_size = 0;
  Expect("regular-file size is available for an inherited log",
         livox::lidar::GetRegularFileSize(cached_log.string(), cached_size) &&
             cached_size == 9999u);
  Expect("directory is not a regular log file",
         !livox::lidar::GetRegularFileSize(base.string(), cached_size));

  LoggerResourceBudget budget(10000u, 10000u, cached_size, 9999u, 1u, 1u);
  Expect("usage below the limit does not cause unprompted byte cleanup",
         !budget.NeedsCleanup(0u));
  Expect("reservation with insufficient headroom is rejected",
         !budget.ReserveDisk(7u, 0u, 2u));
  Expect("rejected reservation requests cleanup below the limit",
         budget.NeedsCleanup(0u));
  Expect("cleanup demand is scoped to the selected log type",
         !budget.NeedsCleanup(1u));

  Expect("remove inherited regular log", fs::remove(cached_log));
  budget.ReleaseCompletedFile(0u, cached_log.filename().string(), cached_size);
  Expect("cleanup clears satisfied demand", !budget.NeedsCleanup(0u));
  Expect("inherited log cleanup refunds all charged bytes",
         budget.ReserveDisk(7u, 0u, 10000u));
}

void CheckFileCountCleanup() {
  LoggerResourceBudget budget(8192u, 8192u, 1u, 0u, 1u, 0u);
  Expect("one completed file leaves room in a two-file quota",
         !budget.NeedsCleanup(0u));
  Expect("reserve the second slot for an active file",
         budget.ReserveFile(7u, 0u));
  Expect("active and completed files fill the same quota",
         !budget.ReserveFile(7u, 0u) && budget.NeedsCleanup(0u));
  Expect("file-count pressure is scoped to the selected log type",
         !budget.NeedsCleanup(1u));

  budget.ReleaseCompletedFile(0u, "previous-run.log", 1u);
  Expect("retiring a completed file frees one slot",
         !budget.NeedsCleanup(0u) && budget.ReserveFile(7u, 0u));
  Expect("the active reservation still counts after cleanup",
         !budget.ReserveFile(7u, 0u));
}

}  // namespace

int main() {
  InitLogger();

  const auto unique =
      std::chrono::high_resolution_clock::now().time_since_epoch().count();
  const fs::path base = fs::canonical(fs::temp_directory_path()) /
      ("livox_logger_payload_" + std::to_string(unique));

  std::shared_ptr<livox::lidar::LivoxLidarLoggerCfg> config =
      std::make_shared<livox::lidar::LivoxLidarLoggerCfg>();
  config->lidar_log_enable = true;
  config->lidar_log_cache_size = 4u;
  config->lidar_log_path = base.string();

  LoggerManager& manager = LoggerManager::GetInstance();
  Expect("logger manager init", manager.Init(config));
  CheckResourceBudgets();
  CheckCleanupHeadroom(base);
  CheckFileCountCleanup();

  livox::lidar::DetectionData detection = {};
  detection.dev_type = 1u;
  std::memcpy(detection.sn, "test-device", 12u);
  manager.AddDevice(0x0100007Fu, &detection);

  CheckValidBehavior(&manager);
  CheckMalformedBoundaries(&manager);
  manager.Destory();

  std::error_code cleanup_error;
  fs::remove_all(base, cleanup_error);
  Expect("temporary logger directory cleanup", !cleanup_error);
  UninitLogger();
  return failures == 0 ? 0 : 1;
}
