#pragma once

#ifdef INFINITIME_SON_BUILD

#include <lvgl/src/lv_core/lv_obj.h>
#include <cstdint>
#include "displayapp/screens/Screen.h"
#include "displayapp/apps/Apps.h"
#include "displayapp/Controllers.h"
#include "displayapp/screens/SportCommon.h"
#include "displayapp/screens/Symbols.h"

namespace Pinetime {
  namespace Controllers {
    class MotionController;
  }

  namespace Applications {
    namespace Screens {

      class Activity : public Screen {
      public:
        Activity(Controllers::MotionController& motionController, DisplayApp* displayApp);
        ~Activity() override;

        void Refresh() override;
        bool OnTouchEvent(TouchEvents event) override;

      private:
        void SelectMetric(uint8_t newMetric, int8_t direction);
        void UpdateLabels(uint32_t value, uint32_t target, bool met, uint32_t percent, const char* valueText,
                          const char* unitText, const char* targetText);
        void SetLabel(lv_obj_t* label, const char* text, int x, int baselineY, const lv_font_t* font, uint32_t colour);

        Controllers::MotionController& motionController;
        DisplayApp* displayApp;
        Sport::BarView bar;
        lv_obj_t* labelTitle = nullptr;
        lv_obj_t* labelPage = nullptr;
        lv_obj_t* labelValue = nullptr;
        lv_obj_t* labelUnit = nullptr;
        lv_obj_t* labelPercent = nullptr;
        lv_obj_t* labelTarget = nullptr;
        uint8_t metric = 0;
        uint8_t lastMetric = 0xFF;
        uint32_t lastValue = 0xFFFFFFFFU;
        lv_task_t* taskRefresh = nullptr;
      };
    }

    template <>
    struct AppTraits<Apps::Activity> {
      static constexpr Apps app = Apps::Activity;
      static constexpr const char* icon = Screens::Symbols::stopWatch;

      static Screens::Screen* Create(AppControllers& controllers) {
        return new Screens::Activity(controllers.motionController, controllers.displayApp);
      }

      static bool IsAvailable(Pinetime::Controllers::FS& /*filesystem*/) {
        return true;
      }
    };
  }
}

#endif
