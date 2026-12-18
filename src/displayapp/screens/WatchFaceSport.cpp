#ifdef INFINITIME_SON_BUILD
#include "displayapp/screens/WatchFaceSport.h"

#include <lvgl/lvgl.h>
#include <lvgl/src/lv_misc/lv_txt.h>
#include <algorithm>
#include <cstdio>
#include <optional>

#include "components/alarm/AlarmController.h"
#include "components/battery/BatteryController.h"
#include "components/ble/BleController.h"
#include "components/ble/SimpleWeatherService.h"
#include "components/datetime/DateTimeController.h"
#include "components/fs/FS.h"
#include "components/heartrate/HeartRateController.h"
#include "components/motion/MotionController.h"
#include "components/settings/Settings.h"
#include "displayapp/DisplayApp.h"
#include "displayapp/screens/SportAssets.h"
#include "displayapp/screens/SportDigits.h"
#include "displayapp/screens/SportRle.h"
#include "displayapp/screens/SportSeconds.h"

LV_FONT_DECLARE(sport_hr)
LV_FONT_DECLARE(sport_status)

using namespace Pinetime::Applications::Screens;
using namespace Pinetime::Applications;

namespace {
  constexpr uint32_t kColourBlack = 0x000000;
  constexpr uint32_t kColourStatusBg = 0x10130F;
  constexpr uint32_t kColourStatusBorder = 0x2B3321;
  constexpr uint32_t kColourHrBg = 0x171C14;
  constexpr uint32_t kColourHrBorder = 0xC4D92E;
  constexpr uint32_t kColourYellow = 0xE8FF3B;
  constexpr uint32_t kColourWhite = 0xFFFFFF;
  constexpr uint32_t kColourBpm = 0xD8E67A;
  constexpr uint32_t kColourHeart = 0xFF5A5F;
  constexpr uint32_t kColourHrText = 0xFFFFFF;
  constexpr uint8_t kHrValidMin = 30;
  constexpr uint8_t kHrValidMax = 230;

  int BaselineTop(const lv_font_t* font, int baseline) {
    if (font == nullptr) {
      return baseline;
    }
    return baseline - (font->line_height - font->base_line);
  }

  void StyleLabel(lv_obj_t* label, const lv_font_t* font, uint32_t colour) {
    lv_obj_set_style_local_text_font(label, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, font);
    lv_obj_set_style_local_text_color(label, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(colour));
    lv_obj_set_click(label, false);
  }

  void StyleIcon(lv_obj_t* img, const lv_img_dsc_t* src, int x, int y, uint32_t colour) {
    lv_img_set_src(img, src);
    lv_obj_set_pos(img, x, y);
    lv_obj_set_style_local_image_recolor(img, LV_IMG_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(colour));
    lv_obj_set_style_local_image_recolor_opa(img, LV_IMG_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);
    lv_obj_set_click(img, false);
  }

  // Map SimpleWeatherService icon ids to the generated small masks.
  uint8_t WeatherIconSlot(Pinetime::Controllers::SimpleWeatherService::Icons icon) {
    using Icons = Pinetime::Controllers::SimpleWeatherService::Icons;
    switch (icon) {
      case Icons::Sun:
        return 1; // sun
      case Icons::CloudsSun:
        return 0; // sun + cloud (mockup)
      case Icons::Clouds:
      case Icons::BrokenClouds:
      case Icons::Smog:
        return 2; // cloud
      case Icons::CloudShowerHeavy:
      case Icons::CloudSunRain:
        return 3; // rain
      case Icons::Thunderstorm:
        return 4; // storm
      case Icons::Snow:
        return 5; // snow
      default:
        return 0;
    }
  }
}

