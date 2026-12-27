#ifdef INFINITIME_SON_BUILD

#include "components/healthlog/HealthLog.h"

#include <algorithm>
#include <cstring>

namespace {
  constexpr const char* dirPath = "/hrlog";
  constexpr const char* ackPath = "/hrlog/ack";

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

  uint8_t Crc8(const uint8_t* data, uint16_t len) {
    uint8_t crc = 0xFF;
    for (uint16_t i = 0; i < len; ++i) {
      crc ^= data[i];
      for (uint8_t bit = 0; bit < 8; ++bit) {
        if ((crc & 0x80u) != 0) {
          crc = static_cast<uint8_t>((crc << 1) ^ 0x07u);
        } else {
          crc = static_cast<uint8_t>(crc << 1);
        }
      }
    }
    return crc;
  }

  char HexDigit(uint8_t nibble) {
    return nibble < 10 ? static_cast<char>('0' + nibble) : static_cast<char>('a' + nibble - 10);
  }

  void FormatSegmentPath(char* out, uint32_t seq) {
    constexpr uint16_t dirLength = 6; // strlen("/hrlog")
    std::memcpy(out, dirPath, dirLength);
    out[dirLength] = '/';
    for (uint8_t i = 0; i < 8; ++i) {
      const uint8_t shift = static_cast<uint8_t>((7 - i) * 4);
      out[dirLength + 1 + i] = HexDigit(static_cast<uint8_t>((seq >> shift) & 0x0Fu));
    }
    out[dirLength + 9] = '\0';
  }

  bool ParseSegmentName(const char* name, uint32_t& seq) {
    uint32_t value = 0;
    for (uint8_t i = 0; i < 8; ++i) {
      const char c = name[i];
      if (c == '\0') {
        return false;
      }
      uint8_t digit = 0;
      if (c >= '0' && c <= '9') {
        digit = static_cast<uint8_t>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        digit = static_cast<uint8_t>(c - 'a' + 10);
      } else {
        return false;
      }
      value = (value << 4) | digit;
    }
    if (name[8] != '\0') {
      return false;
    }
    seq = value;
    return true;
  }
}

namespace Pinetime {
  namespace Controllers {
    void HealthLog::OnForegroundReading(uint8_t bpm) {
      foregroundBpm.store(bpm, std::memory_order_relaxed);
    }

    void HealthLog::OnBackgroundMeasurementFinished(uint8_t bpm) {
      backgroundResult.store(static_cast<uint16_t>(0x100u | bpm), std::memory_order_relaxed);
    }

    void HealthLog::CountForeground(HrCounter counter) {
      auto& slot = hrCounters[static_cast<uint8_t>(counter)];
      uint32_t value = slot.load(std::memory_order_relaxed);
      while (value < 0xFFFFFFu) {
        const uint32_t next = value + 1u;
        if (slot.compare_exchange_weak(value, next, std::memory_order_relaxed, std::memory_order_relaxed)) {
          return;
        }
      }
    }

    void HealthLog::OnPhoneRequest() {
      requestReceived.store(true, std::memory_order_release);
    }

    void HealthLog::OnPhoneAck(uint32_t token) {
      ackToken.store(token, std::memory_order_relaxed);
      ackReceived.store(true, std::memory_order_release);
    }

    void HealthLog::OnPhoneGone() {
      requestReceived.store(false, std::memory_order_release);
      phoneGone.store(true, std::memory_order_release);
    }

    void HealthLog::ResetState() {
      foregroundBpm.store(0, std::memory_order_relaxed);
      backgroundResult.store(0, std::memory_order_relaxed);
      ackToken.store(0, std::memory_order_relaxed);
      ackReceived.store(false, std::memory_order_relaxed);
      requestReceived.store(false, std::memory_order_relaxed);
      phoneGone.store(false, std::memory_order_relaxed);
      for (uint8_t i = 0; i < hrCounterCount; ++i) {
        hrCounters[i].store(0, std::memory_order_relaxed);
        hrSnapshot[i] = 0;
      }
      ClearSlots();
      pendingCount = 0;
      bootTag = 0;
      tickStarted = false;
      intervalStart = 0;
      loggedSteps = 0;
      clockWasValid = false;
      clockHeldValid = false;
      clockValidSince = 0;
      segmentCount = 0;
      nextSeq = 0;
      acked = 0;
      streaming = false;
      sentEnd = 0;
      sentAt = 0;
      retryAt = 0;
      pageSize = 0;
      file = {};
      dir = {};
      info = {};
    }

