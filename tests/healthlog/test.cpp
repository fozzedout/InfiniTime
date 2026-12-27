#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include <string>

#include "components/fs/FS.h"
#include "components/healthlog/HealthLog.h"
#include "ram_device.h"

using Pinetime::Controllers::FS;
using Pinetime::Controllers::HealthLog;

namespace {
  struct StoredRecord {
    uint32_t epoch;
    uint8_t bpm;
    uint16_t steps;
  };

  struct ParsedPage {
    uint8_t count;
    uint32_t token;
    uint16_t remaining;
    uint16_t size;
    std::vector<StoredRecord> records;
  };

  uint16_t ReadU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
  }

  uint32_t ReadU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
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

  uint8_t ReadU8Hex(const char* name, uint8_t index) {
    const char c = name[index];
    if (c >= '0' && c <= '9') {
      return static_cast<uint8_t>(c - '0');
    }
    assert(c >= 'a' && c <= 'f');
    return static_cast<uint8_t>(c - 'a' + 10);
  }

  uint32_t ParseSeq(const char* name) {
    uint32_t value = 0;
    for (uint8_t i = 0; i < 8; ++i) {
      value = (value << 4) | ReadU8Hex(name, i);
    }
    assert(name[8] == '\0');
    return value;
  }

  bool IsSegmentName(const char* name) {
    uint8_t len = 0;
    while (name[len] != '\0') {
      ++len;
    }
    if (len != 8) {
      return false;
    }
    for (uint8_t i = 0; i < 8; ++i) {
      const char c = name[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
        return false;
      }
    }
    return true;
  }

  ParsedPage ParsePage(const uint8_t* data, uint16_t size) {
    assert(size >= 8);
    assert(data[0] == 1);
    ParsedPage page {};
    page.count = data[1];
    page.token = ReadU32(data + 2);
    page.remaining = ReadU16(data + 6);
    page.size = size;
    assert(page.count <= 35);
    assert(size == static_cast<uint16_t>(8 + page.count * 7));
    for (uint8_t i = 0; i < page.count; ++i) {
      const uint8_t* rec = data + 8 + static_cast<uint16_t>(i) * 7;
      page.records.push_back(StoredRecord {ReadU32(rec), rec[4], ReadU16(rec + 5)});
    }
    return page;
  }

  bool RecEq(const StoredRecord& a, const StoredRecord& b) {
    return a.epoch == b.epoch && a.bpm == b.bpm && a.steps == b.steps;
  }

  std::vector<ParsedPage> DrainPages(FS& fs, HealthLog& log, uint32_t mtu, const HealthLog::Clock& clock, bool ackFinal = true) {
    std::vector<ParsedPage> pages;
    log.OnPhoneRequest();
    for (int guard = 0; guard < 100000; ++guard) {
      if (!log.WorkDue(clock, true)) {
        break;
      }
      const uint16_t maxPayload = static_cast<uint16_t>(mtu - 3);
      log.Work(fs, clock, maxPayload);
      const uint16_t size = log.PageSize();
      if (size == 0) {
        break;
      }
      ParsedPage page = ParsePage(log.Page(), size);
      assert(size <= maxPayload);
      pages.push_back(page);
      if (page.remaining == 0) {
        if (ackFinal) {
          log.OnPhoneAck(page.token);
          if (log.WorkDue(clock, true)) {
            log.Work(fs, clock, maxPayload);
          }
        }
        break;
      }
      log.OnPhoneAck(page.token);
    }
    return pages;
  }

  std::vector<StoredRecord> Flatten(const std::vector<ParsedPage>& pages) {
    std::vector<StoredRecord> out;
    for (const auto& page : pages) {
      out.insert(out.end(), page.records.begin(), page.records.end());
    }
    return out;
  }

  std::vector<StoredRecord> GenerateRecords(FS& fs,
                                            HealthLog& log,
                                            uint32_t count,
                                            uint32_t startUptime,
                                            uint32_t utcBase,
                                            uint32_t stepsPerRecord = 10,
                                            uint8_t bpmBase = 50) {
    std::vector<StoredRecord> expected;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - startUptime), true}; };
    log.Tick(clockAt(startUptime), 0, true);
    log.Tick(clockAt(startUptime + 30), 0, true);
    for (uint32_t k = 1; k <= count; ++k) {
      const uint32_t up = startUptime + k * 600;
      const uint8_t bpm = static_cast<uint8_t>(bpmBase + (k % 100));
      log.OnBackgroundMeasurementFinished(bpm);
      log.Tick(clockAt(up), k * stepsPerRecord, true);
      if ((k % 8) == 0 || k == count) {
        const auto clock = clockAt(up);
        if (log.WorkDue(clock, true)) {
          log.Work(fs, clock, 0);
        }
      }
      expected.push_back(StoredRecord {clockAt(up).utc, bpm, static_cast<uint16_t>(stepsPerRecord)});
    }
    return expected;
  }

  void ResetAll() {
    ramDevice.Reset();
  }

  void testPureBackgroundCadence() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, true);
    log.Tick(clockAt(start + 30), 0, true);

    const uint32_t records = 12;
    for (uint32_t k = 1; k <= records; ++k) {
      const uint32_t up = start + k * 600;
      const uint8_t bpm = static_cast<uint8_t>(60 + (k % 40));
      log.OnBackgroundMeasurementFinished(bpm);
      log.Tick(clockAt(up), k * 100, true);
      const auto clock = clockAt(up);
      if (log.WorkDue(clock, true)) {
        log.Work(fs, clock, 0);
      }
    }

    const auto pages = DrainPages(fs, log, 256, clockAt(start + records * 600));
    const auto got = Flatten(pages);
    assert(got.size() == records);
    for (uint32_t k = 1; k <= records; ++k) {
      const uint8_t bpm = static_cast<uint8_t>(60 + (k % 40));
      assert(got[k - 1].epoch == utcBase + k * 600);
      assert(got[k - 1].bpm == bpm);
      assert(got[k - 1].steps == 100);
    }
  }

  void testFailedBackground() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, true);
    log.Tick(clockAt(start + 30), 0, true);

    log.OnBackgroundMeasurementFinished(0);
    log.Tick(clockAt(start + 60), 123, true);
    auto clock = clockAt(start + 60);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 0);

    log.OnBackgroundMeasurementFinished(0);
    log.Tick(clockAt(start + 120), 173, true);
    clock = clockAt(start + 120);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 0);

    const auto got = Flatten(DrainPages(fs, log, 256, clockAt(start + 120)));
    assert(got.size() == 2);
    assert(got[0].epoch == utcBase + 60);
    assert(got[0].bpm == 0);
    assert(got[0].steps == 123);
    assert(got[1].epoch == utcBase + 120);
    assert(got[1].bpm == 0);
    assert(got[1].steps == 50);
  }

  void testForegroundHour() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t utcBase = 1700000000;
    for (uint32_t tms = 0; tms <= 3600u * 1000u; tms += 100) {
      const uint32_t up = tms / 1000;
      if ((tms % 500) == 0) {
        log.OnForegroundReading(100);
      }
      log.Tick(HealthLog::Clock {up, utcBase + up, true}, up, false);
    }
    const HealthLog::Clock endClock {3600, utcBase + 3600, true};
    assert(log.WorkDue(endClock, true));
    log.Work(fs, endClock, 0);

    const auto got = Flatten(DrainPages(fs, log, 256, endClock));
    assert(got.size() == 6);
    for (uint32_t i = 0; i < 6; ++i) {
      const uint32_t up = (i + 1) * 600;
      assert(got[i].epoch == utcBase + up);
      assert(got[i].bpm == 100);
      assert(got[i].steps == 600);
    }
  }

  void testStepsCarry() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, true);
    log.Tick(clockAt(start + 30), 0, true);

    log.OnBackgroundMeasurementFinished(75);
    log.Tick(clockAt(start + 60), 70000, true);
    auto clock = clockAt(start + 60);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 0);

    log.OnBackgroundMeasurementFinished(76);
    log.Tick(clockAt(start + 120), 70000, true);
    clock = clockAt(start + 120);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 0);

    const auto got = Flatten(DrainPages(fs, log, 256, clock));
    assert(got.size() == 2);
    assert(got[0].steps == 65535);
    assert(got[0].bpm == 75);
    assert(got[1].steps == 4465);
    assert(got[1].bpm == 76);
  }

  void testClockUnsetThenSet() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    log.Tick(HealthLog::Clock {start, 0, false}, 0, false);
    log.OnForegroundReading(80);
    log.Tick(HealthLog::Clock {start + 600, 0, false}, 50, false);
    log.OnForegroundReading(81);
    log.Tick(HealthLog::Clock {start + 1200, 0, false}, 120, false);

    HealthLog::Clock invalidClock {start + 1200, 0, false};
    assert(!log.WorkDue(invalidClock, true));
    log.Work(fs, invalidClock, 256);
    lfs_info info {};
    assert(fs.Stat("/hrlog", &info) == LFS_ERR_NOENT);

    const uint32_t setUptime = start + 1260;
    const uint32_t setUtc = 1700000000;
    log.Tick(HealthLog::Clock {setUptime, setUtc, true}, 120, false);
    const HealthLog::Clock flushClock {setUptime + 31, setUtc + 31, true};
    log.Tick(flushClock, 120, false);
    assert(log.WorkDue(flushClock, true));
    log.Work(fs, flushClock, 0);

    const uint32_t rec1Uptime = start + 600;
    const uint32_t rec2Uptime = start + 1200;
    const uint32_t rec1Epoch = flushClock.utc - (flushClock.uptime - rec1Uptime);
    const uint32_t rec2Epoch = flushClock.utc - (flushClock.uptime - rec2Uptime);

    const auto got = Flatten(DrainPages(fs, log, 256, flushClock));
    assert(got.size() == 2);
    assert(got[0].epoch == rec1Epoch);
    assert(got[0].bpm == 80);
    assert(got[0].steps == 50);
    assert(got[1].epoch == rec2Epoch);
    assert(got[1].bpm == 81);
    assert(got[1].steps == 70);
  }

  void testRebootKeepsRecords() {
    ResetAll();
    std::vector<StoredRecord> expected;
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      expected = GenerateRecords(fs, log, 25, 1000, 1700000000);
    }
    FS fs2;
    fs2.Init();
    HealthLog log2;
    log2.Load(fs2);
    const HealthLog::Clock clock {1000 + 25 * 600, 1700000000 + 25 * 600, true};
    const auto got = Flatten(DrainPages(fs2, log2, 256, clock));
    assert(got.size() == expected.size());
    for (size_t i = 0; i < got.size(); ++i) {
      assert(RecEq(got[i], expected[i]));
    }
  }

  void testOverflowRetention() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);
    GenerateRecords(fs, log, 6000, 1000, 1700000000);

    std::vector<std::pair<uint32_t, uint16_t>> segs;
    lfs_dir_t dir {};
    lfs_info info {};
    assert(fs.DirOpen("/hrlog", &dir) >= 0);
    while (fs.DirRead(&dir, &info) > 0) {
      if (info.type != LFS_TYPE_REG || !IsSegmentName(info.name)) {
        continue;
      }
      uint16_t count = static_cast<uint16_t>(info.size / 8);
      if (count > 512) {
        count = 512;
      }
      segs.emplace_back(ParseSeq(info.name), count);
    }
    fs.DirClose(&dir);
    std::sort(segs.begin(), segs.end());
    uint32_t total = 0;
    for (const auto& s : segs) {
      total += s.second;
    }
    assert(!segs.empty());
    assert(total >= 4032 && total <= 4608);
    assert(segs.front().first > 0);
    for (size_t i = 1; i < segs.size(); ++i) {
      assert(segs[i].first == segs[i - 1].first + 512);
      assert(segs[i - 1].second == 512);
    }
    assert(segs.back().first + segs.back().second == 6000);
  }

  void testPartialTailAndCorruptRecord() {
    ResetAll();
    std::vector<StoredRecord> expected;
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      expected = GenerateRecords(fs, log, 5, 1000, 1700000000);
    }
    {
      FS fs;
      fs.Init();
      lfs_file_t file {};
      const char* path = "/hrlog/00000000";
      assert(fs.FileOpen(&file, path, LFS_O_WRONLY) >= 0);
      assert(fs.FileSeek(&file, 5 * 8) >= 0);
      const uint8_t garbage[3] = {0xAA, 0xBB, 0xCC};
      assert(fs.FileWrite(&file, garbage, 3) == 3);
      assert(fs.FileClose(&file) == 0);

      assert(fs.FileOpen(&file, path, LFS_O_RDWR) >= 0);
      assert(fs.FileSeek(&file, 2 * 8 + 4) >= 0);
      const uint8_t bad = 0xFF;
      assert(fs.FileWrite(&file, &bad, 1) == 1);
      assert(fs.FileClose(&file) == 0);
    }
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);

      const uint32_t start2 = 10000;
      const uint32_t utcBase2 = 1700010000;
      auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase2 + (up - start2), true}; };
      log.Tick(clockAt(start2), 0, true);
      log.Tick(clockAt(start2 + 30), 0, true);
      log.OnBackgroundMeasurementFinished(200);
      log.Tick(clockAt(start2 + 60), 77, true);
      const auto clock = clockAt(start2 + 60);
      assert(log.WorkDue(clock, true));
      log.Work(fs, clock, 0);

      lfs_info info {};
      assert(fs.Stat("/hrlog/00000000", &info) >= 0);
      assert(info.size == 6 * 8);

      const auto got = Flatten(DrainPages(fs, log, 256, clock));
      assert(got.size() == 5);
      assert(RecEq(got[0], expected[0]));
      assert(RecEq(got[1], expected[1]));
      assert(RecEq(got[2], expected[3]));
      assert(RecEq(got[3], expected[4]));
      assert(got[4].epoch == utcBase2 + 60);
      assert(got[4].bpm == 200);
      assert(got[4].steps == 77);
    }
  }

  void testDrainMtu() {
    for (uint32_t mtu : {256u, 23u}) {
      ResetAll();
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      const auto expected = GenerateRecords(fs, log, 100, 1000, 1700000000);
      const HealthLog::Clock clock {1000 + 100 * 600, 1700000000 + 100 * 600, true};

      // Too small for even header + one record: build nothing.
      log.OnPhoneRequest();
      log.Work(fs, clock, 14);
      assert(log.PageSize() == 0);

      const auto pages = DrainPages(fs, log, mtu, clock, false);
      const auto got = Flatten(pages);
      assert(got.size() == 100);
      for (size_t i = 0; i < got.size(); ++i) {
        assert(RecEq(got[i], expected[i]));
      }
      if (mtu == 256) {
        assert(pages.size() == 3);
        assert(pages[0].count == 35 && pages[0].token == 35 && pages[0].remaining == 65);
        assert(pages[1].count == 35 && pages[1].token == 70 && pages[1].remaining == 30);
        assert(pages[2].count == 30 && pages[2].token == 100 && pages[2].remaining == 0);
      } else {
        assert(pages.size() == 100);
        for (size_t i = 0; i < pages.size(); ++i) {
          assert(pages[i].count == 1);
          assert(pages[i].token == i + 1);
          assert(pages[i].remaining == static_cast<uint16_t>(99 - i));
          assert(pages[i].size == 15);
        }
      }
    }
  }

  void testNoAckRedelivered() {
    ResetAll();
    std::vector<StoredRecord> expected;
    std::vector<StoredRecord> firstPageRecords;
    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    const HealthLog::Clock clock {start + 50 * 600, utcBase + 50 * 600, true};
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      expected = GenerateRecords(fs, log, 50, start, utcBase);
      log.OnPhoneRequest();
      assert(log.WorkDue(clock, true));
      log.Work(fs, clock, 253);
      assert(log.PageSize() > 0);
      const ParsedPage p1 = ParsePage(log.Page(), log.PageSize());
      assert(p1.count == 35 && p1.token == 35 && p1.remaining == 15);
      firstPageRecords = p1.records;

      log.OnPhoneGone();
      log.Tick(clock, 500, true);
      log.OnPhoneRequest();
      assert(log.WorkDue(clock, true));
      log.Work(fs, clock, 253);
      const ParsedPage p2 = ParsePage(log.Page(), log.PageSize());
      assert(p2.count == 35 && p2.token == 35 && p2.remaining == 15);
      for (size_t i = 0; i < p2.records.size(); ++i) {
        assert(RecEq(p2.records[i], firstPageRecords[i]));
      }
    }
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      log.OnPhoneRequest();
      assert(log.WorkDue(clock, true));
      log.Work(fs, clock, 253);
      const ParsedPage p3 = ParsePage(log.Page(), log.PageSize());
      assert(p3.count == 35 && p3.token == 35 && p3.remaining == 15);
      for (size_t i = 0; i < p3.records.size(); ++i) {
        assert(RecEq(p3.records[i], firstPageRecords[i]));
      }
    }
  }

  void testAckBeyondSentRejected() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);
    GenerateRecords(fs, log, 20, 1000, 1700000000);
    const HealthLog::Clock clock {1000 + 20 * 600, 1700000000 + 20 * 600, true};

    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    const ParsedPage p1 = ParsePage(log.Page(), log.PageSize());
    assert(p1.count == 20 && p1.token == 20 && p1.remaining == 0);

    log.OnPhoneAck(25);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 0);

    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    const ParsedPage p2 = ParsePage(log.Page(), log.PageSize());
    assert(p2.count == 20 && p2.token == 20 && p2.remaining == 0);
    for (size_t i = 0; i < p2.records.size(); ++i) {
      assert(RecEq(p2.records[i], p1.records[i]));
    }
  }

  void testDuplicateAckNoPage() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);
    GenerateRecords(fs, log, 40, 1000, 1700000000);
    const HealthLog::Clock clock {1000 + 40 * 600, 1700000000 + 40 * 600, true};

    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    const ParsedPage p1 = ParsePage(log.Page(), log.PageSize());
    assert(p1.count == 35 && p1.token == 35 && p1.remaining == 5);

    log.OnPhoneAck(p1.token);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    const ParsedPage p2 = ParsePage(log.Page(), log.PageSize());
    assert(p2.count == 5 && p2.token == 40 && p2.remaining == 0);

    log.OnPhoneAck(p2.token);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 0);

    log.OnPhoneAck(p2.token);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 0);

    log.OnPhoneAck(p1.token);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 0);
  }

  void testPartialAckThenReboot() {
    // Partially acked within one segment: no ack file yet, so reboot redelivers from 0.
    {
      ResetAll();
      std::vector<StoredRecord> expected;
      std::vector<StoredRecord> p1Records;
      const HealthLog::Clock clock {1000 + 40 * 600, 1700000000 + 40 * 600, true};
      {
        FS fs;
        fs.Init();
        HealthLog log;
        log.Load(fs);
        expected = GenerateRecords(fs, log, 40, 1000, 1700000000);
        log.OnPhoneRequest();
        log.Work(fs, clock, 253);
        const ParsedPage p1 = ParsePage(log.Page(), log.PageSize());
        p1Records = p1.records;
        log.OnPhoneAck(p1.token);
        log.Work(fs, clock, 253);
        const ParsedPage p2 = ParsePage(log.Page(), log.PageSize());
        assert(p2.count == 5 && p2.token == 40 && p2.remaining == 0);
        // Do not ack p2.
      }
      FS fs2;
      fs2.Init();
      HealthLog log2;
      log2.Load(fs2);
      log2.OnPhoneRequest();
      log2.Work(fs2, clock, 253);
      const ParsedPage firstAfterReboot = ParsePage(log2.Page(), log2.PageSize());
      assert(firstAfterReboot.count == 35 && firstAfterReboot.token == 35);
      for (size_t i = 0; i < p1Records.size(); ++i) {
        assert(RecEq(firstAfterReboot.records[i], p1Records[i]));
      }
      const auto got = Flatten(DrainPages(fs2, log2, 256, clock));
      assert(got.size() == expected.size());
    }

    // Partial ack crossing a segment boundary: ack file persisted, reboot resumes after it.
    ResetAll();
    std::vector<StoredRecord> expected;
    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    const HealthLog::Clock clock {start + 600 * 600, utcBase + 600 * 600, true};
    uint32_t boundaryToken = 0;
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      expected = GenerateRecords(fs, log, 600, start, utcBase);

      log.OnPhoneRequest();
      for (int guard = 0; guard < 100; ++guard) {
        assert(log.WorkDue(clock, true));
        log.Work(fs, clock, 253);
        const ParsedPage page = ParsePage(log.Page(), log.PageSize());
        if (page.token >= 512) {
          boundaryToken = page.token;
          log.OnPhoneAck(page.token);
          break;
        }
        log.OnPhoneAck(page.token);
      }
      assert(boundaryToken >= 512);
      // Process the boundary ack (writes ack file + deletes the first segment, builds next page).
      assert(log.WorkDue(clock, true));
      log.Work(fs, clock, 253);
    }
    {
      FS fs2;
      fs2.Init();
      HealthLog log2;
      log2.Load(fs2);
      const auto got = Flatten(DrainPages(fs2, log2, 256, clock));
      assert(boundaryToken <= 600);
      assert(got.size() == 600 - boundaryToken);
      for (size_t i = 0; i < got.size(); ++i) {
        assert(RecEq(got[i], expected[boundaryToken + i]));
      }
    }
  }

  void testFsFullDoesNotHang() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    lfs_file_t filler {};
    const int openRc = fs.FileOpen(&filler, "/fill", LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    assert(openRc == 0);
    std::vector<uint8_t> chunk(4096, 0xAA);
    int fillRc = 0;
    for (int i = 0; i < 2000; ++i) {
      const int w = fs.FileWrite(&filler, chunk.data(), static_cast<uint32_t>(chunk.size()));
      if (w != static_cast<int>(chunk.size())) {
        fillRc = w;
        break;
      }
    }
    fs.FileClose(&filler);
    assert(fillRc < 0);

    // Also consume the remaining metadata slots with tiny files so creating /hrlog hits NOSPC.
    std::vector<std::string> tinyFiles;
    const uint8_t tiny[32] = {};
    for (uint32_t i = 0; i < 10000; ++i) {
      char tinyPath[24] = {};
      std::snprintf(tinyPath, sizeof(tinyPath), "/f%u", i);
      lfs_file_t tinyFile {};
      const int openTiny = fs.FileOpen(&tinyFile, tinyPath, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
      if (openTiny < 0) {
        break;
      }
      tinyFiles.emplace_back(tinyPath);
      const int w = fs.FileWrite(&tinyFile, tiny, sizeof(tiny));
      const int closeTiny = fs.FileClose(&tinyFile);
      if (w != static_cast<int>(sizeof(tiny)) || closeTiny != 0) {
        break;
      }
    }
    assert(!tinyFiles.empty());

    const uint32_t start = 100000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, false);
    log.Tick(clockAt(start + 30), 0, false);
    log.OnForegroundReading(88);
    log.Tick(clockAt(start + 600), 55, false);
    auto clock = clockAt(start + 600);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(!log.WorkDue(clock, true)); // retryAt holds it off instead of spinning

    clock = clockAt(start + 661);
    log.Tick(clock, 55, false);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(!log.WorkDue(clock, true));

    for (const auto& path : tinyFiles) {
      fs.FileDelete(path.c_str());
    }
    assert(fs.FileDelete("/fill") == 0);
    clock = clockAt(start + 722);
    log.Tick(clock, 55, false);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 0);

    const auto got = Flatten(DrainPages(fs, log, 256, clock));
    assert(got.size() == 1);
    assert(got[0].epoch == utcBase + 600);
    assert(got[0].bpm == 88);
    assert(got[0].steps == 55);
  }

  void testPowerCutDuringWrites() {
    ResetAll();
    const uint32_t baseStart = 1000;
    const uint32_t baseUtc = 1700000000;
    std::vector<StoredRecord> baseline;
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      baseline = GenerateRecords(fs, log, 510, baseStart, baseUtc);
    }
    const std::vector<uint8_t> baselineImage = ramDevice.Snapshot();

    const uint32_t trialStart = 20000;
    const uint32_t trialUtc = 1700100000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, trialUtc + (up - trialStart), true}; };
    std::vector<StoredRecord> newExpected;
    for (uint32_t k = 1; k <= 4; ++k) {
      newExpected.push_back(StoredRecord {trialUtc + k * 60, static_cast<uint8_t>(200 + k), 10});
    }

    auto prepareAndWork = [&](int abortAfter, int& progsUsed) {
      ramDevice.Restore(baselineImage);
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      log.Tick(clockAt(trialStart), 0, true);
      log.Tick(clockAt(trialStart + 30), 0, true);
      for (uint32_t k = 1; k <= 4; ++k) {
        log.OnBackgroundMeasurementFinished(static_cast<uint8_t>(200 + k));
        log.Tick(clockAt(trialStart + k * 60), k * 10, true);
      }
      ramDevice.ResetStats();
      ramDevice.abortAfterProgs = abortAfter;
      ramDevice.aborted = false;
      const auto clock = clockAt(trialStart + 240);
      assert(log.WorkDue(clock, true));
      log.Work(fs, clock, 0);
      progsUsed = static_cast<int>(ramDevice.totalProgs);
    };

    int totalProgs = 0;
    {
      int used = 0;
      prepareAndWork(-1, used);
      totalProgs = used;
    }
    assert(totalProgs > 0);

    for (int n = 0; n <= totalProgs; ++n) {
      int used = 0;
      // prepareAndWork resets the device, so the aborted write state stays in ramDevice.data.
      {
        ramDevice.Restore(baselineImage);
        FS fs;
        fs.Init();
        HealthLog log;
        log.Load(fs);
        log.Tick(clockAt(trialStart), 0, true);
        log.Tick(clockAt(trialStart + 30), 0, true);
        for (uint32_t k = 1; k <= 4; ++k) {
          log.OnBackgroundMeasurementFinished(static_cast<uint8_t>(200 + k));
          log.Tick(clockAt(trialStart + k * 60), k * 10, true);
        }
        ramDevice.ResetStats();
        ramDevice.abortAfterProgs = n;
        ramDevice.aborted = false;
        const auto clock = clockAt(trialStart + 240);
        assert(log.WorkDue(clock, true));
        log.Work(fs, clock, 0);
        used = static_cast<int>(ramDevice.totalProgs);
      }
      (void) used;
      ramDevice.abortAfterProgs = -1;
      ramDevice.aborted = false;

      FS fs2;
      fs2.Init();
      HealthLog log2;
      log2.Load(fs2);
      const auto got = Flatten(DrainPages(fs2, log2, 256, clockAt(trialStart + 240), false));
      assert(got.size() >= baseline.size());
      for (size_t i = 0; i < baseline.size(); ++i) {
        assert(RecEq(got[i], baseline[i]));
      }
      const size_t extra = got.size() - baseline.size();
      assert(extra <= newExpected.size());
      for (size_t i = 0; i < extra; ++i) {
        assert(RecEq(got[baseline.size() + i], newExpected[i]));
      }
    }
  }

  void testForegroundMedianSlots() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, false);
    log.Tick(clockAt(start + 30), 0, false);

    std::vector<uint8_t> expected;
    for (uint8_t slot = 0; slot < 30; ++slot) {
      const uint32_t baseUp = start + static_cast<uint32_t>(slot) * 20;
      // Two readings in the slot: the first must be overwritten by the last.
      const uint8_t first = static_cast<uint8_t>(200 - slot);
      uint8_t last = static_cast<uint8_t>(61 + slot);
      if (slot == 0) {
        last = 61;
        expected.push_back(last);
      } else if (slot == 29) {
        last = 30; // outlier
        expected.push_back(last);
      } else if (slot == 15) {
        last = 220; // upper outlier
        expected.push_back(last);
      } else if (slot == 7) {
        last = 45; // lower outlier
        expected.push_back(last);
      } else {
        expected.push_back(last);
      }
      log.OnForegroundReading(first);
      log.Tick(clockAt(baseUp + 1), 0, false);
      log.OnForegroundReading(last);
      log.Tick(clockAt(baseUp + 2), 0, false);
    }
    log.Tick(clockAt(start + 600), 123, false);
    const auto clock = clockAt(start + 600);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);

    std::sort(expected.begin(), expected.end());
    const uint8_t median =
      static_cast<uint8_t>((static_cast<uint16_t>(expected[expected.size() / 2 - 1]) + expected[expected.size() / 2]) / 2);
    const auto got = Flatten(DrainPages(fs, log, 256, clock));
    assert(got.size() == 1);
    assert(got[0].epoch == utcBase + 600);
    assert(got[0].bpm == median);
    assert(got[0].steps == 123);
  }

  void testShortForegroundThenBackground() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, true);
    log.Tick(clockAt(start + 30), 0, true);

    for (uint32_t t = 0; t <= 100; t += 10) {
      log.OnForegroundReading(82);
      log.Tick(clockAt(start + t), t * 2, false);
    }
    // Nothing closes before 600 s.
    log.Tick(clockAt(start + 599), 200, false);
    assert(!log.WorkDue(clockAt(start + 599), true));
    log.Tick(clockAt(start + 600), 200, false);
    auto clock = clockAt(start + 600);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);

    log.OnBackgroundMeasurementFinished(70);
    log.Tick(clockAt(start + 700), 240, true);
    clock = clockAt(start + 700);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);

    for (uint32_t t = 800; t <= 1300; t += 100) {
      log.Tick(clockAt(start + t), 240, true);
    }
    clock = clockAt(start + 1300);
    log.Work(fs, clock, 253);
    const auto got = Flatten(DrainPages(fs, log, 256, clock));
    assert(got.size() == 2);
    assert(got[0].epoch == utcBase + 600);
    assert(got[0].bpm == 82);
    assert(got[0].steps == 200);
    assert(got[1].epoch == utcBase + 700);
    assert(got[1].bpm == 70);
    assert(got[1].steps == 40);
  }

  void testEarlyBackgroundClosesAtReading() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };

    const uint32_t resultCount = 12;
    const uint32_t firstResult = 646;
    const uint32_t resultDrift = 601;
    const uint32_t lastResult = firstResult + (resultCount - 1) * resultDrift;
    std::vector<uint32_t> resultTimes;
    std::vector<uint8_t> resultBpms;
    for (uint32_t k = 0; k < resultCount; ++k) {
      resultTimes.push_back(firstResult + k * resultDrift);
      resultBpms.push_back(static_cast<uint8_t>(55 + k));
    }

    auto stepsAt = [](uint32_t t) { return t * 3; };
    uint32_t nextResult = 0;
    uint32_t totalSteps = 0;
    for (uint32_t t = 0; t <= lastResult; ++t) {
      totalSteps = stepsAt(t);
      if (t == 10) {
        log.OnForegroundReading(88);
      }
      if (t == 640) {
        log.OnBackgroundMeasurementFinished(0); // failed 40 s after the 600 s close
      }
      if (nextResult < resultCount && t == resultTimes[nextResult]) {
        log.OnBackgroundMeasurementFinished(resultBpms[nextResult]);
        ++nextResult;
      }
      const auto clock = clockAt(start + t);
      log.Tick(clock, totalSteps, true);
      if (log.WorkDue(clock, true)) {
        log.Work(fs, clock, 0);
      }
    }
    assert(nextResult == resultCount);

    const auto clock = clockAt(start + lastResult);
    const auto got = Flatten(DrainPages(fs, log, 256, clock));
    assert(got.size() == resultCount + 1);
    assert(got[0].epoch == utcBase + 600);
    assert(got[0].bpm == 88);
    assert(got[0].steps == stepsAt(600));
    uint32_t stepsSum = 0;
    for (const auto& rec : got) {
      stepsSum += rec.steps;
    }
    for (uint32_t k = 0; k < resultCount; ++k) {
      assert(got[k + 1].epoch == utcBase + resultTimes[k]);
      assert(got[k + 1].bpm == resultBpms[k]);
    }
    assert(stepsSum == totalSteps);
  }

  void ReplayToInFlightPage(FS& fs, HealthLog& log, const HealthLog::Clock& clock, uint32_t targetToken) {
    log.OnPhoneRequest();
    for (int guard = 0; guard < 1000; ++guard) {
      assert(log.WorkDue(clock, true));
      log.Work(fs, clock, 253);
      const ParsedPage page = ParsePage(log.Page(), log.PageSize());
      if (page.token == targetToken) {
        return;
      }
      assert(page.token < targetToken);
      log.OnPhoneAck(page.token);
    }
    assert(false);
  }

  void testPowerCutDuringBoundaryAck() {
    ResetAll();
    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    const HealthLog::Clock clock = clockAt(start + 600 * 600);
    std::vector<StoredRecord> baseline;
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      baseline = GenerateRecords(fs, log, 600, start, utcBase);
    }
    const std::vector<uint8_t> image = ramDevice.Snapshot();

    auto runTarget = [&](int abortAfter, uint64_t& progs) {
      ramDevice.Restore(image);
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      ReplayToInFlightPage(fs, log, clock, 525);
      log.OnPhoneAck(525);
      ramDevice.ResetStats();
      ramDevice.abortAfterProgs = abortAfter;
      ramDevice.aborted = false;
      log.Work(fs, clock, 253);
      progs = ramDevice.totalProgs;
    };

    uint64_t totalProgs = 0;
    runTarget(-1, totalProgs);
    assert(totalProgs > 0);

    for (int n = 0; n <= static_cast<int>(totalProgs); ++n) {
      uint64_t used = 0;
      runTarget(n, used);
      ramDevice.abortAfterProgs = -1;
      ramDevice.aborted = false;

      FS fs2;
      fs2.Init();
      HealthLog log2;
      log2.Load(fs2);
      const auto got = Flatten(DrainPages(fs2, log2, 256, clock, false));
      size_t offset = 0;
      if (got.size() == baseline.size()) {
        offset = 0;
      } else {
        assert(got.size() == baseline.size() - 525);
        offset = 525;
      }
      for (size_t i = 0; i < got.size(); ++i) {
        assert(RecEq(got[i], baseline[offset + i]));
      }
    }
  }

  void testPowerCutDuringFinalAck() {
    ResetAll();
    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    const HealthLog::Clock clock = clockAt(start + 40 * 600);
    std::vector<StoredRecord> baseline;
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      baseline = GenerateRecords(fs, log, 40, start, utcBase);
    }
    const std::vector<uint8_t> image = ramDevice.Snapshot();

    auto runTarget = [&](int abortAfter, uint64_t& progs) {
      ramDevice.Restore(image);
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      ReplayToInFlightPage(fs, log, clock, 40);
      log.OnPhoneAck(40);
      ramDevice.ResetStats();
      ramDevice.abortAfterProgs = abortAfter;
      ramDevice.aborted = false;
      log.Work(fs, clock, 253);
      progs = ramDevice.totalProgs;
    };

    uint64_t totalProgs = 0;
    runTarget(-1, totalProgs);
    assert(totalProgs > 0);

    for (int n = 0; n <= static_cast<int>(totalProgs); ++n) {
      uint64_t used = 0;
      runTarget(n, used);
      ramDevice.abortAfterProgs = -1;
      ramDevice.aborted = false;

      FS fs2;
      fs2.Init();
      HealthLog log2;
      log2.Load(fs2);
      const auto got = Flatten(DrainPages(fs2, log2, 256, clock, false));
      if (got.empty()) {
        continue;
      }
      assert(got.size() == baseline.size());
      for (size_t i = 0; i < got.size(); ++i) {
        assert(RecEq(got[i], baseline[i]));
      }
    }
  }

  void testStreamingAppendPushes() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, true);
    log.Tick(clockAt(start + 30), 0, true);

    // Request on an empty log builds an empty page, then a new record pushes one page.
    log.OnPhoneRequest();
    auto clock = clockAt(start + 30);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 8);
    const ParsedPage emptyPage = ParsePage(log.Page(), log.PageSize());
    assert(emptyPage.count == 0 && emptyPage.remaining == 0);

    log.OnBackgroundMeasurementFinished(61);
    log.Tick(clockAt(start + 90), 15, true);
    clock = clockAt(start + 90);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() > 0);
    const ParsedPage pushed = ParsePage(log.Page(), log.PageSize());
    assert(pushed.count == 1);
    assert(pushed.records[0].bpm == 61);
    assert(pushed.records[0].steps == 15);

    // With a page in flight, a new record does not push until 60 s have passed since that page.
    ResetAll();
    FS fs2;
    fs2.Init();
    HealthLog log2;
    log2.Load(fs2);
    log2.Tick(clockAt(start), 0, true);
    log2.Tick(clockAt(start + 30), 0, true);
    log2.OnBackgroundMeasurementFinished(60);
    log2.Tick(clockAt(start + 60), 10, true);
    clock = clockAt(start + 60);
    assert(log2.WorkDue(clock, true));
    log2.Work(fs2, clock, 253);
    assert(log2.PageSize() == 0);

    log2.OnPhoneRequest();
    assert(log2.WorkDue(clock, true));
    log2.Work(fs2, clock, 253);
    const ParsedPage inFlight = ParsePage(log2.Page(), log2.PageSize());
    assert(inFlight.count == 1 && inFlight.token == 1);

    log2.OnBackgroundMeasurementFinished(62);
    log2.Tick(clockAt(start + 120), 20, true);
    clock = clockAt(start + 120);
    assert(log2.WorkDue(clock, true));
    log2.Work(fs2, clock, 253);
    assert(log2.PageSize() == 0);

    log2.OnBackgroundMeasurementFinished(63);
    log2.Tick(clockAt(start + 181), 30, true);
    clock = clockAt(start + 181);
    assert(log2.WorkDue(clock, true));
    log2.Work(fs2, clock, 253);
    assert(log2.PageSize() > 0);
    const ParsedPage stalePush = ParsePage(log2.Page(), log2.PageSize());
    assert(stalePush.count == 3);
    assert(stalePush.records[0].bpm == 60);
    assert(stalePush.records[1].bpm == 62);
    assert(stalePush.records[2].bpm == 63);
    assert(stalePush.remaining == 0);
  }

  void testAllCorruptBacklog() {
    ResetAll();
    std::vector<StoredRecord> expected;
    {
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      expected = GenerateRecords(fs, log, 10, 1000, 1700000000);
    }
    {
      FS fs;
      fs.Init();
      lfs_file_t file {};
      assert(fs.FileOpen(&file, "/hrlog/00000000", LFS_O_RDWR) >= 0);
      const uint8_t garbage[8] = {0, 0, 0, 0, 0, 0, 0, 0};
      for (int i = 0; i < 10; ++i) {
        assert(fs.FileSeek(&file, static_cast<uint32_t>(i * 8)) >= 0);
        assert(fs.FileWrite(&file, garbage, 8) == 8);
      }
      assert(fs.FileClose(&file) == 0);
    }
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);
    const HealthLog::Clock clock {1000 + 10 * 600, 1700000000 + 10 * 600, true};

    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 8);
    const ParsedPage page = ParsePage(log.Page(), log.PageSize());
    assert(page.count == 0);
    assert(page.remaining == 0);
    assert(page.token == 10);
  }

  void testBootRowFormat() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.RecordBoot(start, 2, true, "d56dcb6c");
    log.Tick(clockAt(start), 0, true);
    log.Tick(clockAt(start + 30), 0, true);
    log.OnBackgroundMeasurementFinished(60);
    log.Tick(clockAt(start + 60), 10, true);

    const auto clock = clockAt(start + 60);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 0);

    uint8_t expectedBoot[8] = {};
    const uint32_t tag = 0x92d56dcbu;
    expectedBoot[0] = static_cast<uint8_t>(tag);
    expectedBoot[1] = static_cast<uint8_t>(tag >> 8);
    expectedBoot[2] = static_cast<uint8_t>(tag >> 16);
    expectedBoot[3] = static_cast<uint8_t>(tag >> 24);
    const uint32_t bootEpoch = utcBase;
    expectedBoot[4] = static_cast<uint8_t>(bootEpoch);
    expectedBoot[5] = static_cast<uint8_t>(bootEpoch >> 8);
    expectedBoot[6] = static_cast<uint8_t>(bootEpoch >> 16);
    expectedBoot[7] = Crc8(expectedBoot, 7);

    uint8_t expectedNormal[8] = {};
    const uint32_t normalEpoch = utcBase + 60;
    expectedNormal[0] = static_cast<uint8_t>(normalEpoch);
    expectedNormal[1] = static_cast<uint8_t>(normalEpoch >> 8);
    expectedNormal[2] = static_cast<uint8_t>(normalEpoch >> 16);
    expectedNormal[3] = static_cast<uint8_t>(normalEpoch >> 24);
    expectedNormal[4] = 60;
    expectedNormal[5] = 10;
    expectedNormal[6] = 0;
    expectedNormal[7] = Crc8(expectedNormal, 7);

    lfs_info info {};
    assert(fs.Stat("/hrlog/00000000", &info) >= 0);
    assert(info.size == 16);
    lfs_file_t file {};
    assert(fs.FileOpen(&file, "/hrlog/00000000", LFS_O_RDONLY) >= 0);
    uint8_t flashBytes[16] = {};
    assert(fs.FileRead(&file, flashBytes, sizeof(flashBytes)) == static_cast<int>(sizeof(flashBytes)));
    assert(fs.FileClose(&file) == 0);
    assert(std::memcmp(flashBytes, expectedBoot, 8) == 0);
    assert(std::memcmp(flashBytes + 8, expectedNormal, 8) == 0);

    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 8 + 2 * 7);
    assert(log.Page()[1] == 2);
    assert(std::memcmp(log.Page() + 8, expectedBoot, 7) == 0);
    assert(std::memcmp(log.Page() + 15, expectedNormal, 7) == 0);
    const ParsedPage page = ParsePage(log.Page(), log.PageSize());
    assert(page.records.size() == 2);
    assert(page.records[0].epoch == 0x92d56dcb);
    assert(page.records[1].epoch == normalEpoch);
    assert(page.records[1].bpm == 60);
    assert(page.records[1].steps == 10);
  }

  void testBootRowSurvivesPendingOverflow() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    log.RecordBoot(start, 1, false, "abcdef");
    uint32_t totalSteps = 0;
    for (uint32_t k = 1; k <= 10; ++k) {
      totalSteps += 10;
      const uint32_t up = start + k * 60;
      log.OnBackgroundMeasurementFinished(static_cast<uint8_t>(70 + k));
      log.Tick(HealthLog::Clock {up, 0, false}, totalSteps, true);
    }

    const uint32_t setUptime = start + 1000;
    const uint32_t setUtc = 1700000000;
    log.Tick(HealthLog::Clock {setUptime, setUtc, true}, totalSteps, false);
    const HealthLog::Clock flushClock {setUptime + 31, setUtc + 31, true};
    log.Tick(flushClock, totalSteps, false);

    const auto pages = DrainPages(fs, log, 256, flushClock);
    const auto got = Flatten(pages);
    assert(got.size() == 8);
    assert(got[0].epoch == 0x81abcdefu);
    const uint32_t expectedBootEpoch = flushClock.utc - (flushClock.uptime - start);
    const uint32_t storedLow24 = static_cast<uint32_t>(got[0].bpm) | (static_cast<uint32_t>(got[0].steps) << 8);
    assert(storedLow24 == (expectedBootEpoch & 0xFFFFFFu));
    uint32_t stepsSum = 0;
    for (size_t i = 1; i < got.size(); ++i) {
      stepsSum += got[i].steps;
    }
    assert(stepsSum == totalSteps);
  }

  void testBootCommitHashParsing() {
    struct Case {
      const char* hash;
      uint32_t commit;
    };
    const Case cases[] = {
      {"", 0x000000},
      {"abc", 0xabc000},
      {"Ab12", 0xab1200},
      {"12345678", 0x123456},
      {"12zz", 0x120000},
      {"zzzz", 0x000000},
    };
    for (const auto& c : cases) {
      ResetAll();
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);

      const uint32_t start = 1000;
      const uint32_t utcBase = 1700000000;
      auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
      log.RecordBoot(start, 0, false, c.hash);
      log.Tick(clockAt(start), 0, true);
      log.Tick(clockAt(start + 30), 0, true);
      const auto clock = clockAt(start + 30);
      assert(log.WorkDue(clock, true));
      log.Work(fs, clock, 0);
      log.OnPhoneRequest();
      assert(log.WorkDue(clock, true));
      log.Work(fs, clock, 253);
      assert(log.PageSize() == 15);
      const ParsedPage page = ParsePage(log.Page(), log.PageSize());
      assert(page.records.size() == 1);
      assert(page.records[0].epoch == (0x80000000u | c.commit));
    }
  }

  void testHrCounterRowsFormat() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, true);
    log.Tick(clockAt(start + 30), 0, true);

    for (uint32_t i = 0; i < 1; ++i)
      log.CountForeground(HealthLog::HrCounter::Accepted);
    for (uint32_t i = 0; i < 258; ++i)
      log.CountForeground(HealthLog::HrCounter::NoPeak);
    for (uint32_t i = 0; i < 3; ++i)
      log.CountForeground(HealthLog::HrCounter::Ambiguous);
    for (uint32_t i = 0; i < 4; ++i)
      log.CountForeground(HealthLog::HrCounter::NotEnoughData);
    for (uint32_t i = 0; i < 5; ++i)
      log.CountForeground(HealthLog::HrCounter::SensorReset);
    for (uint32_t i = 0; i < 6; ++i)
      log.CountForeground(HealthLog::HrCounter::HoldExpired);

    log.OnBackgroundMeasurementFinished(60);
    log.Tick(clockAt(start + 60), 10, true);
    const auto clock = clockAt(start + 60);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);

    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 8 + 4 * 7);
    const ParsedPage page = ParsePage(log.Page(), log.PageSize());
    assert(page.count == 4);
    assert(page.records[0].epoch == utcBase + 60);
    assert(page.records[0].bpm == 60);
    assert(page.records[0].steps == 10);

    const uint8_t* row0 = log.Page() + 8 + 7;
    const uint8_t* row1 = row0 + 7;
    const uint8_t* row2 = row1 + 7;
    assert(ReadU32(row0) == 0xC0000001u); // pair 0: Accepted=1, NoPeak=258
    assert(row0[4] == 0x02 && row0[5] == 0x01 && row0[6] == 0x00);
    assert(ReadU32(row1) == 0xC1000003u); // pair 1: Ambiguous=3, NotEnoughData=4
    assert(row1[4] == 4 && row1[5] == 0 && row1[6] == 0);
    assert(ReadU32(row2) == 0xC2000005u); // pair 2: SensorReset=5, HoldExpired=6
    assert(row2[4] == 6 && row2[5] == 0 && row2[6] == 0);
  }

  void testHrCountersNoRowsWhenZeroOrUnchanged() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, true);
    log.Tick(clockAt(start + 30), 0, true);

    // Zero counters: only the sample row is written.
    log.OnBackgroundMeasurementFinished(60);
    log.Tick(clockAt(start + 60), 10, true);
    auto clock = clockAt(start + 60);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 0);
    auto got = Flatten(DrainPages(fs, log, 256, clock));
    assert(got.size() == 1);
    assert(got[0].bpm == 60 && got[0].steps == 10);

    // Changed counters ride along with the next pending sample row.
    log.CountForeground(HealthLog::HrCounter::Accepted);
    log.OnBackgroundMeasurementFinished(61);
    log.Tick(clockAt(start + 120), 20, true);
    clock = clockAt(start + 120);
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 0);
    got = Flatten(DrainPages(fs, log, 256, clock));
    assert(got.size() == 4);
    assert(got[0].bpm == 61 && got[0].steps == 10);
    assert(got[1].epoch == 0xC0000001u);

    // Unchanged counters: a new request yields no fresh counter rows.
    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 8);
    const ParsedPage empty = ParsePage(log.Page(), log.PageSize());
    assert(empty.count == 0 && empty.remaining == 0);
  }

  void testHrCountersRequestWithNoPendingSamples() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };
    log.Tick(clockAt(start), 0, true);
    log.Tick(clockAt(start + 30), 0, true);
    const auto clock = clockAt(start + 30);

    // No pending sample rows at all, only changed foreground counters.
    log.CountForeground(HealthLog::HrCounter::Accepted);
    log.CountForeground(HealthLog::HrCounter::NoPeak);
    log.CountForeground(HealthLog::HrCounter::Ambiguous);
    log.CountForeground(HealthLog::HrCounter::NotEnoughData);
    log.CountForeground(HealthLog::HrCounter::SensorReset);
    log.CountForeground(HealthLog::HrCounter::HoldExpired);

    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(log.PageSize() == 8 + 3 * 7);
    const ParsedPage page = ParsePage(log.Page(), log.PageSize());
    assert(page.count == 3 && page.token == 3 && page.remaining == 0);
    assert(page.records[0].epoch == 0xC0000001u);
    assert(page.records[1].epoch == 0xC1000001u);
    assert(page.records[2].epoch == 0xC2000001u);

    lfs_info info {};
    assert(fs.Stat("/hrlog/00000000", &info) >= 0);
    assert(info.size == 3 * 8);

    // A later request with unchanged counters does not write the snapshot again.
    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 253);
    assert(fs.Stat("/hrlog/00000000", &info) >= 0);
    assert(info.size == 3 * 8);
  }

  void testHrCountersSplitAcrossSegment() {
    ResetAll();
    FS fs;
    fs.Init();
    HealthLog log;
    log.Load(fs);

    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;
    const auto expected = GenerateRecords(fs, log, 511, start, utcBase);
    const auto clock = HealthLog::Clock {start + 511 * 600, utcBase + 511 * 600, true};

    lfs_info info {};
    assert(fs.Stat("/hrlog/00000000", &info) >= 0);
    assert(info.size == 511 * 8);

    log.CountForeground(HealthLog::HrCounter::Accepted);
    log.CountForeground(HealthLog::HrCounter::NoPeak);
    log.CountForeground(HealthLog::HrCounter::Ambiguous);
    log.CountForeground(HealthLog::HrCounter::NotEnoughData);
    log.CountForeground(HealthLog::HrCounter::SensorReset);
    log.CountForeground(HealthLog::HrCounter::HoldExpired);

    log.OnPhoneRequest();
    assert(log.WorkDue(clock, true));
    log.Work(fs, clock, 0);

    // First row fills the existing 512-record segment; the other two start the next one.
    assert(fs.Stat("/hrlog/00000000", &info) >= 0);
    assert(info.size == 512 * 8);
    assert(fs.Stat("/hrlog/00000200", &info) >= 0);
    assert(info.size == 2 * 8);

    const auto got = Flatten(DrainPages(fs, log, 256, clock));
    assert(got.size() == 511 + 3);
    for (size_t i = 0; i < expected.size(); ++i) {
      assert(RecEq(got[i], expected[i]));
    }
    assert(got[511].epoch == 0xC0000001u);
    assert((got[511].bpm | (got[511].steps << 8)) == 1);
    assert(got[512].epoch == 0xC1000001u);
    assert((got[512].bpm | (got[512].steps << 8)) == 1);
    assert(got[513].epoch == 0xC2000001u);
    assert((got[513].bpm | (got[513].steps << 8)) == 1);
  }

  void PrintEraseRates() {
    const uint32_t days = 7;
    const uint32_t records = 144 * days;
    const uint32_t start = 1000;
    const uint32_t utcBase = 1700000000;

    auto clockAt = [&](uint32_t up) { return HealthLog::Clock {up, utcBase + (up - start), true}; };

    uint64_t disconnectedErases = 0;
    {
      ResetAll();
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      log.Tick(clockAt(start), 0, true);
      log.Tick(clockAt(start + 30), 0, true);
      ramDevice.ResetStats();
      for (uint32_t k = 1; k <= records; ++k) {
        const uint32_t up = start + k * 600;
        log.OnBackgroundMeasurementFinished(static_cast<uint8_t>(50 + (k % 100)));
        log.Tick(clockAt(up), k * 10, true);
        const auto clock = clockAt(up);
        assert(log.WorkDue(clock, true));
        log.Work(fs, clock, 253);
        assert(log.PageSize() == 0);
      }
      disconnectedErases = ramDevice.totalErases;
    }

    uint64_t connectedErases = 0;
    {
      ResetAll();
      FS fs;
      fs.Init();
      HealthLog log;
      log.Load(fs);
      log.Tick(clockAt(start), 0, true);
      log.Tick(clockAt(start + 30), 0, true);
      ramDevice.ResetStats();
      log.OnPhoneRequest();
      for (uint32_t k = 1; k <= records; ++k) {
        const uint32_t up = start + k * 600;
        log.OnBackgroundMeasurementFinished(static_cast<uint8_t>(50 + (k % 100)));
        log.Tick(clockAt(up), k * 10, true);
        const auto clock = clockAt(up);
        assert(log.WorkDue(clock, true));
        log.Work(fs, clock, 253);
        assert(log.PageSize() > 0);
        const ParsedPage page = ParsePage(log.Page(), log.PageSize());
        log.OnPhoneAck(page.token);
        assert(log.WorkDue(clock, true));
        log.Work(fs, clock, 253);
        assert(log.PageSize() == 0);
      }
      connectedErases = ramDevice.totalErases;
    }

    std::printf("erases/day at 144 records/day: disconnected=%.1f connected=%.1f\n",
                static_cast<double>(disconnectedErases) / days,
                static_cast<double>(connectedErases) / days);
  }
}

