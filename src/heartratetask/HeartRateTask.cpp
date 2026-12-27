#include "heartratetask/HeartRateTask.h"
#include <drivers/Hrs3300.h>
#include <components/heartrate/HeartRateController.h>
#include <limits>
#include <nrf_log.h>

#ifdef INFINITIME_POWER_LOG
#include "components/powerlog/PowerLog.h"
#endif

#include "utility/Math.h"

using namespace Pinetime::Applications;

namespace {
  constexpr TickType_t backgroundMeasurementTimeLimit = 30 * configTICK_RATE_HZ;
  // Covers the 6.4 s window refill after a reset, plus a second reset or rejected analyses:
  // in simulation 99% of the interruptions caused by resets end within 13.2 s.
  // A longer hold leaves a stale value on screen while the real rate climbs
  constexpr TickType_t readingHoldLimit = 14 * configTICK_RATE_HZ;
  constexpr uint8_t readFailureRecoveryLimit = 3;
  constexpr uint16_t maxBridgedSamples = 1;
}

TickType_t HeartRateTask::SampleOffset(uint32_t periods) {
  // Target system tick is the elapsed sensor ticks multiplied by the sensor tick duration (i.e. the elapsed time)
  // multiplied by the system tick rate
  // Since the sensor tick duration is a whole number of milliseconds, we compute in milliseconds and then divide by 1000
  // To avoid the number of milliseconds overflowing a u32, we take a factor of 2 out of the divisor and dividend
  // (1024 / 2) * 65536 * 100 = 3355443200 which is less than 2^32

  // Guard against future tick rate changes
  static_assert((configTICK_RATE_HZ / 2ULL) * (std::numeric_limits<uint16_t>::max() + 1ULL) *
                    static_cast<uint64_t>((Pinetime::Controllers::Ppg::deltaTms)) <
                  std::numeric_limits<uint32_t>::max(),
                "Overflow");
  return Utility::RoundedDiv(static_cast<uint32_t>(configTICK_RATE_HZ / 2) * periods *
                               static_cast<uint32_t>((Pinetime::Controllers::Ppg::deltaTms)),
                             static_cast<uint32_t>(1000 / 2));
}

std::optional<TickType_t> HeartRateTask::BackgroundMeasurementInterval() const {
  auto interval = settings.GetHeartRateBackgroundMeasurementInterval();
  if (!interval.has_value()) {
    return std::nullopt;
  }
  return interval.value() * configTICK_RATE_HZ;
}

bool HeartRateTask::BackgroundMeasurementNeeded() const {
  auto backgroundPeriod = BackgroundMeasurementInterval();
  if (!backgroundPeriod.has_value()) {
    return false;
  }
  return xTaskGetTickCount() - lastMeasurementTime >= backgroundPeriod.value();
};

TickType_t HeartRateTask::CurrentTaskDelay() {
  auto backgroundPeriod = BackgroundMeasurementInterval();
  TickType_t currentTime = xTaskGetTickCount();
  auto CalculateSleepTicks = [&]() {
    // On count overflow, advance start time seamlessly and reset count
    // Count is 16bit to avoid overflow in elapsedTarget
    // Count overflows every 100ms * u16 max = ~2 hours, much more often than the tick count (~48 days)
    // So no need to check for tick count overflow
    if (count == std::numeric_limits<decltype(count)>::max()) {
      measurementStartTime += SampleOffset(count);
      count = 0;
    }
    TickType_t elapsed = currentTime - measurementStartTime;
    TickType_t elapsedTarget = SampleOffset(count + 1U);
    if (elapsedTarget > elapsed) {
      return elapsedTarget - elapsed;
    }
    return static_cast<TickType_t>(0);
  };
  switch (state) {
    case States::Disabled:
      return portMAX_DELAY;
    case States::Waiting:
      // Sleep until a new event if background measuring disabled
      if (!backgroundPeriod.has_value()) {
        return portMAX_DELAY;
      }
      // Sleep until the next background measurement
      if (currentTime - lastMeasurementTime < backgroundPeriod.value()) {
        return backgroundPeriod.value() - (currentTime - lastMeasurementTime);
      }
      // If one is due now, go straight away
      return 0;
    case States::BackgroundMeasuring:
    case States::ForegroundMeasuring:
      return CalculateSleepTicks();
  }
  // Needed to keep dumb compiler happy, this is unreachable
  // Any new additions to States will cause the above switch statement not to compile, so this is safe
  return portMAX_DELAY;
}

