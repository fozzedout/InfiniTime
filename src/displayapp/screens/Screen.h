#pragma once

#include <cstdint>
#include "displayapp/TouchEvents.h"
#include <lvgl/lvgl.h>

namespace Pinetime {
  namespace Applications {
    class DisplayApp;

    namespace Screens {
      class Screen {
      private:
        virtual void Refresh() {
        }

      public:
        explicit Screen() = default;

        virtual ~Screen() = default;

        static void RefreshTaskCallback(lv_task_t* task);

        bool IsRunning() const {
          return running;
        }

        /** @return false if the button hasn't been handled by the app, true if it has been handled */
        virtual bool OnButtonPushed() {
          return false;
        }

        /** @return false if the event hasn't been handled by the app, true if it has been handled */
        // Returning true will cancel lvgl tap
        virtual bool OnTouchEvent(TouchEvents /*event*/) {
          return false;
        }

        virtual bool OnTouchEvent(uint16_t /*x*/, uint16_t /*y*/) {
          return false;
        }

#ifdef INFINITIME_SON_BUILD
        /** @return false if the event hasn't been handled. Only the son's watch face overrides
         *  this (longer press = 1.8 s PRIME entry); the stock build keeps its exact vtable. */
        virtual bool OnButtonLongerPressed() {
          return false;
        }

        /** None = no heart rate on this screen, or measurement stopped; Waiting = measuring, no
         *  reading yet; Shown = a reading is displayed. DisplayApp uses it to hold off the
         *  inactivity timeout. */
        enum class HeartRateView : uint8_t { None, Waiting, Shown };
        virtual HeartRateView GetHeartRateView() const {
          return HeartRateView::None;
        }
#endif

      protected:
        bool running = true;
      };
    }
  }
}
