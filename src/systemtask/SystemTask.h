#pragma once

#include <memory>

#include <FreeRTOS.h>
#include <queue.h>
#include <task.h>
#include <timers.h>
#include <heartratetask/HeartRateTask.h>
#include <components/settings/Settings.h>
#include <drivers/Bma421.h>
#include <drivers/PinMap.h>
#include <components/motion/MotionController.h>

#include "systemtask/SystemMonitor.h"
#include "components/ble/NimbleController.h"
#include "components/ble/NotificationManager.h"
#include "components/stopwatch/StopWatchController.h"
#include "components/alarm/AlarmController.h"
#include "components/fs/FS.h"
#include "touchhandler/TouchHandler.h"
#include "buttonhandler/ButtonHandler.h"
#include "buttonhandler/ButtonActions.h"

#ifdef PINETIME_IS_RECOVERY
  #include "displayapp/DisplayAppRecovery.h"
#else
  #include "components/settings/Settings.h"
  #include "displayapp/DisplayApp.h"
#endif

#include "drivers/Watchdog.h"
#include "systemtask/Messages.h"

#ifdef INFINITIME_POWER_LOG
#include "components/powerlog/PowerLog.h"
#endif

#ifdef INFINITIME_SON_BUILD
#include "components/persistence/PersistStore.h"
#endif

extern std::chrono::time_point<std::chrono::system_clock, std::chrono::nanoseconds> NoInit_BackUpTime;

namespace Pinetime {
  namespace Drivers {
    class Cst816S;
    class SpiMaster;
    class SpiNorFlash;
    class St7789;
    class TwiMaster;
    class Hrs3300;
  }

  namespace Controllers {
    class Battery;
    class TouchHandler;
    class ButtonHandler;
  }

  namespace System {
    class SystemTask {
    public:
      enum class SystemTaskState { Sleeping, Running, GoingToSleep, AODSleeping };
      SystemTask(Drivers::SpiMaster& spi,
                 Pinetime::Drivers::SpiNorFlash& spiNorFlash,
                 Drivers::TwiMaster& twiMaster,
                 Drivers::Cst816S& touchPanel,
                 Controllers::Battery& batteryController,
                 Controllers::Ble& bleController,
                 Controllers::DateTime& dateTimeController,
                 Controllers::StopWatchController& stopWatchController,
                 Controllers::AlarmController& alarmController,
                 Drivers::Watchdog& watchdog,
                 Pinetime::Controllers::NotificationManager& notificationManager,
                 Pinetime::Drivers::Hrs3300& heartRateSensor,
                 Pinetime::Controllers::MotionController& motionController,
                 Pinetime::Drivers::Bma421& motionSensor,
                 Controllers::Settings& settingsController,
                 Pinetime::Controllers::HeartRateController& heartRateController,
                 Pinetime::Applications::DisplayApp& displayApp,
                 Pinetime::Applications::HeartRateTask& heartRateApp,
                 Pinetime::Controllers::FS& fs,
                 Pinetime::Controllers::TouchHandler& touchHandler,
                 Pinetime::Controllers::ButtonHandler& buttonHandler);

      void Start();
      void PushMessage(Messages msg);

      bool IsSleepDisabled() {
        return wakeLocksHeld > 0;
      }

      Pinetime::Controllers::NimbleController& nimble() {
        return nimbleController;
      };

      Pinetime::Controllers::NotificationManager& GetNotificationManager() {
        return notificationManager;
      };

      Pinetime::Controllers::Settings& GetSettings() {
        return settingsController;
      };

      bool IsSleeping() const {
        return state != SystemTaskState::Running;
      }

#ifdef INFINITIME_SON_BUILD
      // Read-only for the simulator harness: asserts that PRIME released its wake lock.
      uint8_t WakeLocksHeld() const {
        return wakeLocksHeld;
      }

