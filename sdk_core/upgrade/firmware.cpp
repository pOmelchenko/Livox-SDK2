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

#include <string.h>

#include <new>

#include "firmware.h"

namespace livox {
namespace lidar {

Firmware::Firmware() : data_(nullptr), file_size_(0) {
  memset((void *)&header_, 0, sizeof(header_));
  memset((void *)&tail_, 0, sizeof(tail_));
}

Firmware::~Firmware() {
  Reset();
}

void Firmware::Close() {
  if (file_.is_open()) {
    file_.close();
  }
}

void Firmware::Reset() {
  Close();
  file_.clear();
  delete[] data_;
  data_ = nullptr;
  file_size_ = 0;
  memset((void *)&header_, 0, sizeof(header_));
  memset((void *)&tail_, 0, sizeof(tail_));
}

bool Firmware::Open(const char *firmware_path) {
  Reset();
  if (!firmware_path) {
    return false;
  }

  file_.open(firmware_path,
             std::ios::in | std::ifstream::binary | std::ios_base::ate);
  if (!file_.is_open()) {
    printf("Open %s firmware file fail!\n", firmware_path);
    Reset();
    return false;
  }

  const std::streamoff file_size = file_.tellg();
  if (file_size < 0) {
    printf("Read firmware file size fail!\n");
    Reset();
    return false;
  }
  file_size_ = static_cast<uint64_t>(file_size);
  file_.seekg(0, std::ios::beg);
  if (!file_ || file_size_ < MiniFileSize()) {
    printf("Firmware file size is too small!\n");
    Reset();
    return false;
  }

  if (!ReadAndCheckHeader()) {
    printf("Firmware file header is wrong!\n");
    Reset();
    return false;
  }

  //printf("Firmware file total size %lu\n", file_size_);
  return true;
}

uint64_t Firmware::MiniFileSize() {
  return sizeof(header_) + sizeof(tail_) + 1;
}

bool Firmware::ReadAndCheckHeader() {
  file_.seekg(0, std::ios::beg);
  file_.read((char *)(&header_), sizeof(header_));
  if (!file_ || file_.gcount() != static_cast<std::streamsize>(sizeof(header_))) {
    printf("Read firmware header fail!\n");
    return false;
  }
  printf("This firmware is used for device[%d].\n", header_.device_type);

  // FastCRC's legacy mcrf4xx name is the Livox seed-0 compatibility profile.
  uint16_t crc = crc16_.mcrf4xx(
      reinterpret_cast<const uint8_t *>(&header_),
      kLivoxFirmwareHeaderChecksumOffset);
  if (crc != header_.header_checksum) {
    printf("Header checksum[%4x %4x] error!\n", crc, header_.header_checksum);
    return false;
  }

  printf("Firmware raw data size : %d\n", header_.firmware_length);
  if (header_.firmware_length == 0 ||
      header_.firmware_length > kMaxFirmwarePayloadSize) {
    printf("Firmware data size is invalid!\n");
    return false;
  }

  const uint64_t package_overhead = sizeof(header_) + sizeof(tail_);
  if (file_size_ < package_overhead ||
      file_size_ - package_overhead != header_.firmware_length) {
    printf("Firmware file layout does not match header!\n");
    return false;
  }

  data_ = new (std::nothrow) uint8_t[header_.firmware_length];
  if (!data_) {
    printf("Allocate firmware data fail!\n");
    return false;
  }

  file_.read((char *)(data_), header_.firmware_length);
  if (!file_ ||
      file_.gcount() != static_cast<std::streamsize>(header_.firmware_length)) {
    printf("Read firmware data fail!\n");
    return false;
  }

  file_.read((char *)(&tail_), sizeof(tail_));
  if (!file_ || file_.gcount() != static_cast<std::streamsize>(sizeof(tail_))) {
    printf("Read firmware tail fail!\n");
    return false;
  }

  printf("All firmware data have be read successfully.\n");
  return true;
}

}
}
