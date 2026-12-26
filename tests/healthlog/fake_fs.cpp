#include "components/fs/FS.h"

#include <cassert>

#include "ram_device.h"

using namespace Pinetime::Controllers;

FS::FS() {
  config.context = this;
  config.read = SectorRead;
  config.prog = SectorProg;
  config.erase = SectorErase;
  config.sync = SectorSync;
  config.read_size = 16;
  config.prog_size = 8;
  config.block_size = blockSize;
  config.block_count = blockCount;
  config.block_cycles = 1000;
  config.cache_size = 16;
  config.lookahead_size = 16;
  config.name_max = 50;
  config.attr_max = 50;
}

void FS::Init() {
  bool blank = true;
  for (size_t i = 0; i < blockSize && blank; ++i) {
    if (ramDevice.data[i] != 0xFF) {
      blank = false;
    }
  }
  if (blank) {
    assert(lfs_format(&lfs, &config) == LFS_ERR_OK);
  }
  int err = lfs_mount(&lfs, &config);
  if (err != LFS_ERR_OK) {
    lfs_format(&lfs, &config);
    err = lfs_mount(&lfs, &config);
    assert(err == LFS_ERR_OK);
  }
}

int FS::FileOpen(lfs_file_t* file_p, const char* fileName, const int flags) {
  return lfs_file_open(&lfs, file_p, fileName, flags);
}

int FS::FileClose(lfs_file_t* file_p) {
  return lfs_file_close(&lfs, file_p);
}

int FS::FileRead(lfs_file_t* file_p, uint8_t* buff, uint32_t size) {
  return static_cast<int>(lfs_file_read(&lfs, file_p, buff, size));
}

int FS::FileWrite(lfs_file_t* file_p, const uint8_t* buff, uint32_t size) {
  return static_cast<int>(lfs_file_write(&lfs, file_p, buff, size));
}

int FS::FileSeek(lfs_file_t* file_p, uint32_t pos) {
  return static_cast<int>(lfs_file_seek(&lfs, file_p, pos, LFS_SEEK_SET));
}

int FS::FileDelete(const char* fileName) {
  return lfs_remove(&lfs, fileName);
}

int FS::DirOpen(const char* path, lfs_dir_t* lfs_dir) {
  return lfs_dir_open(&lfs, lfs_dir, path);
}

int FS::DirClose(lfs_dir_t* lfs_dir) {
  return lfs_dir_close(&lfs, lfs_dir);
}

int FS::DirRead(lfs_dir_t* dir, lfs_info* info) {
  return lfs_dir_read(&lfs, dir, info);
}

int FS::DirRewind(lfs_dir_t* dir) {
  return lfs_dir_rewind(&lfs, dir);
}

int FS::DirCreate(const char* path) {
  return lfs_mkdir(&lfs, path);
}

lfs_ssize_t FS::GetFSSize() {
  return lfs_fs_size(&lfs);
}

int FS::Rename(const char* oldPath, const char* newPath) {
  return lfs_rename(&lfs, oldPath, newPath);
}

int FS::Stat(const char* path, lfs_info* info) {
  return lfs_stat(&lfs, path, info);
}

int FS::SectorSync(const struct lfs_config* /*c*/) {
  return 0;
}

int FS::SectorErase(const struct lfs_config* /*c*/, lfs_block_t block) {
  return ramDevice.Erase(block);
}

int FS::SectorProg(const struct lfs_config* /*c*/, lfs_block_t block, lfs_off_t off, const void* buffer, lfs_size_t size) {
  return ramDevice.Prog(block, off, buffer, size);
}

int FS::SectorRead(const struct lfs_config* /*c*/, lfs_block_t block, lfs_off_t off, void* buffer, lfs_size_t size) {
  return ramDevice.Read(block, off, buffer, size);
}