      // Called from the button GPIOTE ISR on every pin edge. Records the tick of the FIRST edge
      // since the last button event SystemTask processed, i.e. when the press physically began
      // (bounces after it are ignored). Single writer (ISR) / single consumer (SystemTask).
      void OnButtonEdgeFromISR(TickType_t tick) {
        if (!buttonEdgePending) {
          buttonEdgeTick = tick;
          buttonEdgePending = true;
        }
      }
#endif

    private:
      TaskHandle_t taskHandle;

      Pinetime::Drivers::SpiMaster& spi;
      Pinetime::Drivers::SpiNorFlash& spiNorFlash;
      Pinetime::Drivers::TwiMaster& twiMaster;
      Pinetime::Drivers::Cst816S& touchPanel;
      Pinetime::Controllers::Battery& batteryController;

      Pinetime::Controllers::Ble& bleController;
      Pinetime::Controllers::DateTime& dateTimeController;
      Pinetime::Controllers::StopWatchController& stopWatchController;
      Pinetime::Controllers::AlarmController& alarmController;
      QueueHandle_t systemTasksMsgQueue;
      Pinetime::Drivers::Watchdog& watchdog;
      Pinetime::Controllers::NotificationManager& notificationManager;
      Pinetime::Drivers::Hrs3300& heartRateSensor;
      Pinetime::Drivers::Bma421& motionSensor;
      Pinetime::Controllers::Settings& settingsController;
      Pinetime::Controllers::HeartRateController& heartRateController;
      Pinetime::Controllers::MotionController& motionController;

      Pinetime::Applications::DisplayApp& displayApp;
      Pinetime::Applications::HeartRateTask& heartRateApp;
      Pinetime::Controllers::FS& fs;
      Pinetime::Controllers::TouchHandler& touchHandler;
      Pinetime::Controllers::ButtonHandler& buttonHandler;
      Pinetime::Controllers::NimbleController nimbleController;

      static void Process(void* instance);
      void Work();
      bool isBleDiscoveryTimerRunning = false;
      uint8_t bleDiscoveryTimer = 0;
      TimerHandle_t measureBatteryTimer;
      uint8_t wakeLocksHeld = 0;
      SystemTaskState state = SystemTaskState::Running;

#ifdef INFINITIME_POWER_LOG
      // Battery-drain diagnostic (see components/powerlog/PowerLog.h). SystemTask owns the flash
      // sleep state, so it is also the only writer of /powerlog.csv.
      uint32_t powerLogPendingMs = 0;    // ms accumulated since the last R row was due
      bool powerLogFileTransfer = false; // BLE FS transfer in flight: never touch the flash
      bool powerLogFirmwareUpdate = false;
      void PowerLogFillContext(Controllers::PowerLogContext& context, uint32_t deferredS);
      void PowerLogWrite(bool flashAsleep, uint32_t deferredS);
#endif

      void HandleButtonAction(Controllers::ButtonActions action);
      bool fastWakeUpDone = false;
#ifdef INFINITIME_SON_BUILD
      volatile TickType_t buttonEdgeTick = 0;    // tick of the first edge of the unprocessed press
      volatile bool buttonEdgePending = false;   // an edge stamp is waiting to be consumed
      TickType_t awakeSince = 0;                 // tick of the last sleep->running transition (or boot)
      bool pressMayArm = false;                  // current press began settled; SystemTask-only state
      Controllers::PersistStore persistStore;
      bool persistRestoreDone = false;
      bool persistProvisional = false;      // saved records applied before the clock was set
      uint32_t persistProvisionalDay = 0;
      uint32_t persistProvisionalSteps = 0;
      uint32_t persistProvisionalTrip = 0;
      bool persistFirmwareUpdate = false;
      bool persistFileTransfer = false;
      void PersistCommit(TickType_t now, bool force = false);
#endif

      void GoToRunning();
      void GoToSleep();
      void UpdateMotion();
#ifdef INFINITIME_SON_BUILD
      uint32_t TodayKey();
#endif
      static constexpr TickType_t batteryMeasurementPeriod = pdMS_TO_TICKS(10 * 60 * 1000);

      SystemMonitor monitor;
    };
  }
}
