#pragma once

// Battery-drain diagnostic (CMake option INFINITIME_POWER_LOG, OFF by default).
//
// Release builds have NRF_LOG_ENABLED 0 and the watch has no SWD probe, so the only way to see
// what costs battery is to write cumulative counters to a file in littlefs (/powerlog.csv) and
// read it back later over the BLE FS service. The whole component compiles away when the option
// is off: every use is inside `#ifdef INFINITIME_POWER_LOG` and the source file is only added to
// the build through a generator expression.

#ifdef INFINITIME_POWER_LOG

#include <cstdint>

namespace Pinetime {
  namespace Controllers {
    class FS;

    // Why SystemTask left the sleeping state. Counted only on real sleep->running transitions.
    enum class WakeCause : uint8_t {
      Button = 0,
      Touch,
      Motion,
      Notification,
      Alarm,
      Chime,
      Charging,
      Ble,
      WakeLock,
      Other,
      NumCauses
    };

    // What SystemTask knows and PowerLog cannot read for itself. Filled in by SystemTask, which
    // owns the references to battery/settings/BLE/dateTime/FS.
    struct PowerLogContext {
      uint32_t epoch = 0;              // dateTimeController.CurrentDateTime(), seconds since epoch
      uint32_t uptimeS = 0;            // dateTimeController.Uptime(), seconds since boot
      uint16_t millivolts = 0;         // batteryController.Voltage()
      uint8_t percent = 0;             // batteryController.PercentRemaining()
      bool charging = false;           // batteryController.IsCharging()
      bool powerPresent = false;       // batteryController.IsPowerPresent()
      uint8_t systemState = 0;         // SystemTask::SystemTaskState as an integer
      bool bleConnected = false;       // bleController.IsConnected()
      uint32_t locksNow = 0;           // SystemTask::wakeLocksHeld at record time
      uint32_t deferredS = 0;          // how late this row was written, seconds
      bool setAod = false;             // Settings::GetAlwaysOnDisplaySetting() (raw setting)
      uint32_t setWakeBits = 0;        // Settings::getWakeUpModes() bitset as an integer
      bool touchAwakeInSleep = false;  // DoubleTap wake mode: touch panel stays awake in sleep
      uint32_t setHrBgS = 0;           // HR background interval, raw seconds (65535 = off)
      uint8_t setChime = 0;            // Settings::GetChimeOption()
      uint8_t setNotif = 0;            // Settings::GetNotificationStatus()
      uint32_t setScreenTimeoutMs = 0; // Settings::GetScreenTimeOut()
      bool setBleRadio = false;        // Settings::GetBleRadioEnabled()
    };

    // Cumulative counters since boot. Every counter has exactly one writer task, so plain volatile
    // fields are enough: nothing is ever reset and the analysis diffs consecutive rows.
    class PowerLog {
    public:
      static constexpr uint32_t RecordPeriodMinutes = 15;
      // One R row is 55 values; with every column at its 10-digit maximum the line is 597 bytes, so
      // 640 can never truncate. The buffer is a single static in PowerLog.cpp (no task stack, no heap).
      static constexpr uint32_t RowBufferSize = 640;

      // Fed by SystemTask.
      volatile uint32_t wakes[static_cast<uint32_t>(WakeCause::NumCauses)] = {};
      volatile uint32_t wakeTotal = 0;
      volatile uint32_t msRunning = 0;
      volatile uint32_t msGoingToSleep = 0;
      volatile uint32_t msSleeping = 0;
      volatile uint32_t msAodSleeping = 0;
      volatile uint32_t msBleConnected = 0;
      volatile uint32_t locksMax = 0;
      volatile uint32_t touchIrqs = 0;
      volatile uint32_t buttonEvents = 0;

      // Fed by HeartRateTask.
      volatile uint8_t hrState = 0;
      volatile uint32_t hrOnTicks = 0;
      volatile uint32_t hrStartTick = 0;
      volatile bool hrMeasuring = false;
      volatile uint32_t hrStarts = 0;
      volatile uint32_t hrBgStarts = 0;
      volatile uint32_t hrOk = 0;

      // Fed by the Nimble GAP callback / advertising path.
      volatile uint32_t bleConnects = 0;
      volatile uint32_t bleDisconnects = 0;
      volatile uint32_t bleAdv = 0;
      volatile uint32_t bleFastAdv = 0;
      volatile uint32_t bleUpdates = 0;
      volatile uint32_t bleNtx = 0;
      volatile uint32_t bleItvl = 0;    // 1.25 ms units
      volatile uint32_t bleLatency = 0; // connection events
      volatile uint32_t bleSupTo = 0;   // 10 ms units

      // Fed by the motor controller. The motor blocks other tasks, so this is a real cost.
      volatile uint32_t motorRuns = 0;

      void SetPendingWakeCause(WakeCause cause) {
        pendingWakeCause = cause;
      }

      void ClearPendingWakeCause() {
        pendingWakeCause = WakeCause::Other;
      }

      // SystemTask only: called where SystemTask::wakeLocksHeld is incremented.
      void LocksHeld(uint32_t held) {
        if (held > locksMax) {
          locksMax = held;
        }
      }

      // SystemTask only, after a real sleep->running transition.
      void CountWake();

      // sysState is PowerLog::SysState as an integer (SystemTaskState order).
      void AddStateTime(uint8_t sysState, uint32_t ms);

      // Appends the boot row, creating /powerlog.csv with its header when the file is missing.
      int Boot(FS& fs, const PowerLogContext& ctx, const char* resetReason, const char* gitHash);

      // Appends one counter row, rotating the file first when it got too big.
      int Record(FS& fs, const PowerLogContext& ctx);

    private:
      WakeCause pendingWakeCause = WakeCause::Other;
    };

    PowerLog& PowerLogInstance();
  }
}

#endif