WatchFaceSport::WatchFaceSport(Controllers::DateTime& dateTimeController,
                               const Controllers::Battery& batteryController,
                               const Controllers::Ble& bleController,
                               const Controllers::AlarmController& alarmController,
                               Controllers::HeartRateController& heartRateController,
                               Controllers::MotionController& motionController,
                               Controllers::Settings& settingsController,
                               Controllers::SimpleWeatherService* weatherController,
                               Controllers::FS& filesystem,
                               Applications::DisplayApp* displayApp)
  : dateTimeController {dateTimeController},
    batteryController {batteryController},
    bleController {bleController},
    heartRateController {heartRateController},
    motionController {motionController},
    settingsController {settingsController},
    weatherController {weatherController},
    displayApp {displayApp},
    // The elbow tile already shows the battery level, so the corner keeps only BLE/alarm/plug.
    statusIcons(batteryController, bleController, alarmController, false) {

  lv_obj_set_style_local_bg_color(lv_scr_act(), LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourBlack));
  lv_obj_set_style_local_bg_opa(lv_scr_act(), LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);

  (void)filesystem;
  SportRle::RegisterDecoder();
  activeStatusFont = &sport_status;
  activeHrFont = &sport_hr;

  // ---- Bars (left / bottom-left) ----
  for (uint8_t i = 0; i < 3; ++i) {
    bars[i].Create(lv_scr_act(), i);
  }

  // ---- Elbow status tile (x = 58..123, y = 92..175) ----
  statusTile = lv_obj_create(lv_scr_act(), nullptr);
  lv_obj_set_pos(statusTile, 58, 92);
  lv_obj_set_size(statusTile, 66, 84);
  lv_obj_set_style_local_radius(statusTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, 10);
  lv_obj_set_style_local_bg_color(statusTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourStatusBg));
  lv_obj_set_style_local_bg_opa(statusTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);
  lv_obj_set_style_local_border_width(statusTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, 1);
  lv_obj_set_style_local_border_color(statusTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourStatusBorder));
  lv_obj_set_click(statusTile, false);

  labelDate = lv_label_create(lv_scr_act(), nullptr);
  StyleLabel(labelDate, activeStatusFont, kColourWhite);
  lv_label_set_text_static(labelDate, "SAT 01");

  weatherIcon = lv_img_create(lv_scr_act(), nullptr);
  StyleIcon(weatherIcon, SportAssets::weatherIcons[0], SportAssets::weatherIconX[0], SportAssets::weatherIconY[0], kColourYellow);

  labelTemp = lv_label_create(lv_scr_act(), nullptr);
  StyleLabel(labelTemp, activeStatusFont, kColourYellow);
  lv_label_set_text_static(labelTemp, "--\xC2\xB0");
  lv_obj_set_pos(labelTemp, 86, BaselineTop(activeStatusFont, 140));

  batteryFrame = lv_img_create(lv_scr_act(), nullptr);
  StyleIcon(batteryFrame, &SportAssets::iconBatteryFrame, SportAssets::batteryFrameX, SportAssets::batteryFrameY, kColourYellow);

  batteryFill = lv_obj_create(lv_scr_act(), nullptr);
  lv_obj_set_pos(batteryFill, 68, 159);
  lv_obj_set_size(batteryFill, 9, 5);
  lv_obj_set_style_local_radius(batteryFill, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, 1);
  lv_obj_set_style_local_bg_color(batteryFill, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourYellow));
  lv_obj_set_style_local_bg_opa(batteryFill, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);
  lv_obj_set_style_local_border_width(batteryFill, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, 0);
  lv_obj_set_click(batteryFill, false);

  labelBattery = lv_label_create(lv_scr_act(), nullptr);
  StyleLabel(labelBattery, activeStatusFont, kColourYellow);
  lv_label_set_text_static(labelBattery, "92%");
  lv_obj_set_pos(labelBattery, 86, BaselineTop(activeStatusFont, 164));

  // ---- Heart-rate tile (bottom-right, x = 124..233, y = 167..228) ----
  hrTile = lv_obj_create(lv_scr_act(), nullptr);
  lv_obj_set_pos(hrTile, 124, 167);
  lv_obj_set_size(hrTile, 110, 62);
  lv_obj_set_style_local_radius(hrTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, 13);
  lv_obj_set_style_local_bg_color(hrTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourHrBg));
  lv_obj_set_style_local_bg_opa(hrTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);
  lv_obj_set_style_local_border_width(hrTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, 2);
  lv_obj_set_style_local_border_color(hrTile, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourHrBorder));
  lv_obj_set_click(hrTile, false);

  heartIcon = lv_img_create(lv_scr_act(), nullptr);
  StyleIcon(heartIcon, &SportAssets::iconHeart, SportAssets::heartIconX, SportAssets::heartIconY, kColourHeart);

  labelHr = lv_label_create(lv_scr_act(), nullptr);
  StyleLabel(labelHr, activeHrFont, kColourHrText);
  lv_label_set_text_static(labelHr, "--");
  CenterLabel(labelHr, "--", 184, 202);

  chevronIcon = lv_img_create(lv_scr_act(), nullptr);
  StyleIcon(chevronIcon, &SportAssets::iconChevron, SportAssets::chevronIconX, SportAssets::chevronIconY, kColourYellow);

  bpmImage = lv_img_create(lv_scr_act(), nullptr);
  lv_img_set_src(bpmImage, &SportDigits::bpmImg);
  lv_obj_set_pos(bpmImage, 184 - static_cast<int>(SportAssets::bpmW + 1) / 2, 217 + SportAssets::bpmYOff);
  lv_obj_set_click(bpmImage, false);

  // ---- Hero clock ----
  for (int i = 0; i < 2; ++i) {
    hourImg[i] = lv_img_create(lv_scr_act(), nullptr);
    minuteImg[i] = lv_img_create(lv_scr_act(), nullptr);
    secondImg[i] = lv_img_create(lv_scr_act(), nullptr);
    lv_obj_set_click(hourImg[i], false);
    lv_obj_set_click(minuteImg[i], false);
    lv_obj_set_click(secondImg[i], false);
  }

  // Status icons widget last so it stays in the clear top-right corner.
  statusIcons.Create();

  taskRefresh = lv_task_create(RefreshTaskCallback, 100, LV_TASK_PRIO_MID, this);
  Refresh();
}

