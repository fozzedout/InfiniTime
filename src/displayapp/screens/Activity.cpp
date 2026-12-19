#ifdef INFINITIME_SON_BUILD
#include "displayapp/screens/Activity.h"

#include <lvgl/lvgl.h>
#include <lvgl/src/lv_misc/lv_txt.h>
#include <cstdio>
#include <algorithm>

#include "components/motion/MotionController.h"
#include "displayapp/DisplayApp.h"
#include "displayapp/screens/Symbols.h"

using namespace Pinetime::Applications::Screens;

namespace {
  constexpr uint32_t kColourWhite = 0xFFFFFF;
  constexpr uint32_t kColourMuted = 0x8A9099;
  constexpr uint32_t kColourUnit = 0xB8BEC4;

  int BaselineTop(const lv_font_t* font, int baseline) {
    if (font == nullptr) {
      return baseline;
    }
    return baseline - (font->line_height - font->base_line);
  }
}

Activity::Activity(Controllers::MotionController& motionController, DisplayApp* displayApp)
  : motionController {motionController}, displayApp {displayApp} {
  lv_obj_set_style_local_bg_color(lv_scr_act(), LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, LV_COLOR_BLACK);
  lv_obj_set_style_local_bg_opa(lv_scr_act(), LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);

  lv_obj_t* page = lv_scr_act();
  bar.Create(page, 0);

  auto makeLabel = [](lv_obj_t* parent, const lv_font_t* font, uint32_t colour) {
    lv_obj_t* l = lv_label_create(parent, nullptr);
    lv_obj_set_style_local_text_font(l, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, font);
    lv_obj_set_style_local_text_color(l, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(colour));
    lv_obj_set_click(l, false);
    return l;
  };

  labelTitle = makeLabel(page, &jetbrains_mono_bold_20, kColourWhite);
  lv_label_set_text_static(labelTitle, "STEPS");
  lv_obj_set_pos(labelTitle, 70, BaselineTop(&jetbrains_mono_bold_20, 28));

  labelPage = makeLabel(page, &jetbrains_mono_bold_20, kColourMuted);
  lv_label_set_text_static(labelPage, "1/3");
  lv_obj_set_pos(labelPage, 198, BaselineTop(&jetbrains_mono_bold_20, 226));

  labelValue = makeLabel(page, &jetbrains_mono_42, kColourWhite);
  lv_label_set_text_static(labelValue, "0");
  lv_obj_set_pos(labelValue, 70, BaselineTop(&jetbrains_mono_42, 92));

  labelUnit = makeLabel(page, &jetbrains_mono_bold_20, kColourUnit);
  lv_label_set_text_static(labelUnit, "steps");
  lv_obj_set_pos(labelUnit, 72, BaselineTop(&jetbrains_mono_bold_20, 114));

  labelPercent = makeLabel(page, &jetbrains_mono_42, kColourWhite);
  lv_label_set_text_static(labelPercent, "0%");
  lv_obj_set_pos(labelPercent, 70, BaselineTop(&jetbrains_mono_42, 158));

  labelTarget = makeLabel(page, &jetbrains_mono_bold_20, kColourMuted);
  lv_label_set_text_static(labelTarget, "Goal: 10000");
  lv_obj_set_pos(labelTarget, 72, BaselineTop(&jetbrains_mono_bold_20, 180));

  taskRefresh = lv_task_create(RefreshTaskCallback, 100, LV_TASK_PRIO_MID, this);
  Refresh();
}

Activity::~Activity() {
  if (taskRefresh != nullptr) {
    lv_task_del(taskRefresh);
    taskRefresh = nullptr;
  }
  lv_obj_clean(lv_scr_act());
}

void Activity::SetLabel(lv_obj_t* label, const char* text, int x, int baselineY, const lv_font_t* font, uint32_t colour) {
  lv_label_set_text(label, text);
  lv_obj_set_style_local_text_font(label, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, font);
  lv_obj_set_style_local_text_color(label, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(colour));
  lv_obj_set_pos(label, x, BaselineTop(font, baselineY));
}

void Activity::SelectMetric(uint8_t newMetric, int8_t direction) {
  // Page change uses the display's hardware vertical scroll (as the stock Notifications and
  // Settings pages do): the next page is drawn off-screen in 4-line strips and the ST7789's
  // scroll start moves 4 lines per strip, so the old page slides out as the new one slides in
  // at the panel's own scan rate, with no intermediate full-screen frames.
  if (displayApp != nullptr) {
    displayApp->SetFullRefresh(direction > 0 ? DisplayApp::FullRefreshDirections::Up : DisplayApp::FullRefreshDirections::Down);
  }
  metric = newMetric;
  bar.SetMetric(metric);
  lastMetric = 0xFF;
  lastValue = 0xFFFFFFFFU;
  Refresh();
  lv_obj_invalidate(lv_scr_act());
}

