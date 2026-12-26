#pragma once

#include <lvgl/lvgl.h>
#include <components/fs/FS.h>

namespace Pinetime {
  namespace Drivers {
    class St7789;
  }

  namespace Components {
    class LittleVgl {
    public:
      enum class FullRefreshDirections { None, Up, Down, Left, Right, LeftAnim, RightAnim };
      LittleVgl(Pinetime::Drivers::St7789& lcd, Pinetime::Controllers::FS& filesystem);

      LittleVgl(const LittleVgl&) = delete;
      LittleVgl& operator=(const LittleVgl&) = delete;
      LittleVgl(LittleVgl&&) = delete;
      LittleVgl& operator=(LittleVgl&&) = delete;

      void Init();

      void FlushDisplay(const lv_area_t* area, lv_color_t* color_p);
      bool GetTouchPadInfo(lv_indev_data_t* ptr);
      void SetFullRefresh(FullRefreshDirections direction);
      void SetNewTouchPoint(int16_t x, int16_t y, bool contact);
      void CancelTap();
      void ClearTouchState();
      bool IsScrolling();

      bool GetFullRefresh() {
        bool returnValue = fullRefresh;
        if (fullRefresh) {
          fullRefresh = false;
        }
        return returnValue;
      }

    private:
      void InitDisplay();
      void InitTouchpad();
      void InitFileSystem();

      Pinetime::Drivers::St7789& lcd;
      Pinetime::Controllers::FS& filesystem;

      lv_disp_buf_t disp_buf_2;
#ifdef INFINITIME_SON_BUILD
      // 8 lines: 7.7 KB less RAM than 16 (it comes straight out of the FreeRTOS heap)
      // for the same frame time once the Sport fonts are uncompressed.
      static constexpr uint8_t nbWriteLines = 8;
#else
      static constexpr uint8_t nbWriteLines = 4;
#endif
      lv_color_t buf2_1[LV_HOR_RES_MAX * nbWriteLines];
      lv_color_t buf2_2[LV_HOR_RES_MAX * nbWriteLines];

      lv_disp_drv_t disp_drv;

      bool fullRefresh = false;
      static constexpr uint16_t totalNbLines = 320;
      static constexpr uint16_t visibleNbLines = 240;

      static constexpr uint8_t MaxScrollOffset() {
        return LV_VER_RES_MAX - nbWriteLines;
      }

      FullRefreshDirections scrollDirection = FullRefreshDirections::None;
      uint16_t writeOffset = 0;
      uint16_t scrollOffset = 0;

      lv_point_t touchPoint = {};
      bool tapped = false;
      bool isCancelled = false;
    };
  }
}
