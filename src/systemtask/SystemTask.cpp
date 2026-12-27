#include "systemtask/SystemTask.h"
#include <hal/nrf_rtc.h>
#include <libraries/gpiote/app_gpiote.h>
#include <libraries/log/nrf_log.h>
#include "BootloaderVersion.h"
#include "components/battery/BatteryController.h"
#include "components/ble/BleController.h"
#if defined(INFINITIME_DAD_BUILD) || defined(INFINITIME_SON_BUILD)
#include "components/heartrate/HeartRateController.h"
#endif
#include "displayapp/TouchEvents.h"
#include "drivers/Cst816s.h"
#include "drivers/St7789.h"
#include "drivers/InternalFlash.h"
#include "drivers/SpiMaster.h"
#include "drivers/SpiNorFlash.h"
#include "drivers/TwiMaster.h"
#include "drivers/Hrs3300.h"
#include "drivers/PinMap.h"
#include "main.h"
#include "BootErrors.h"
#ifdef INFINITIME_SON_BUILD
#include "Version.h"
#include "components/datetime/DateTimeController.h"
#include "components/firmwarevalidator/FirmwareValidator.h"
#include <chrono>
#endif

#ifdef INFINITIME_POWER_LOG
#include "Version.h"
#include "components/datetime/DateTimeController.h"
#endif

#include <memory>

using namespace Pinetime::System;

#ifdef INFINITIME_POWER_LOG
using Pinetime::Controllers::PowerLogContext;
using Pinetime::Controllers::PowerLogInstance;
using Pinetime::Controllers::WakeCause;

namespace {
  inline uint32_t TicksToMs(TickType_t ticks) {
    return static_cast<uint32_t>((static_cast<uint64_t>(ticks) * 1000u) / configTICK_RATE_HZ);
  }
}
#endif

namespace {
  inline bool in_isr() {
    return (SCB->ICSR & SCB_ICSR_VECTACTIVE_Msk) != 0;
  }
}

void MeasureBatteryTimerCallback(TimerHandle_t xTimer) {
  auto* sysTask = static_cast<SystemTask*>(pvTimerGetTimerID(xTimer));
  sysTask->PushMessage(Pinetime::System::Messages::MeasureBatteryTimerExpired);
}

SystemTask::SystemTask(Drivers::SpiMaster& spi,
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
                       Pinetime::Controllers::ButtonHandler& buttonHandler)
  : spi {spi},
    spiNorFlash {spiNorFlash},
    twiMaster {twiMaster},
    touchPanel {touchPanel},
    batteryController {batteryController},
    bleController {bleController},
    dateTimeController {dateTimeController},
    stopWatchController {stopWatchController},
    alarmController {alarmController},
    watchdog {watchdog},
    notificationManager {notificationManager},
    heartRateSensor {heartRateSensor},
    motionSensor {motionSensor},
    settingsController {settingsController},
    heartRateController {heartRateController},
    motionController {motionController},
    displayApp {displayApp},
    heartRateApp(heartRateApp),
    fs {fs},
    touchHandler {touchHandler},
    buttonHandler {buttonHandler},
    nimbleController(*this,
                     bleController,
                     dateTimeController,
                     notificationManager,
                     batteryController,
                     spiNorFlash,
                     heartRateController,
                     motionController,
                     fs
#ifdef INFINITIME_SON_BUILD
                     ,
                     healthLog
#endif
                     ) {
}

void SystemTask::Start() {
  systemTasksMsgQueue = xQueueCreate(10, 1);
#ifdef INFINITIME_SON_BUILD
  // 700 words: with LTO, Work() plus a littlefs write (PersistCommit, health log) needs up to about 1.9 KB, and an
  // overflow lands in the message queue allocated just before it and ends as a watchdog reset.
  constexpr uint16_t stackWords = 700;
#else
  constexpr uint16_t stackWords = 350;
#endif
  if (pdPASS != xTaskCreate(SystemTask::Process, "MAIN", stackWords, this, 1, &taskHandle)) {
    APP_ERROR_HANDLER(NRF_ERROR_NO_MEM);
  }
}

void SystemTask::Process(void* instance) {
  auto* app = static_cast<SystemTask*>(instance);
  NRF_LOG_INFO("systemtask task started!");
  app->Work();
}