    void HealthLog::ClearSlots() {
      slotBpm.fill(0);
    }

    bool HealthLog::AnySlot() const {
      for (uint8_t v : slotBpm) {
        if (v != 0) {
          return true;
        }
      }
      return false;
    }

    uint8_t HealthLog::MedianSlots() {
      uint8_t n = 0;
      for (uint8_t v : slotBpm) {
        if (v != 0) {
          sortedSlots[n] = v;
          ++n;
        }
      }
      if (n == 0) {
        return 0;
      }
      std::sort(sortedSlots.begin(), sortedSlots.begin() + n);
      if ((n & 1u) != 0) {
        return sortedSlots[n / 2];
      }
      return static_cast<uint8_t>((static_cast<uint16_t>(sortedSlots[n / 2 - 1]) + sortedSlots[n / 2]) / 2);
    }

    void HealthLog::RecordBoot(uint32_t uptime, uint8_t resetReason, bool validated, const char* commitHash) {
      uint32_t commit = 0;
      if (commitHash != nullptr) {
        bool reading = true;
        for (uint8_t i = 0; i < 6; ++i) {
          uint8_t digit = 0;
          if (reading) {
            const char c = commitHash[i];
            if (c == '\0') {
              reading = false;
            } else if (c >= '0' && c <= '9') {
              digit = static_cast<uint8_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
              digit = static_cast<uint8_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
              digit = static_cast<uint8_t>(c - 'A' + 10);
            } else {
              reading = false;
            }
          }
          commit = (commit << 4) | digit;
        }
      }
      bootTag = 0x80000000u | (validated ? (1u << 28) : 0u) | (static_cast<uint32_t>(resetReason & 0x0Fu) << 24) | commit;
      pending[0] = Pending {uptime, 0, 0, true};
      pendingCount = 1;
    }

    void HealthLog::CloseInterval(uint32_t uptime, uint8_t bpm, uint32_t totalSteps) {
      const uint32_t delta = totalSteps - loggedSteps;
      const uint16_t steps = delta > 65535u ? 65535u : static_cast<uint16_t>(delta);
      loggedSteps += steps;
      if (pendingCount == pendingCapacity) {
        // A boot row stays at pending[0] and takes no steps.
        const uint8_t first = pending[0].boot ? 1 : 0;
        const Pending dropped = pending[first];
        for (uint8_t i = first + 1; i < pendingCapacity; ++i) {
          pending[i - 1] = pending[i];
        }
        --pendingCount;
        const uint32_t merged = static_cast<uint32_t>(pending[first].steps) + dropped.steps;
        pending[first].steps = merged > 65535u ? 65535u : static_cast<uint16_t>(merged);
      }
      pending[pendingCount] = Pending {uptime, steps, bpm};
      ++pendingCount;
      ClearSlots();
      intervalStart = uptime;
    }