WatchFaceSport::~WatchFaceSport() {
  if (taskRefresh != nullptr) {
    lv_task_del(taskRefresh);
    taskRefresh = nullptr;
  }
  lv_obj_clean(lv_scr_act());
}

void WatchFaceSport::CenterLabel(lv_obj_t* label, const char* text, int centerX, int baselineY, int letterSpace) {
  const lv_font_t* font = lv_obj_get_style_text_font(label, LV_LABEL_PART_MAIN);
  lv_obj_set_style_local_text_letter_space(label, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, letterSpace);
  lv_point_t sz = {};
  _lv_txt_get_size(&sz, text, font, letterSpace, 0, LV_COORD_MAX, LV_TXT_FLAG_NONE);
  lv_obj_set_pos(label, centerX - sz.x / 2, BaselineTop(font, baselineY));
}

void WatchFaceSport::SetDigit(lv_obj_t* img, const lv_img_dsc_t* imgs, uint8_t digit, const SportAssets::Glyph& g,
                              int originX, int penPx, int baselineY, uint8_t& shownDigit) {
  if (shownDigit != digit) {
    lv_img_set_src(img, &imgs[digit]);
    shownDigit = digit;
  }
  lv_obj_set_pos(img, originX + penPx + g.xOff, baselineY + g.yOff);
}

