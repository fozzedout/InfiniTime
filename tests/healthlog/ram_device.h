#pragma once

#include <cstdint>
#include <cstddef>
#include <vector>
#include <littlefs/lfs.h>

// RAM block device with flat NOR semantics: program can only clear bits, erase sets 0xFF.
class RamDevice {
public:
  static constexpr size_t blockSize = 4096;
  static constexpr size_t blockCount = 844;
  static constexpr size_t totalSize = blockSize * blockCount;

  RamDevice();

  std::vector<uint8_t> data;
  std::vector<uint32_t> progsPerBlock;
  std::vector<uint32_t> erasesPerBlock;
  uint64_t totalProgs = 0;
  uint64_t totalErases = 0;
  int abortAfterProgs = -1;
  bool aborted = false;

  void Reset();
  void ResetStats();
  void Restore(const std::vector<uint8_t>& snapshot);
  std::vector<uint8_t> Snapshot() const;

  int Read(lfs_block_t block, lfs_off_t off, void* buffer, lfs_size_t size);
  int Prog(lfs_block_t block, lfs_off_t off, const void* buffer, lfs_size_t size);
  int Erase(lfs_block_t block);
};

extern RamDevice ramDevice;
