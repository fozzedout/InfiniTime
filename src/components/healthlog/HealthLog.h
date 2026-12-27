#pragma once

#ifdef INFINITIME_SON_BUILD

#include <array>
#include <atomic>
#include <cstdint>

#include "components/fs/FS.h"
#include "components/settings/Settings.h"

namespace Pinetime {
  namespace Controllers {
    // Heart rate + step backlog log (INFINITIME_SON_BUILD only).
    //
    // Time is passed in by the caller so the folding/on-flash logic is host testable.
    // Everything is SystemTask-only except the atomic handoff methods called from
    // HeartRateTask (OnForegroundReading / OnBackgroundMeasurementFinished) and NimBLE
    // (OnPhoneRequest / OnPhoneAck / OnPhoneGone).
    //
    // On-flash layout (format changes must use a new directory name):
    //   /hrlog/<8 hex digits>   up to 512 records of 8 bytes = one 4096-byte block
    //     { u32 epoch UTC, u8 bpm, u16 steps, u8 crc8(poly 0x07, init 0xFF) over bytes 0..6 }
    //     boot row: bytes 0..3 = u32 tag word:
    //       bit 31 = 1, bits 30..29 = 0, bit 28 = image validated,
    //       bits 27..24 = reset reason (Watchdog::ResetReason order),
    //       bits 23..0 = first 6 hex digits of the git commit hash;
    //       bytes 4..6 = u24 LE, low 24 bits of the boot's epoch UTC;
    //       byte 7 = crc8 over bytes 0..6.
    //     counter row: bytes 0..3 = u32 tag word:
    //       bit 31 = 1, bit 30 = 1, bit 29 = 0, bits 28..24 = pair index 0..2,
    //       bits 23..0 = u24 (saturated) value of counter 2*pair;
    //       bytes 4..6 = u24 LE (saturated) value of counter 2*pair+1;
    //       byte 7 = crc8 over bytes 0..6.
    //       pair 0 = (Accepted, NoPeak), pair 1 = (Ambiguous, NotEnoughData),
    //       pair 2 = (SensorReset, HoldExpired). 3 rows per changed snapshot, after pending rows.
    //   /hrlog/ack              { u32 token, u8 crc8 over token }
    //   File name = sequence number of the segment's first record.
    // Boot and counter rows extend the format compatibly (same directory name): older firmware
    // passes them through. A reader tests bit 31 of the leading u32 to tell them from samples,
    // then bit 30 to tell counter rows from boot rows (boot has bits 30..29 = 0).
    // A record is valid when its CRC matches and the leading u32 is neither 0 nor 0xFFFFFFFF.
    class HealthLog {
    public:
      struct Clock {
        uint32_t uptime;
        uint32_t utc;
        bool valid;
      };

      enum class HrCounter : uint8_t { Accepted, NoPeak, Ambiguous, NotEnoughData, SensorReset, HoldExpired };
      static constexpr uint8_t hrCounterCount = 6;

      static constexpr uint16_t intervalSeconds = Settings::healthLogIntervalSeconds;
      static constexpr uint16_t graceSeconds = 60;
      static constexpr uint16_t slotSeconds = 20;
      static constexpr uint16_t slotCount = (intervalSeconds + graceSeconds) / slotSeconds + 1;
      static constexpr uint16_t backgroundCloseSeconds = 60;
      static constexpr uint16_t clockSettleSeconds = 30;
      static constexpr uint16_t recordsPerSegment = 512;
      static constexpr uint16_t recordBytes = 8;
      static constexpr uint16_t maxSegments =
        (Settings::healthLogMinRecords + recordsPerSegment - 1) / recordsPerSegment + 1;
      static constexpr uint16_t pendingCapacity = 8;
      static constexpr uint16_t pageHeaderBytes = 8;
      static constexpr uint16_t pageRecordBytes = 7;
      static constexpr uint16_t maxPageRecords = 35;
      static constexpr uint16_t pageBufferBytes = pageHeaderBytes + maxPageRecords * pageRecordBytes;
      static constexpr uint16_t minMaxPayload = pageHeaderBytes + pageRecordBytes;
      static constexpr uint32_t retrySeconds = 60;
      static constexpr uint32_t pageStaleSeconds = 60;