HeartRateTask::HeartRateTask(Drivers::Hrs3300& heartRateSensor,
                             Controllers::HeartRateController& controller,
                             Controllers::Settings& settings)
  : heartRateSensor {heartRateSensor}, controller {controller}, settings {settings} {
}

void HeartRateTask::Start() {
  messageQueue = xQueueCreate(10, 1);
  controller.SetHeartRateTask(this);

  if (pdPASS != xTaskCreate(HeartRateTask::Process, "Heartrate", 500, this, 1, &taskHandle)) {
    APP_ERROR_HANDLER(NRF_ERROR_NO_MEM);
  }
}

void HeartRateTask::Process(void* instance) {
  auto* app = static_cast<HeartRateTask*>(instance);
  app->Work();
}

void HeartRateTask::Work() {
  // measurementStartTime is always initialised before use by StartMeasurement
  // Need to initialise lastMeasurementTime so that the first background measurement happens at a reasonable time
  lastMeasurementTime = xTaskGetTickCount();
  valueCurrentlyShown = false;

  while (true) {
    TickType_t delay = CurrentTaskDelay();
    Messages msg;
    States newState = state;

    if (xQueueReceive(messageQueue, &msg, delay) == pdTRUE) {
      switch (msg) {
        case Messages::GoToSleep:
          // Ignore power state changes when disabled
          if (state == States::Disabled) {
            break;
          }
          // State is necessarily ForegroundMeasuring
          // As previously screen was on and measurement is enabled
          if (BackgroundMeasurementNeeded()) {
            newState = States::BackgroundMeasuring;
          } else {
            newState = States::Waiting;
          }
          break;
        case Messages::WakeUp:
          // Ignore power state changes when disabled
          if (state == States::Disabled) {
            break;
          }
          newState = States::ForegroundMeasuring;
          break;
        case Messages::Enable:
          // Can only be enabled when the screen is on
          // If this constraint is somehow violated, the unexpected state
          // will self-resolve at the next screen on event
          newState = States::ForegroundMeasuring;
          valueCurrentlyShown = false;
          holdingReading = false;
          controller.Update(Controllers::HeartRateController::States::NotEnoughData, controller.HeartRate());
          break;
        case Messages::Disable:
          newState = States::Disabled;
          controller.Update(Controllers::HeartRateController::States::Stopped, controller.HeartRate());
          break;
      }
    }
    if (newState == States::Waiting && BackgroundMeasurementNeeded()) {
      newState = States::BackgroundMeasuring;
    } else if (newState == States::BackgroundMeasuring && !BackgroundMeasurementNeeded()) {
      newState = States::Waiting;
    }

    const bool measuring = newState == States::ForegroundMeasuring || newState == States::BackgroundMeasuring;
    const bool wasMeasuring = state == States::ForegroundMeasuring || state == States::BackgroundMeasuring;
    if (measuring && newState != state) {
      BeginAttempt();
    }
    // Apply state transition (switch sensor on/off)
    if (measuring && !wasMeasuring) {
      StartMeasurement();
#ifdef INFINITIME_POWER_LOG
      {
        // Counted here, where the target state is known (StartMeasurement does not take one).
        auto& powerLog = Pinetime::Controllers::PowerLogInstance();
        powerLog.hrStarts = powerLog.hrStarts + 1;
        if (newState == States::BackgroundMeasuring) {
          powerLog.hrBgStarts = powerLog.hrBgStarts + 1;
        }
      }
#endif
    } else if (!measuring && wasMeasuring) {
      StopMeasurement();
    }
    // A value from before the wake-up gets the same hold, counted from the wake-up:
    // a reset does not blank it at once, and it cannot stay without a new reading
    if (newState == States::ForegroundMeasuring && state != States::ForegroundMeasuring) {
      holdStartTime = attemptStartTime;
      holdingReading = valueCurrentlyShown;
    }
    state = newState;
#ifdef INFINITIME_POWER_LOG
    Pinetime::Controllers::PowerLogInstance().hrState = static_cast<uint8_t>(state);
#endif

    if (state == States::ForegroundMeasuring || state == States::BackgroundMeasuring) {
      if (CurrentTaskDelay() == 0) {
        const TickType_t elapsed = xTaskGetTickCount() - measurementStartTime;
        while (count < std::numeric_limits<decltype(count)>::max() && elapsed >= SampleOffset(count + 2U)) {
          count++;
          if (missedSamples < std::numeric_limits<decltype(missedSamples)>::max()) {
            missedSamples++;
          }
        }
        HandleSensorData();
        count++;
      }
    }
  }
}