    void HealthLog::Tick(const Clock& clock, uint32_t totalSteps, bool backgroundIsTick) {
      if (phoneGone.exchange(false, std::memory_order_acq_rel)) {
        streaming = false;
        sentEnd = acked;
      }

      if (!clock.valid) {
        clockWasValid = false;
        clockHeldValid = false;
      } else {
        if (!clockWasValid) {
          clockWasValid = true;
          clockValidSince = clock.uptime;
        }
        clockHeldValid = (clock.uptime - clockValidSince) >= clockSettleSeconds;
      }

      if (!tickStarted) {
        tickStarted = true;
        intervalStart = clock.uptime;
      }

      uint32_t elapsed = clock.uptime - intervalStart;
      const uint8_t fg = foregroundBpm.exchange(0, std::memory_order_relaxed);
      if (fg != 0) {
        uint32_t index = elapsed / slotSeconds;
        if (index >= slotCount) {
          index = slotCount - 1;
        }
        slotBpm[index] = fg;
      }

      const uint16_t bg = backgroundResult.exchange(0, std::memory_order_relaxed);
      if (bg != 0) {
        const uint8_t bgBpm = static_cast<uint8_t>(bg & 0xFFu);
        // A successful result is the reading time: folding would stamp the next close
        // late and lock that phase for every following record.
        if (backgroundIsTick && (bgBpm != 0 || elapsed >= backgroundCloseSeconds)) {
          const uint8_t closeBpm = bgBpm != 0 ? bgBpm : MedianSlots();
          CloseInterval(clock.uptime, closeBpm, totalSteps);
          return;
        }
        if (bgBpm != 0) {
          uint32_t index = elapsed / slotSeconds;
          if (index >= slotCount) {
            index = slotCount - 1;
          }
          slotBpm[index] = bgBpm;
        }
      }

      elapsed = clock.uptime - intervalStart;
      if (elapsed >= intervalSeconds && AnySlot()) {
        CloseInterval(clock.uptime, MedianSlots(), totalSteps);
      } else if (elapsed >= static_cast<uint32_t>(intervalSeconds) + graceSeconds) {
        CloseInterval(clock.uptime, 0, totalSteps);
      }
    }

    bool HealthLog::WorkDue(const Clock& clock, bool screenOff) const {
      if (requestReceived.load(std::memory_order_acquire) || ackReceived.load(std::memory_order_acquire)) {
        return true;
      }
      if (pendingCount == 0) {
        return false;
      }
      if (!clock.valid || !clockHeldValid) {
        return false;
      }
      if (clock.uptime < retryAt) {
        return false;
      }
      if (screenOff) {
        return true;
      }
      return (clock.uptime - pending[0].uptime) >= intervalSeconds;
    }

    void HealthLog::InsertSegment(uint32_t base, uint16_t count) {
      for (uint8_t i = 0; i < segmentCount; ++i) {
        if (segments[i].base == base) {
          return;
        }
      }
      if (segmentCount == maxSegments) {
        if (base <= segments[0].base) {
          return;
        }
        for (uint8_t i = 0; i < maxSegments - 1; ++i) {
          segments[i] = segments[i + 1];
        }
        --segmentCount;
      }
      uint8_t pos = segmentCount;
      while (pos > 0 && segments[pos - 1].base > base) {
        segments[pos] = segments[pos - 1];
        --pos;
      }
      segments[pos] = Segment {base, count};
      ++segmentCount;
    }

    void HealthLog::DeleteUnwantedSegments(FS& fs) {
      for (;;) {
        bool found = false;
        if (fs.DirOpen(dirPath, &dir) < 0) {
          return;
        }
        while (fs.DirRead(&dir, &info) > 0) {
          if (info.type != LFS_TYPE_REG) {
            continue;
          }
          uint32_t base = 0;
          if (!ParseSegmentName(info.name, base)) {
            continue;
          }
          bool keep = false;
          for (uint8_t i = 0; i < segmentCount; ++i) {
            if (segments[i].base == base) {
              keep = true;
              break;
            }
          }
          if (keep) {
            continue;
          }
          FormatSegmentPath(deletePath, base);
          found = true;
          break;
        }
        fs.DirClose(&dir);
        if (!found) {
          return;
        }
        if (fs.FileDelete(deletePath) != 0) {
          return;
        }
      }
    }

