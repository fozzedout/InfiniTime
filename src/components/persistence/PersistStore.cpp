#ifdef INFINITIME_SON_BUILD

#include "components/persistence/PersistStore.h"

#include <cstring>

#include "components/fs/FS.h"

namespace Pinetime {
  namespace Controllers {
    namespace {
      constexpr const char* dataPath = "/persist.dat";
      constexpr const char* tempPath = "/persist.tmp";

      constexpr uint32_t magic = 0x54535250u; // 'PRST'
      constexpr uint16_t formatVersion = 1;
      constexpr uint16_t headerSize = 12;
      constexpr uint16_t recordHeaderSize = 4;
      constexpr uint16_t crcSize = 4;

      uint16_t ReadU16(const uint8_t* p) {
        return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
      }

      uint32_t ReadU32(const uint8_t* p) {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
      }

      void WriteU16(uint8_t* p, uint16_t v) {
        p[0] = static_cast<uint8_t>(v);
        p[1] = static_cast<uint8_t>(v >> 8);
      }

      void WriteU32(uint8_t* p, uint32_t v) {
        p[0] = static_cast<uint8_t>(v);
        p[1] = static_cast<uint8_t>(v >> 8);
        p[2] = static_cast<uint8_t>(v >> 16);
        p[3] = static_cast<uint8_t>(v >> 24);
      }

      uint32_t Crc32Update(uint32_t crc, const uint8_t* data, uint16_t len) {
        for (uint16_t i = 0; i < len; ++i) {
          crc ^= data[i];
          for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
          }
        }
        return crc;
      }
    }

    void PersistStore::ResetData() {
      recordsSize = 0;
      recordCount = 0;
      generation = 0;
      dirty = false;
    }

    bool PersistStore::Find(uint16_t id, uint16_t& offset, uint16_t& length) const {
      uint16_t pos = 0;
      while (static_cast<uint32_t>(pos) + recordHeaderSize <= recordsSize) {
        const uint16_t recordId = ReadU16(records + pos);
        const uint16_t recordLen = ReadU16(records + pos + 2);
        if (static_cast<uint32_t>(pos) + recordHeaderSize + recordLen > recordsSize) {
          return false;
        }
        if (recordId == id) {
          offset = pos;
          length = recordLen;
          return true;
        }
        pos = static_cast<uint16_t>(pos + recordHeaderSize + recordLen);
      }
      return false;
    }

    bool PersistStore::Load(FS& fs) {
      ResetData();

      lfs_info info {};
      if (fs.Stat(dataPath, &info) != LFS_ERR_OK || info.type != LFS_TYPE_REG) {
        return false;
      }
      if (info.size < static_cast<uint32_t>(headerSize) + crcSize ||
          info.size > static_cast<uint32_t>(headerSize) + maxRecordsBytes + crcSize) {
        return false;
      }

      lfs_file_t file {};
      if (fs.FileOpen(&file, dataPath, LFS_O_RDONLY) != LFS_ERR_OK) {
        return false;
      }

      uint8_t header[headerSize];
      bool ok = fs.FileRead(&file, header, headerSize) == headerSize;
      if (ok) {
        ok = ReadU32(header) == magic && ReadU16(header + 4) == formatVersion;
      }

      uint16_t count = 0;
      if (ok) {
        count = ReadU16(header + 6);
        const uint32_t recordBytes = info.size - headerSize - crcSize;
        if (static_cast<uint32_t>(count) * recordHeaderSize > recordBytes) {
          ok = false;
        }
      }

      for (uint16_t i = 0; ok && i < count; ++i) {
        uint8_t recordHeader[recordHeaderSize];
        ok = fs.FileRead(&file, recordHeader, recordHeaderSize) == recordHeaderSize;
        if (!ok) {
          break;
        }
        const uint16_t id = ReadU16(recordHeader);
        const uint16_t length = ReadU16(recordHeader + 2);
        if (static_cast<uint32_t>(recordsSize) + recordHeaderSize + length > maxRecordsBytes) {
          ok = false;
          break;
        }
        WriteU16(records + recordsSize, id);
        WriteU16(records + recordsSize + 2, length);
        recordsSize = static_cast<uint16_t>(recordsSize + recordHeaderSize);
        if (length > 0) {
          ok = fs.FileRead(&file, records + recordsSize, length) == length;
          if (!ok) {
            break;
          }
          recordsSize = static_cast<uint16_t>(recordsSize + length);
        }
        recordCount++;
      }

      uint8_t crcBytes[crcSize];
      if (ok) {
        ok = fs.FileRead(&file, crcBytes, crcSize) == crcSize;
      }
      if (ok && static_cast<uint32_t>(headerSize) + recordsSize + crcSize != info.size) {
        ok = false;
      }
      if (ok) {
        uint32_t crc = Crc32Update(0xFFFFFFFFu, header, headerSize);
        crc = Crc32Update(crc, records, recordsSize);
        crc ^= 0xFFFFFFFFu;
        ok = crc == ReadU32(crcBytes);
      }

      fs.FileClose(&file);
      if (!ok) {
        ResetData();
        return false;
      }
      generation = ReadU32(header + 8);
      return true;
    }