bool HeartRateTask::PushMessage(HeartRateTask::Messages msg) {
  if (xQueueSend(messageQueue, &msg, pdMS_TO_TICKS(100)) != pdTRUE) {
    NRF_LOG_WARNING("HR task queue full");
    return false;
  }
  return true;
}

void HeartRateTask::BeginAttempt() {
  attemptStartTime = xTaskGetTickCount();
  measurementSucceeded = false;
  sensorRecoveryUsed = false;
}

void HeartRateTask::FinishBackgroundAttempt([[maybe_unused]] uint8_t bpm) {
  // Schedule from the start of the attempt to keep a constant background period
  lastMeasurementTime = attemptStartTime;
  // If the next one is already due the sensor stays on, and that attempt starts here
  BeginAttempt();
#ifdef INFINITIME_SON_BUILD
  controller.OnBackgroundMeasurementFinished(bpm);
#endif
}

void HeartRateTask::RecoverSensor() {
  if (sensorRecoveryUsed) {
    return;
  }
  sensorRecoveryUsed = true;
  if (!heartRateSensor.Reconfigure()) {
    NRF_LOG_INFO("HR sensor reconfigure failed");
  }
}

void HeartRateTask::StartMeasurement() {
  const bool started = heartRateSensor.Enable();
  ppg.Reset(true);
  vTaskDelay(100);
  if (!started) {
    RecoverSensor();
  }
  holdingReading = false;
  consecutiveReadFailures = 0;
  missedSamples = 0;
#ifdef INFINITIME_SON_BUILD
  sensorResetCounted = false;
#endif
  count = 0;
  measurementStartTime = xTaskGetTickCount();
#ifdef INFINITIME_POWER_LOG
  {
    auto& powerLog = Pinetime::Controllers::PowerLogInstance();
    powerLog.hrStartTick = static_cast<uint32_t>(measurementStartTime);
    powerLog.hrMeasuring = true;
  }
#endif
}

void HeartRateTask::StopMeasurement() {
  const bool stopped = heartRateSensor.Disable();
  ppg.Reset(true);
  vTaskDelay(100);
  if (!stopped) {
    heartRateSensor.Disable();
  }
#ifdef INFINITIME_POWER_LOG
  {
    // Bank the sensor-on ticks of this measurement; the running one is added at record time.
    auto& powerLog = Pinetime::Controllers::PowerLogInstance();
    if (powerLog.hrMeasuring) {
      powerLog.hrOnTicks = powerLog.hrOnTicks + (static_cast<uint32_t>(xTaskGetTickCount()) - powerLog.hrStartTick);
      powerLog.hrMeasuring = false;
    }
  }
#endif
}