void SystemTask::Work() {
  BootErrors bootError = BootErrors::None;

  watchdog.Setup(7, Drivers::Watchdog::SleepBehaviour::Run, Drivers::Watchdog::HaltBehaviour::Pause);
  watchdog.Start();
  NRF_LOG_INFO("Last reset reason : %s", Pinetime::Drivers::ResetReasonToString(watchdog.GetResetReason()));
  if (!nrfx_gpiote_is_init()) {
    nrfx_gpiote_init();
  }

  spi.Init();
  spiNorFlash.Init();
  spiNorFlash.Wakeup();

  fs.Init();

  nimbleController.Init();

  twiMaster.Init();
  /*
   * TODO We disable this warning message until we ensure it won't be displayed
   * on legitimate PineTime equipped with a compatible touch controller.
   * (some users reported false positive). See https://github.com/InfiniTimeOrg/InfiniTime/issues/763
  if (!touchPanel.Init()) {
    bootError = BootErrors::TouchController;
  }
   */
  touchPanel.Init();
  dateTimeController.Register(this);
  batteryController.Register(this);
  motionSensor.SoftReset();
  alarmController.Init(this);

  // Reset the TWI device because the motion sensor chip most probably crashed it...
  twiMaster.Sleep();
  twiMaster.Init();

  motionSensor.Init();
  motionController.Init(motionSensor.DeviceType());
  settingsController.Init();
#ifdef INFINITIME_SON_BUILD
  persistStore.Load(fs);
  healthLog.Load(fs);
  if constexpr (Controllers::Settings::healthLogEnabled) {
    static_assert(static_cast<uint8_t>(Pinetime::Drivers::Watchdog::ResetReason::HardReset) == 8,
                  "Reset reason numbers are stored on flash");
    // Watchdog::Setup() read and cleared RESETREAS once; GetResetReason() returns the stored value.
    healthLog.RecordBoot(HealthLogClock().uptime,
                         static_cast<uint8_t>(watchdog.GetResetReason()),
                         Controllers::FirmwareValidator {}.IsValidated(),
                         Pinetime::Version::GitCommitHash());
  }
#endif
#ifdef INFINITIME_POWER_LOG
  {
    // Boot row of the battery-drain log. The reset reason tells a watchdog/brown-out death from a
    // plain power-off; every counter starts again from zero in the next row.
    PowerLogContext context;
    PowerLogFillContext(context, 0);
    PowerLogInstance().Boot(fs,
                            context,
                            Pinetime::Drivers::ResetReasonToString(watchdog.GetResetReason()),
                            Pinetime::Version::GitCommitHash());
  }
#endif

  displayApp.Register(this);
  displayApp.Register(&nimbleController.weather());
  displayApp.Register(&nimbleController.music());
  displayApp.Register(&nimbleController.navigation());
  displayApp.Start(bootError);

  heartRateSensor.Init();
  heartRateSensor.Disable();
#ifdef INFINITIME_SON_BUILD
  heartRateController.SetHealthLog(&healthLog);
#endif
  heartRateApp.Start();
#if defined(INFINITIME_DAD_BUILD) || defined(INFINITIME_SON_BUILD)
  // The face shows a heart rate straight after boot instead of waiting for the HR app.
  heartRateController.Enable();
#endif

  buttonHandler.Init(this);

  // Setup Interrupts
  nrfx_gpiote_in_config_t pinConfig;
  pinConfig.skip_gpio_setup = false;
  pinConfig.hi_accuracy = false;
  pinConfig.is_watcher = false;

  // Button
  nrf_gpio_cfg_output(PinMap::ButtonEnable);
  nrf_gpio_pin_set(PinMap::ButtonEnable);
  pinConfig.sense = NRF_GPIOTE_POLARITY_TOGGLE;
  pinConfig.pull = NRF_GPIO_PIN_PULLDOWN;
  nrfx_gpiote_in_init(PinMap::Button, &pinConfig, nrfx_gpiote_evt_handler);
  nrfx_gpiote_in_event_enable(PinMap::Button, true);

  // Touchscreen
  pinConfig.sense = NRF_GPIOTE_POLARITY_HITOLO;
  pinConfig.pull = NRF_GPIO_PIN_PULLUP;
  nrfx_gpiote_in_init(PinMap::Cst816sIrq, &pinConfig, nrfx_gpiote_evt_handler);
  nrfx_gpiote_in_event_enable(PinMap::Cst816sIrq, true);

  // Power present
  pinConfig.sense = NRF_GPIOTE_POLARITY_TOGGLE;
  pinConfig.pull = NRF_GPIO_PIN_NOPULL;
  nrfx_gpiote_in_init(PinMap::PowerPresent, &pinConfig, nrfx_gpiote_evt_handler);
  nrfx_gpiote_in_event_enable(PinMap::PowerPresent, true);

  batteryController.MeasureVoltage();

  measureBatteryTimer = xTimerCreate("measureBattery", batteryMeasurementPeriod, pdTRUE, this, MeasureBatteryTimerCallback);
  xTimerStart(measureBatteryTimer, portMAX_DELAY);

  constexpr TickType_t stateUpdatePeriod = pdMS_TO_TICKS(100);
  // Stores when the state (motion, watchdog, time persistence etc) was last updated
  // If there are many events being received by the message queue, this prevents
  // having to update motion etc after every single event, which is bad
  // for efficiency and for motion wake algorithms which expect motion readings
  // to be 100ms apart
  TickType_t lastStateUpdate = xTaskGetTickCount() - stateUpdatePeriod; // Force immediate run
  TickType_t elapsed;

#pragma clang diagnostic push
#pragma ide diagnostic ignored "EndlessLoop"
  while (true) {
    Messages msg;

    elapsed = xTaskGetTickCount() - lastStateUpdate;
    TickType_t waitTime;
    if (elapsed >= stateUpdatePeriod) {
      waitTime = 0;
    } else {
      waitTime = stateUpdatePeriod - elapsed;
    }
    if (xQueueReceive(systemTasksMsgQueue, &msg, waitTime) == pdTRUE) {
      switch (msg) {
        case Messages::EnableSleeping:
          wakeLocksHeld--;
          break;
        case Messages::DisableSleeping:
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().SetPendingWakeCause(WakeCause::WakeLock);
#endif
          GoToRunning();
          wakeLocksHeld++;
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().LocksHeld(wakeLocksHeld);
#endif
          break;
        case Messages::GoToRunning:
          GoToRunning();
          break;
        case Messages::GoToSleep:
          GoToSleep();
          break;
        case Messages::OnNewTime:
          if (alarmController.AnyAlarmEnabled()) {
            alarmController.ScheduleNextAlarm();
          }
          break;
        case Messages::OnNewNotification:
          if (settingsController.GetNotificationStatus() == Pinetime::Controllers::Settings::Notification::On) {
            if (IsSleeping()) {
#ifdef INFINITIME_POWER_LOG
              PowerLogInstance().SetPendingWakeCause(WakeCause::Notification);
#endif
              GoToRunning();
            }
            displayApp.PushMessage(Pinetime::Applications::Display::Messages::NewNotification);
          }
          break;
        case Messages::SetOffAlarm:
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().SetPendingWakeCause(WakeCause::Alarm);
#endif
          GoToRunning();
          displayApp.PushMessage(Pinetime::Applications::Display::Messages::AlarmTriggered);
          break;
        case Messages::BleConnected:
          displayApp.PushMessage(Pinetime::Applications::Display::Messages::NotifyDeviceActivity);
          isBleDiscoveryTimerRunning = true;
          bleDiscoveryTimer = 5;
          break;
        case Messages::BleFirmwareUpdateStarted:
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().SetPendingWakeCause(WakeCause::Ble);
          powerLogFirmwareUpdate = true;
#endif
#ifdef INFINITIME_SON_BUILD
          persistFirmwareUpdate = true;
#endif
          GoToRunning();
          wakeLocksHeld++;
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().LocksHeld(wakeLocksHeld);
#endif
          displayApp.PushMessage(Pinetime::Applications::Display::Messages::BleFirmwareUpdateStarted);
          break;
        case Messages::BleFirmwareUpdateFinished:
#ifdef INFINITIME_POWER_LOG
          powerLogFirmwareUpdate = false;
#endif
#ifdef INFINITIME_SON_BUILD
          persistFirmwareUpdate = false;
#endif
          if (bleController.State() == Pinetime::Controllers::Ble::FirmwareUpdateStates::Validated) {
#ifdef INFINITIME_SON_BUILD
            if (persistRestoreDone) {
              persistStore.SetU32(Controllers::PersistStore::RecordId::DayKey, TodayKey());
              persistStore.SetU32(Controllers::PersistStore::RecordId::Steps, motionController.NbSteps());
              persistStore.SetU32(Controllers::PersistStore::RecordId::TripSteps, motionController.GetTripSteps());
              persistStore.SetU32(Controllers::PersistStore::RecordId::ActiveMinutes, motionController.ActiveMinutes());
              // Last save before the reset; the device is Running here, which is safe
              // because FS calls are serialised by the FS mutex.
              PersistCommit(xTaskGetTickCount(), true);
            }
            if constexpr (Controllers::Settings::healthLogEnabled) {
              healthLog.CloseAndFlush(fs, HealthLogClock(), motionController.TotalSteps());
            }
#endif
            NVIC_SystemReset();
          }
          wakeLocksHeld--;
          break;
        case Messages::StartFileTransfer:
          NRF_LOG_INFO("[systemtask] FS Started");
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().SetPendingWakeCause(WakeCause::Ble);
          powerLogFileTransfer = true;
#endif
#ifdef INFINITIME_SON_BUILD
          persistFileTransfer = true;
#endif
          GoToRunning();
          wakeLocksHeld++;
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().LocksHeld(wakeLocksHeld);
#endif
          // TODO add intent of fs access icon or something
          break;
        case Messages::StopFileTransfer:
#ifdef INFINITIME_POWER_LOG
          powerLogFileTransfer = false;
#endif
#ifdef INFINITIME_SON_BUILD
          persistFileTransfer = false;
#endif
          NRF_LOG_INFO("[systemtask] FS Stopped");
          wakeLocksHeld--;
          // TODO add intent of fs access icon or something
          break;
        case Messages::OnTouchEvent:
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().touchIrqs = PowerLogInstance().touchIrqs + 1;
#endif
          // Finish immediately if no new events
          if (!touchHandler.ProcessTouchInfo(touchPanel.GetTouchInfo())) {
            break;
          }
          if (state == SystemTaskState::Running) {
            displayApp.PushMessage(Pinetime::Applications::Display::Messages::TouchEvent);
          } else {
            // If asleep, check for touch panel wake triggers
            auto gesture = touchHandler.GestureGet();
            if (settingsController.GetNotificationStatus() != Controllers::Settings::Notification::Sleep &&
                gesture != Pinetime::Applications::TouchEvents::None &&
                ((gesture == Pinetime::Applications::TouchEvents::DoubleTap &&
                  settingsController.isWakeUpModeOn(Pinetime::Controllers::Settings::WakeUpMode::DoubleTap)) ||
                 (gesture == Pinetime::Applications::TouchEvents::Tap &&
                  settingsController.isWakeUpModeOn(Pinetime::Controllers::Settings::WakeUpMode::SingleTap)))) {
#ifdef INFINITIME_POWER_LOG
              PowerLogInstance().SetPendingWakeCause(WakeCause::Touch);
#endif
              GoToRunning();
            }
          }
          break;
        case Messages::HandleButtonEvent: {
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().buttonEvents = PowerLogInstance().buttonEvents + 1;
#endif
          Controllers::ButtonActions action = Controllers::ButtonActions::None;
          if (nrf_gpio_pin_read(Pinetime::PinMap::Button) == 0) {
            action = buttonHandler.HandleEvent(Controllers::ButtonHandler::Events::Release);
          } else {
            action = buttonHandler.HandleEvent(Controllers::ButtonHandler::Events::Press);
            // This is for faster wakeup, sacrificing special longpress and doubleclick handling while sleeping
            if (IsSleeping()) {
              fastWakeUpDone = true;
#ifdef INFINITIME_POWER_LOG
              PowerLogInstance().SetPendingWakeCause(WakeCause::Button);
#endif
              GoToRunning();
              break;
            }
          }
          HandleButtonAction(action);
        } break;
        case Messages::HandleButtonTimerEvent: {
          auto action = buttonHandler.HandleEvent(Controllers::ButtonHandler::Events::Timer);
          HandleButtonAction(action);
        } break;
        case Messages::OnDisplayTaskSleeping:
        case Messages::OnDisplayTaskAOD:
          // The state was set to GoingToSleep when GoToSleep() was called
          // If the state is no longer GoingToSleep, we have since transitioned back to Running
          // In this case absorb the OnDisplayTaskSleeping/AOD
          // as DisplayApp is about to receive GoToRunning
          if (state != SystemTaskState::GoingToSleep) {
            break;
          }

          // Must keep SPI and flash awake when still updating the display for always on
          if (msg == Messages::OnDisplayTaskSleeping) {
            if (BootloaderVersion::IsValid()) {
              // First versions of the bootloader do not expose their version and cannot initialize the SPI NOR FLASH
              // if it's in sleep mode. Avoid bricked device by disabling sleep mode on these versions.
              spiNorFlash.Sleep();
            }
            spi.Sleep();
          }

          // Double Tap needs the touch screen to be in normal mode
          if (!settingsController.isWakeUpModeOn(Pinetime::Controllers::Settings::WakeUpMode::DoubleTap)) {
            touchPanel.Sleep();
          }

          if (msg == Messages::OnDisplayTaskSleeping) {
            state = SystemTaskState::Sleeping;
          } else {
            state = SystemTaskState::AODSleeping;
          }
          break;
        case Messages::OnNewDay:
#ifdef INFINITIME_SON_BUILD
          if (!dateTimeController.IsTimeSet()) {
            // The unset boot clock starts at 00:00, which fires a spurious new day; it would wipe the provisional restore.
            break;
          }
#endif
          if (!motionSensor.ResetStepCounter()) {
            NRF_LOG_WARNING("Step counter reset failed");
          }
          motionController.AdvanceDay();
          break;
        case Messages::OnNewHour:
          using Pinetime::Controllers::AlarmController;
          if (settingsController.GetNotificationStatus() != Controllers::Settings::Notification::Sleep &&
              settingsController.GetChimeOption() == Controllers::Settings::ChimesOption::Hours && !alarmController.IsAlerting()) {
#ifdef INFINITIME_POWER_LOG
            PowerLogInstance().SetPendingWakeCause(WakeCause::Chime);
#endif
            GoToRunning();
            displayApp.PushMessage(Pinetime::Applications::Display::Messages::Chime);
          }
          break;
        case Messages::OnNewHalfHour:
          using Pinetime::Controllers::AlarmController;
          if (settingsController.GetNotificationStatus() != Controllers::Settings::Notification::Sleep &&
              settingsController.GetChimeOption() == Controllers::Settings::ChimesOption::HalfHours && !alarmController.IsAlerting()) {
#ifdef INFINITIME_POWER_LOG
            PowerLogInstance().SetPendingWakeCause(WakeCause::Chime);
#endif
            GoToRunning();
            displayApp.PushMessage(Pinetime::Applications::Display::Messages::Chime);
          }
          break;
        case Messages::OnChargingEvent:
          batteryController.ReadPowerState();
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().SetPendingWakeCause(WakeCause::Charging);
#endif
          GoToRunning();
          break;
        case Messages::MeasureBatteryTimerExpired:
          batteryController.MeasureVoltage();
          break;
        case Messages::BatteryPercentageUpdated:
          nimbleController.NotifyBatteryLevel(batteryController.PercentRemaining());
          break;
        case Messages::OnPairing:
#ifdef INFINITIME_POWER_LOG
          PowerLogInstance().SetPendingWakeCause(WakeCause::Ble);
#endif
          GoToRunning();
          displayApp.PushMessage(Pinetime::Applications::Display::Messages::ShowPairingKey);
          break;
        case Messages::BleRadioEnableToggle:
          if (settingsController.GetBleRadioEnabled()) {
            nimbleController.EnableRadio();
          } else {
            nimbleController.DisableRadio();
          }
          break;
        default:
          break;
      }
    }
    elapsed = xTaskGetTickCount() - lastStateUpdate;
    if (elapsed >= stateUpdatePeriod) {
#ifdef INFINITIME_POWER_LOG
      {
        // Attribute the elapsed ticks to the state we were in, and decide whether a log row is due.
        // Writing itself is deferred to a state where touching the flash is safe.
        auto& powerLog = PowerLogInstance();
        const uint32_t elapsedMs = TicksToMs(elapsed);
        powerLog.AddStateTime(static_cast<uint8_t>(state), elapsedMs);
        if (bleController.IsConnected()) {
          powerLog.msBleConnected = powerLog.msBleConnected + elapsedMs;
        }
        powerLogPendingMs += elapsedMs;

        constexpr uint32_t recordPeriodMs = Pinetime::Controllers::PowerLog::RecordPeriodMinutes * 60u * 1000u;
        if (powerLogPendingMs >= recordPeriodMs) {
          const uint32_t deferredS = (powerLogPendingMs - recordPeriodMs) / 1000u;
          const bool flashBusy = powerLogFileTransfer || powerLogFirmwareUpdate;
          const bool flashAsleep = state == SystemTaskState::Sleeping;
          // Sleeping and AODSleeping are safe to write in (AOD keeps SPI awake, Sleeping wakes it for
          // the write). Running/GoingToSleep wait, but a row more than an hour late is written anyway.
          if (!flashBusy &&
              (flashAsleep || state == SystemTaskState::AODSleeping || deferredS > 60u * 60u)) {
            PowerLogWrite(flashAsleep, deferredS);
            powerLogPendingMs = 0;
          }
        }
      }
#endif
      UpdateMotion();
      if (isBleDiscoveryTimerRunning) {
        if (bleDiscoveryTimer == 0) {
          isBleDiscoveryTimerRunning = false;
          // Services discovery is deferred from 3 seconds to avoid the conflicts between the host communicating with the
          // target and vice-versa. I'm not sure if this is the right way to handle this...
          nimbleController.StartDiscovery();
        } else {
          bleDiscoveryTimer--;
        }
      }
      monitor.Process();
      NoInit_BackUpTime = dateTimeController.CurrentDateTime();
#ifdef INFINITIME_SON_BUILD
      NoInit_TimeZone = dateTimeController.TzOffset();
      NoInit_DstOffset = dateTimeController.DstOffset();
      NoInit_TimeIsSet = dateTimeController.IsTimeSet();
      if (!persistRestoreDone) {
        if (!dateTimeController.IsTimeSet()) {
          // Cold boot, clock not set yet: show the saved records now, assuming the saved day is today.
          // Nothing is written until the clock is set (persistRestoreDone stays false).
          if (!persistProvisional) {
            persistProvisional = true; // one attempt only
            uint32_t savedDayKey = 0;
            if (persistStore.GetU32(Controllers::PersistStore::RecordId::DayKey, savedDayKey)) {
              uint32_t savedSteps = 0;
              uint32_t savedTripSteps = 0;
              uint32_t savedActiveMinutes = 0;
              persistStore.GetU32(Controllers::PersistStore::RecordId::Steps, savedSteps);
              persistStore.GetU32(Controllers::PersistStore::RecordId::TripSteps, savedTripSteps);
              persistStore.GetU32(Controllers::PersistStore::RecordId::ActiveMinutes, savedActiveMinutes);
              motionController.Restore(savedDayKey, savedSteps, savedTripSteps, savedActiveMinutes);
              persistProvisionalDay = savedDayKey;
              persistProvisionalSteps = savedSteps;
              persistProvisionalTrip = savedTripSteps;
            } else {
              persistProvisionalDay = 0;
              persistProvisionalSteps = 0;
              persistProvisionalTrip = 0;
            }
          }
        } else if (persistProvisional) {
          // Clock now set (BLE/manual): keep the provisional restore if it was today, else undo it.
          if (persistProvisionalDay == 0 || persistProvisionalDay != TodayKey()) {
            if (persistProvisionalDay != 0) {
              motionController.UndoRestore(persistProvisionalSteps, persistProvisionalTrip);
            }
            persistStore.Clear();
          }
          persistRestoreDone = true;
        } else {
          uint32_t savedDayKey = 0;
          if (persistStore.GetU32(Controllers::PersistStore::RecordId::DayKey, savedDayKey) &&
              savedDayKey == TodayKey()) {
            uint32_t savedSteps = 0;
            uint32_t savedTripSteps = 0;
            uint32_t savedActiveMinutes = 0;
            persistStore.GetU32(Controllers::PersistStore::RecordId::Steps, savedSteps);
            persistStore.GetU32(Controllers::PersistStore::RecordId::TripSteps, savedTripSteps);
            persistStore.GetU32(Controllers::PersistStore::RecordId::ActiveMinutes, savedActiveMinutes);
            motionController.Restore(savedDayKey, savedSteps, savedTripSteps, savedActiveMinutes);
          } else {
            persistStore.Clear();
          }
          persistRestoreDone = true;
        }
      }
      if (persistRestoreDone) {
        persistStore.SetU32(Controllers::PersistStore::RecordId::DayKey, TodayKey());
        persistStore.SetU32(Controllers::PersistStore::RecordId::Steps, motionController.NbSteps());
        persistStore.SetU32(Controllers::PersistStore::RecordId::TripSteps, motionController.GetTripSteps());
        persistStore.SetU32(Controllers::PersistStore::RecordId::ActiveMinutes, motionController.ActiveMinutes());
        PersistCommit(xTaskGetTickCount());
      }
      UpdateHealthLog();
#endif
      if (nrf_gpio_pin_read(PinMap::Button) == 0) {
        watchdog.Reload();
      }
      lastStateUpdate = xTaskGetTickCount();
    }
  }
#pragma clang diagnostic pop
}