    void HealthLog::Load(FS& fs) {
      ResetState();

      if (fs.DirOpen(dirPath, &dir) >= 0) {
        while (fs.DirRead(&dir, &info) > 0) {
          if (info.type != LFS_TYPE_REG) {
            continue;
          }
          uint32_t base = 0;
          if (!ParseSegmentName(info.name, base)) {
            continue;
          }
          uint16_t count = static_cast<uint16_t>(info.size / recordBytes);
          if (count > recordsPerSegment) {
            count = recordsPerSegment;
          }
          if (count == 0) {
            continue;
          }
          InsertSegment(base, count);
        }
        fs.DirClose(&dir);
      }

      // A later segment wins on overlap: clamp the earlier one to end where the later starts.
      for (uint8_t i = 1; i < segmentCount; ++i) {
        const uint32_t prevEnd = segments[i - 1].base + segments[i - 1].count;
        if (segments[i].base < prevEnd) {
          segments[i - 1].count = static_cast<uint16_t>(segments[i].base - segments[i - 1].base);
        }
      }
      uint8_t kept = 0;
      for (uint8_t i = 0; i < segmentCount; ++i) {
        if (segments[i].count != 0) {
          segments[kept] = segments[i];
          ++kept;
        }
      }
      segmentCount = kept;

      if (fs.Stat(ackPath, &info) >= 0 && info.type == LFS_TYPE_REG && info.size == 5) {
        if (fs.FileOpen(&file, ackPath, LFS_O_RDONLY) >= 0) {
          const int n = fs.FileRead(&file, readBuffer.data(), 5);
          fs.FileClose(&file);
          if (n == 5 && Crc8(readBuffer.data(), 4) == readBuffer[4]) {
            acked = ReadU32(readBuffer.data());
          }
        }
      }

      kept = 0;
      for (uint8_t i = 0; i < segmentCount; ++i) {
        if (segments[i].base + segments[i].count > acked) {
          segments[kept] = segments[i];
          ++kept;
        }
      }
      segmentCount = kept;

      const uint32_t lastEnd = segmentCount > 0 ? segments[segmentCount - 1].base + segments[segmentCount - 1].count : 0;
      nextSeq = lastEnd > acked ? lastEnd : acked;
      sentEnd = acked;
      DeleteUnwantedSegments(fs);
    }

    bool HealthLog::EnsureDirectory(FS& fs) {
      const int rc = fs.DirCreate(dirPath);
      return rc == 0 || rc == LFS_ERR_EXIST;
    }

    bool HealthLog::DeleteOldestSegment(FS& fs) {
      if (segmentCount == 0) {
        return true;
      }
      FormatSegmentPath(deletePath, segments[0].base);
      const int rc = fs.FileDelete(deletePath);
      if (rc == 0 || rc == LFS_ERR_NOENT) {
        for (uint8_t i = 1; i < segmentCount; ++i) {
          segments[i - 1] = segments[i];
        }
        --segmentCount;
        return true;
      }
      return false;
    }

    bool HealthLog::WriteAck(FS& fs, uint32_t token) {
      if (!EnsureDirectory(fs)) {
        return false;
      }
      WriteU32(writeBuffer.data(), token);
      writeBuffer[4] = Crc8(writeBuffer.data(), 4);
      if (fs.FileOpen(&file, ackPath, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC) < 0) {
        return false;
      }
      const int written = fs.FileWrite(&file, writeBuffer.data(), 5);
      const int closeRc = fs.FileClose(&file);
      return written == 5 && closeRc == 0;
    }

    void HealthLog::DeleteWhollyAckedSegments(FS& fs) {
      uint8_t kept = 0;
      for (uint8_t i = 0; i < segmentCount; ++i) {
        const Segment seg = segments[i];
        if (seg.base + seg.count <= acked) {
          FormatSegmentPath(deletePath, seg.base);
          const int rc = fs.FileDelete(deletePath);
          if (rc == 0 || rc == LFS_ERR_NOENT) {
            continue;
          }
        }
        segments[kept] = seg;
        ++kept;
      }
      segmentCount = kept;
    }

    bool HealthLog::CountersDiffer() const {
      for (uint8_t i = 0; i < hrCounterCount; ++i) {
        if (hrCounters[i].load(std::memory_order_relaxed) != hrSnapshot[i]) {
          return true;
        }
      }
      return false;
    }

