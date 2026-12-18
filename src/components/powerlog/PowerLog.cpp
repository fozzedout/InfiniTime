// Battery-drain diagnostic (see PowerLog.h). Compiled only with INFINITIME_POWER_LOG.
#ifdef INFINITIME_POWER_LOG

#include "components/powerlog/PowerLog.h"

#include <FreeRTOS.h>
#include <task.h>

#include <cstdio>
#include <cstring>

#include "components/fs/FS.h"

extern "C" {
// Fed from the FreeRTOS tickless-idle path (src/FreeRTOS/port_cmsis_systick.c), which cannot
// include this header: C linkage, declared extern there. RTC ticks are configTICK_RATE_HZ (1024 Hz).
volatile uint32_t powerlog_sleep_entries = 0;
volatile uint32_t powerlog_slept_rtc_ticks = 0;
}

namespace Pinetime {
  namespace Controllers {
    namespace {
      constexpr const char* fileName = "/powerlog.csv";
      constexpr const char* oldFileName = "/powerlog.old.csv";

      // Rotate before the file grows past this. 96 KiB is roughly two weeks of 15-minute rows.
      constexpr uint32_t maxFileSize = 96 * 1024;

      // The B row columns are named here; the R row columns by the next line.
      constexpr const char* headerComment = "# B,epoch,uptime_s,reset_reason,git\r\n";
      constexpr const char* headerColumns =
        "R,epoch,uptime_s,mv,pct,chg,pwr,sys_state,ms_run,ms_going,ms_sleep,ms_aod,mcu_sleeps,mcu_slept_ticks,"
        "wakes,w_button,w_touch,w_motion,w_notif,w_alarm,w_chime,w_charge,w_ble,w_lock,w_other,locks_now,locks_max,"
        "touch_irq,btn_evt,hr_state,hr_on_ms,hr_starts,hr_bg_starts,hr_ok,ble_conn,ms_ble_conn,ble_connects,"
        "ble_disconnects,ble_adv,ble_fast_adv,ble_updates,ble_itvl,ble_latency,ble_sup_to,ble_ntx,motor,set_aod,"
        "set_wake_bits,touch_awake_in_sleep,set_hr_bg_s,set_chime,set_notif,set_timeout_ms,set_ble_radio,deferred_s\r\n";

      // Only SystemTask writes the file (it owns the SPI/flash sleep state and its own 1400-byte
      // stack), so one static line buffer and one static file handle are enough. Both live in
      // .bss: no heap, no task stack.
      char lineBuffer[PowerLog::RowBufferSize];
      lfs_file_t logFile;

      // Namespace-scope, so it is constant-initialized: no __cxa_guard on the first call.
      PowerLog powerLog;

      uint32_t TicksToMs(uint32_t ticks) {
        return static_cast<uint32_t>((static_cast<uint64_t>(ticks) * 1000u) / configTICK_RATE_HZ);
      }

      int AppendText(FS& fs, const char* text) {
        if (fs.FileOpen(&logFile, fileName, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_APPEND) != LFS_ERR_OK) {
          return -1;
        }
        const int written = fs.FileWrite(&logFile, reinterpret_cast<const uint8_t*>(text), strlen(text));
        const int closed = fs.FileClose(&logFile);
        return (written < 0) ? written : closed;
      }

      // Creates the file with its header (first boot, or right after a rotation).
      bool CreateWithHeader(FS& fs) {
        if (fs.FileOpen(&logFile, fileName, LFS_O_WRONLY | LFS_O_CREAT) != LFS_ERR_OK) {
          return false;
        }
        fs.FileWrite(&logFile, reinterpret_cast<const uint8_t*>(headerComment), strlen(headerComment));
        fs.FileWrite(&logFile, reinterpret_cast<const uint8_t*>(headerColumns), strlen(headerColumns));
        return fs.FileClose(&logFile) == LFS_ERR_OK;
      }
    }

    PowerLog& PowerLogInstance() {
      return powerLog;
    }

    void PowerLog::CountWake() {
      const uint32_t cause = static_cast<uint32_t>(pendingWakeCause);
      if (cause < static_cast<uint32_t>(WakeCause::NumCauses)) {
        wakes[cause] = wakes[cause] + 1;
      }
      wakeTotal = wakeTotal + 1;
      pendingWakeCause = WakeCause::Other;
    }

    void PowerLog::AddStateTime(uint8_t sysState, uint32_t ms) {
      // SystemTaskState order: Sleeping, Running, GoingToSleep, AODSleeping.
      switch (sysState) {
        case 0:
          msSleeping = msSleeping + ms;
          break;
        case 1:
          msRunning = msRunning + ms;
          break;
        case 2:
          msGoingToSleep = msGoingToSleep + ms;
          break;
        case 3:
          msAodSleeping = msAodSleeping + ms;
          break;
        default:
          break;
      }
    }