void SystemTask::GoToRunning() {
  if (state == SystemTaskState::Running) {
#ifdef INFINITIME_POWER_LOG
    // No transition happened, so the cause must not be attributed to some later wake.
    PowerLogInstance().ClearPendingWakeCause();
#endif
    return;
  }
#ifdef INFINITIME_POWER_LOG
  // Counted here so only real sleep->running transitions appear in the log.
  PowerLogInstance().CountWake();
#endif
  if (state == SystemTaskState::Sleeping || state == SystemTaskState::AODSleeping) {
    // SPI only switched off when entering Sleeping, not AOD or GoingToSleep
    if (state == SystemTaskState::Sleeping) {
      spi.Wakeup();
      spiNorFlash.Wakeup();
    }

    // Double Tap needs the touch screen to be in normal mode
    if (!settingsController.isWakeUpModeOn(Pinetime::Controllers::Settings::WakeUpMode::DoubleTap)) {
      touchPanel.Wakeup();
    }
  }

  displayApp.PushMessage(Pinetime::Applications::Display::Messages::GoToRunning);
  heartRateApp.PushMessage(Pinetime::Applications::HeartRateTask::Messages::WakeUp);

  if (bleController.IsRadioEnabled() && !bleController.IsConnected()) {
    nimbleController.RestartFastAdv();
  }

  state = SystemTaskState::Running;
};

