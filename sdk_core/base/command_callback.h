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

#ifndef LIVOX_COMMAND_CALLBACK_H
#define LIVOX_COMMAND_CALLBACK_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include "comm/define.h"
#include "livox_lidar_api.h"

namespace livox {
namespace lidar {

class CommandCallback {
 public:
  virtual ~CommandCallback() {}
  virtual bool IsResponseValid(const void *data, uint32_t data_len) const {
    return false;
  }
  virtual void operator()(livox_status status,uint32_t handle, void *data) = 0;
};

template <class ResponseType>
struct CommandResponseValidator {
  static bool IsValid(const void *data, uint32_t data_len) {
    return data != nullptr && data_len >= sizeof(ResponseType);
  }
};

template <>
struct CommandResponseValidator<LivoxLidarDiagInternalInfoResponse> {
  static bool IsValid(const void *data, uint32_t data_len) {
    const size_t response_header =
        offsetof(LivoxLidarDiagInternalInfoResponse, data);
    if (data == nullptr || data_len < response_header) {
      return false;
    }

    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    uint16_t param_num = 0;
    std::memcpy(&param_num,
                bytes + offsetof(LivoxLidarDiagInternalInfoResponse, param_num),
                sizeof(param_num));

    const size_t param_header = offsetof(LivoxLidarKeyValueParam, value);
    size_t offset = response_header;
    for (uint16_t i = 0; i < param_num; ++i) {
      const size_t remaining = data_len - offset;
      if (remaining < param_header) {
        return false;
      }

      uint16_t value_len = 0;
      std::memcpy(&value_len,
                  bytes + offset + offsetof(LivoxLidarKeyValueParam, length),
                  sizeof(value_len));
      if (value_len > remaining - param_header) {
        return false;
      }
      offset += param_header + value_len;
    }
    return true;
  }
};

template <>
struct CommandResponseValidator<LivoxLidarRequestFirmwareInfoResponse> {
  static bool IsValid(const void *data, uint32_t data_len) {
    const size_t response_header =
        offsetof(LivoxLidarRequestFirmwareInfoResponse, info);
    if (data == nullptr || data_len < response_header) {
      return false;
    }

    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    uint16_t info_len = 0;
    std::memcpy(&info_len,
                bytes + offsetof(LivoxLidarRequestFirmwareInfoResponse, length),
                sizeof(info_len));
    return info_len <= data_len - response_header;
  }
};

template <class ResponseType>
class TypedCommandCallback : public CommandCallback {
 public:
  bool IsResponseValid(const void *data, uint32_t data_len) const override {
    return CommandResponseValidator<ResponseType>::IsValid(data, data_len);
  }
};

template <class T, class ResponseType>
class MemberFunctionCallback : public TypedCommandCallback<ResponseType> {
 public:
  typedef void (T::*MemFn)(livox_status status, uint32_t handle, ResponseType *data);

  MemberFunctionCallback(T *cls, MemFn func) : this_(cls), func_(func) {}
  void operator()(livox_status status, uint32_t handle, void *data) {
    if (this_) {
      (this_->*func_)(status, handle, static_cast<ResponseType *>(data));
    }
  }

 private:
  T *this_;
  MemFn func_;
};

template <class T>
class MemberFunctionCallback<T, uint8_t> : public TypedCommandCallback<uint8_t> {
 public:
  typedef void (T::*MemFn)(livox_status status, uint32_t handle, uint8_t response);

  MemberFunctionCallback(T *cls, MemFn func) : this_(cls), func_(func) {}
  void operator()(livox_status status, uint32_t handle, void *data) {
    if (this_) {
      if (data == NULL) {
        (this_->*func_)(status, handle, 0);
      } else {
        (this_->*func_)(status, handle, static_cast<uint8_t>(reinterpret_cast<uintptr_t>(data)));
      }
    }
  }

 private:
  T *this_;
  MemFn func_;
};

template <class T, class ResponseType>
std::shared_ptr<CommandCallback> MakeCommandCallback(T *cls,
                                                       typename MemberFunctionCallback<T, ResponseType>::MemFn func) {
  std::shared_ptr<CommandCallback> cb(new MemberFunctionCallback<T, ResponseType>(cls, func));
  return cb;
}

template <class T>
class FunctionStatusCallback : public TypedCommandCallback<T> {
 public:
  typedef void (*Fn)(livox_status status, uint32_t handle, T *data, void *client_data);

 public:
  FunctionStatusCallback(Fn func, void *client_data)
      : func_(func), client_data_(client_data) {}
  FunctionStatusCallback(Fn func, void *client_data,
                         const std::shared_ptr<void>& client_data_owner)
      : func_(func),
        client_data_(client_data),
        client_data_owner_(client_data_owner) {}
  void operator()(livox_status status, uint32_t handle, void *data) {
    if (func_) {
      (*func_)(status, handle, static_cast<T *>(data), client_data_);
    }
  }

 private:
  Fn func_;
  void *client_data_;
  std::shared_ptr<void> client_data_owner_;
};

template <>
class FunctionStatusCallback<uint8_t> : public TypedCommandCallback<uint8_t> {
 public:
  typedef void (*Fn)(livox_status status, uint32_t handle, uint8_t data, void *client_data);