int main() {
  testPureBackgroundCadence();
  std::printf("PASS pure background cadence\n");
  testFailedBackground();
  std::printf("PASS failed background\n");
  testForegroundHour();
  std::printf("PASS 1h foreground -> 6 records\n");
  testStepsCarry();
  std::printf("PASS steps > 65535 carry\n");
  testClockUnsetThenSet();
  std::printf("PASS clock unset then set\n");
  testRebootKeepsRecords();
  std::printf("PASS reboot keeps records\n");
  testOverflowRetention();
  std::printf("PASS overflow retention\n");
  testPartialTailAndCorruptRecord();
  std::printf("PASS partial tail and corrupt record\n");
  testDrainMtu();
  std::printf("PASS drain MTU 256/23\n");
  testNoAckRedelivered();
  std::printf("PASS no-ack redelivery\n");
  testAckBeyondSentRejected();
  std::printf("PASS ack beyond sent rejected\n");
  testDuplicateAckNoPage();
  std::printf("PASS duplicate ack gives no page\n");
  testPartialAckThenReboot();
  std::printf("PASS partial ack then reboot\n");
  testFsFullDoesNotHang();
  std::printf("PASS FS full does not hang\n");
  testPowerCutDuringWrites();
  std::printf("PASS power cut during writes\n");
  testForegroundMedianSlots();
  std::printf("PASS foreground median of slots\n");
  testShortForegroundThenBackground();
  std::printf("PASS short foreground then background\n");
  testEarlyBackgroundClosesAtReading();
  std::printf("PASS early background closes at reading\n");
  testPowerCutDuringBoundaryAck();
  std::printf("PASS power cut during boundary ack\n");
  testPowerCutDuringFinalAck();
  std::printf("PASS power cut during final ack\n");
  testStreamingAppendPushes();
  std::printf("PASS streaming append push rules\n");
  testAllCorruptBacklog();
  std::printf("PASS all-corrupt backlog\n");
  testBootRowFormat();
  std::printf("PASS boot row format\n");
  testBootRowSurvivesPendingOverflow();
  std::printf("PASS boot row survives pending overflow\n");
  testBootCommitHashParsing();
  std::printf("PASS boot commit hash parsing\n");
  testHrCounterRowsFormat();
  std::printf("PASS counter row format\n");
  testHrCountersNoRowsWhenZeroOrUnchanged();
  std::printf("PASS counter rows absent when zero/unchanged\n");
  testHrCountersRequestWithNoPendingSamples();
  std::printf("PASS counter rows flushed on request with no pending\n");
  testHrCountersSplitAcrossSegment();
  std::printf("PASS counter snapshot split across segment\n");
  PrintEraseRates();
  return 0;
}