void SystemTask::GoToSleep() {
  if (IsSleeping()) {
    return;
  }
  if (IsSleepDisabled()) {
    return;
  }
  NRF_LOG_INFO("[systemtask] Going to sleep");
  if (settingsController.GetAlwaysOnDisplay()) {
    displayApp.PushMessage(Pinetime::Applications::Display::Messages::GoToAOD);
  } else {
    displayApp.PushMessage(Pinetime::Applications::Display::Messages::GoToSleep);
  }
  heartRateApp.PushMessage(Pinetime::Applications::HeartRateTask::Messages::GoToSleep);

  state = SystemTaskState::GoingToSleep;
};

#ifdef INFINITIME_SON_BUILD
uint32_t SystemTask::TodayKey() {
  return static_cast<uint32_t>(dateTimeController.Year()) * 372u + static_cast<uint32_t>(dateTimeController.DayOfYear());
}

void SystemTask::PersistCommit(TickType_t now, bool force) {
  if (persistFirmwareUpdate || persistFileTransfer) {
    return;
  }
  // Like the PowerLog writer, the store is only committed while the screen is off
  // (Sleeping/AOD), so the busy-polling SPI flash erase/program never runs on SystemTask
  // (priority 1) while the priority-0 DisplayApp is in use; the store stays dirty in RAM
  // and is committed at the next sleep.
  if (!force && state != SystemTaskState::Sleeping && state != SystemTaskState::AODSleeping) {
    return;
  }
  if (!persistStore.CommitDue(now)) {
    return;
  }
  const bool flashAsleep = state == SystemTaskState::Sleeping;
  if (flashAsleep) {
    spi.Wakeup();
    spiNorFlash.Wakeup();
  }
  persistStore.CommitIfDue(fs, now);
  if (flashAsleep) {
    if (BootloaderVersion::IsValid()) {
      spiNorFlash.Sleep();
    }
    spi.Sleep();
  }
}

