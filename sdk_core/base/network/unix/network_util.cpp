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
#ifndef WIN32
#include "base/network/network_util.h"
#include <errno.h>
#include <ifaddrs.h>
#include <memory>
#include <string>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <netdb.h>
#ifdef __APPLE__
#include <net/if.h>
#endif

namespace livox {
namespace lidar {
namespace util {

#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
namespace {
bool BindToInterface(int sock, const char* name, const std::string& netif) {
#ifdef __APPLE__
  errno = 0;
  const unsigned int index = if_nametoindex(name);
  if (index == 0) {
    printf("resolve interface for %s failed: %s\n", netif.c_str(),
           strerror(errno ? errno : ENXIO));
    return false;
  }
  if (setsockopt(sock, IPPROTO_IP, IP_BOUND_IF, &index, sizeof(index)) != 0) {
    printf("IP_BOUND_IF for %s failed: %s\n", netif.c_str(), strerror(errno));
    return false;
  }
#else
  if (setsockopt(sock, SOL_SOCKET, SO_BINDTODEVICE, name, strlen(name) + 1) != 0) {
    printf("SO_BINDTODEVICE for %s (%s) failed: %s\n",
           netif.c_str(), name, strerror(errno));
    return false;
  }
#endif
  return true;
}

bool BindToLocalInterface(int sock, const std::string& netif) {
  // Wildcard and limited-broadcast receivers are shared across interfaces.
  if (netif.empty() || netif == "255.255.255.255") {
    return true;
  }
  const in_addr_t local_ip = inet_addr(netif.c_str());
  if (local_ip == htonl(INADDR_ANY)) {
    return true;
  }
  if (local_ip == INADDR_NONE) {
    printf("resolve interface for %s failed: invalid IPv4 address\n", netif.c_str());
    return false;
  }

  struct ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0) {
    printf("getifaddrs for %s failed: %s\n", netif.c_str(), strerror(errno));
    return false;
  }
  const std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> list(interfaces, freeifaddrs);
  for (const struct ifaddrs* entry = interfaces; entry; entry = entry->ifa_next) {
    if (!entry->ifa_addr || !entry->ifa_name || entry->ifa_addr->sa_family != AF_INET) {
      continue;
    }
    const auto* address = reinterpret_cast<const struct sockaddr_in*>(entry->ifa_addr);
    if (address->sin_addr.s_addr == local_ip) {
      // Binding an IPv4 address alone still leaves interface selection to routing.
      return BindToInterface(sock, entry->ifa_name, netif);
    }
  }
  printf("resolve interface for %s failed: %s\n", netif.c_str(), strerror(EADDRNOTAVAIL));
  return false;
}
}  // namespace
#endif

socket_t CreateSocket(uint16_t port, bool nonblock, bool reuse_port, bool is_broadcast, const std::string netif, const std::string multicast_ip) {
  int status = -1;
  int on = 1;
  int sock = -1;
  int recv_buff_size = 1024 * 1024 * 200;
  struct sockaddr_in servaddr;

  sock = socket(AF_INET, SOCK_DGRAM, 0);
  if (sock < 0) {
    printf("create failed\n");
    return -1;
  }

  if (nonblock) {
    status = ioctl(sock, FIONBIO, (char*)&on);
    if (status != 0) {
      printf("noblock failed\n");
      close(sock);
      return -1;
    }
  }

  if (reuse_port) {
    status = setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                        (char *) &on, sizeof (on));
    if (status != 0) {
      printf("reuse port failed\n");
      close(sock);
      return -1;
   }
#ifdef __APPLE__
    status = setsockopt(sock, SOL_SOCKET, SO_REUSEPORT,
                        (char *) &on, sizeof (on));
    if (status != 0) {
      printf("reuse port failed\n");
      close(sock);
      return -1;
   }
#endif
  }
  status = setsockopt(sock, SOL_SOCKET, SO_RCVBUF,
	  (char *)&recv_buff_size, sizeof(recv_buff_size));
  if (status != 0) {
	  close(sock);
	  return -1;
  }

#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
  if (!BindToLocalInterface(sock, netif)) {
    close(sock);
    return -1;
  }
#endif

  memset(&servaddr, 0, sizeof(servaddr));

  // Filling server information
  servaddr.sin_family    = AF_INET; // IPv4
  if (netif.empty()) {
    servaddr.sin_addr.s_addr = INADDR_ANY;
  } else {
    if(!multicast_ip.empty()){
      servaddr.sin_addr.s_addr = inet_addr(multicast_ip.c_str());
    } else {
#ifdef __APPLE__
      if (netif == "255.255.255.255") {
        servaddr.sin_addr.s_addr = INADDR_ANY;
      } else
#endif
      {
      servaddr.sin_addr.s_addr = inet_addr(netif.c_str());
      }
    }
  }
  servaddr.sin_port = htons(port);

