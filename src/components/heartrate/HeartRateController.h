#pragma once

#include <cstdint>
#include <components/ble/HeartRateService.h>
#ifdef INFINITIME_SON_BUILD
#include "components/healthlog/HealthLog.h"
#endif

namespace Pinetime {
  namespace Applications {
    class HeartRateTask;
  }

  namespace System {
    class SystemTask;
  }

  namespace Controllers {
    class HealthLog;

    class HeartRateController {
    public:
      enum class States : uint8_t { Stopped, NotEnoughData, NoTouch, Running };

      HeartRateController() = default;
      bool Enable();
      bool Disable();
      void Update(States newState, uint8_t heartRate);

      void SetHeartRateTask(Applications::HeartRateTask* task);

      States State() const {
        return state;
      }

      uint8_t HeartRate() const {
        return heartRate;
      }

      void SetService(Pinetime::Controllers::HeartRateService* service);

#ifdef INFINITIME_SON_BUILD
      void SetHealthLog(Controllers::HealthLog* log);
      void OnForegroundReading(uint8_t bpm);
      void OnBackgroundMeasurementFinished(uint8_t bpm);
      void CountForeground(HealthLog::HrCounter counter);
      uint32_t ForegroundReadings() const {
        return foregroundReadings;
      }
#endif

    private:
      Applications::HeartRateTask* task = nullptr;
      States state = States::Stopped;
      uint8_t heartRate = 0;
      Pinetime::Controllers::HeartRateService* service = nullptr;
#ifdef INFINITIME_SON_BUILD
      Controllers::HealthLog* healthLog = nullptr;
      uint32_t foregroundReadings = 0;
#endif
    };
  }
}