Pinetime::Controllers::HealthLog::Clock SystemTask::HealthLogClock() {
  Controllers::HealthLog::Clock clock {};
  clock.uptime = static_cast<uint32_t>(dateTimeController.Uptime().count());
  const int64_t utc =
    std::chrono::duration_cast<std::chrono::seconds>(dateTimeController.UTCDateTime().time_since_epoch()).count();
  clock.utc = static_cast<uint32_t>(utc);
  clock.valid = dateTimeController.IsTimeSet() && Controllers::HealthLog::ClockStorable(utc, clock.uptime);
  return clock;
}

void SystemTask::UpdateHealthLog() {
  if constexpr (!Controllers::Settings::healthLogEnabled) {
    return;
  }
  const Controllers::HealthLog::Clock clock = HealthLogClock();

  const auto backgroundInterval = settingsController.GetHeartRateBackgroundMeasurementInterval();
  const bool backgroundIsTick =
    backgroundInterval.has_value() && backgroundInterval.value() >= Controllers::HealthLog::intervalSeconds;
  healthLog.Tick(clock, motionController.TotalSteps(), backgroundIsTick);

  if (persistFirmwareUpdate || persistFileTransfer) {
    return;
  }
  const bool screenOff = state == SystemTaskState::Sleeping || state == SystemTaskState::AODSleeping;
  if (!healthLog.WorkDue(clock, screenOff)) {
    return;
  }
  const bool flashAsleep = state == SystemTaskState::Sleeping;
  if (flashAsleep) {
    spi.Wakeup();
    spiNorFlash.Wakeup();
  }
  healthLog.Work(fs, clock, nimbleController.healthLog().MaxPayload());
  if (healthLog.PageSize() > 0) {
    nimbleController.healthLog().SendPage(healthLog.Page(), healthLog.PageSize());
  }
  if (flashAsleep) {
    if (BootloaderVersion::IsValid()) {
      spiNorFlash.Sleep();
    }
    spi.Sleep();
  }
}
#endif

