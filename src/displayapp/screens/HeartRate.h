#pragma once

#include <cstdint>
#include <chrono>
#include <optional>
#include "displayapp/screens/Screen.h"
#include "systemtask/SystemTask.h"
#include "systemtask/WakeLock.h"
#include "Symbols.h"
#include <lvgl/src/lv_core/lv_style.h>
#include <lvgl/src/lv_core/lv_obj.h>

namespace Pinetime {
  namespace Controllers {
    class HeartRateController;
#ifdef INFINITIME_SON_BUILD
    class Settings;
    class MotorController;
#endif
  }

  namespace Applications {
    namespace Screens {

      class HeartRate : public Screen {
      public:
#ifdef INFINITIME_SON_BUILD
        HeartRate(Controllers::HeartRateController& HeartRateController,
                  Controllers::Settings& settingsController,
                  Controllers::MotorController& motorController);
        static bool WantsScreenOn();
        void OnWake() override;
        void OnWarmUpEvent(lv_event_t event);
        void OnTargetEvent(lv_event_t event);
        bool OnTouchEvent(TouchEvents event) override;
#else
        HeartRate(Controllers::HeartRateController& HeartRateController, System::SystemTask& systemTask);
#endif
        ~HeartRate() override;

        void Refresh() override;

        void OnStartStopEvent(lv_event_t event);

      private:
        Controllers::HeartRateController& heartRateController;
#ifdef INFINITIME_SON_BUILD
        Controllers::Settings& settingsController;
        Controllers::MotorController& motorController;
#else
        Pinetime::System::WakeLock wakeLock;
#endif
        void UpdateStartStopButton(bool isRunning);
        std::optional<bool> startStopShown;
        lv_obj_t* label_hr;
        lv_obj_t* label_bpm;
        lv_obj_t* label_status;
        lv_obj_t* btn_startStop;
        lv_obj_t* label_startStop;
#ifdef INFINITIME_SON_BUILD
        void UpdateWarmUpButton();
        void UpdateTargetLabel();
        void EnterEdit();
        void LeaveEdit();
        void AdjustTarget(int delta);
        void StartRun();
        void StopRun();
        void ResumeRun(TickType_t now);
        void StartReachedBurst(TickType_t now);
        void CancelReachedBurst();
        lv_obj_t* label_target = nullptr;
        lv_obj_t* targetHit = nullptr;
        lv_obj_t* btn_warmUp = nullptr;
        lv_obj_t* label_warmUp = nullptr;
        uint8_t editTarget = 0;
        bool editing = false;
        TickType_t lastEditInput = 0;
        bool dwellActive = false;
        TickType_t dwellStart = 0;
        uint32_t dwellReadings = 0;
        uint32_t burstReadings = 0;
        uint8_t pulseCount = 0;
        TickType_t nextPulseTime = 0;
        TickType_t nextBurstTime = 0;
        bool repeatArmed = false;
        uint8_t hrColourKey = 0xFF;
        uint8_t statusColourKey = 0xFF;
        uint8_t targetColourKey = 0xFF;
#endif

        lv_task_t* taskRefresh;
      };
    }

    template <>
    struct AppTraits<Apps::HeartRate> {
      static constexpr Apps app = Apps::HeartRate;
      static constexpr const char* icon = Screens::Symbols::heartBeat;

      static Screens::Screen* Create(AppControllers& controllers) {
#ifdef INFINITIME_SON_BUILD
        return new Screens::HeartRate(controllers.heartRateController,
                                      controllers.settingsController,
                                      controllers.motorController);
#else
        return new Screens::HeartRate(controllers.heartRateController, *controllers.systemTask);
#endif
      };

      static bool IsAvailable(Pinetime::Controllers::FS& /*filesystem*/) {
        return true;
      };
    };
  }
}
