#include "components/motion/MotionController.h"

#include <algorithm>

#include <task.h>

#include "utility/Math.h"

using namespace Pinetime::Controllers;

namespace {
  constexpr inline int32_t Clamp(int32_t val, int32_t min, int32_t max) {
    return val < min ? min : (val > max ? max : val);
  }

  // only returns meaningful values if inputs are acceleration due to gravity
  int16_t DegreesRolled(int16_t y, int16_t z, int16_t prevY, int16_t prevZ) {
    int16_t prevYAngle = Pinetime::Utility::Asin(Clamp(prevY * 32, -32767, 32767));
    int16_t yAngle = Pinetime::Utility::Asin(Clamp(y * 32, -32767, 32767));

    if (z < 0 && prevZ < 0) {
      return yAngle - prevYAngle;
    }
    if (prevZ < 0) {
      if (y < 0) {
        return -prevYAngle - yAngle - 180;
      }
      return -prevYAngle - yAngle + 180;
    }
    if (z < 0) {
      if (y < 0) {
        return prevYAngle + yAngle + 180;
      }
      return prevYAngle + yAngle - 180;
    }
    return prevYAngle - yAngle;
  }
}

void MotionController::AdvanceDay() {
#ifdef INFINITIME_SON_BUILD
  stepsBaseline = -static_cast<int32_t>(lastSensorSteps);
  currentTripSteps = 0;
  restoreApplied = false;
  activeMinutes = 0;
  activityStartSteps = 0;
  activityDayKey = 0xFFFFFFFFU;
  activityMinute = 0xFFFFU;
#endif
  --nbSteps; // Higher index = further in the past
  SetSteps(Days::Today, 0);
  if (service != nullptr) {
    service->OnNewStepCountValue(NbSteps(Days::Today));
  }
}

void MotionController::Update(int16_t x, int16_t y, int16_t z, uint32_t sensorSteps) {
#ifdef INFINITIME_SON_BUILD
  uint32_t nbSteps;
  if (sensorSteps == 0) {
    // Failed read and a cleared counter cannot be told apart yet: hold today's count.
    nbSteps = NbSteps(Days::Today);
  } else if (sensorSteps < lastSensorSteps && sensorSteps <= maxStepsPerUpdate) {
    // The sensor counter was cleared: continue counting on top of today's count.
    const uint32_t today = NbSteps(Days::Today);
    stepsBaseline = static_cast<int32_t>(today);
    nbSteps = today + sensorSteps;
    lastSensorSteps = sensorSteps;
  } else {
    // A drop to more than maxStepsPerUpdate is a corrupt read; following the level
    // self-heals on the next good read.
    const int32_t today = static_cast<int32_t>(sensorSteps) + stepsBaseline;
    nbSteps = today > 0 ? static_cast<uint32_t>(today) : 0;
    lastSensorSteps = sensorSteps;
  }
#else
  const uint32_t nbSteps = sensorSteps;
#endif
  uint32_t oldSteps = NbSteps(Days::Today);
  if (oldSteps != nbSteps && service != nullptr) {
    service->OnNewStepCountValue(nbSteps);
  }

  if (service != nullptr && (xHistory[0] != x || yHistory[0] != y || zHistory[0] != z)) {
    service->OnNewMotionValues(x, y, z);
  }

  lastTime = time;
  time = xTaskGetTickCount();

  xHistory++;
  xHistory[0] = x;
  yHistory++;
  yHistory[0] = y;
  zHistory++;
  zHistory[0] = z;

  // Update accumulated speed
  // Currently polling at 10Hz, if this ever goes faster scalar and EMA might need adjusting
  TickType_t timeDelta = time - lastTime;
  if (timeDelta > 0) {
    int32_t speed = std::abs(zHistory[0] - zHistory[histSize - 1] + ((yHistory[0] - yHistory[histSize - 1]) / 2) +
                             ((xHistory[0] - xHistory[histSize - 1]) / 4)) *
                    100 / timeDelta;
    // integer version of (.2 * speed) + ((1 - .2) * accumulatedSpeed);
    accumulatedSpeed = speed / 5 + accumulatedSpeed * 4 / 5;
  }

  stats = GetAccelStats();

  int32_t deltaSteps = nbSteps - oldSteps;
  if (deltaSteps > 0) {
    currentTripSteps += deltaSteps;
#ifdef INFINITIME_SON_BUILD
    // Guard against corrupt jumps; currentTripSteps keeps its existing behaviour.
    if (deltaSteps <= static_cast<int32_t>(maxStepsPerUpdate)) {
      totalSteps += static_cast<uint32_t>(deltaSteps);
    }
#endif
  }
  SetSteps(Days::Today, nbSteps);
}

MotionController::AccelStats MotionController::GetAccelStats() const {
  AccelStats stats;

  for (uint8_t i = 0; i < AccelStats::numHistory; i++) {
    stats.xMean += xHistory[histSize - i];
    stats.yMean += yHistory[histSize - i];
    stats.zMean += zHistory[histSize - i];
    stats.prevXMean += xHistory[1 + i];
    stats.prevYMean += yHistory[1 + i];
    stats.prevZMean += zHistory[1 + i];
  }
  stats.xMean /= AccelStats::numHistory;
  stats.yMean /= AccelStats::numHistory;
  stats.zMean /= AccelStats::numHistory;
  stats.prevXMean /= AccelStats::numHistory;
  stats.prevYMean /= AccelStats::numHistory;
  stats.prevZMean /= AccelStats::numHistory;

  for (uint8_t i = 0; i < AccelStats::numHistory; i++) {
    stats.xVariance += (xHistory[histSize - i] - stats.xMean) * (xHistory[histSize - i] - stats.xMean);
    stats.yVariance += (yHistory[histSize - i] - stats.yMean) * (yHistory[histSize - i] - stats.yMean);
    stats.zVariance += (zHistory[histSize - i] - stats.zMean) * (zHistory[histSize - i] - stats.zMean);
  }
  stats.xVariance /= AccelStats::numHistory;
  stats.yVariance /= AccelStats::numHistory;
  stats.zVariance /= AccelStats::numHistory;

  return stats;
}

