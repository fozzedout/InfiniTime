#pragma once

#ifdef INFINITIME_SON_BUILD

#include <cstdint>
#include <lvgl/lvgl.h>
#include "displayapp/screens/SportAssets.h"

namespace Pinetime {
  namespace Applications {
    namespace Screens {
      namespace Sport {
        // Ruben's fixed daily activity goals (v5d face targets).
        static constexpr uint32_t kStepsTarget = 10000;
        static constexpr uint32_t kDistanceTargetMeters = 8000; // 8 km
        static constexpr uint32_t kActiveMinutesTarget = 60;    // 60 min
        // There is no stride setting on the watch: one step is taken as 0.75 m.
        static constexpr uint32_t kStrideMillimeters = 750;

        // Distance walked today, in whole metres (0.75 m per step, rounded down).
        inline uint32_t DistanceMeters(uint32_t steps) {
          return static_cast<uint32_t>((static_cast<uint64_t>(steps) * kStrideMillimeters) / 1000u);
        }

        // One J/L bar: a vertical stem, a quarter circle around (59,181), a horizontal tail
        // ending at x = 94 (the 8 px round cap reaches x = 98).
        struct BarSpec {
          uint8_t metric; // 0 = steps, 1 = distance, 2 = active time
          int16_t x;
          int16_t yTop;
          int16_t yBottom;
          int16_t radius;
          int16_t tailY;
          uint32_t trackColor;
          uint32_t dimFill;
          uint32_t dimSymbol;
          uint32_t dimTick;
          uint32_t metFill;
          uint32_t metSymbol;
          uint32_t metTick;
        };

        extern const BarSpec kBarSpecs[3];

        // Builds the path from the top of the bar along the stem/arc/tail up to `frac` (0..1).
        uint16_t BuildBarPath(const BarSpec& spec, float frac, lv_point_t* pts, uint8_t maxPts);

        // True when (x, y) lands on the drawn bar shape on the Sport face, with a finger-sized margin:
        // the three stems (x 15/31/47, 8 px wide, y 12..181), the quarter arcs and tails below
        // y = 181 out to the ticks (x 101) and the symbols (x 105..119, y 186..232).
        bool BarsHit(int x, int y);

        const SportAssets::Icon* IconForMetric(uint8_t metric);

        // Owns one bar's LVGL lines/tick/symbol and updates colours/state.
        struct BarView {
          const BarSpec* spec = nullptr;
          lv_obj_t* track = nullptr;
          lv_obj_t* fill = nullptr;
          lv_obj_t* tick = nullptr;
          lv_obj_t* symbol = nullptr;
          lv_point_t trackPts[24] = {};
          lv_point_t fillPts[24] = {};
          lv_point_t tickPts[2] = {};
          uint16_t trackCount = 0;
          uint16_t lastFillCount = 0;
          lv_point_t lastFillEnd = {};
          int8_t lastMet = -1;
          uint8_t currentMetric = 0xFF;
          bool highlighted = false;

          void Create(lv_obj_t* parent, uint8_t metric);
          void SetMetric(uint8_t metric);
          void SetHighlight(bool on);
          void Update(uint32_t value, uint32_t target);
        };
      }
    }
  }
}

#endif
