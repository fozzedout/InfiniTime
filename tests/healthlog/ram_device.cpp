#include <algorithm>
#include "ram_device.h"

#include <cstring>
#include <littlefs/lfs.h>

RamDevice ramDevice;

RamDevice::RamDevice()
  : data(totalSize, 0xFF),
    progsPerBlock(blockCount, 0),
    erasesPerBlock(blockCount, 0) {
}

void RamDevice::Reset() {
  std::fill(data.begin(), data.end(), static_cast<uint8_t>(0xFF));
  ResetStats();
  abortAfterProgs = -1;
  aborted = false;
}

void RamDevice::ResetStats() {
  std::fill(progsPerBlock.begin(), progsPerBlock.end(), 0);
  std::fill(erasesPerBlock.begin(), erasesPerBlock.end(), 0);
  totalProgs = 0;
  totalErases = 0;
}

void RamDevice::Restore(const std::vector<uint8_t>& snapshot) {
  data = snapshot;
  ResetStats();
  abortAfterProgs = -1;
  aborted = false;
}

std::vector<uint8_t> RamDevice::Snapshot() const {
  return data;
}

int RamDevice::Read(lfs_block_t block, lfs_off_t off, void* buffer, lfs_size_t size) {
  if (block >= blockCount || off + size > blockSize) {
    return LFS_ERR_IO;
  }
  std::memcpy(buffer, data.data() + block * blockSize + off, size);
  return 0;
}

int RamDevice::Prog(lfs_block_t block, lfs_off_t off, const void* buffer, lfs_size_t size) {
  if (aborted) {
    return LFS_ERR_IO;
  }
  if (abortAfterProgs >= 0 && totalProgs >= static_cast<uint64_t>(abortAfterProgs)) {
    aborted = true;
    return LFS_ERR_IO;
  }
  if (block >= blockCount || off + size > blockSize) {
    return LFS_ERR_IO;
  }
  const auto* src = static_cast<const uint8_t*>(buffer);
  uint8_t* dst = data.data() + block * blockSize + off;
  for (lfs_size_t i = 0; i < size; ++i) {
    dst[i] = static_cast<uint8_t>(dst[i] & src[i]);
  }
  progsPerBlock[block]++;
  totalProgs++;
  return 0;
}

int RamDevice::Erase(lfs_block_t block) {
  if (aborted) {
    return LFS_ERR_IO;
  }
  if (block >= blockCount) {
    return LFS_ERR_IO;
  }
  std::memset(data.data() + block * blockSize, 0xFF, blockSize);
  erasesPerBlock[block]++;
  totalErases++;
  return 0;
}
