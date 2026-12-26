#ifdef INFINITIME_SON_BUILD
#include "displayapp/screens/SportCommon.h"

#include <algorithm>

namespace Pinetime {
  namespace Applications {
    namespace Screens {
      namespace Sport {
        namespace {
          constexpr float kPi = 3.14159265358979323846f;
          constexpr float kCenterX = 59.0f;
          constexpr float kCenterY = 181.0f;
          constexpr float kTailX = 94.0f;
          constexpr int kArcSamples = 16;

          // Precomputed (cos(theta), sin(theta)) for theta = pi - (i / 16) * (pi / 2), i = 0..16.
          // Avoids pulling soft/libm sinf/cosf/rem_pio2 into the son build.
          constexpr float kArcCos[kArcSamples + 1] = {
            -1.0000000f, -0.9951847f, -0.9807853f, -0.9569403f, -0.9238795f, -0.8819213f,
            -0.8314696f, -0.7730105f, -0.7071068f, -0.6343933f, -0.5555702f, -0.4713967f,
            -0.3826834f, -0.2902847f, -0.1950903f, -0.0980171f,  0.0000000f,
          };
          constexpr float kArcSin[kArcSamples + 1] = {
             0.0000000f,  0.0980171f,  0.1950903f,  0.2902847f,  0.3826834f,  0.4713967f,
             0.5555702f,  0.6343933f,  0.7071068f,  0.7730105f,  0.8314696f,  0.8819213f,
             0.9238795f,  0.9569403f,  0.9807853f,  0.9951847f,  1.0000000f,
          };

          inline lv_coord_t RoundCoord(float v) {
            return static_cast<lv_coord_t>(v >= 0.0f ? (v + 0.5f) : (v - 0.5f));
          }

          lv_obj_t* MakeLine(lv_obj_t* parent, uint8_t width, uint32_t color) {
            auto* line = lv_line_create(parent, nullptr);
            lv_obj_set_style_local_line_width(line, LV_LINE_PART_MAIN, LV_STATE_DEFAULT, width);
            lv_obj_set_style_local_line_color(line, LV_LINE_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(color));
            lv_obj_set_style_local_line_rounded(line, LV_LINE_PART_MAIN, LV_STATE_DEFAULT, true);
            lv_obj_set_click(line, false);
            return line;
          }

          void SetIconColor(lv_obj_t* img, uint32_t color) {
            lv_obj_set_style_local_image_recolor(img, LV_IMG_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(color));
            lv_obj_set_style_local_image_recolor_opa(img, LV_IMG_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);
          }
        }

        const BarSpec kBarSpecs[3] = {
          // Outer, y = 225: Steps (magenta), 10,000 target.
          {0, 15, 28, 181, 44, 225,
           0x3B1528, 0x9E3B6E, 0xB55283, 0x9E3B6E, 0xFF3B9A, 0xFF3B9A, 0xFF3B9A},
          // Middle, y = 209: Distance (cyan), 8 km target.
          {1, 31, 20, 181, 28, 209,
           0x10323A, 0x2B8A9C, 0x3F9EB0, 0x2B8A9C, 0x00E5FF, 0x00E5FF, 0x00E5FF},
          // Inner, y = 193: Active Time (yellow), 60 min target.
          {2, 47, 12, 181, 12, 193,
           0x424814, 0x9BA832, 0xAEB846, 0x9BA832, 0xE8FF3B, 0xE8FF3B, 0xE8FF3B},
        };

        const SportAssets::Icon* IconForMetric(uint8_t metric) {
          switch (metric) {
            case 0:
              return &SportAssets::iconSymbolFootprints;
            case 1:
              return &SportAssets::iconSymbolRoute;
            default:
              return &SportAssets::iconSymbolStopwatch;
          }
        }

