#pragma once
#include <functional>
#include <map>
#include <string>
#include "device_manager.h"
namespace channel_test {
struct Socket {
  uint16_t port;
  std::string host;
  std::string group;
  const livox::lidar::IOLoop* loop;
  unsigned removed;
  unsigned closed;
};
extern std::map<int, Socket> sockets;
extern bool fail_multicast;
extern std::string fail_bind_host;
extern std::function<void()> on_delegate;
extern unsigned registered_devices;
}