bool MotionController::ShouldRaiseWake() const {
  constexpr uint32_t varianceThresh = 56 * 56;
  constexpr int16_t xThresh = 384;
  constexpr int16_t yThresh = -64;
  constexpr int16_t rollDegreesThresh = -45;

  if (std::abs(stats.xMean) > xThresh) {
    return false;
  }

  // if the variance is below the threshold, the accelerometer values can be considered to be from acceleration due to gravity
  if (stats.yVariance > varianceThresh || (stats.yMean < -724 && stats.zVariance > varianceThresh) || stats.yMean > yThresh) {
    return false;
  }

  return DegreesRolled(stats.yMean, stats.zMean, stats.prevYMean, stats.prevZMean) < rollDegreesThresh;
}

bool MotionController::ShouldLowerSleep() const {
  if ((stats.xMean > 887 && DegreesRolled(stats.xMean, stats.zMean, stats.prevXMean, stats.prevZMean) > 30) ||
      (stats.xMean < -887 && DegreesRolled(stats.xMean, stats.zMean, stats.prevXMean, stats.prevZMean) < -30)) {
    return true;
  }

  if (stats.yMean < 724 || DegreesRolled(stats.yMean, stats.zMean, stats.prevYMean, stats.prevZMean) < 30) {
    return false;
  }

  for (uint8_t i = AccelStats::numHistory + 1; i < yHistory.Size(); i++) {
    if (yHistory[i] < 265) {
      return false;
    }
  }

  return true;
}

void MotionController::Init(Pinetime::Drivers::Bma421::DeviceTypes types) {
  switch (types) {
    case Drivers::Bma421::DeviceTypes::BMA421:
      this->deviceType = DeviceTypes::BMA421;
      break;
    case Drivers::Bma421::DeviceTypes::BMA425:
      this->deviceType = DeviceTypes::BMA425;
      break;
    default:
      this->deviceType = DeviceTypes::Unknown;
      break;
  }
}

#ifdef INFINITIME_SON_BUILD
void MotionController::UpdateActivity(uint32_t dayKey, uint16_t minuteOfDay, uint32_t steps) {
  if (dayKey != activityDayKey) {
    // First sample of a new day (or first sample ever): reset with the daily step counter.
    activityDayKey = dayKey;
    activeMinutes = 0;
    activityMinute = minuteOfDay;
    activityStartSteps = steps;
    return;
  }
  if (minuteOfDay == activityMinute) {
    return;
  }
  // The previous minute has just ended. The steps since the activity baseline accumulate
  // across minutes: credit one minute per rollover at most, and advance the baseline by exactly
  // kActiveMinuteSteps so the surplus carries over into later minutes. A step counter that
  // dropped below the baseline (reset) credits nothing. (A large clock jump is evaluated as one
  // finished minute; real time advances one minute at a time.)
  if (steps >= activityStartSteps && (steps - activityStartSteps) >= kActiveMinuteSteps) {
    activeMinutes++;
    activityStartSteps += kActiveMinuteSteps;
  }
  activityMinute = minuteOfDay;
}

// Restore may happen provisionally right after boot before the clock is set, or once the clock is
// valid (see SystemTask), so steps counted since boot are already in the sensor counter and in the
// live step/trip/activity state. Merge instead of overwriting: the saved step count joins the
// baseline (NbSteps = max(0, sensorSteps + baseline)) and today's cached count, while
// activityStartSteps moves by the same saved count so the carried step delta ignores the restored
// steps and only sees motion since boot.
void MotionController::Restore(uint32_t dayKey, uint32_t steps, uint32_t tripSteps, uint32_t activeMinutes) {
  restoreApplied = true;
  stepsBaseline += static_cast<int32_t>(steps);
  SetSteps(Days::Today, NbSteps(Days::Today) + steps);
  currentTripSteps += tripSteps;
  activityStartSteps += steps;
  if (activityDayKey == dayKey) {
    this->activeMinutes += activeMinutes;
  } else {
    activityDayKey = dayKey;
    this->activeMinutes = activeMinutes;
  }
  if (service != nullptr) {
    service->OnNewStepCountValue(NbSteps(Days::Today));
  }
}

void MotionController::UndoRestore(uint32_t steps, uint32_t tripSteps) {
  if (!restoreApplied) {
    return;
  }
  restoreApplied = false;
  // Active minutes are not touched: UpdateActivity resets them itself when the day key changes.
  stepsBaseline -= static_cast<int32_t>(steps);
  const uint32_t today = NbSteps(Days::Today);
  SetSteps(Days::Today, today - std::min<uint32_t>(steps, today));
  currentTripSteps -= std::min<uint32_t>(tripSteps, currentTripSteps);
  activityStartSteps -= std::min<uint32_t>(steps, activityStartSteps);
  if (service != nullptr) {
    service->OnNewStepCountValue(NbSteps(Days::Today));
  }
}
#endif