  status = bind(sock, (const struct sockaddr *)&servaddr, sizeof(servaddr));
  if (status != 0) {
    printf("bind failed %s:%u: %s\n",
           netif.empty() ? "0.0.0.0" : netif.c_str(),
           port,
           strerror(errno));
    close(sock);
    return -1;
  }

  if (is_broadcast) {
    status = setsockopt(sock, SOL_SOCKET, SO_BROADCAST,
                        (char *)&on, sizeof(on));
    if (status != 0) {
      close(sock);
      printf("broad cast failed\n");
      return -1;
    }
  }

  if (!multicast_ip.empty()) {
    struct ip_mreq mreq;
    bzero(&mreq, sizeof(struct ip_mreq));
    mreq.imr_interface.s_addr = netif.empty() ? htonl(INADDR_ANY) : inet_addr(netif.c_str());
    mreq.imr_multiaddr.s_addr = inet_addr(multicast_ip.c_str());
    if (setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(struct ip_mreq)) == -1) {
      printf("setsockopt failed\n");
      close(sock);
      return -1;
    }
  }
  return sock;
}


// socket_t CreateSocket(uint16_t port, bool nonblock, bool reuse_port, bool is_broadcast) {
//   int status = -1;
//   int on = -1;
//   int sock = -1;
//   struct sockaddr_in servaddr;

//   sock = socket(AF_INET, SOCK_DGRAM, 0);
//   if (sock < 0) {
//     return -1;
//   }

//   if (nonblock) {
//     status = ioctl(sock, FIONBIO, (char*)&on);
//     if (status != 0) {
//       close(sock);
//       return -1;
//     }
//   }

//   if (reuse_port) {
//     status = setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
//                         (char *) &on, sizeof (on));
//     if (status != 0) {
//       close(sock);
//       return -1;
//     }
//   }

//   if (is_broadcast) {
//     status = setsockopt(sock, SOL_SOCKET, SO_BROADCAST,
//                         (char *)&on, sizeof(on));
//     if (status != 0) {
//       close(sock);
//       return -1;
//     }
//   }

//   memset(&servaddr, 0, sizeof(servaddr));

//   // Filling server information
//   servaddr.sin_family    = AF_INET; // IPv4
//   servaddr.sin_addr.s_addr = INADDR_ANY;
//   servaddr.sin_port = htons(port);

//   status = bind(sock, (const struct sockaddr *)&servaddr, sizeof(servaddr));
//   if (status != 0) {
//     close(sock);
//     return -1;
//   }

//   return sock;
// }

void CloseSock(int sock) {
  if (sock >= 0) {
    close(sock);
  }
}

bool FindLocalIp(const struct sockaddr_in &client_addr, uint32_t &local_ip) {
  struct ifaddrs *if_addrs = NULL, *addrs = NULL;
  if (getifaddrs(&if_addrs) == -1) {
    return false;
  }
  addrs = if_addrs;
  bool found = false;
  while (if_addrs != NULL) {
    if ((if_addrs->ifa_addr != NULL) && (if_addrs->ifa_addr->sa_family == AF_INET))  // check it is IP4
    {
      // is a connected IP4 Address
      struct sockaddr_in *ifu_localaddr = (struct sockaddr_in *)if_addrs->ifa_addr;
      struct sockaddr_in *ifu_netmask = (struct sockaddr_in *)if_addrs->ifa_netmask;
      if (ifu_localaddr->sin_addr.s_addr != htonl(INADDR_ANY)) {
        if ((ifu_localaddr->sin_addr.s_addr & ifu_netmask->sin_addr.s_addr) ==
            (client_addr.sin_addr.s_addr & ifu_netmask->sin_addr.s_addr)) {
          local_ip = ifu_localaddr->sin_addr.s_addr;
          found = true;
          break;
        }
      }
    }
    if_addrs = if_addrs->ifa_next;
  }

  if (addrs) {
    freeifaddrs(addrs);
  }
  return found;
}

size_t RecvFrom(socket_t &sock, void *buff,  size_t buf_size, int flag, struct sockaddr *addr, int *addrlen) {
  return recvfrom(sock, buff, buf_size, 0, addr, (socklen_t *)addrlen);
}

}  // namespace util
} // namespace lidar
}  // namespace livox

#endif  // WIN32