        uint16_t BuildBarPath(const BarSpec& s, float frac, lv_point_t* pts, uint8_t maxPts) {
          if (frac <= 0.0f || maxPts < 2) {
            return 0;
          }
          if (frac > 1.0f) {
            frac = 1.0f;
          }
          const float l1 = static_cast<float>(s.yBottom - s.yTop);
          const float l2 = kPi * 0.5f * static_cast<float>(s.radius);
          const float l3 = kTailX - kCenterX; // 35 px
          const float total = l1 + l2 + l3;
          float d = frac * total;
          uint16_t count = 0;
          auto add = [&](float x, float y) {
            if (count < maxPts) {
              const lv_coord_t ix = RoundCoord(x);
              const lv_coord_t iy = RoundCoord(y);
              if (count > 0 && pts[count - 1].x == ix && pts[count - 1].y == iy) {
                return;
              }
              pts[count++] = {ix, iy};
            }
          };

          add(static_cast<float>(s.x), static_cast<float>(s.yTop));
          if (d <= l1) {
            add(static_cast<float>(s.x), static_cast<float>(s.yTop) + d);
            return count;
          }
          add(static_cast<float>(s.x), static_cast<float>(s.yBottom));
          float rem = d - l1;
          if (rem < l2) {
            const float fIdx = (rem / l2) * static_cast<float>(kArcSamples);
            int full = static_cast<int>(fIdx);
            if (full > kArcSamples) {
              full = kArcSamples;
            }
            for (int i = 1; i <= full; ++i) {
              add(kCenterX + static_cast<float>(s.radius) * kArcCos[i],
                  kCenterY + static_cast<float>(s.radius) * kArcSin[i]);
            }
            if (full < kArcSamples) {
              const float alpha = fIdx - static_cast<float>(full);
              if (alpha > 0.01f) {
                const float c = kArcCos[full] + (kArcCos[full + 1] - kArcCos[full]) * alpha;
                const float sn = kArcSin[full] + (kArcSin[full + 1] - kArcSin[full]) * alpha;
                add(kCenterX + static_cast<float>(s.radius) * c,
                    kCenterY + static_cast<float>(s.radius) * sn);
              }
            }
            return count;
          }
          for (int i = 1; i <= kArcSamples; ++i) {
            add(kCenterX + static_cast<float>(s.radius) * kArcCos[i],
                kCenterY + static_cast<float>(s.radius) * kArcSin[i]);
          }
          rem -= l2;
          if (rem > 0.01f) {
            add(kCenterX + rem, static_cast<float>(s.tailY));
          }
          return count;
        }

        bool BarsHit(int x, int y) {
          return (x <= 56 && y <= 236) || (y >= 179 && x <= 122);
        }

        void BarView::Create(lv_obj_t* parent, uint8_t metric) {
          if (track != nullptr) {
            return;
          }
          track = MakeLine(parent, 8, 0);
          fill = MakeLine(parent, 8, 0);
          tick = MakeLine(parent, 2, 0);
          symbol = lv_img_create(parent, nullptr);
          lv_obj_set_click(symbol, false);
          SetMetric(metric);
        }

        void BarView::SetMetric(uint8_t metric) {
          if (metric > 2) {
            metric = 2;
          }
          if (metric == currentMetric) {
            return;
          }
          currentMetric = metric;
          lastMet = -1;
          lastFillCount = 0;
          lastFillEnd = {};
          spec = &kBarSpecs[metric];
          trackCount = BuildBarPath(*spec, 1.0f, trackPts, sizeof(trackPts) / sizeof(trackPts[0]));
          lv_line_set_points(track, trackPts, trackCount);
          lv_obj_set_style_local_line_color(track, LV_LINE_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(spec->trackColor));
          highlighted = false;

          tickPts[0] = {101, static_cast<lv_coord_t>(spec->tailY - 5)};
          tickPts[1] = {101, static_cast<lv_coord_t>(spec->tailY + 5)};
          lv_line_set_points(tick, tickPts, 2);

          const SportAssets::Icon* ic = IconForMetric(metric);
          lv_img_set_src(symbol, ic->img);
          lv_obj_set_pos(symbol, ic->x, ic->y);
          lv_obj_set_hidden(fill, true);
        }

        void BarView::SetHighlight(bool on) {
          if (spec == nullptr || track == nullptr || on == highlighted) {
            return;
          }
          highlighted = on;
          lv_obj_set_style_local_line_color(track,
                                             LV_LINE_PART_MAIN,
                                             LV_STATE_DEFAULT,
                                             lv_color_hex(on ? spec->dimSymbol : spec->trackColor));
        }

        void BarView::Update(uint32_t value, uint32_t target) {
          if (spec == nullptr) {
            return;
          }
          const int8_t met = (target > 0 && value >= target) ? 1 : 0;
          float frac = 0.0f;
          if (target > 0) {
            frac = static_cast<float>(value) / static_cast<float>(target);
            if (frac > 1.0f) {
              frac = 1.0f;
            }
          }
          if (met != lastMet) {
            const uint32_t fillColor = met ? spec->metFill : spec->dimFill;
            const uint32_t symbolColor = met ? spec->metSymbol : spec->dimSymbol;
            const uint32_t tickColor = met ? spec->metTick : spec->dimTick;
            lv_obj_set_style_local_line_color(fill, LV_LINE_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(fillColor));
            lv_obj_set_style_local_line_color(tick, LV_LINE_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(tickColor));
            SetIconColor(symbol, symbolColor);
            lastMet = met;
          }

          const uint16_t fc = BuildBarPath(*spec, frac, fillPts, sizeof(fillPts) / sizeof(fillPts[0]));
          if (fc >= 2) {
            const lv_point_t endPt = fillPts[fc - 1];
            if (fc != lastFillCount || endPt.x != lastFillEnd.x || endPt.y != lastFillEnd.y) {
              lv_line_set_points(fill, fillPts, fc);
              lv_obj_set_hidden(fill, false);
              lastFillCount = fc;
              lastFillEnd = endPt;
            }
          } else if (lastFillCount != 0) {
            lv_obj_set_hidden(fill, true);
            lastFillCount = 0;
            lastFillEnd = {};
          }
        }
      }
    }
  }
}
#endif