void Activity::UpdateLabels(uint32_t value, uint32_t target, bool met, uint32_t percent, const char* valueText,
                            const char* unitText, const char* targetText) {
  (void) value;
  (void) target;
  const Sport::BarSpec& spec = Sport::kBarSpecs[metric];
  const uint32_t accent = met ? spec.metSymbol : spec.dimSymbol;
  static constexpr const char* titles[3] = {"STEPS", "DISTANCE", "ACTIVE TIME"};
  lv_label_set_text_static(labelTitle, titles[metric]);
  lv_obj_set_style_local_text_color(labelTitle, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(accent));
  char pageText[8];
  std::snprintf(pageText, sizeof(pageText), "%u/3", static_cast<unsigned>(metric + 1));
  lv_label_set_text(labelPage, pageText);
  SetLabel(labelValue, valueText, 70, 92, &jetbrains_mono_42, kColourWhite);
  SetLabel(labelUnit, unitText, 72, 114, &jetbrains_mono_bold_20, kColourUnit);
  char pct[12];
  std::snprintf(pct, sizeof(pct), "%lu%%", static_cast<unsigned long>(percent));
  SetLabel(labelPercent, pct, 70, 158, &jetbrains_mono_42, accent);
  SetLabel(labelTarget, targetText, 72, 180, &jetbrains_mono_bold_20, kColourMuted);
}

void Activity::Refresh() {
  uint32_t value = 0;
  uint32_t target = 1;
  if (metric == 0) {
    value = motionController.NbSteps();
    target = Sport::kStepsTarget;
  } else if (metric == 1) {
    value = Sport::DistanceMeters(motionController.NbSteps());
    target = Sport::kDistanceTargetMeters;
  } else {
    value = motionController.ActiveMinutes();
    target = Sport::kActiveMinutesTarget;
  }

  if (metric == lastMetric && value == lastValue) {
    return;
  }
  lastMetric = metric;
  lastValue = value;

  const bool met = target > 0 && value >= target;
  const uint32_t percent = target > 0 ? static_cast<uint32_t>(std::min<uint64_t>(100ull, (static_cast<uint64_t>(value) * 100ull) / target)) : 0;

  char valueBuf[24] = {};
  const char* unit = "";
  char targetBuf[24] = {};
  if (metric == 0) {
    std::snprintf(valueBuf, sizeof(valueBuf), "%lu", static_cast<unsigned long>(value));
    unit = "steps";
    std::snprintf(targetBuf, sizeof(targetBuf), "Goal: %lu", static_cast<unsigned long>(target));
  } else if (metric == 1) {
    const uint32_t tenths = (value + 50u) / 100u;
    std::snprintf(valueBuf, sizeof(valueBuf), "%lu.%lu", static_cast<unsigned long>(tenths / 10u), static_cast<unsigned long>(tenths % 10u));
    unit = "km";
    std::snprintf(targetBuf, sizeof(targetBuf), "Goal: %lu.%lu km", static_cast<unsigned long>(target / 1000u),
                  static_cast<unsigned long>((target % 1000u) / 100u));
  } else {
    std::snprintf(valueBuf, sizeof(valueBuf), "%lu", static_cast<unsigned long>(value));
    unit = "min";
    std::snprintf(targetBuf, sizeof(targetBuf), "Goal: %lu min", static_cast<unsigned long>(target));
  }

  bar.Update(value, target);
  UpdateLabels(value, target, met, percent, valueBuf, unit, targetBuf);
}

bool Activity::OnTouchEvent(TouchEvents event) {
  if (event == TouchEvents::SwipeUp) {
    if (metric < 2) {
      SelectMetric(static_cast<uint8_t>(metric + 1), +1);
    }
    return true;
  }
  if (event == TouchEvents::SwipeDown) {
    if (metric > 0) {
      SelectMetric(static_cast<uint8_t>(metric - 1), -1);
    } else {
      // At the top of the list: stop the screen so DisplayApp pops back to the Sport face
      // (DisplayApp only maps SwipeRight to "back" because Activity is opened with LeftAnim).
      running = false;
    }
    return true;
  }
  return false;
}
#endif