    bool HealthLog::Flush(FS& fs, const Clock& clock) {
      std::array<uint32_t, hrCounterCount> snapshot {};
      for (uint8_t i = 0; i < hrCounterCount; ++i) {
        snapshot[i] = hrCounters[i].load(std::memory_order_relaxed);
      }
      bool countersChanged = false;
      for (uint8_t i = 0; i < hrCounterCount; ++i) {
        if (snapshot[i] != hrSnapshot[i]) {
          countersChanged = true;
          break;
        }
      }
      uint8_t counterRowsLeft = countersChanged ? 3 : 0;
      uint8_t counterRowsWritten = 0;
      if (pendingCount == 0 && counterRowsLeft == 0) {
        return true;
      }
      if (!clock.valid) {
        return false;
      }

      while (pendingCount > 0 || counterRowsLeft > 0) {
        bool newSegment = false;
        uint16_t freeRecords = 0;
        uint32_t base = 0;
        uint16_t offsetRecords = 0;

        if (segmentCount == 0) {
          newSegment = true;
          freeRecords = recordsPerSegment;
          base = nextSeq;
        } else {
          const Segment& last = segments[segmentCount - 1];
          const uint32_t end = last.base + last.count;
          if (last.count >= recordsPerSegment || end != nextSeq) {
            newSegment = true;
            freeRecords = recordsPerSegment;
            base = nextSeq;
          } else {
            newSegment = false;
            freeRecords = static_cast<uint16_t>(recordsPerSegment - last.count);
            base = last.base;
            offsetRecords = last.count;
          }
        }

        if (newSegment) {
          if (segmentCount == maxSegments) {
            if (!DeleteOldestSegment(fs)) {
              retryAt = clock.uptime + retrySeconds;
              return false;
            }
          }
          if (!EnsureDirectory(fs)) {
            retryAt = clock.uptime + retrySeconds;
            return false;
          }
        }

        const uint8_t pendingInBatch =
          pendingCount < freeRecords ? pendingCount : static_cast<uint8_t>(freeRecords);
        const uint16_t remainingFree = static_cast<uint16_t>(freeRecords - pendingInBatch);
        const uint8_t counterInBatch =
          counterRowsLeft < remainingFree ? counterRowsLeft : static_cast<uint8_t>(remainingFree);
        const uint8_t batch = static_cast<uint8_t>(pendingInBatch + counterInBatch);

        for (uint8_t i = 0; i < pendingInBatch; ++i) {
          const Pending& p = pending[i];
          const uint32_t epoch = clock.utc - (clock.uptime - p.uptime);
          uint8_t* rec = writeBuffer.data() + static_cast<uint16_t>(i) * recordBytes;
          if (p.boot) {
            WriteU32(rec, bootTag);
            rec[4] = static_cast<uint8_t>(epoch);
            rec[5] = static_cast<uint8_t>(epoch >> 8);
            rec[6] = static_cast<uint8_t>(epoch >> 16);
          } else {
            WriteU32(rec, epoch);
            rec[4] = p.bpm;
            WriteU16(rec + 5, p.steps);
          }
          rec[7] = Crc8(rec, 7);
        }
        for (uint8_t i = 0; i < counterInBatch; ++i) {
          const uint8_t pair = static_cast<uint8_t>(counterRowsWritten + i);
          const uint32_t first = snapshot[2 * pair] & 0xFFFFFFu;
          const uint32_t second = snapshot[2 * pair + 1] & 0xFFFFFFu;
          const uint32_t tag = 0xC0000000u | (static_cast<uint32_t>(pair) << 24) | first;
          uint8_t* rec =
            writeBuffer.data() + static_cast<uint16_t>(pendingInBatch + i) * recordBytes;
          WriteU32(rec, tag);
          rec[4] = static_cast<uint8_t>(second);
          rec[5] = static_cast<uint8_t>(second >> 8);
          rec[6] = static_cast<uint8_t>(second >> 16);
          rec[7] = Crc8(rec, 7);
        }

        FormatSegmentPath(pathBuffer, base);
        int failRc = fs.FileOpen(&file, pathBuffer, LFS_O_WRONLY | LFS_O_CREAT);
        if (failRc >= 0) {
          const uint32_t offset = static_cast<uint32_t>(offsetRecords) * recordBytes;
          const int seekRc = fs.FileSeek(&file, offset);
          if (seekRc < 0) {
            failRc = seekRc;
          } else {
            const int expected = static_cast<int>(static_cast<uint32_t>(batch) * recordBytes);
            const int written = fs.FileWrite(&file, writeBuffer.data(), static_cast<uint32_t>(expected));
            if (written != expected) {
              failRc = written < 0 ? written : LFS_ERR_IO;
            }
          }
          const int closeRc = fs.FileClose(&file);
          if (closeRc != 0 && failRc == 0) {
            failRc = closeRc;
          }
        }

        if (failRc != 0) {
          retryAt = clock.uptime + retrySeconds;
          if (failRc == LFS_ERR_NOSPC) {
            DeleteOldestSegment(fs);
          }
          return false;
        }

        if (newSegment) {
          segments[segmentCount] = Segment {base, static_cast<uint16_t>(batch)};
          ++segmentCount;
        } else {
          segments[segmentCount - 1].count = static_cast<uint16_t>(segments[segmentCount - 1].count + batch);
        }
        nextSeq += batch;
        for (uint8_t i = pendingInBatch; i < pendingCount; ++i) {
          pending[i - pendingInBatch] = pending[i];
        }
        pendingCount = static_cast<uint8_t>(pendingCount - pendingInBatch);
        counterRowsLeft = static_cast<uint8_t>(counterRowsLeft - counterInBatch);
        counterRowsWritten = static_cast<uint8_t>(counterRowsWritten + counterInBatch);
        if (counterRowsWritten == 3) {
          hrSnapshot = snapshot;
        }
      }
      return true;
    }