void SystemTask::UpdateMotion() {
  // Unconditionally update motion
  // Reading steps/motion characteristics must return up to date information even when not subscribed to notifications

  auto motionValues = motionSensor.Process();

  motionController.Update(motionValues.x, motionValues.y, motionValues.z, motionValues.steps);
#ifdef INFINITIME_SON_BUILD
  if (dateTimeController.IsTimeSet()) {
    // Sport face's active-minute tracker: runs whenever motion is updated, independent
    // of which screen (if any) is open. It waits for a real clock because it keys on the
    // date, and the compile-time boot clock would reset the restored active minutes.
    const uint32_t dayKey = TodayKey();
    const uint16_t minuteOfDay = static_cast<uint16_t>(dateTimeController.Hours() * 60u + dateTimeController.Minutes());
    motionController.UpdateActivity(dayKey, minuteOfDay, motionController.NbSteps());
  }
#endif

  if (settingsController.GetNotificationStatus() != Controllers::Settings::Notification::Sleep) {
    if ((settingsController.isWakeUpModeOn(Pinetime::Controllers::Settings::WakeUpMode::RaiseWrist) &&
         motionController.ShouldRaiseWake()) ||
        (settingsController.isWakeUpModeOn(Pinetime::Controllers::Settings::WakeUpMode::Shake) &&
         motionController.CurrentShakeSpeed() > settingsController.GetShakeThreshold())) {
#ifdef INFINITIME_POWER_LOG
      PowerLogInstance().SetPendingWakeCause(WakeCause::Motion);
#endif
      GoToRunning();
    } else if (settingsController.isWakeUpModeOn(Pinetime::Controllers::Settings::WakeUpMode::LowerWrist) &&
               state == SystemTaskState::Running && motionController.ShouldLowerSleep()) {
      GoToSleep();
    }
  }
}