    void PersistStore::Set(uint16_t id, const void* data, uint16_t len) {
      if (data == nullptr && len != 0) {
        return;
      }

      uint16_t offset = 0;
      uint16_t oldLength = 0;
      if (Find(id, offset, oldLength)) {
        if (oldLength == len) {
          if (len == 0 || std::memcmp(records + offset + recordHeaderSize, data, len) == 0) {
            return;
          }
          std::memcpy(records + offset + recordHeaderSize, data, len);
          dirty = true;
          return;
        }

        const uint16_t oldTotal = static_cast<uint16_t>(recordHeaderSize + oldLength);
        const uint16_t newTotal = static_cast<uint16_t>(recordHeaderSize + len);
        const uint32_t newSize = static_cast<uint32_t>(recordsSize) - oldTotal + newTotal;
        if (newSize > maxRecordsBytes) {
          return;
        }
        const uint16_t tailOffset = static_cast<uint16_t>(offset + oldTotal);
        const uint16_t tailLength = static_cast<uint16_t>(recordsSize - tailOffset);
        if (tailLength > 0) {
          std::memmove(records + offset + newTotal, records + tailOffset, tailLength);
        }
        recordsSize = static_cast<uint16_t>(newSize);
        WriteU16(records + offset, id);
        WriteU16(records + offset + 2, len);
        if (len > 0) {
          std::memcpy(records + offset + recordHeaderSize, data, len);
        }
        dirty = true;
        return;
      }

      if (static_cast<uint32_t>(recordsSize) + recordHeaderSize + len > maxRecordsBytes) {
        return;
      }
      WriteU16(records + recordsSize, id);
      WriteU16(records + recordsSize + 2, len);
      recordsSize = static_cast<uint16_t>(recordsSize + recordHeaderSize);
      if (len > 0) {
        std::memcpy(records + recordsSize, data, len);
        recordsSize = static_cast<uint16_t>(recordsSize + len);
      }
      recordCount++;
      dirty = true;
    }

    void PersistStore::SetU32(uint16_t id, uint32_t value) {
      uint8_t bytes[4];
      WriteU32(bytes, value);
      Set(id, bytes, sizeof(bytes));
    }

    bool PersistStore::Get(uint16_t id, void* out, uint16_t len) const {
      if (out == nullptr && len != 0) {
        return false;
      }
      uint16_t offset = 0;
      uint16_t recordLength = 0;
      if (!Find(id, offset, recordLength) || recordLength != len) {
        return false;
      }
      if (len > 0) {
        std::memcpy(out, records + offset + recordHeaderSize, len);
      }
      return true;
    }

    bool PersistStore::GetU32(uint16_t id, uint32_t& out) const {
      uint8_t bytes[4];
      if (!Get(id, bytes, sizeof(bytes))) {
        return false;
      }
      out = ReadU32(bytes);
      return true;
    }

    void PersistStore::Remove(uint16_t id) {
      uint16_t offset = 0;
      uint16_t length = 0;
      if (!Find(id, offset, length)) {
        return;
      }
      const uint16_t total = static_cast<uint16_t>(recordHeaderSize + length);
      const uint16_t tailOffset = static_cast<uint16_t>(offset + total);
      const uint16_t tailLength = static_cast<uint16_t>(recordsSize - tailOffset);
      if (tailLength > 0) {
        std::memmove(records + offset, records + tailOffset, tailLength);
      }
      recordsSize = static_cast<uint16_t>(recordsSize - total);
      recordCount--;
      dirty = true;
    }

    void PersistStore::Clear() {
      if (recordCount == 0 && recordsSize == 0) {
        return;
      }
      recordsSize = 0;
      recordCount = 0;
      dirty = true;
    }

    bool PersistStore::Commit(FS& fs) {
      if (!dirty) {
        return true;
      }

      uint8_t header[headerSize];
      WriteU32(header, magic);
      WriteU16(header + 4, formatVersion);
      WriteU16(header + 6, recordCount);
      const uint32_t nextGeneration = generation + 1u;
      WriteU32(header + 8, nextGeneration);

      uint32_t crc = Crc32Update(0xFFFFFFFFu, header, headerSize);
      crc = Crc32Update(crc, records, recordsSize);
      crc ^= 0xFFFFFFFFu;
      uint8_t crcBytes[crcSize];
      WriteU32(crcBytes, crc);

      lfs_file_t file {};
      if (fs.FileOpen(&file, tempPath, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC) != LFS_ERR_OK) {
        return false;
      }
      bool ok = fs.FileWrite(&file, header, headerSize) == headerSize;
      if (ok && recordsSize > 0) {
        ok = fs.FileWrite(&file, records, recordsSize) == recordsSize;
      }
      if (ok) {
        ok = fs.FileWrite(&file, crcBytes, crcSize) == crcSize;
      }
      if (fs.FileClose(&file) != LFS_ERR_OK) {
        ok = false;
      }
      if (!ok) {
        fs.FileDelete(tempPath);
        return false;
      }
      if (fs.Rename(tempPath, dataPath) != LFS_ERR_OK) {
        fs.FileDelete(tempPath);
        return false;
      }

      generation = nextGeneration;
      dirty = false;
      return true;
    }

    bool PersistStore::CommitDue(TickType_t now) const {
      static constexpr TickType_t intervalTicks = static_cast<TickType_t>(configTICK_RATE_HZ) * MinCommitIntervalSeconds;
      return dirty && static_cast<TickType_t>(now - lastCommitTick) >= intervalTicks;
    }

    bool PersistStore::CommitIfDue(FS& fs, TickType_t now) {
      if (!CommitDue(now)) {
        return false;
      }
      lastCommitTick = now;
      return Commit(fs);
    }
  }
}

#endif
