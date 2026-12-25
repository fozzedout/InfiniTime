#pragma once

#ifdef INFINITIME_SON_BUILD

#include <lvgl/lvgl.h>
#include <cstdint>
#include <FreeRTOS.h>
#include "displayapp/screens/Screen.h"
#include "displayapp/apps/Apps.h"
#include "displayapp/Controllers.h"
#include "displayapp/screens/SportCommon.h"
#include "displayapp/widgets/StatusIcons.h"
#include "utility/DirtyValue.h"

namespace Pinetime {
  namespace Controllers {
    class DateTime;
    class Battery;
    class Ble;
    class AlarmController;
    class HeartRateController;
    class MotionController;
    class Settings;
    class SimpleWeatherService;
    class FS;
  }

  namespace Applications {
    class DisplayApp;

    namespace Screens {

      class WatchFaceSport : public Screen {
      public:
        WatchFaceSport(Controllers::DateTime& dateTimeController,
                       const Controllers::Battery& batteryController,
                       const Controllers::Ble& bleController,
                       const Controllers::AlarmController& alarmController,
                       Controllers::HeartRateController& heartRateController,
                       Controllers::MotionController& motionController,
                       Controllers::Settings& settingsController,
                       Controllers::SimpleWeatherService* weatherController,
                       Controllers::FS& filesystem,
                       Applications::DisplayApp* displayApp);
        ~WatchFaceSport() override;

        void Refresh() override;
        bool OnTouchEvent(TouchEvents event) override;
        bool OnTouchEvent(uint16_t x, uint16_t y) override;
        HeartRateView GetHeartRateView() const override;

      private:
        void UpdateClock();
        void UpdateBars();
        void UpdateStatusTile();
        void UpdateHeartRateTile();
        void UpdateWeather(bool hasWeather, int16_t tempCelsius, uint8_t iconId);
        void ApplyStatusFont();
        void SetDigit(lv_obj_t* img, const lv_img_dsc_t* imgs, uint8_t digit, const SportAssets::Glyph& g,
                      int originX, int penPx, int baselineY, uint8_t& shownDigit);
        void PlacePair(lv_obj_t* img[2], uint8_t value, const SportAssets::Glyph table[10], const lv_img_dsc_t* imgs,
                       int spacingQ8, int originX, int baselineY, uint8_t shown[2]);
        void CenterLabel(lv_obj_t* label, const char* text, int centerX, int baselineY, int letterSpace = 0);
        void BeginPress(int x, int y);
        void TrackPress(int x, int y);
        void EndPress();
        void CancelPress();
        void OpenActivity();
        void SetBarsHighlight(bool on);
        void PollPress();
        static void PressTaskCallback(lv_task_t* task);

        Controllers::DateTime& dateTimeController;
        const Controllers::Battery& batteryController;
        const Controllers::Ble& bleController;
        Controllers::HeartRateController& heartRateController;
        Controllers::MotionController& motionController;
        Controllers::Settings& settingsController;
        Controllers::SimpleWeatherService* weatherController;
        Applications::DisplayApp* displayApp;

        Widgets::StatusIcons statusIcons;
        Sport::BarView bars[3];

        const lv_font_t* activeStatusFont = nullptr;
        const lv_font_t* activeHrFont = nullptr;

        lv_obj_t* statusTile = nullptr;
        lv_obj_t* labelDate = nullptr;
        lv_obj_t* labelTemp = nullptr;
        lv_obj_t* labelBattery = nullptr;
        lv_obj_t* weatherIcon = nullptr;
        lv_obj_t* batteryFrame = nullptr;
        lv_obj_t* batteryFill = nullptr;

        lv_obj_t* hrTile = nullptr;
        lv_obj_t* labelHr = nullptr;
        lv_obj_t* heartIcon = nullptr;
        lv_obj_t* chevronIcon = nullptr;
        lv_obj_t* bpmImage = nullptr;

        lv_obj_t* hourImg[2] = {};
        lv_obj_t* minuteImg[2] = {};
        lv_obj_t* secondImg[2] = {};
        uint8_t shownHour[2] = {0xFF, 0xFF};
        uint8_t shownMinute[2] = {0xFF, 0xFF};
        uint8_t shownSecond[2] = {0xFF, 0xFF};

        uint8_t lastHour = 0xFF;
        uint8_t lastMinute = 0xFF;
        uint8_t lastSecond = 0xFF;
        int16_t lastDay = -1;
        uint8_t lastWeekday = 0xFF;
        uint8_t lastBattery = 0xFF;
        uint8_t lastBpm = 0xFF;
        bool lastHrValid = false;

        uint32_t lastSteps = 0xFFFFFFFFU;
        uint32_t lastDistanceMeters = 0xFFFFFFFFU;
        uint32_t lastActiveMinutes = 0xFFFFFFFFU;
        int16_t lastWeatherTemp = 0x7FFF;
        int16_t lastWeatherIcon = -1;

        // Press tracking: the face opens Activity when a press that started on the bars lifts
        // without having travelled (it does not wait for the touch controller's Tap gesture).
        static constexpr int kTapSlop = 24; // px a press may drift and still count as a press
        bool pressActive = false;
        bool pressOnBars = false;
        bool pressCancelled = false;
        static constexpr uint32_t kGestureMatchMs = 1000; // a late Tap/DoubleTap may belong to the press that just ended
        bool activityRequested = false; // per instance: DisplayApp destroys the face when Activity opens
        bool lastPressValid = false;    // the ended press (downX/Y, lastX/Y) can still claim a late gesture
        TickType_t pressEndTick = 0;
        int downX = 0;
        int downY = 0;
        int lastX = 0; // last touching sample of the current/ended press
        int lastY = 0;
        bool fallbackVisible = false;

        lv_task_t* taskPress = nullptr;
        lv_task_t* taskRefresh = nullptr;
      };
    }

    template <>
    struct WatchFaceTraits<WatchFace::Sport> {
      static constexpr WatchFace watchFace = WatchFace::Sport;
      static constexpr const char* name = "Sport";

      static Screens::Screen* Create(AppControllers& controllers) {
        return new Screens::WatchFaceSport(controllers.dateTimeController,
                                           controllers.batteryController,
                                           controllers.bleController,
                                           controllers.alarmController,
                                           controllers.heartRateController,
                                           controllers.motionController,
                                           controllers.settingsController,
                                           controllers.weatherController,
                                           controllers.filesystem,
                                           controllers.displayApp);
      }

      static bool IsAvailable(Pinetime::Controllers::FS& /*filesystem*/) {
        return true;
      }
    };
  }
}

#endif