      static constexpr bool ClockStorable(int64_t utc, uint32_t uptime) {
        // Sample rows need bit 31 clear (it marks a boot row, and the phone stores a signed 32-bit time);
        // utc > uptime keeps every back-dated row above zero.
        return utc > static_cast<int64_t>(uptime) && utc <= 0x7FFFFFFF;
      }

      void OnForegroundReading(uint8_t bpm);
      void OnBackgroundMeasurementFinished(uint8_t bpm);
      void CountForeground(HrCounter counter);
      void OnPhoneRequest();
      void OnPhoneAck(uint32_t token);
      void OnPhoneGone();

      void Load(FS& fs);
      void RecordBoot(uint32_t uptime, uint8_t resetReason, bool validated, const char* commitHash);
      void Tick(const Clock& clock, uint32_t totalSteps, bool backgroundIsTick);
      bool WorkDue(const Clock& clock, bool screenOff) const;
      void Work(FS& fs, const Clock& clock, uint16_t maxPayload);
      const uint8_t* Page() const {
        return pageBuffer.data();
      }
      uint16_t PageSize() const {
        return pageSize;
      }
      void CloseAndFlush(FS& fs, const Clock& clock, uint32_t totalSteps);

    private:
      struct Segment {
        uint32_t base = 0;
        uint16_t count = 0;
      };

      struct Pending {
        uint32_t uptime = 0;
        uint16_t steps = 0;
        uint8_t bpm = 0;
        bool boot = false;
      };

      std::atomic<uint8_t> foregroundBpm {0};
      std::atomic<uint16_t> backgroundResult {0};
      std::atomic<uint32_t> ackToken {0};
      std::atomic<bool> ackReceived {false};
      std::atomic<bool> requestReceived {false};
      std::atomic<bool> phoneGone {false};
      std::array<std::atomic<uint32_t>, hrCounterCount> hrCounters {};
      std::array<uint32_t, hrCounterCount> hrSnapshot {};

      std::array<uint8_t, slotCount> slotBpm {};
      std::array<uint8_t, slotCount> sortedSlots {};
      std::array<Pending, pendingCapacity> pending {};
      uint32_t bootTag = 0;
      uint8_t pendingCount = 0;
      bool tickStarted = false;
      uint32_t intervalStart = 0;
      uint32_t loggedSteps = 0;

      bool clockWasValid = false;
      bool clockHeldValid = false;
      uint32_t clockValidSince = 0;

      std::array<Segment, maxSegments> segments {};
      uint8_t segmentCount = 0;
      uint32_t nextSeq = 0;
      uint32_t acked = 0;

      bool streaming = false;
      uint32_t sentEnd = 0;
      uint32_t sentAt = 0;
      uint32_t retryAt = 0;

      std::array<uint8_t, pageBufferBytes> pageBuffer {};
      uint16_t pageSize = 0;
      std::array<uint8_t, (pendingCapacity + 3) * recordBytes> writeBuffer {};
      std::array<uint8_t, recordBytes> readBuffer {};
      char pathBuffer[24] = {};
      char deletePath[24] = {};

      // File handles/dir state live here (never on SystemTask's small stack).
      lfs_file_t file {};
      lfs_dir_t dir {};
      lfs_info info {};

      void ResetState();
      void ClearSlots();
      bool AnySlot() const;
      uint8_t MedianSlots();
      void CloseInterval(uint32_t uptime, uint8_t bpm, uint32_t totalSteps);
      void InsertSegment(uint32_t base, uint16_t count);
      void DeleteUnwantedSegments(FS& fs);
      bool EnsureDirectory(FS& fs);
      bool DeleteOldestSegment(FS& fs);
      bool WriteAck(FS& fs, uint32_t token);
      void DeleteWhollyAckedSegments(FS& fs);
      bool Flush(FS& fs, const Clock& clock);
      bool CountersDiffer() const;
      bool HasRemainingRecords() const;
      void BuildPage(FS& fs, uint32_t uptime, uint16_t maxPayload);
    };
  }
}

#endif