 public:
  FunctionStatusCallback(Fn func, void *client_data) : func_(func), client_data_(client_data) {}
  FunctionStatusCallback(Fn func, void *client_data,
                         const std::shared_ptr<void>& client_data_owner)
      : func_(func),
        client_data_(client_data),
        client_data_owner_(client_data_owner) {}
  void operator()(livox_status status, uint32_t handle, void *data) {
    if (func_) {
      if (data == NULL) {
        (*func_)(status, handle, 0, client_data_);
      } else {
        (*func_)(status, handle, *(uint8_t *)data, client_data_);
      }
    }
  }

 private:
  Fn func_;
  void *client_data_;
  std::shared_ptr<void> client_data_owner_;
};

template <class T>
std::shared_ptr<CommandCallback> MakeCommandCallback(typename FunctionStatusCallback<T>::Fn func, void *client_data) {
  std::shared_ptr<CommandCallback> cb(new FunctionStatusCallback<T>(func, client_data));
  return cb;
}

template <class T>
std::shared_ptr<CommandCallback> MakeCommandCallback(
    typename FunctionStatusCallback<T>::Fn func, void *client_data,
    const std::shared_ptr<void>& client_data_owner) {
  std::shared_ptr<CommandCallback> cb(
      new FunctionStatusCallback<T>(func, client_data, client_data_owner));
  return cb;
}

template <class T>
class MessageCallback : public TypedCommandCallback<T> {
 public:
  typedef void (*Fn)(livox_status status, uint32_t handle, T *data);

 public:
  MessageCallback(const Fn &func) : func_(func) {}
  void operator()(livox_status status, uint32_t handle, void *data) {
    if (func_) {
      (*func_)(status, handle, static_cast<T *>(data));
    }
  }

 private:
  Fn func_;
};

template <class ResponseType>
class BoostFunctionMessageCallback : public TypedCommandCallback<ResponseType> {
 public:
  typedef std::function<void(livox_status, uint8_t, ResponseType *)> Fn;

 public:
  BoostFunctionMessageCallback(const Fn &func) : func_(func) {}
  void operator()(livox_status status, uint32_t handle, void *data) {
    if (func_) {
      func_(status, handle, static_cast<ResponseType *>(data));
    }
  }

 private:
  Fn func_;
};

template <class T>
std::shared_ptr<CommandCallback> MakeMessageCallback(typename MessageCallback<T>::Fn func) {
  std::shared_ptr<CommandCallback> cb(new MessageCallback<T>(func));
  return cb;
}

template <class T>
std::shared_ptr<CommandCallback> MakeMessageCallback(typename BoostFunctionMessageCallback<T>::Fn func) {
  std::shared_ptr<CommandCallback> cb(new BoostFunctionMessageCallback<T>(func));
  return cb;
}

template <class T, class ResponseType>
class MemberMessageCallback : public TypedCommandCallback<ResponseType> {
 public:
  typedef void (T::*MemFn)(livox_status status, uint32_t handle, ResponseType *data);

  MemberMessageCallback(T *cls, MemFn func) : this_(cls), func_(func) {}
  void operator()(livox_status status,uint32_t handle, void *data) {
    if (this_) {
      (this_->*func_)(status, handle, (ResponseType *)data);
    }
  }

 private:
  T *this_;
  MemFn func_;
};

template <class T, class ResponseType>
std::shared_ptr<CommandCallback> MakeMemberMessageCallback(
    T *_this,
    typename MemberMessageCallback<T, ResponseType>::MemFn func) {
  std::shared_ptr<CommandCallback> cb(new MemberMessageCallback<T, ResponseType>(_this, func));
  return cb;
}

template <class ResponseType>
class BoostFunctionCallback : public TypedCommandCallback<ResponseType> {
 public:
  typedef std::function<void(uint8_t, uint8_t, ResponseType *)> Fn;
  BoostFunctionCallback(const Fn &func) : func_(func) {}
  void operator()(livox_status status,uint32_t handle, void *data) {
    if (func_) {
      if (data == NULL) {
        func_(status, handle, NULL);
      } else {
        func_(status, handle, (ResponseType *)data);
      }
    }
  }

 private:
  Fn func_;
};

template <>
class BoostFunctionCallback<uint8_t> : public TypedCommandCallback<uint8_t> {
 public:
  typedef std::function<void(uint8_t, uint8_t, uint8_t)> Fn;
  BoostFunctionCallback(const Fn &func) : func_(func) {}
  void operator()(livox_status status,uint32_t handle, void *data) {
    if (func_) {
      if (data == NULL) {
        func_(status, handle, 0);
      } else {
        func_(status, handle, static_cast<uint8_t>(reinterpret_cast<uintptr_t>(data)));
      }
    }
  }

 private:
  Fn func_;
};

template <class ResponseType>
std::shared_ptr<CommandCallback> MakeCommandCallback(const typename BoostFunctionCallback<ResponseType>::Fn &func) {
  std::shared_ptr<CommandCallback> cb(new BoostFunctionCallback<ResponseType>(func));
  return cb;
}

} // namespace lidar
}  // namespace livox
#endif  // LIVOX_COMMAND_CALLBACK_H
