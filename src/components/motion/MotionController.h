#pragma once

#include <cstdint>

#include <FreeRTOS.h>

#include "drivers/Bma421.h"
#include "components/ble/MotionService.h"
#include "utility/CircularBuffer.h"

namespace Pinetime {
  namespace Controllers {
    class MotionController {
    public:
      enum class DeviceTypes {
        Unknown,
        BMA421,
        BMA425,
      };

      enum class Days : uint8_t {
        Today = 0,
        Yesterday,
      };

      static constexpr size_t stepHistorySize = 2; // Store this many day's step counter

      void AdvanceDay();

      void Update(int16_t x, int16_t y, int16_t z, uint32_t sensorSteps);

#ifdef INFINITIME_SON_BUILD
      // Sport watch face: active minutes for today. A minute is credited when the steps
      // accumulated since the activity baseline reach kActiveMinuteSteps (30 steps/min, a slow
      // walking pace). The baseline advances by exactly kActiveMinuteSteps per credited minute,
      // so surplus and sub-threshold steps carry over into later minutes (for example,
      // 12 + 12 + 12 steps over three minutes earns one active minute). At most one active
      // minute is credited per clock-minute rollover, so active minutes never outrun elapsed
      // minutes. Updated from SystemTask::UpdateMotion() (100 ms, also while a screen is not
      // open) and reset together with the daily step counter in AdvanceDay()/on a date change.
      static constexpr uint32_t kActiveMinuteSteps = 30;
      uint32_t ActiveMinutes() const {
        return activeMinutes;
      }
      void UpdateActivity(uint32_t dayKey, uint16_t minuteOfDay, uint32_t steps);
      void Restore(uint32_t dayKey, uint32_t steps, uint32_t tripSteps, uint32_t activeMinutes);
      void UndoRestore(uint32_t steps, uint32_t tripSteps);
#endif

      int16_t X() const {
        return xHistory[0];
      }

      int16_t Y() const {
        return yHistory[0];
      }

      int16_t Z() const {
        return zHistory[0];
      }

      uint32_t NbSteps(Days day = Days::Today) const {
        return nbSteps[static_cast<std::underlying_type_t<Days>>(day)];
      }

#ifdef INFINITIME_SON_BUILD
      // Steps counted since boot, monotonic (restores/resets/carries do not touch it).
      uint32_t TotalSteps() const {
        return totalSteps;
      }
      // Update runs every 100 ms, so a delta larger than this in one tick is a corrupt
      // reading, not real steps.
      static constexpr uint32_t maxStepsPerUpdate = 100;
#endif

      void ResetTrip() {
        currentTripSteps = 0;
      }

      uint32_t GetTripSteps() const {
        return currentTripSteps;
      }

      bool ShouldRaiseWake() const;
      bool ShouldLowerSleep() const;

      int32_t CurrentShakeSpeed() const {
        return accumulatedSpeed;
      }

      DeviceTypes DeviceType() const {
        return deviceType;
      }

      void Init(Pinetime::Drivers::Bma421::DeviceTypes types);

      void SetService(Pinetime::Controllers::MotionService* service) {
        this->service = service;
      }

      Pinetime::Controllers::MotionService* GetService() const {
        return service;
      }

    private:
      Utility::CircularBuffer<uint32_t, stepHistorySize> nbSteps = {0};
      uint32_t currentTripSteps = 0;

      void SetSteps(Days day, uint32_t steps) {
        nbSteps[static_cast<std::underlying_type_t<Days>>(day)] = steps;
      }

      TickType_t lastTime = 0;
      TickType_t time = 0;

#ifdef INFINITIME_SON_BUILD
      uint32_t totalSteps = 0;
      int32_t stepsBaseline = 0;
      uint32_t lastSensorSteps = 0;
      bool restoreApplied = false;
      uint32_t activeMinutes = 0;
      uint32_t activityStartSteps = 0;
      uint32_t activityDayKey = 0xFFFFFFFFU;
      uint16_t activityMinute = 0xFFFFU;
#endif

      struct AccelStats {
        static constexpr uint8_t numHistory = 2;

        int16_t xMean = 0;
        int16_t yMean = 0;
        int16_t zMean = 0;
        int16_t prevXMean = 0;
        int16_t prevYMean = 0;
        int16_t prevZMean = 0;

        uint32_t xVariance = 0;
        uint32_t yVariance = 0;
        uint32_t zVariance = 0;
      };

      AccelStats GetAccelStats() const;

      AccelStats stats = {};

      static constexpr uint8_t histSize = 8;
      Utility::CircularBuffer<int16_t, histSize> xHistory = {};
      Utility::CircularBuffer<int16_t, histSize> yHistory = {};
      Utility::CircularBuffer<int16_t, histSize> zHistory = {};
      int32_t accumulatedSpeed = 0;

      DeviceTypes deviceType = DeviceTypes::Unknown;
      Pinetime::Controllers::MotionService* service = nullptr;
    };
  }
}