    bool HealthLog::HasRemainingRecords() const {
      for (uint8_t i = 0; i < segmentCount; ++i) {
        if (segments[i].base + segments[i].count > acked) {
          return true;
        }
      }
      return false;
    }

    void HealthLog::BuildPage(FS& fs, uint32_t uptime, uint16_t maxPayload) {
      pageSize = 0;
      if (maxPayload < minMaxPayload) {
        return;
      }
      uint16_t maxRecords = static_cast<uint16_t>((maxPayload - pageHeaderBytes) / pageRecordBytes);
      if (maxRecords > maxPageRecords) {
        maxRecords = maxPageRecords;
      }

      uint32_t start = acked;
      if (segmentCount > 0 && segments[0].base > start) {
        start = segments[0].base;
      }
      bool anySegment = false;
      for (uint8_t i = 0; i < segmentCount; ++i) {
        if (segments[i].base + segments[i].count > start) {
          anySegment = true;
          break;
        }
      }

      uint8_t count = 0;
      uint32_t token = start;
      bool coveredCorrupt = false;
      bool readError = false;

      if (!anySegment) {
        token = nextSeq;
      } else {
        bool stop = false;
        for (uint8_t i = 0; i < segmentCount && !stop && !readError; ++i) {
          const Segment seg = segments[i];
          const uint32_t end = seg.base + seg.count;
          if (end <= start) {
            continue;
          }
          uint32_t index = 0;
          if (start > seg.base) {
            index = start - seg.base;
          }
          if (index >= seg.count) {
            continue;
          }
          FormatSegmentPath(pathBuffer, seg.base);
          if (fs.FileOpen(&file, pathBuffer, LFS_O_RDONLY) < 0) {
            readError = true;
            break;
          }
          if (index > 0) {
            const int seekRc = fs.FileSeek(&file, index * recordBytes);
            if (seekRc < 0) {
              fs.FileClose(&file);
              readError = true;
              break;
            }
          }
          for (uint32_t recIndex = index; recIndex < seg.count; ++recIndex) {
            if (count >= maxRecords) {
              stop = true;
              break;
            }
            const int n = fs.FileRead(&file, readBuffer.data(), recordBytes);
            if (n != recordBytes) {
              readError = true;
              break;
            }
            const uint32_t seq = seg.base + recIndex;
            const uint32_t epoch = ReadU32(readBuffer.data());
            const uint8_t bpm = readBuffer[4];
            const uint16_t steps = ReadU16(readBuffer.data() + 5);
            const bool valid = Crc8(readBuffer.data(), 7) == readBuffer[7] && epoch != 0 && epoch != 0xFFFFFFFFu;
            token = seq + 1;
            if (valid) {
              uint8_t* out = pageBuffer.data() + pageHeaderBytes + static_cast<uint16_t>(count) * pageRecordBytes;
              WriteU32(out, epoch);
              out[4] = bpm;
              WriteU16(out + 5, steps);
              ++count;
            } else {
              coveredCorrupt = true;
            }
          }
          fs.FileClose(&file);
        }
      }

      if (count == 0 && coveredCorrupt && token > acked) {
        acked = token;
      }

      uint32_t remainingValue = nextSeq > token ? nextSeq - token : 0;
      if (remainingValue > 65535u) {
        remainingValue = 65535u;
      }

      pageBuffer[0] = 1;
      pageBuffer[1] = count;
      WriteU32(pageBuffer.data() + 2, token);
      WriteU16(pageBuffer.data() + 6, static_cast<uint16_t>(remainingValue));
      pageSize = static_cast<uint16_t>(pageHeaderBytes + static_cast<uint16_t>(count) * pageRecordBytes);
      sentEnd = token;
      sentAt = uptime;
    }

