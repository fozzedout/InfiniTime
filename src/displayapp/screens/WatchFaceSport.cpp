#ifdef INFINITIME_SON_BUILD
#include "displayapp/screens/WatchFaceSport.h"

#include <lvgl/lvgl.h>
#include <lvgl/src/lv_misc/lv_txt.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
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
  if (taskPress != nullptr) {
    lv_task_del(taskPress);
    taskPress = nullptr;
  }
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

Screen::HeartRateView WatchFaceSport::GetHeartRateView() const {
  if (heartRateController.State() == Controllers::HeartRateController::States::Stopped) {
    return HeartRateView::None;
  }
  const uint8_t bpm = heartRateController.HeartRate();
  const bool valid = heartRateController.State() == Controllers::HeartRateController::States::Running && bpm >= kHrValidMin &&
                     bpm <= kHrValidMax;
  return valid ? HeartRateView::Shown : HeartRateView::Waiting;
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
  int gx = lastX;
  int gy = lastY;
  bool fingerDown = false;
  if (displayApp != nullptr) {
    gx = displayApp->Touch().GetX();
    gy = displayApp->Touch().GetY();
    fingerDown = displayApp->Touch().IsTouching();
  }

  if (event == TouchEvents::Tap || event == TouchEvents::DoubleTap) {
    // The controller reports Tap/DoubleTap after the finger has lifted (after its double-tap
    // window). Work out which press the gesture belongs to:
    //  - the press still being tracked, if the finger is actually up (its lift sample was lost
    //    or has not been polled yet): finish it now with its own verdict;
    //  - the press that ended just before, if the gesture lands where that press lifted: it has
    //    already had its verdict on lift (it would have opened Activity if it qualified);
    //  - otherwise a press that no touching sample reached (e.g. a quick tap while the face was
    //    busy drawing): judge it on the gesture's own point.
    // A press that is still down when a gesture arrives is a newer press; the gesture is left
    // alone so it cannot end or veto that press (a DoubleTap reported on the second touch of a
    // double tap on the bars is swallowed so it does not put the watch to sleep; that press
    // opens Activity on lift).
    if (pressActive && fingerDown) {
      return event == TouchEvents::DoubleTap && pressOnBars && !pressCancelled;
    }
    int px = gx;
    int py = gy;
    bool known = false;
    bool qualifies = false;
    if (pressActive) {
      px = downX;
      py = downY;
      known = true;
      qualifies = pressOnBars && !pressCancelled;
      if (!qualifies) {
        SetBarsHighlight(false);
      }
      EndPress();
    } else if (lastPressValid && (xTaskGetTickCount() - pressEndTick) < pdMS_TO_TICKS(kGestureMatchMs) &&
               std::abs(gx - lastX) <= kTapSlop && std::abs(gy - lastY) <= kTapSlop) {
      px = downX;
      py = downY;
      known = true;
      qualifies = false; // a qualifying press opened Activity on lift and this face is gone
    }
    lastPressValid = false;

    if (event == TouchEvents::Tap && px >= 124 && px <= 234 && py >= 167 && py <= 229) {
      // Dedicated HR tile: x = 124..234, y = 167..229.
      if (displayApp != nullptr) {
        displayApp->StartApp(Apps::HeartRate, DisplayApp::FullRefreshDirections::None);
      }
      return true;
    }
    // Bars area (Sport::BarsHit): left stem strips plus the bottom arc/tail/symbol band. A
    // DoubleTap on the bars also opens Activity rather than putting the watch to sleep.
    if (known ? qualifies : Sport::BarsHit(px, py)) {
      OpenActivity();
      return true;
    }
    return false;
  }
  if (event == TouchEvents::LongTap) {
    return pressActive && pressOnBars && !pressCancelled;
  }
  if (event == TouchEvents::SwipeUp || event == TouchEvents::SwipeDown || event == TouchEvents::SwipeLeft ||
      event == TouchEvents::SwipeRight) {
    if (pressActive && pressOnBars && !pressCancelled) {
      if (fingerDown) {
        TrackPress(gx, gy);
      }
      if (!pressCancelled) {
        return true;
      }
    }
    return false;
  }
  return false;
}

bool WatchFaceSport::OnTouchEvent(uint16_t x, uint16_t y) {
  // Only called by DisplayApp while a finger is down.
  if (!pressActive) {
    BeginPress(x, y);
  } else {
    TrackPress(x, y);
  }
  return false;
}

void WatchFaceSport::BeginPress(int x, int y) {
  pressActive = true;
  pressCancelled = false;
  lastPressValid = false;
  downX = x;
  downY = y;
  lastX = x;
  lastY = y;
  pressOnBars = Sport::BarsHit(x, y);
  if (pressOnBars) {
    SetBarsHighlight(true);
  }
  if (taskPress == nullptr) {
    taskPress = lv_task_create(PressTaskCallback, 20, LV_TASK_PRIO_MID, this);
  }
}

// Fed only with samples taken while the finger is down: the lift frame's coordinates are never
// used to judge travel.
void WatchFaceSport::TrackPress(int x, int y) {
  lastX = x;
  lastY = y;
  if (pressOnBars && !pressCancelled && (std::abs(x - downX) > kTapSlop || std::abs(y - downY) > kTapSlop)) {
    CancelPress();
  }
}

void WatchFaceSport::CancelPress() {
  pressCancelled = true;
  SetBarsHighlight(false);
}

void WatchFaceSport::EndPress() {
  pressActive = false;
  lastPressValid = true;
  pressEndTick = xTaskGetTickCount();
  if (taskPress != nullptr) {
    lv_task_del(taskPress);
    taskPress = nullptr;
  }
}

void WatchFaceSport::OpenActivity() {
  if (activityRequested) {
    return;
  }
  activityRequested = true;
  if (displayApp != nullptr) {
    displayApp->StartApp(Apps::Activity, DisplayApp::FullRefreshDirections::LeftAnim);
  }
}

void WatchFaceSport::SetBarsHighlight(bool on) {
  for (uint8_t i = 0; i < 3; ++i) {
    bars[i].SetHighlight(on);
  }
}

void WatchFaceSport::PollPress() {
  if (!pressActive) {
    return;
  }
  if (displayApp == nullptr) {
    EndPress();
    return;
  }
  if (displayApp->Touch().IsTouching()) {
    TrackPress(displayApp->Touch().GetX(), displayApp->Touch().GetY());
    return;
  }
  // Lifted: judge the press on its touching samples only.
  if (pressOnBars && !pressCancelled) {
    OpenActivity();
  } else {
    SetBarsHighlight(false);
  }
  EndPress();
}

void WatchFaceSport::PressTaskCallback(lv_task_t* task) {
  static_cast<WatchFaceSport*>(task->user_data)->PollPress();
}
#endif
