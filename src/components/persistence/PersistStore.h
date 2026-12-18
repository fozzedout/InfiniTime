#pragma once

// Generic flash-backed persisted-variable store (INFINITIME_SON_BUILD only).
//
// File /persist.dat holds a little-endian header
//   { uint32 magic = 0x54535250 ('PRST'), uint16 formatVersion = 1,
//     uint16 recordCount, uint32 generation }
// followed by recordCount records { uint16 id, uint16 length, payload[length] },
// followed by a CRC32 (reflected 0xEDB88320) over the header and all records.
// Writes go to /persist.tmp and are moved over /persist.dat with an atomic lfs_rename,
// so a power loss leaves either the old file or the complete new one. Unknown record ids
// are kept intact. A malformed/wrong-magic/wrong-CRC file is ignored silently.
//
// Storage is fixed-size and static (no heap, no dynamic allocation). There is no locking:
// this class is single-task and must only be used from SystemTask.
//
// CommitIfDue() rate-limits writes to one attempt per MinCommitIntervalSeconds using the
// monotonic FreeRTOS tick count (passed in by the caller), never the wall clock, so BLE
// time synchronization or other clock jumps cannot trigger extra flash writes. The interval
// is measured from boot and from the previous write attempt, successful or not, so the first
// write happens no sooner than 60 s after boot and a failing flash is not retried faster than
// the limit either. No other code path writes the file.

#ifdef INFINITIME_SON_BUILD

#include <cstdint>
#include <FreeRTOS.h>

namespace Pinetime {
  namespace Controllers {
    class FS;

    class PersistStore {
    public:
      enum RecordId : uint16_t { DayKey = 1, Steps = 2, TripSteps = 3, ActiveMinutes = 4 };

      static constexpr uint32_t MinCommitIntervalSeconds = 60;

      // Loads and validates /persist.dat. Returns false (empty store) on any failure.
      bool Load(FS& fs);

      // Sets/removes records in RAM and marks the store dirty only if the bytes changed.
      void Set(uint16_t id, const void* data, uint16_t len);
      void SetU32(uint16_t id, uint32_t value);
      bool Get(uint16_t id, void* out, uint16_t len) const;
      bool GetU32(uint16_t id, uint32_t& out) const;
      void Remove(uint16_t id);
      void Clear();

      bool IsDirty() const {
        return dirty;
      }

      // Writes the whole store atomically and clears dirty on success.
      bool Commit(FS& fs);

      // True when the store is dirty and the per-boot rate limit allows a write attempt now.
      bool CommitDue(TickType_t now) const;

      // Attempts Commit() if CommitDue(now); records the attempt tick before writing.
      bool CommitIfDue(FS& fs, TickType_t now);

    private:
      // Total record area (each record has a 4-byte id/length header plus its payload).
      static constexpr uint16_t maxRecordsBytes = 128;

      uint8_t records[maxRecordsBytes] = {};
      uint16_t recordsSize = 0;
      uint16_t recordCount = 0;
      uint32_t generation = 0;
      bool dirty = false;
      TickType_t lastCommitTick = 0;

      bool Find(uint16_t id, uint16_t& offset, uint16_t& length) const;
      void ResetData();
    };
  }
}

#endif
