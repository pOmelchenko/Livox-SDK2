#include <cstdlib>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include "view_mode_test_support.h"
#include "base/logging.h"
#include "debug_point_cloud_handler/debug_point_cloud_manager.h"
#include "logger_handler/logger_manager.h"
#include "upgrade_manager.h"
#include "spdlog/sinks/null_sink.h"

std::shared_ptr<spdlog::logger> logger(new spdlog::logger("view-mode-tests",
    std::make_shared<spdlog::sinks::null_sink_mt>()));
bool is_save_log_file = false;
bool is_console_log_enable = false;
void InitLogger() {}
void UninitLogger() {}

namespace view_mode_test {
Failure failure = Failure::kNone;
bool expected_master = true;
unsigned invalid_startup_roles = 0;
bool fail_command_send = false;
namespace {
std::mutex transport_mutex;
std::map<socket_t, uint16_t> sockets;
std::vector<std::vector<uint8_t>> commands;
socket_t next_socket = 10;
uint16_t fail_bind_port = 0;
std::atomic<unsigned> discovery_broadcasts{0};
// Socket receive fixtures belong to the calling receiver thread. In particular,
// receiving must not acquire the sender's transport mutex and accidentally
// synchronize otherwise-racy codec accesses before ThreadSanitizer sees them.
thread_local const std::vector<uint8_t>* received_bytes = nullptr;
thread_local sockaddr_in received_address = {};
void ProbeRole() {
  const auto config = livox::lidar::DeviceManager::GetInstance().sdk_framework_cfg_ptr_;
  if (!config || config->master_sdk != expected_master) ++invalid_startup_roles;
}
}
int SendTo(socket_t socket, const char* bytes, int size, int,
           const sockaddr*, socklen_t) {
  std::lock_guard<std::mutex> lock(transport_mutex);
  if (!sockets.count(socket)) std::abort();
  livox::lidar::CommPacket packet = {};
  livox::lidar::CommPort codec;
  if (!codec.ParseCommStream(reinterpret_cast<uint8_t*>(const_cast<char*>(bytes)),
                             size, &packet)) std::abort();
  if (packet.cmd_id != livox::lidar::kCommandIDLidarSearch) {
    commands.emplace_back(bytes, bytes + size);
    if (fail_command_send) return -1;
  } else {
    discovery_broadcasts.fetch_add(1, std::memory_order_relaxed);
  }
  return size;
}
std::vector<std::vector<uint8_t>> Commands() {
  std::lock_guard<std::mutex> lock(transport_mutex);
  return commands;
}
void FailNextBind(uint16_t port) {
  std::lock_guard<std::mutex> lock(transport_mutex);
  fail_bind_port = port;
}
unsigned SocketsAt(uint16_t port) {
  std::lock_guard<std::mutex> lock(transport_mutex);
  unsigned count = 0;
  for (const auto& socket : sockets) if (socket.second == port) ++count;
  return count;
}
unsigned DiscoveryBroadcasts() {
  return discovery_broadcasts.load(std::memory_order_relaxed);
}
void DeliverDatagram(const std::vector<uint8_t>& bytes, uint32_t source,
                     uint16_t port) {
  if (received_bytes) std::abort();
  received_bytes = &bytes;
  received_address = {};
  received_address.sin_family = AF_INET;
  received_address.sin_addr.s_addr = source;
  received_address.sin_port = htons(port);
  livox::lidar::DeviceManager::GetInstance().OnData(socket_t(-1), nullptr);
  if (received_bytes) std::abort();
}
}  // namespace view_mode_test