void SystemTask::HandleButtonAction(Controllers::ButtonActions action) {
  if (IsSleeping()) {
    return;
  }

  displayApp.PushMessage(Pinetime::Applications::Display::Messages::NotifyDeviceActivity);

  using Actions = Controllers::ButtonActions;

  switch (action) {
    case Actions::Click:
      // If the first action after fast wakeup is a click, it should be ignored.
      if (!fastWakeUpDone) {
        displayApp.PushMessage(Applications::Display::Messages::ButtonPushed);
      }
      break;
    case Actions::DoubleClick:
      displayApp.PushMessage(Applications::Display::Messages::ButtonDoubleClicked);
      break;
    case Actions::LongPress:
      displayApp.PushMessage(Applications::Display::Messages::ButtonLongPressed);
      break;
    case Actions::LongerPress:
      displayApp.PushMessage(Applications::Display::Messages::ButtonLongerPressed);
      break;
    default:
      return;
  }

  fastWakeUpDone = false;
}

void SystemTask::PushMessage(System::Messages msg) {
  if (in_isr()) {
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    xQueueSendFromISR(systemTasksMsgQueue, &msg, &xHigherPriorityTaskWoken);
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
  } else {
    xQueueSend(systemTasksMsgQueue, &msg, portMAX_DELAY);
  }
}