    void HealthLog::Work(FS& fs, const Clock& clock, uint16_t maxPayload) {
      pageSize = 0;
      bool acceptedAck = false;

      if (ackReceived.exchange(false, std::memory_order_acq_rel)) {
        const uint32_t token = ackToken.load(std::memory_order_relaxed);
        if (token > acked && token <= sentEnd) {
          acked = token;
          bool whollyAcked = false;
          bool remaining = false;
          for (uint8_t i = 0; i < segmentCount; ++i) {
            const uint32_t end = segments[i].base + segments[i].count;
            if (end <= acked) {
              whollyAcked = true;
            } else {
              remaining = true;
            }
          }
          if (!remaining || whollyAcked) {
            if (WriteAck(fs, token)) {
              DeleteWhollyAckedSegments(fs);
            }
          }
          acceptedAck = true;
        }
      }

      const bool request = requestReceived.exchange(false, std::memory_order_acq_rel);
      const bool countersPending = CountersDiffer();
      const bool flushAllowed = (pendingCount > 0 || (request && countersPending)) && clock.valid && clockHeldValid &&
                                clock.uptime >= retryAt;
      bool flushedNew = false;
      if (flushAllowed) {
        const uint8_t before = pendingCount;
        Flush(fs, clock);
        flushedNew = pendingCount < before;
      }

      bool build = false;
      if (request) {
        streaming = true;
        build = true;
      } else if (acceptedAck && HasRemainingRecords()) {
        build = true;
      } else if (flushedNew && streaming) {
        const bool nothingInFlight = sentEnd <= acked;
        const bool stalePage = (clock.uptime - sentAt) > pageStaleSeconds;
        if (nothingInFlight || stalePage) {
          build = true;
        }
      }

      if (build) {
        BuildPage(fs, clock.uptime, maxPayload);
      }
    }

    void HealthLog::CloseAndFlush(FS& fs, const Clock& clock, uint32_t totalSteps) {
      pageSize = 0;
      const uint8_t fg = foregroundBpm.exchange(0, std::memory_order_relaxed);
      if (fg != 0) {
        uint32_t elapsed = clock.uptime - intervalStart;
        uint32_t index = elapsed / slotSeconds;
        if (index >= slotCount) {
          index = slotCount - 1;
        }
        slotBpm[index] = fg;
      }
      const uint32_t delta = totalSteps - loggedSteps;
      const uint8_t bpm = MedianSlots();
      if (delta != 0 || bpm != 0) {
        CloseInterval(clock.uptime, bpm, totalSteps);
      }
      if (clock.valid) {
        Flush(fs, clock);
      }
    }
  }
}

#endif