namespace livox { namespace lidar {
namespace util {
socket_t CreateSocket(uint16_t port, bool, bool, bool, const std::string,
                      const std::string) {
  std::lock_guard<std::mutex> lock(view_mode_test::transport_mutex);
  if (port && view_mode_test::fail_bind_port == port) {
    view_mode_test::fail_bind_port = 0;
    return -1;
  }
  const auto socket = view_mode_test::next_socket++;
  view_mode_test::sockets[socket] = port;
  return socket;
}
void CloseSock(socket_t socket) {
  std::lock_guard<std::mutex> lock(view_mode_test::transport_mutex);
  if (view_mode_test::sockets.erase(socket) != 1) std::abort();
}
size_t RecvFrom(socket_t&, void* bytes, size_t capacity, int,
                sockaddr* address, int* address_size) {
  const auto* received = view_mode_test::received_bytes;
  if (!received || received->size() > capacity ||
      *address_size < int(sizeof(sockaddr_in))) std::abort();
  std::memcpy(bytes, received->data(), received->size());
  std::memcpy(address, &view_mode_test::received_address, sizeof(sockaddr_in));
  *address_size = sizeof(sockaddr_in);
  view_mode_test::received_bytes = nullptr;
  return received->size();
}
}
// No event-loop threads or timer callbacks are started by these doubles.
ThreadBase::ThreadBase() : quit_(false) {}
ThreadBase::~ThreadBase() {}
bool ThreadBase::Start() { view_mode_test::ProbeRole(); return true; }
IOThread::~IOThread() {}
void IOThread::Stop() {}
bool IOThread::IsCurrentThread() const { return false; }
void IOThread::ThreadFunc() { std::abort(); }
bool IOThread::Init(bool, bool) {
  view_mode_test::ProbeRole();
  loop_ = std::make_shared<IOLoop>(false, false);
  return view_mode_test::failure != view_mode_test::Failure::kIOInit;
}
void IOLoop::AddDelegate(socket_t, IOLoopDelegate*, void*) {}
void IOLoop::RemoveDelegate(socket_t, IOLoopDelegate*) {}
// GCC's UBSan vptr checks reference backend RTTI even though the fake loops
// never allocate a backend. Define its key functions and the owned pipe's
// destructor; reaching any of them would violate the no-I/O test boundary.
void MultipleIOBase::PollWakeUp() { std::abort(); }
void MultipleIOBase::CheckTimer() { std::abort(); }
void MultipleIOBase::WakeUpInit() { std::abort(); }
void MultipleIOBase::WakeUpUninit() { std::abort(); }
WakeUpPipe::~WakeUpPipe() { std::abort(); }

LoggerManager::LoggerManager() {}
LoggerManager::~LoggerManager() {}
LoggerManager& LoggerManager::GetInstance() { static LoggerManager value; return value; }
bool LoggerManager::Init(std::shared_ptr<LivoxLidarLoggerCfg>) {
  view_mode_test::ProbeRole();
  return view_mode_test::failure != view_mode_test::Failure::kLogger;
}
bool LoggerManager::GetLogEnable() { return false; }
void LoggerManager::Destory() {}
void LoggerManager::AddDevice(uint32_t, const DetectionData*) {}
void LoggerManager::Handler(uint32_t, uint16_t, uint8_t*, uint32_t) { std::abort(); }
livox_status LoggerManager::StartLogger(uint32_t, LivoxLidarLogType,
    LivoxLidarLoggerCallback, void*) { std::abort(); }
livox_status LoggerManager::StopLogger(uint32_t, LivoxLidarLogType,
    LivoxLidarLoggerCallback, void*) { std::abort(); }
DebugPointCloudManager::DebugPointCloudManager() {}
DebugPointCloudManager::~DebugPointCloudManager() {}
void DebugPointCloudManager::Destory() {}
DebugPointCloudManager& DebugPointCloudManager::GetInstance() {
  static DebugPointCloudManager value; return value;
}
bool DebugPointCloudManager::SetStorePath(std::string) { return true; }
void DebugPointCloudManager::AddDevice(uint32_t, const DetectionData*) {}
void DebugPointCloudManager::Handler(uint32_t, uint16_t, uint8_t*, uint32_t) { std::abort(); }
bool DebugPointCloudManager::Enable(bool) { std::abort(); }
// Firmware operations are unrelated to initialization and must stay unused.
UpgradeManager& UpgradeManager::GetInstance() { std::abort(); }
bool UpgradeManager::SetLivoxLidarUpgradeFirmwarePath(const char*) { std::abort(); }
void UpgradeManager::SetLivoxLidarUpgradeProgressCallback(
    OnLivoxLidarUpgradeProgressCallback, void*) { std::abort(); }
void UpgradeManager::UpgradeLivoxLidars(const uint32_t*, uint8_t) { std::abort(); }
}}  // namespace livox::lidar