void HeartRateTask::HandleSensorData() {
  const auto sensorData = heartRateSensor.ReadHrsAls();
  const TickType_t now = xTaskGetTickCount();

  auto DropReading = [this](Controllers::HeartRateController::States shownState, TickType_t time) {
    if (state == States::ForegroundMeasuring && valueCurrentlyShown && (time - holdStartTime) < readingHoldLimit) {
      holdingReading = true;
    } else {
#ifdef INFINITIME_SON_BUILD
      if (state == States::ForegroundMeasuring && valueCurrentlyShown) {
        controller.CountForeground(Controllers::HealthLog::HrCounter::HoldExpired);
      }
#endif
      controller.Update(shownState, 0);
      valueCurrentlyShown = false;
      holdingReading = false;
    }
  };

  int bpm = 0;
  if (!sensorData.has_value()) {
    if (missedSamples < std::numeric_limits<decltype(missedSamples)>::max()) {
      missedSamples++;
    }
    if (consecutiveReadFailures < std::numeric_limits<decltype(consecutiveReadFailures)>::max()) {
      consecutiveReadFailures++;
    }
    if (consecutiveReadFailures == readFailureRecoveryLimit) {
      RecoverSensor();
    }
  }

  // The FFT needs evenly spaced samples: a longer gap means starting a new window
  if (missedSamples > maxBridgedSamples) {
    ppg.Reset(true);
#ifdef INFINITIME_SON_BUILD
    if (state == States::ForegroundMeasuring && !sensorResetCounted) {
      controller.CountForeground(Controllers::HealthLog::HrCounter::SensorReset);
      sensorResetCounted = true;
    }
#endif
    DropReading(Controllers::HeartRateController::States::NotEnoughData, now);
  }

  if (sensorData.has_value()) {
    if (missedSamples == maxBridgedSamples) {
      ppg.BridgeMissedSample(sensorData->hrs);
    }
    missedSamples = 0;
#ifdef INFINITIME_SON_BUILD
    sensorResetCounted = false;
#endif
    consecutiveReadFailures = 0;
    const int8_t ambient = ppg.Preprocess(sensorData->hrs, sensorData->als);
    if (ambient > 0) {
      // Contact lost: reset all DAQ buffers
      ppg.Reset(true);
#ifdef INFINITIME_SON_BUILD
      if (state == States::ForegroundMeasuring) {
        controller.CountForeground(Controllers::HealthLog::HrCounter::SensorReset);
      }
#endif
      DropReading(Controllers::HeartRateController::States::NotEnoughData, now);
    } else {
      bpm = ppg.HeartRate();
#ifdef INFINITIME_SON_BUILD
      if (state == States::ForegroundMeasuring) {
        switch (ppg.LastAnalysis()) {
          case Controllers::Ppg::Analysis::NoPeak:
            controller.CountForeground(Controllers::HealthLog::HrCounter::NoPeak);
            break;
          case Controllers::Ppg::Analysis::Ambiguous:
            controller.CountForeground(Controllers::HealthLog::HrCounter::Ambiguous);
            break;
          case Controllers::Ppg::Analysis::NotEnoughData:
            controller.CountForeground(Controllers::HealthLog::HrCounter::NotEnoughData);
            break;
          default:
            break;
        }
      }
#endif
    }
  }

  // Reset requested, or not enough data
  if (bpm == -1) {
    // Reset all DAQ buffers except HRS buffer
    ppg.Reset(false);
    DropReading(Controllers::HeartRateController::States::Running, now);
    bpm = 0;
  } else if (bpm == -2) {
    // Not enough data
    bpm = 0;
    if (!valueCurrentlyShown) {
      controller.Update(Controllers::HeartRateController::States::NotEnoughData, bpm);
    }
  }

  // Only the running average is left: keep showing the last reading, but it is not a new one
  if (bpm != 0 && !ppg.HasFreshPeak()) {
    holdingReading = valueCurrentlyShown;
    bpm = 0;
  }

  // Checked before accepting a reading, so that a late sample cannot complete an expired attempt
  if (state == States::BackgroundMeasuring && (now - attemptStartTime) >= backgroundMeasurementTimeLimit) {
    controller.Update(Controllers::HeartRateController::States::Running, 0);
    valueCurrentlyShown = false;
    holdingReading = false;
    FinishBackgroundAttempt(0);
    return;
  }

  if (bpm != 0) {
#ifdef INFINITIME_POWER_LOG
    Pinetime::Controllers::PowerLogInstance().hrOk = Pinetime::Controllers::PowerLogInstance().hrOk + 1;
#endif
    valueCurrentlyShown = true;
    holdingReading = false;
    holdStartTime = now;
    sensorRecoveryUsed = false;
    // The running average trails a changing rate by several seconds, so only background readings use it
    if (state == States::ForegroundMeasuring) {
      bpm = ppg.LatestHeartRate();
    }
    controller.Update(Controllers::HeartRateController::States::Running, static_cast<uint8_t>(bpm));
    if (state == States::BackgroundMeasuring) {
      FinishBackgroundAttempt(static_cast<uint8_t>(bpm));
    } else {
      measurementSucceeded = true;
      lastMeasurementTime = now;
#ifdef INFINITIME_SON_BUILD
      controller.OnForegroundReading(static_cast<uint8_t>(bpm));
      if (state == States::ForegroundMeasuring) {
        controller.CountForeground(Controllers::HealthLog::HrCounter::Accepted);
      }
#endif
    }
    return;
  }
  if (holdingReading && (now - holdStartTime) >= readingHoldLimit) {
#ifdef INFINITIME_SON_BUILD
    if (state == States::ForegroundMeasuring) {
      controller.CountForeground(Controllers::HealthLog::HrCounter::HoldExpired);
    }
#endif
    controller.Update(Controllers::HeartRateController::States::NotEnoughData, 0);
    valueCurrentlyShown = false;
    holdingReading = false;
  }
  // A foreground attempt gives up after the time limit, and tells background scheduling
  // not to start immediately after an unsuccessful long foreground measurement.
  if (state == States::ForegroundMeasuring && (now - attemptStartTime) > backgroundMeasurementTimeLimit) {
    // Propagate failure if no value within the time limit, so stale heart rates are not
    // displayed beyond the limit. Once a successful reading is recorded it is only cleared
    // by a dropout that cannot be held or by the reading hold limit.
    if (!measurementSucceeded) {
      controller.Update(Controllers::HeartRateController::States::Running, 0);
      valueCurrentlyShown = false;
      holdingReading = false;
    }
    lastMeasurementTime = now;
  }
}