void WatchFaceSport::PlacePair(lv_obj_t* img[2], uint8_t value, const SportAssets::Glyph table[10],
                               const lv_img_dsc_t* imgs, int spacingQ8, int originX, int baselineY, uint8_t shown[2]) {
  const uint8_t tens = value / 10;
  const uint8_t ones = value % 10;
  const int pen0 = 0;
  // Same integer pen position as the generator used when composing two-digit strings.
  const int pen1 = ((static_cast<int>(table[tens].advQ8) + spacingQ8) + 128) >> 8;
  SetDigit(img[0], imgs, tens, table[tens], originX, pen0, baselineY, shown[0]);
  SetDigit(img[1], imgs, ones, table[ones], originX, pen1, baselineY, shown[1]);
}

void WatchFaceSport::UpdateClock() {
  const uint8_t hour = static_cast<uint8_t>(dateTimeController.Hours());
  const uint8_t minute = static_cast<uint8_t>(dateTimeController.Minutes());
  const uint8_t second = static_cast<uint8_t>(dateTimeController.Seconds());
  const uint8_t day = static_cast<uint8_t>(dateTimeController.Day());
  const uint8_t weekday = static_cast<uint8_t>(dateTimeController.DayOfWeek());

  if (hour != lastHour) {
    PlacePair(hourImg,
              hour,
              SportAssets::hourDigits,
              SportDigits::hourDigitImgs,
              SportAssets::hourSpacingQ8,
              96,
              74,
              shownHour);
    lastHour = hour;
  }
  if (minute != lastMinute) {
    PlacePair(minuteImg,
              minute,
              SportAssets::minuteDigits,
              SportDigits::minuteDigitImgs,
              SportAssets::minuteSpacingQ8,
              132,
              152,
              shownMinute);
    lastMinute = minute;
  }
  if (second != lastSecond) {
    PlacePair(secondImg,
              second,
              SportAssets::secondDigits,
              SportAssets::secondDigitImgs,
              SportAssets::secondSpacingQ8,
              193,
              74,
              shownSecond);
    lastSecond = second;
  }

  if (day != lastDay || weekday != lastWeekday) {
    char dateBuf[16];
    std::snprintf(dateBuf,
                  sizeof(dateBuf),
                  "%s %02u",
                  dateTimeController.DayOfWeekShortToString(),
                  static_cast<unsigned>(day));
    lv_label_set_text(labelDate, dateBuf);
    CenterLabel(labelDate, dateBuf, 91, 114);
    lastDay = day;
    lastWeekday = weekday;
  }
}

void WatchFaceSport::UpdateBars() {
  const uint32_t steps = motionController.NbSteps();
  const uint32_t distance = Sport::DistanceMeters(steps);
  const uint32_t active = motionController.ActiveMinutes();

  if (steps != lastSteps) {
    bars[0].Update(steps, Sport::kStepsTarget);
    lastSteps = steps;
  }
  if (distance != lastDistanceMeters) {
    bars[1].Update(distance, Sport::kDistanceTargetMeters);
    lastDistanceMeters = distance;
  }
  if (active != lastActiveMinutes) {
    bars[2].Update(active, Sport::kActiveMinutesTarget);
    lastActiveMinutes = active;
  }
}

void WatchFaceSport::UpdateWeather(bool hasWeather, int16_t tempCelsius, uint8_t iconId) {
  int16_t shownTemp = 0x7FFE; // sentinel for "--"
  uint8_t slot = 0;
  if (hasWeather) {
    if (settingsController.GetWeatherFormat() == Controllers::Settings::WeatherFormat::Imperial) {
      shownTemp = static_cast<int16_t>(tempCelsius * 9 / 5 + 32);
    } else {
      shownTemp = tempCelsius;
    }
    slot = WeatherIconSlot(static_cast<Controllers::SimpleWeatherService::Icons>(iconId));
  }
  if (shownTemp != lastWeatherTemp) {
    if (hasWeather) {
      lv_label_set_text_fmt(labelTemp, "%d\xC2\xB0", static_cast<int>(shownTemp));
    } else {
      lv_label_set_text_static(labelTemp, "--\xC2\xB0");
    }
    lv_obj_set_pos(labelTemp, 86, BaselineTop(activeStatusFont, 140));
    lastWeatherTemp = shownTemp;
  }
  if (static_cast<int16_t>(slot) != lastWeatherIcon) {
    lv_img_set_src(weatherIcon, SportAssets::weatherIcons[slot]);
    lv_obj_set_pos(weatherIcon, SportAssets::weatherIconX[slot], SportAssets::weatherIconY[slot]);
    lv_obj_set_style_local_image_recolor(weatherIcon, LV_IMG_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourYellow));
    lv_obj_set_style_local_image_recolor_opa(weatherIcon, LV_IMG_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);
    lastWeatherIcon = static_cast<int16_t>(slot);
  }
}