#ifdef INFINITIME_POWER_LOG
void SystemTask::PowerLogFillContext(PowerLogContext& context, uint32_t deferredS) {
  const auto now = dateTimeController.CurrentDateTime();
  context.epoch = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count());
  context.uptimeS = static_cast<uint32_t>(dateTimeController.Uptime().count());
  context.millivolts = batteryController.Voltage();
  context.percent = batteryController.PercentRemaining();
  context.charging = batteryController.IsCharging();
  context.powerPresent = batteryController.IsPowerPresent();
  context.systemState = static_cast<uint8_t>(state);
  context.bleConnected = bleController.IsConnected();
  context.locksNow = wakeLocksHeld;
  context.deferredS = deferredS;
  context.setAod = settingsController.GetAlwaysOnDisplaySetting();
  context.setWakeBits = static_cast<uint32_t>(settingsController.getWakeUpModes().to_ulong());
  context.touchAwakeInSleep = settingsController.isWakeUpModeOn(Controllers::Settings::WakeUpMode::DoubleTap);
  const auto hrBackground = settingsController.GetHeartRateBackgroundMeasurementInterval();
  // Raw setting: 65535 (no background measurement) must stay distinguishable from a real interval.
  context.setHrBgS = hrBackground.has_value() ? hrBackground.value() : 65535u;
  context.setChime = static_cast<uint8_t>(settingsController.GetChimeOption());
  context.setNotif = static_cast<uint8_t>(settingsController.GetNotificationStatus());
  context.setScreenTimeoutMs = settingsController.GetScreenTimeOut();
  context.setBleRadio = settingsController.GetBleRadioEnabled();
}

void SystemTask::PowerLogWrite(bool flashAsleep, uint32_t deferredS) {
  // Same flash wake/sleep dance as GoToRunning()/OnDisplayTaskSleeping(): the SPI NOR flash cannot
  // be touched while it is in deep sleep, and must go back to sleep if the watch stays asleep.
  if (flashAsleep) {
    spi.Wakeup();
    spiNorFlash.Wakeup();
  }

  PowerLogContext context;
  PowerLogFillContext(context, deferredS);
  PowerLogInstance().Record(fs, context);

  if (flashAsleep) {
    if (BootloaderVersion::IsValid()) {
      spiNorFlash.Sleep();
    }
    spi.Sleep();
  }
}
#endif