    int PowerLog::Boot(FS& fs, const PowerLogContext& ctx, const char* resetReason, const char* gitHash) {
      lfs_info info {};
      if (fs.Stat(fileName, &info) != LFS_ERR_OK) {
        if (!CreateWithHeader(fs)) {
          return -1;
        }
      }
      const int length = snprintf(lineBuffer,
                                  sizeof(lineBuffer),
                                  "B,%lu,%lu,%s,%s\r\n",
                                  static_cast<unsigned long>(ctx.epoch),
                                  static_cast<unsigned long>(ctx.uptimeS),
                                  resetReason,
                                  gitHash);
      if (length <= 0) {
        return -1;
      }
      return AppendText(fs, lineBuffer);
    }

    int PowerLog::Record(FS& fs, const PowerLogContext& ctx) {
      lfs_info info {};
      if (fs.Stat(fileName, &info) != LFS_ERR_OK) {
        // Missing (first write, or deleted over BLE): recreate it with the header.
        if (!CreateWithHeader(fs)) {
          return -1;
        }
      } else if (info.size > maxFileSize) {
        fs.FileDelete(oldFileName);
        if (fs.Rename(fileName, oldFileName) == LFS_ERR_OK) {
          CreateWithHeader(fs);
        }
      }

      // Sensor-on time still running at record time, so the column is up to date in every row.
      uint32_t hrTicks = hrOnTicks;
      if (hrMeasuring) {
        hrTicks += xTaskGetTickCount() - hrStartTick;
      }

      const int length = snprintf(
        lineBuffer,
        sizeof(lineBuffer),
        "R,%lu,%lu,%lu,%lu,%lu,%lu,%lu,"
        "%lu,%lu,%lu,%lu,%lu,%lu,"
        "%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,"
        "%lu,%lu,%lu,%lu,"
        "%lu,%lu,%lu,%lu,%lu,"
        "%lu,%lu,%lu,%lu,%lu,%lu,%lu,"
        "%lu,%lu,%lu,%lu,"
        "%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,"
        "\r\n",
        static_cast<unsigned long>(ctx.epoch),
        static_cast<unsigned long>(ctx.uptimeS),
        static_cast<unsigned long>(ctx.millivolts),
        static_cast<unsigned long>(ctx.percent),
        static_cast<unsigned long>(ctx.charging ? 1u : 0u),
        static_cast<unsigned long>(ctx.powerPresent ? 1u : 0u),
        static_cast<unsigned long>(ctx.systemState),
        static_cast<unsigned long>(msRunning),
        static_cast<unsigned long>(msGoingToSleep),
        static_cast<unsigned long>(msSleeping),
        static_cast<unsigned long>(msAodSleeping),
        static_cast<unsigned long>(powerlog_sleep_entries),
        static_cast<unsigned long>(powerlog_slept_rtc_ticks),
        static_cast<unsigned long>(wakeTotal),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::Button)]),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::Touch)]),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::Motion)]),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::Notification)]),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::Alarm)]),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::Chime)]),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::Charging)]),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::Ble)]),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::WakeLock)]),
        static_cast<unsigned long>(wakes[static_cast<uint32_t>(WakeCause::Other)]),
        static_cast<unsigned long>(ctx.locksNow),
        static_cast<unsigned long>(locksMax),
        static_cast<unsigned long>(touchIrqs),
        static_cast<unsigned long>(buttonEvents),
        static_cast<unsigned long>(hrState),
        static_cast<unsigned long>(TicksToMs(hrTicks)),
        static_cast<unsigned long>(hrStarts),
        static_cast<unsigned long>(hrBgStarts),
        static_cast<unsigned long>(hrOk),
        static_cast<unsigned long>(ctx.bleConnected ? 1u : 0u),
        static_cast<unsigned long>(msBleConnected),
        static_cast<unsigned long>(bleConnects),
        static_cast<unsigned long>(bleDisconnects),
        static_cast<unsigned long>(bleAdv),
        static_cast<unsigned long>(bleFastAdv),
        static_cast<unsigned long>(bleUpdates),
        static_cast<unsigned long>(bleItvl),
        static_cast<unsigned long>(bleLatency),
        static_cast<unsigned long>(bleSupTo),
        static_cast<unsigned long>(bleNtx),
        static_cast<unsigned long>(motorRuns),
        static_cast<unsigned long>(ctx.setAod ? 1u : 0u),
        static_cast<unsigned long>(ctx.setWakeBits),
        static_cast<unsigned long>(ctx.touchAwakeInSleep ? 1u : 0u),
        static_cast<unsigned long>(ctx.setHrBgS),
        static_cast<unsigned long>(ctx.setChime),
        static_cast<unsigned long>(ctx.setNotif),
        static_cast<unsigned long>(ctx.setScreenTimeoutMs),
        static_cast<unsigned long>(ctx.setBleRadio ? 1u : 0u),
        static_cast<unsigned long>(ctx.deferredS));
      if (length <= 0) {
        return -1;
      }
      return AppendText(fs, lineBuffer);
    }
  }
}

#endif
