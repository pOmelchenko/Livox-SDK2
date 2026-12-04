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

#include "logger_manager.h"

#include "command_handler/detection_data_admission.h"
#include "file_manager.h"

#include "command_handler/general_command_handler.h"

#include "base/logging.h"
#include "comm/protocol.h"
#include "comm/generate_seq.h"

#include <cstddef>
#include <algorithm>
#include <map>
#include <iomanip>
#include <chrono>
#include <iostream>
#include <condition_variable>
#ifdef WIN32
#include<winsock2.h>
#else
#include <sys/socket.h>
#endif

namespace livox {
namespace lidar {

constexpr uint16_t kMaxExceptionLogCachSizeMb = 200;
constexpr uint16_t kExceptionLogCacheRatio = 1;
constexpr uint16_t kRealtimeLogCacheRatio = 3;

uint64_t GetCompletedLogFileCount(const std::string& path) {
  if (!IsDirectoryExits(path)) {
    return 0;
  }
  std::multimap<std::string, std::string> files;
  return GetFileNames(path, files) ? files.size() : 0;
}

uint64_t GetLogFileLimit(uint64_t byte_limit) {
  return byte_limit == 0
      ? 0
      : std::min<uint64_t>(
            65536, std::max<uint64_t>(1, byte_limit / 4096));
}

bool QuotaReached(uint64_t usage, uint64_t limit) {
  return limit == 0 ? usage != 0 : usage >= limit;
}

LoggerManager::LoggerManager()
    : log_enable_(false),
      log_cycle_delete_enable_(false),
      log_root_path_("./"),
      max_realtimelog_cache_size_(150 * 1024 * 1024),
      max_exceptionlog_cache_size_(50 * 1024 * 1024),
      comm_port_(nullptr),
      cycle_delete_thread_(nullptr),
      cond_(false),
      is_destroy_(false) {
}

LoggerManager& LoggerManager::GetInstance() {
  static LoggerManager logger_manager;
  return logger_manager;
}

bool LoggerManager::Init(std::shared_ptr<LivoxLidarLoggerCfg> lidar_logger_cfg_ptr) {
  std::lock_guard<std::mutex> state_lock(state_mutex_);
  is_destroy_.store(false);
  if (lidar_logger_cfg_ptr == nullptr || 
      lidar_logger_cfg_ptr->lidar_log_enable == false) {
    log_enable_.store(false);
    return true;
  }
  
  // Do not enable the log when the allocated space is equal to 0 MB and greater than 1000 TB
  if (lidar_logger_cfg_ptr->lidar_log_cache_size == 0 || lidar_logger_cfg_ptr->lidar_log_cache_size > 1000000000) {
    log_enable_.store(false);
    return true;
  }

  comm_port_.reset(new CommPort());
  log_enable_.store(lidar_logger_cfg_ptr->lidar_log_enable);

  // Only 200 MB of exception log space will be allocated.
  if (lidar_logger_cfg_ptr->lidar_log_cache_size > 
      kMaxExceptionLogCachSizeMb * (kExceptionLogCacheRatio + kRealtimeLogCacheRatio) / kExceptionLogCacheRatio) {
    max_exceptionlog_cache_size_ =
        kMaxExceptionLogCachSizeMb * 1024ULL * 1024ULL;
    max_realtimelog_cache_size_ =
        (lidar_logger_cfg_ptr->lidar_log_cache_size -
         kMaxExceptionLogCachSizeMb) * 1024ULL * 1024ULL;
  } else {
    max_realtimelog_cache_size_ = (lidar_logger_cfg_ptr->lidar_log_cache_size * kRealtimeLogCacheRatio /
                                   (kExceptionLogCacheRatio + kRealtimeLogCacheRatio)) * 1024ULL * 1024ULL;
    max_exceptionlog_cache_size_ = (lidar_logger_cfg_ptr->lidar_log_cache_size * kExceptionLogCacheRatio /
                                    (kExceptionLogCacheRatio + kRealtimeLogCacheRatio)) * 1024ULL * 1024ULL;
  }

  if (!InitLoggerSavePath(lidar_logger_cfg_ptr->lidar_log_path)) {
    LOG_ERROR("Init logger save path failed");
    return false;
  }
  
  if (!ChangeHiddenFiles(log_root_path_)) {
    LOG_ERROR("Change hidden files to normal files failed");
  }

  const std::string realtime_path = log_root_path_ +
      (log_root_path_.back() == '/' ? "" : "/") + "type_0";
  const std::string exception_path = log_root_path_ +
      (log_root_path_.back() == '/' ? "" : "/") + "type_1";
  const uint64_t realtime_usage = IsDirectoryExits(realtime_path)
      ? GetDirTotalSize(realtime_path)
      : 0;
  const uint64_t exception_usage = IsDirectoryExits(exception_path)
      ? GetDirTotalSize(exception_path)
      : 0;
  const uint64_t realtime_files = GetCompletedLogFileCount(realtime_path);
  const uint64_t exception_files = GetCompletedLogFileCount(exception_path);
  resource_budget_ = std::make_shared<LoggerResourceBudget>(
      max_realtimelog_cache_size_, max_exceptionlog_cache_size_,
      realtime_usage, exception_usage, realtime_files, exception_files);

  log_cycle_delete_enable_.store(true);
  cycle_delete_thread_ = std::make_shared<std::thread>(&LoggerManager::CycleDelete, this);
  if (QuotaReached(realtime_usage, max_realtimelog_cache_size_) ||
      QuotaReached(exception_usage, max_exceptionlog_cache_size_) ||
      QuotaReached(realtime_files,
                   GetLogFileLimit(max_realtimelog_cache_size_)) ||
      QuotaReached(exception_files,
                   GetLogFileLimit(max_exceptionlog_cache_size_))) {
    RequestCleanup(true);
  }

  return true;
}

bool LoggerManager::GetLogEnable() {
  return log_enable_.load();
}

bool LoggerManager::InitLoggerSavePath(std::string log_root_path) {
  if (log_root_path.empty()) {
    return false;
  }
  std::string log_root_dir = log_root_path + (log_root_path.back() == '/' ? "" : "/") + "lidar_log/";
  if (access(log_root_dir.c_str(), 0) != EXIT_SUCCESS) {
    if (!MakeDirecotory(log_root_dir)) {
      LOG_ERROR("Can't Create Dir {}", log_root_dir);
      return false;
    }
  }
  log_root_path_ = log_root_dir;
  return true;
}

void LoggerManager::AddDevice(const uint32_t handle, const DetectionData* detection_data) {
  std::lock_guard<std::mutex> state_lock(state_mutex_);
  if (is_destroy_.load()) return;
  if (devices_info_.find(handle) == devices_info_.end()) {
    devices_info_[handle].sn = detail::DetectionSerialNumber(*detection_data);
    devices_info_[handle].dev_type = detection_data->dev_type;
    std::string lidar_ip = std::to_string(detection_data->lidar_ip[0]) + "." +
      std::to_string(detection_data->lidar_ip[1]) + "." +
      std::to_string(detection_data->lidar_ip[2]) + "." +
      std::to_string(detection_data->lidar_ip[3]);
    devices_info_[handle].lidar_ip = lidar_ip;
    devices_info_[handle].cmd_port = detection_data->cmd_port;
  }
}

void LoggerManager::RemoveDevice(const uint32_t handle) {
  std::lock_guard<std::mutex> state_lock(state_mutex_);
  if (devices_info_.find(handle) != devices_info_.end()) {
    devices_info_.erase(handle);
  }
}

livox_status LoggerManager::StartLogger(const uint32_t handle, const LivoxLidarLogType log_type,
    LivoxLidarLoggerCallback cb, void* client_data) {
  if (!IsSupportedLogType(static_cast<uint8_t>(log_type))) {
    return kLivoxLidarStatusNotSupported;
  }
  {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    if (!log_enable_.load() || is_destroy_.load()) {
      return kLivoxLidarStatusSuccess;
    }
    LOG_INFO("Start Logger handler: {}, log_type: {}", handle, log_type);
    if (handlers_.find(handle) == handlers_.end()) {
      if (devices_info_.find(handle) != devices_info_.end()) {
        auto serial_num = devices_info_[handle].sn;
        handlers_[handle] = std::make_shared<LoggerHandler>(
            log_root_path_, serial_num, handle, resource_budget_,
            [this] { RequestCleanup(true); });
        handlers_[handle]->Init();
      }
    }
  }

  EnableDeviceLoggerRequest enable_req = {};
  enable_req.log_type = static_cast<uint8_t>(log_type);
  enable_req.enable = true;

  return GeneralCommandHandler::GetInstance().SendLoggerCommand(handle, 
      kCommandIDLidarCollectionLog, (uint8_t*)&enable_req, sizeof(EnableDeviceLoggerRequest),
      MakeCommandCallback<LivoxLidarLoggerResponse>(cb, client_data));
}

void LoggerManager::Handler(uint32_t handle, uint16_t lidar_port, uint8_t *buf, uint32_t buf_size) {
  std::lock_guard<std::mutex> state_lock(state_mutex_);
  if (!log_enable_.load()) {
    return;
  }

  if (buf == nullptr || buf_size == 0) {
    return;
  }

  CommPacket packet;
  memset(&packet, 0, sizeof(packet));

  if (!(comm_port_->ParseCommStream((uint8_t*)buf, buf_size, &packet))) {
    LOG_INFO("Parse GeneralCommandHandler Command Stream failed.");
    return;
  }
  
  if (packet.cmd_id != kCommandIDLidarPushLog) {
    return;
  }

  constexpr std::size_t kLoggerPayloadPrefixSize =
      offsetof(DeviceLoggerFilePushRequest, data);
  if (packet.data == nullptr ||
      packet.data_len < kLoggerPayloadPrefixSize) {
    return;
  }

  auto data = static_cast<DeviceLoggerFilePushRequest*>((void *)packet.data);
  if (data->data_length > packet.data_len - kLoggerPayloadPrefixSize) {
    return;
  }

  if (!IsSupportedLogType(data->log_type)) {
    return;
  }

  uint8_t flag = data->flag;
  bool admitted = false;
  if (flag & (1 << 1)) {
    admitted = OnLoggerCreate(handle, data);
  } else if (flag & (1 << 2)) {
    admitted = OnLoggerStopped(handle, data);
  } else {
    admitted = OnLoggerTransfer(handle, data);
  }

  if (admitted && (flag & 1)) {
    DeviceLoggerFilePushReponse response = {};
    response.ret_code = 0x00;
    response.log_type = data->log_type;
    response.file_index = data->file_index;
    response.trans_index = data->trans_index;

    GeneralCommandHandler::GetInstance().SendLoggerCommand(handle, kCommandIDLidarPushLog,
                                                           (uint8_t*)&response, sizeof(DeviceLoggerFilePushReponse),
                                                           MakeCommandCallback<DeviceLoggerFilePushReponse>(nullptr, nullptr)); //Send ACK
  }
}

bool LoggerManager::OnLoggerCreate(const uint32_t handle, DeviceLoggerFilePushRequest* data) {
  if (handlers_.find(handle) == handlers_.end()) {
    if (devices_info_.find(handle) != devices_info_.end()) {
      auto serial_num = devices_info_[handle].sn;
      handlers_[handle] = std::make_shared<LoggerHandler>(
          log_root_path_, serial_num, handle, resource_budget_,
          [this] { RequestCleanup(true); });
      handlers_[handle]->Init();
    }
  }

  const auto it = handlers_.find(handle);
  if (it == handlers_.end() || !it->second) return false;
  auto & handler = it->second;
  const bool admitted = handler->StoreLogBag(
      data, static_cast<uint8_t>(Flag::kCreateFile));
  if (!admitted && handler->TakeCleanupRequest()) {
    RequestCleanup();
  }
  return admitted;
}

bool LoggerManager::OnLoggerStopped(const uint32_t handle, DeviceLoggerFilePushRequest* data) {
  if (handlers_.find(handle) == handlers_.end()) {
    LOG_INFO("LogType: {} Stop! File doesn't create", (int)data->log_type);
    return false;
  }

  auto & handler = handlers_[handle];
  if (!handler->StoreLogBag(data, static_cast<uint8_t>(Flag::kEndFile))) {
    if (handler->TakeCleanupRequest()) {
      RequestCleanup();
    }
    return false;
  }

  return true;
}

bool LoggerManager::OnLoggerTransfer(const uint32_t handle, DeviceLoggerFilePushRequest* data) {
  if (handlers_.find(handle) == handlers_.end()) {
    LOG_ERROR("LogType : {} File doesn't create", (int)data->log_type);
    return false;
  }
  auto & handler = handlers_[handle];

  const bool admitted = handler->StoreLogBag(
      data, static_cast<uint8_t>(Flag::kTransferData));
  if (!admitted && handler->TakeCleanupRequest()) {
    RequestCleanup();
  }
  return admitted;
}

void LoggerManager::RequestCleanup(bool force) {
  if (force) {
    cleanup_sticky_.store(false);
    cleanup_pending_.store(false);
  } else {
    cleanup_sticky_.store(true);
  }
  if (cleanup_pending_.exchange(true)) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  cond_ = true;
  cv_.notify_one();
}

bool LoggerManager::TrimLogDirectory(
    uint8_t log_type, const std::string& path, uint64_t limit,
    std::multimap<std::string, std::string>* files) {
  if (!files || !IsDirectoryExits(path)) {
    return false;
  }
  if (!GetFileNames(path, *files)) {
    LOG_ERROR("Can not get filenames in this directory: {}", path);
    return false;
  }
  const uint64_t file_limit = GetLogFileLimit(limit);
  bool removed_file = false;
  while (((resource_budget_ && resource_budget_->NeedsDiskCleanup(log_type)) ||
          files->size() >= file_limit) &&
         !files->empty()) {
    const std::string file_path = path + "/" + files->begin()->second;
    uint64_t file_size = 0;
    if (GetRegularFileSize(file_path, file_size) &&
        remove(file_path.c_str()) == 0) {
      removed_file = true;
      if (resource_budget_) {
        resource_budget_->ReleaseCompletedFile(
            log_type, files->begin()->second, file_size);
      }
    } else {
      LOG_WARN("Failed to remove logger file: {}", file_path);
    }
    files->erase(files->begin());
  }
  files->clear();
  return removed_file;
}

void LoggerManager::CycleDelete() {
  std::string realtime_log_save_path_ = log_root_path_ + (log_root_path_.back() == '/' ? "" : "/") + "type_0";
  std::string exception_log_save_path_ = log_root_path_ + (log_root_path_.back() == '/' ? "" : "/") + "type_1";

  while (log_cycle_delete_enable_.load()) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_for(lock, std::chrono::seconds(600), [&]{ return cond_; });

    const bool removed_realtime = TrimLogDirectory(
        0, realtime_log_save_path_, max_realtimelog_cache_size_,
        &realtime_files_);
    const bool removed_exception = TrimLogDirectory(
        1, exception_log_save_path_, max_exceptionlog_cache_size_,
        &exception_files_);
    if (removed_realtime || removed_exception || !cleanup_sticky_.load()) {
      cleanup_sticky_.store(false);
      cleanup_pending_.store(false);
    }
    cond_ = false;
  }
}

void LoggerManager::StopAllLogger() {
  if (!log_enable_.load()) {
    return;
  }
  for (auto it = devices_info_.begin(); it != devices_info_.end(); ++it) {
    const uint32_t handle = it->first;
    StopLogger(handle, kLivoxLidarRealTimeLog, nullptr, nullptr);
  }
}

livox_status LoggerManager::StopLogger(const uint32_t handle, const LivoxLidarLogType log_type,
    LivoxLidarLoggerCallback cb, void* client_data) {

  if (!IsSupportedLogType(static_cast<uint8_t>(log_type))) {
    return kLivoxLidarStatusNotSupported;
  }

  LOG_INFO("Stop Logger handler: {}, log_type: {}", handle, log_type);

  EnableDeviceLoggerRequest enable_req = {};
  enable_req.log_type = log_type;
  enable_req.enable = false;

  return GeneralCommandHandler::GetInstance().SendLoggerCommand(handle, 
      kCommandIDLidarCollectionLog, (uint8_t*)&enable_req, sizeof(EnableDeviceLoggerRequest),
      MakeCommandCallback<LivoxLidarLoggerResponse>(cb, client_data));
}

void LoggerManager::LoggerStopCallback(livox_status status, uint32_t handle, LivoxLidarLoggerResponse* response, void* client_data) {
  if (status != kLivoxLidarStatusSuccess) {
    LOG_ERROR("Lidar:{} stop logger failed, the status:{}", handle, status);
    if (client_data) {
      LoggerManager* manager = static_cast<LoggerManager*>(client_data);
      manager->StopLogger(handle, kLivoxLidarRealTimeLog, LoggerManager::LoggerStopCallback, client_data);
    }
    return;
  }

  if (response == nullptr) {
    LOG_ERROR("Lidar:{} stop logger failed, the response is nullptr.", handle);
    LoggerManager* manager = static_cast<LoggerManager*>(client_data);
    manager->StopLogger(handle, kLivoxLidarRealTimeLog, LoggerManager::LoggerStopCallback, client_data);
    return;
  } 
  
  if (response->ret_code != 0) {
    LOG_ERROR("Lidar:{} stop logger failed, the ret_code:{}.", handle, response->ret_code);
    LoggerManager* manager = static_cast<LoggerManager*>(client_data);
    manager->StopLogger(handle, kLivoxLidarRealTimeLog, LoggerManager::LoggerStopCallback, client_data);
    return;
  }

  LOG_INFO("The lidar:{} stop logger succ.\n", handle);
  LoggerManager* manager = static_cast<LoggerManager*>(client_data);
  manager->RemoveDevice(handle);
}

void LoggerManager::Destory() {
  std::lock_guard<std::mutex> state_lock(state_mutex_);
  if(is_destroy_) {
    return;
  }
  log_cycle_delete_enable_.store(false);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    cond_ = true;
    cv_.notify_one();
  }

  if (cycle_delete_thread_) {
    cycle_delete_thread_->join();
    cycle_delete_thread_ = nullptr;
  }

  for (auto it = handlers_.begin(); it != handlers_.end(); ++it) {
    it->second->Destory();
  }

  if (!handlers_.empty()) {
    handlers_.clear();
  }

  StopAllLogger();
  if (log_enable_.load()) {
    ChangeHiddenFiles(log_root_path_);
  }
  log_enable_.store(false);
  devices_info_.clear();
  comm_port_.reset();
  resource_budget_.reset();
  is_destroy_.store(true);
}

LoggerManager::~LoggerManager() {
  Destory();
}


} // namespace lidar
}  // namespace livox