void WatchFaceSport::UpdateStatusTile() {
  bool hasWeather = false;
  int16_t tempCelsius = 0;
  uint8_t iconId = 0;
  if (weatherController != nullptr) {
    const auto current = weatherController->Current();
    if (current.has_value()) {
      hasWeather = true;
      tempCelsius = current->temperature.Celsius();
      iconId = static_cast<uint8_t>(current->iconId);
    }
  }
  UpdateWeather(hasWeather, tempCelsius, iconId);

  const uint8_t pct = batteryController.PercentRemaining();
  if (pct != lastBattery) {
    lv_label_set_text_fmt(labelBattery, "%u%%", static_cast<unsigned>(pct));
    lv_obj_set_pos(labelBattery, 86, BaselineTop(activeStatusFont, 164));
    if (pct == 0) {
      lv_obj_set_hidden(batteryFill, true);
    } else {
      uint16_t w = static_cast<uint16_t>((pct * 10u + 50u) / 100u);
      if (w < 1) {
        w = 1;
      }
      if (w > 10) {
        w = 10;
      }
      lv_obj_set_size(batteryFill, w, 5);
      lv_obj_set_hidden(batteryFill, false);
    }
    lastBattery = pct;
  }
}

void WatchFaceSport::UpdateHeartRateTile() {
  const uint8_t bpm = heartRateController.HeartRate();
  const bool valid = heartRateController.State() == Controllers::HeartRateController::States::Running && bpm >= kHrValidMin &&
                     bpm <= kHrValidMax;
  if (valid != lastHrValid || (valid && bpm != lastBpm)) {
    char buf[8];
    if (valid) {
      std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(bpm));
    } else {
      std::snprintf(buf, sizeof(buf), "--");
    }
    lv_label_set_text(labelHr, buf);
    CenterLabel(labelHr, buf, 184, 202);
    lv_obj_set_style_local_text_color(labelHr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourHrText));
    lastHrValid = valid;
    lastBpm = bpm;
  }
}

void WatchFaceSport::Refresh() {
  statusIcons.Update();
  UpdateClock();
  UpdateBars();
  UpdateStatusTile();
  UpdateHeartRateTile();
}

bool WatchFaceSport::OnTouchEvent(TouchEvents event) {
  if (event == TouchEvents::Tap) {
    // Dedicated HR tile: x = 124..234, y = 167..229.
    if (tapX >= 124 && tapX <= 234 && tapY >= 167 && tapY <= 229) {
      if (displayApp != nullptr) {
        displayApp->StartApp(Apps::HeartRate, DisplayApp::FullRefreshDirections::None);
      }
      return true;
    }
    // Bars area: left stem strips plus the bottom arc/tail/symbol band. The status tile
    // (x 58..123, y 92..175) is deliberately not part of it.
    if ((tapY >= 181 && tapX <= 120) || tapX <= 54) {
      if (displayApp != nullptr) {
        displayApp->StartApp(Apps::Activity, DisplayApp::FullRefreshDirections::LeftAnim);
      }
      return true;
    }
  }
  return false;
}

bool WatchFaceSport::OnTouchEvent(uint16_t x, uint16_t y) {
  tapX = x;
  tapY = y;
  return false;
}
#endif
