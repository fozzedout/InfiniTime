#include "displayapp/screens/WatchFaceEngine.h"

#include <lvgl/lvgl.h>
#include <cstdlib>

#include "displayapp/screens/Symbols.h"
#include "components/battery/BatteryController.h"
#include "components/datetime/DateTimeController.h"
#include "components/heartrate/HeartRateController.h"
#include "components/motion/MotionController.h"
#include "components/motor/MotorController.h"
#include "components/settings/Settings.h"
#include "systemtask/Messages.h"
#include "systemtask/SystemTask.h"

using namespace Pinetime::Applications::Screens;
using HrStates = Pinetime::Controllers::HeartRateController::States;

WatchFaceEngine* WatchFaceEngine::active = nullptr;

namespace {
  // HR band colours (everyday label + PRIME background)
  constexpr uint32_t kColourCold = 0x0040FF; // blue
  constexpr uint32_t kColourWarm = 0xFFC800; // amber
  constexpr uint32_t kColourWork = 0x00D040; // green
  constexpr uint32_t kColourRed = 0xFF0000;  // red
  constexpr uint32_t kColourNoData = 0x202020;
  constexpr uint32_t kColourLostGrey = 0x606060;
  constexpr uint32_t kColourLostWhite = 0xFFFFFF;
  constexpr uint32_t kColourBarBg = 0x202020;
  constexpr uint32_t kColourTick = 0x606060;
  constexpr uint32_t kColourGrayText = 0x808080;
  constexpr uint32_t kColourNoReading = 0x606060;

  constexpr uint32_t kRefreshPeriodMs = 100; // matches the PPG cadence
  constexpr uint32_t kBlinkPeriodMs = 500;   // LOST blinks at 1 Hz (500 ms grey / 500 ms white)

  // Motion detector: |dX| + |dY| + |dZ| above this counts as motion (~0.1 g at ~1024 counts/g).
  constexpr int32_t kMotionThreshold = 100;

  // Haptics. Arrival in a band is announced once; leaving a band never buzzes.
  constexpr uint8_t kBuzzEnterWorkMs = 40;
  constexpr uint8_t kBuzzEnterRedMs = 40;
  constexpr uint16_t kBuzzEnterRedGapMs = 150;
  constexpr uint8_t kBuzzPrimeEntryMs = 200;
  constexpr uint8_t kBuzzPrimeExitMs = 255;
  constexpr uint16_t kBuzzPrimeExitGapMs = 200;
  constexpr uint8_t kBuzzRefusedMs = 60;
  constexpr uint16_t kBuzzRefusedGapMs = 150;

  constexpr uint8_t kBattLow = 10;           // below this PRIME is refused
  constexpr uint8_t kBattTight = 15;         // 10..14 % uses the shorter cap
  constexpr uint8_t kBattLabelWarning = 15;  // battery label turns red below this

  // Everyday band bar geometry (x = 20..220, bpm range 60..200).
  constexpr int32_t kBarX = 20;
  constexpr int32_t kBarWidth = 200;
  constexpr int32_t kBarMinBpm = 60;
  constexpr int32_t kBarMaxBpm = 200;

  inline uint32_t Elapsed(uint32_t now, uint32_t since) {
    return now - since;
  }

  int32_t BpmToBarX(uint8_t bpm) {
    constexpr int32_t span = kBarMaxBpm - kBarMinBpm;
    int32_t clamped = static_cast<int32_t>(bpm);
    if (clamped < kBarMinBpm) {
      clamped = kBarMinBpm;
    }
    if (clamped > kBarMaxBpm) {
      clamped = kBarMaxBpm;
    }
    const int32_t offset = (clamped - kBarMinBpm) * kBarWidth;
    // Round to the nearest pixel: 120, 140, 190 -> 106, 134, 206.
    return kBarX + (offset + span / 2) / span;
  }
}

WatchFaceEngine::WatchFaceEngine(Controllers::DateTime& dateTimeController,
                                 const Controllers::Battery& batteryController,
                                 Controllers::HeartRateController& heartRateController,
                                 Controllers::MotionController& motionController,
                                 Controllers::MotorController& motorController,
                                 Controllers::Settings& settingsController,
                                 System::SystemTask& systemTask)
  : dateTimeController {dateTimeController},
    batteryController {batteryController},
    heartRateController {heartRateController},
    motionController {motionController},
    motorController {motorController},
    settingsController {settingsController},
    systemTask {systemTask},
    wakeLock {systemTask} {
  active = this;

  warmUp = settingsController.GetHrWarmUp();
  workUp = settingsController.GetHrWorkUp();
  redUp = settingsController.GetHrRedUp();

  // ---- EVERYDAY ----
  // Step count, top middle: the only label on this face that can hold 5 digits.
  labelSteps = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(labelSteps, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_bold_20);
  lv_obj_set_style_local_text_color(labelSteps, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourGrayText));
  lv_label_set_text_fmt(labelSteps, "%lu", static_cast<unsigned long>(motionController.NbSteps()));
  lv_obj_align(labelSteps, nullptr, LV_ALIGN_IN_TOP_MID, 0, 4);
  lv_obj_set_auto_realign(labelSteps, true);

  labelBatt = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(labelBatt, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_bold_20);
  lv_obj_set_style_local_text_color(labelBatt, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourGrayText));
  lv_label_set_text_fmt(labelBatt, "%d%%", static_cast<int>(batteryController.PercentRemaining()));
  lv_obj_align(labelBatt, nullptr, LV_ALIGN_IN_TOP_RIGHT, -6, 4);
  lv_obj_set_auto_realign(labelBatt, true);

  labelTime = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(labelTime, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_76);
  lv_obj_set_style_local_text_color(labelTime, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, LV_COLOR_WHITE);
  lv_label_set_text_static(labelTime, "0:00");
  lv_obj_align(labelTime, nullptr, LV_ALIGN_CENTER, 0, -40);
  lv_obj_set_auto_realign(labelTime, true);

  labelDate = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(labelDate, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_bold_20);
  lv_obj_set_style_local_text_color(labelDate, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourGrayText));
  lv_label_set_text_static(labelDate, "");
  lv_obj_align(labelDate, nullptr, LV_ALIGN_CENTER, 0, 12);
  lv_obj_set_auto_realign(labelDate, true);

  labelHr = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(labelHr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_42);
  lv_obj_set_style_local_text_color(labelHr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourNoReading));
  lv_label_set_text_static(labelHr, "--");
  lv_obj_align(labelHr, nullptr, LV_ALIGN_CENTER, 12, 62);
  lv_obj_set_auto_realign(labelHr, true);

  iconHeart = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(iconHeart, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_bold_20);
  lv_obj_set_style_local_text_color(iconHeart, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourNoReading));
  lv_label_set_text_static(iconHeart, Symbols::heartBeat);
  lv_obj_align(iconHeart, labelHr, LV_ALIGN_OUT_LEFT_MID, -6, 0);

  barHeat = lv_bar_create(lv_scr_act(), nullptr);
  lv_obj_set_size(barHeat, 200, 10);
  lv_obj_set_pos(barHeat, 20, 216);
  lv_obj_set_style_local_radius(barHeat, LV_BAR_PART_BG, LV_STATE_DEFAULT, 2);
  lv_obj_set_style_local_bg_color(barHeat, LV_BAR_PART_BG, LV_STATE_DEFAULT, lv_color_hex(kColourBarBg));
  lv_obj_set_style_local_border_width(barHeat, LV_BAR_PART_BG, LV_STATE_DEFAULT, 0);
  lv_obj_set_style_local_radius(barHeat, LV_BAR_PART_INDIC, LV_STATE_DEFAULT, 2);
  lv_obj_set_style_local_bg_color(barHeat, LV_BAR_PART_INDIC, LV_STATE_DEFAULT, lv_color_hex(kColourCold));
  lv_bar_set_range(barHeat, 60, 200);
  lv_bar_set_value(barHeat, 60, LV_ANIM_OFF);

  lv_obj_t* ticks[3] = {nullptr, nullptr, nullptr};
  for (auto& tick : ticks) {
    tick = lv_obj_create(lv_scr_act(), nullptr);
    lv_obj_set_size(tick, 2, 16);
    lv_obj_set_style_local_radius(tick, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, 0);
    lv_obj_set_style_local_border_width(tick, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, 0);
    lv_obj_set_style_local_bg_opa(tick, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);
    lv_obj_set_style_local_bg_color(tick, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, lv_color_hex(kColourTick));
    lv_obj_set_y(tick, 213);
  }
  tick120 = ticks[0];
  tick140 = ticks[1];
  tick190 = ticks[2];
  UpdateTicks();

  // ---- PRIME ---- Created once, only hidden/shown. Nothing is created or deleted per tick.
  labelPrimeHr = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(labelPrimeHr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_76);
  lv_obj_set_style_local_text_color(labelPrimeHr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, LV_COLOR_WHITE);
  lv_label_set_text_static(labelPrimeHr, "--");
  lv_obj_align(labelPrimeHr, nullptr, LV_ALIGN_CENTER, 0, -8);
  lv_obj_set_auto_realign(labelPrimeHr, true);
  lv_obj_set_hidden(labelPrimeHr, true);

  labelBand = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(labelBand, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_bold_20);
  lv_obj_set_style_local_text_color(labelBand, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, LV_COLOR_WHITE);
  lv_label_set_text_static(labelBand, "WAIT");
  lv_obj_align(labelBand, nullptr, LV_ALIGN_IN_TOP_MID, 0, 14);
  lv_obj_set_auto_realign(labelBand, true);
  lv_obj_set_hidden(labelBand, true);

  labelLeft = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(labelLeft, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_bold_20);
  lv_obj_set_style_local_text_color(labelLeft, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, LV_COLOR_WHITE);
  lv_label_set_text_static(labelLeft, "8:00");
  lv_obj_align(labelLeft, nullptr, LV_ALIGN_IN_BOTTOM_MID, 0, -14);
  lv_obj_set_auto_realign(labelLeft, true);
  lv_obj_set_hidden(labelLeft, true);

  labelMsg = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_font(labelMsg, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_bold_20);
  lv_obj_set_style_local_text_color(labelMsg, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, LV_COLOR_WHITE);
  lv_label_set_text_static(labelMsg, "");
  lv_obj_align(labelMsg, nullptr, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_auto_realign(labelMsg, true);
  lv_obj_set_hidden(labelMsg, true);

  taskRefresh = lv_task_create(RefreshTaskCallback, kRefreshPeriodMs, LV_TASK_PRIO_MID, this);

  Refresh();
}

WatchFaceEngine::~WatchFaceEngine() {
  if (taskOneShot != nullptr) {
    lv_task_del(taskOneShot);
    taskOneShot = nullptr;
  }
  lv_task_del(taskRefresh);
  if (wakeLockHeld) {
    wakeLock.Release();
    wakeLockHeld = false;
  }
  // The screen background belongs to every screen; put the black back.
  SetScreenBackground(LV_COLOR_BLACK);
  lv_obj_clean(lv_scr_act());
  snapshotState = "gone";
  snapshotBand = "none";
  snapshotEditing = false;
  snapshotEditTarget = "none";
  if (active == this) {
    active = nullptr;
  }
}

void WatchFaceEngine::Refresh() {
  const uint32_t now = lv_tick_get();

  switch (state) {
    case State::Everyday:
      RefreshEveryday(now);
      break;
    case State::Arming:
    case State::Refused:
      break; // decided by the one-shot task
    case State::Prime:
      RefreshPrime(now);
      break;
  }

  // Haptic sequencer: at most one short pulse per tick, so the gaps are exact to one tick.
  if (pendingBuzzes > 0 && static_cast<int32_t>(now - buzzNext) >= 0) {
    motorController.RunForDuration(buzzMs);
    pendingBuzzes--;
    // The gap is measured from the END of this pulse. Starting the next RunForDuration while the
    // previous one is still running would just extend it (xTimerChangePeriod restarts the timer
    // without dropping the motor pin), joining two buzzes into one long one.
    buzzNext = now + buzzMs + buzzGapMs;
  }

  PublishSnapshot(now);
}

void WatchFaceEngine::RefreshEveryday(uint32_t now) {
  UpdateClock();

  displayedBattery = batteryController.PercentRemaining();
  if (displayedBattery.IsUpdated()) {
    const uint8_t pct = displayedBattery.Get();
    lv_label_set_text_fmt(labelBatt, "%d%%", static_cast<int>(pct));
    lv_obj_set_style_local_text_color(labelBatt,
                                      LV_LABEL_PART_MAIN,
                                      LV_STATE_DEFAULT,
                                      pct < kBattLabelWarning ? lv_color_hex(kColourRed) : lv_color_hex(kColourGrayText));
  }

  displayedSteps = motionController.NbSteps();
  if (displayedSteps.IsUpdated()) {
    lv_label_set_text_fmt(labelSteps, "%lu", static_cast<unsigned long>(displayedSteps.Get()));
  }

  const uint8_t bpm = heartRateController.HeartRate();
  const bool valid = heartRateController.State() == HrStates::Running && ValidBpm(bpm);
  if (valid) {
    if (band == Band::NoData) {
      SnapBand(now, bpm); // first reading: no dwell, there is no previous band to flicker from
    } else {
      UpdateBands(now, bpm);
    }
  }
  SetHrLabel(valid ? bpm : 0);
  lv_bar_set_value(barHeat, valid ? static_cast<int16_t>(bpm) : 60, LV_ANIM_OFF);

  // Recolour only when the committed band (or the no-reading state) changes.
  const uint8_t colourKey = valid ? static_cast<uint8_t>(band) : 0xFFU;
  if (colourKey != everydayColourKey) {
    everydayColourKey = colourKey;
    ApplyEverydayColours();
  }
}

void WatchFaceEngine::RefreshPrime(uint32_t now) {
  UpdateClock();

  const uint32_t elapsedMs = Elapsed(now, primeStart);
  const uint32_t capMs = primeCapS * 1000;

  const uint32_t remainingS = elapsedMs < capMs ? (capMs - elapsedMs) / 1000 : 0;
  displayedRemaining = remainingS;
  if (displayedRemaining.IsUpdated()) {
    const uint32_t value = displayedRemaining.Get();
    lv_label_set_text_fmt(labelLeft,
                          "%lu:%02lu",
                          static_cast<unsigned long>(value / 60),
                          static_cast<unsigned long>(value % 60));
  }

  UpdateBattery(now);
  if (state != State::Prime) {
    return;
  }
  UpdateMotion(now);
  if (state != State::Prime) {
    return;
  }
  UpdateHeartRate(now);
  if (state != State::Prime) {
    return;
  }

  if (editing && Elapsed(now, lastEditInput) >= kEditIdleMs) {
    LeaveEdit(true);
  }
  if (state == State::Prime && elapsedMs >= capMs) {
    ExitPrime(now, ExitReason::Time);
  }
}

void WatchFaceEngine::UpdateClock() {
  const uint16_t minutes = static_cast<uint16_t>(static_cast<uint16_t>(dateTimeController.Hours()) * 60U + dateTimeController.Minutes());
  displayedMinutes = minutes;
  if (!displayedMinutes.IsUpdated()) {
    return;
  }
  // 24 h, no leading zero on the hour (mono_76: at most 5 characters, 228 px at 240 px wide).
  lv_label_set_text_fmt(labelTime,
                        "%d:%02d",
                        static_cast<int>(dateTimeController.Hours()),
                        static_cast<int>(dateTimeController.Minutes()));
  lv_label_set_text_fmt(labelDate,
                        "%s %d %s",
                        dateTimeController.DayOfWeekShortToString(),
                        static_cast<int>(dateTimeController.Day()),
                        dateTimeController.MonthShortToString());
}

void WatchFaceEngine::UpdateHeartRate(uint32_t now) {
  const uint8_t bpm = heartRateController.HeartRate();
  const bool valid = heartRateController.State() == HrStates::Running && ValidBpm(bpm);

  const bool justLocked = valid && !lostActive && !hrLocked;
  if (valid) {
    if (lostActive) {
      // Leaving LOST commits immediately: no blink, no dwell.
      lostActive = false;
      zeroSince = 0;
      hrLocked = true;
      SnapBand(now, bpm);
    } else {
      hrLocked = true;
      zeroSince = 0;
      if (band == Band::NoData) {
        SnapBand(now, bpm);
      } else {
        UpdateBands(now, bpm);
      }
    }
    primeWaitShown = false;
    currentBpm = bpm;
    if (justLocked) {
      // WAIT -> colour: repaint the whole PRIME appearance once, on the transition only.
      PaintPrime();
    }
    PaintPrimeDigits(currentBpm);
    return;
  }

  // No usable reading. A new sample window (6.4 s) is not a lost sensor.
  if (zeroSince == 0) {
    zeroSince = now;
  }

  if (!lostActive) {
    const bool lost = hrLocked ? Elapsed(now, zeroSince) >= kLostAfterLockMs : Elapsed(now, primeStart) >= kLostFromEntryMs;
    if (lost) {
      lostActive = true;
      lostSince = now;
      blinkPhase = false;
      band = Band::NoData;
      pendingBand = Band::NoData;
      pendingSince = now;
      primeWaitShown = false;
      currentBpm = 0;
      PaintPrime();
    } else if (!hrLocked && !primeWaitShown) {
      // WAIT is already on screen after entry; only paint it if it is not.
      primeWaitShown = true;
      PaintPrime();
    }
    return;
  }

  // LOST: blink at 1 Hz, and exit after 60 s (the only "off wrist" this firmware can express).
  const bool phase = ((now / kBlinkPeriodMs) % 2U) != 0U;
  if (phase != blinkPhase) {
    blinkPhase = phase;
    PaintPrime();
  }
  if (Elapsed(now, lostSince) >= kOffWristExitMs) {
    ExitPrime(now, ExitReason::OffWrist);
  }
}

void WatchFaceEngine::UpdateBands(uint32_t now, uint8_t bpm) {
  // The candidate is derived from the COMMITTED band, not from the previous candidate: a reading
  // that sits inside the hysteresis dead zone (e.g. 138 while WARM, WORK needs 140 to enter)
  // must not keep a WORK candidate alive. That is the difference between "138/142 jitter" and
  // "held >= 140 for 4 s".
  const Band target = NextBand(band, bpm);
  if (target == band) {
    // still inside the committed band, nothing pending
    pendingBand = band;
    pendingSince = now;
    return;
  }
  if (target != pendingBand) {
    pendingBand = target;
    pendingSince = now;
    return;
  }
  if (Elapsed(now, pendingSince) >= kDwellMs) {
    CommitBand(now, pendingBand);
  }
}

WatchFaceEngine::Band WatchFaceEngine::NextBand(Band current, uint8_t bpm) const {
  // No previous band: snap to where the reading is, with no hysteresis and no dwell.
  if (current == Band::NoData) {
    if (bpm >= redUp) {
      return Band::Red;
    }
    if (bpm >= workUp) {
      return Band::Work;
    }
    if (bpm >= warmUp) {
      return Band::Warm;
    }
    return Band::Cold;
  }

  Band next = current;
  // Rising edges use the upper threshold. Sequential (not else-if), so one reading can climb
  // several bands at once, e.g. COLD straight to RED when a hard effort starts.
  if (next == Band::Cold && bpm >= warmUp) {
    next = Band::Warm;
  }
  if (next == Band::Warm && bpm >= workUp) {
    next = Band::Work;
  }
  if (next == Band::Work && bpm >= redUp) {
    next = Band::Red;
  }
  // ... falling edges use the lower one (hysteresis).
  if (next == Band::Red && bpm < static_cast<uint8_t>(redUp - kHysteresis)) {
    next = Band::Work;
  }
  if (next == Band::Work && bpm < static_cast<uint8_t>(workUp - kHysteresis)) {
    next = Band::Warm;
  }
  if (next == Band::Warm && bpm < static_cast<uint8_t>(warmUp - kHysteresis)) {
    next = Band::Cold;
  }
  return next;
}

void WatchFaceEngine::SnapBand(uint32_t now, uint8_t bpm) {
  const Band next = NextBand(Band::NoData, bpm);
  pendingBand = next;
  pendingSince = now;
  if (next != band) {
    CommitBand(now, next);
  }
}

void WatchFaceEngine::CommitBand(uint32_t now, Band newBand, bool buzz) {
  const auto oldIndex = static_cast<uint8_t>(band);
  const auto newIndex = static_cast<uint8_t>(newBand);
  band = newBand;

  if (state == State::Prime) {
    PaintPrime();
  } else {
    everydayColourKey = static_cast<uint8_t>(band);
    ApplyEverydayColours();
  }

  if (!buzz || state != State::Prime) {
    return;
  }
  // ONE buzz on arrival in the target band, TWO on arrival in REDLINE. Nothing when leaving a
  // band, no repeat, no tone: the point is to say "you are there", not to nag.
  if (newIndex > oldIndex) {
    if (newBand == Band::Work) {
      Buzz(1, kBuzzEnterWorkMs, 0, now);
    } else if (newBand == Band::Red) {
      Buzz(2, kBuzzEnterRedMs, kBuzzEnterRedGapMs, now);
    }
  }
}

void WatchFaceEngine::SnapBandForThresholds(uint32_t now) {
  if (!hrLocked || lostActive || band == Band::NoData) {
    return;
  }
  const Band next = NextBand(Band::NoData, currentBpm);
  pendingBand = next;
  pendingSince = now;
  if (next != band) {
    CommitBand(now, next, false);
  }
}

void WatchFaceEngine::EnterEdit(uint32_t now) {
  editing = true;
  editTarget = EditTarget::Work;
  editDirty = false;
  lastEditInput = now;
  PaintPrime();
}

void WatchFaceEngine::LeaveEdit(bool save) {
  if (!editing) {
    return;
  }
  editing = false;
  editTarget = EditTarget::None;
  if (save && editDirty) {
    settingsController.SetHrWarmUp(warmUp);
    settingsController.SetHrWorkUp(workUp);
    settingsController.SetHrRedUp(redUp);
    settingsController.SaveSettings();
  }
  editDirty = false;
  paintedBpm = 0xFFU;
  if (state == State::Prime) {
    PaintPrime();
  }
}

void WatchFaceEngine::CycleEditTarget() {
  switch (editTarget) {
    case EditTarget::Work:
      editTarget = EditTarget::Red;
      break;
    case EditTarget::Red:
      editTarget = EditTarget::Warm;
      break;
    case EditTarget::Warm:
    default:
      editTarget = EditTarget::Work;
      break;
  }
}

void WatchFaceEngine::AdjustEditTarget(int8_t delta, uint32_t now) {
  int16_t current = 0;
  int16_t minValue = 0;
  int16_t maxValue = 0;
  switch (editTarget) {
    case EditTarget::Warm:
      current = warmUp;
      minValue = kMinWarmUp;
      maxValue = workUp - kMinBandGap;
      if (maxValue > kMaxWarmUp) {
        maxValue = kMaxWarmUp;
      }
      break;
    case EditTarget::Work:
      current = workUp;
      minValue = warmUp + kMinBandGap;
      maxValue = redUp - kMinBandGap;
      break;
    case EditTarget::Red:
      current = redUp;
      minValue = workUp + kMinBandGap;
      maxValue = kMaxRedUp;
      break;
    case EditTarget::None:
      return;
  }
  int16_t next = current + delta;
  if (next < minValue) {
    next = minValue;
  }
  if (next > maxValue) {
    next = maxValue;
  }
  if (next == current) {
    return;
  }
  switch (editTarget) {
    case EditTarget::Warm:
      warmUp = static_cast<uint8_t>(next);
      break;
    case EditTarget::Work:
      workUp = static_cast<uint8_t>(next);
      break;
    case EditTarget::Red:
      redUp = static_cast<uint8_t>(next);
      break;
    case EditTarget::None:
      break;
  }
  editDirty = true;
  UpdateTicks();
  SnapBandForThresholds(now);
  PaintPrime();
}

void WatchFaceEngine::UpdateTicks() {
  // The old warm tick sat at x=106 (bpm 120), the mid-point of the 118/123 hysteresis pair;
  // keep that default position with warmUp - 3 (default 123 - 3 = 120 -> x=106).
  lv_obj_set_x(tick120, BpmToBarX(static_cast<uint8_t>(warmUp - 3)));
  lv_obj_set_x(tick140, BpmToBarX(workUp));
  lv_obj_set_x(tick190, BpmToBarX(redUp));
}

void WatchFaceEngine::ApplyEverydayColours() {
  const bool haveReading = everydayColourKey != 0xFFU;
  const lv_color_t colour = haveReading ? BandColour(band) : lv_color_hex(kColourNoReading);
  lv_obj_set_style_local_text_color(labelHr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, colour);
  lv_obj_set_style_local_text_color(iconHeart, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, colour);
  lv_obj_set_style_local_bg_color(barHeat, LV_BAR_PART_INDIC, LV_STATE_DEFAULT, colour);
}

// Whole-screen PRIME appearance. Only called on a real transition (entry, band commit, WAIT ->
// lock, LOST, blink phase), never once per tick: a full-screen background invalidate at 10 Hz
// would burn the battery the WakeLock is already spending.
void WatchFaceEngine::PaintPrime() {
  if (state != State::Prime) {
    return;
  }
  lv_color_t background;
  lv_color_t text;
  const char* bandText;

  if (lostActive) {
    background = lv_color_hex(blinkPhase ? kColourLostWhite : kColourLostGrey);
    text = LV_COLOR_BLACK;
    bandText = "SENSOR LOST";
  } else if (!hrLocked) {
    background = lv_color_hex(kColourNoData);
    text = LV_COLOR_WHITE;
    bandText = "WAIT";
  } else {
    background = BandColour(band);
    text = PrimeTextColour(band);
    bandText = BandName(band);
  }

  SetScreenBackground(background);
  lv_obj_set_style_local_text_color(labelPrimeHr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, text);
  lv_obj_set_style_local_text_color(labelBand, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, text);
  lv_obj_set_style_local_text_color(labelLeft, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, text);

  if (editing) {
    const char* editText = EditTargetName(editTarget);
    if (editText != paintedBandText) {
      paintedBandText = editText;
      lv_label_set_text_static(labelBand, editText);
    }
    uint8_t value = 0;
    switch (editTarget) {
      case EditTarget::Warm:
        value = warmUp;
        break;
      case EditTarget::Work:
        value = workUp;
        break;
      case EditTarget::Red:
        value = redUp;
        break;
      case EditTarget::None:
        break;
    }
    if (value != paintedBpm) {
      paintedBpm = value;
      lv_label_set_text_fmt(labelPrimeHr, "%d", static_cast<int>(value));
    }
    return;
  }

  if (bandText != paintedBandText) {
    paintedBandText = bandText;
    lv_label_set_text_static(labelBand, bandText);
  }
  PaintPrimeDigits(lostActive || !hrLocked ? 0 : currentBpm);
}

// Only the digits; no background or style work (they change once per second at most).
void WatchFaceEngine::PaintPrimeDigits(uint8_t bpm) {
  if (editing) {
    return;
  }
  if (bpm == paintedBpm) {
    return;
  }
  paintedBpm = bpm;
  if (bpm == 0) {
    lv_label_set_text_static(labelPrimeHr, "--");
  } else {
    lv_label_set_text_fmt(labelPrimeHr, "%d", static_cast<int>(bpm));
  }
}

void WatchFaceEngine::UpdateMotion(uint32_t now) {
  const int32_t dx = std::abs(static_cast<int32_t>(motionController.X()) - static_cast<int32_t>(prevX));
  const int32_t dy = std::abs(static_cast<int32_t>(motionController.Y()) - static_cast<int32_t>(prevY));
  const int32_t dz = std::abs(static_cast<int32_t>(motionController.Z()) - static_cast<int32_t>(prevZ));
  prevX = motionController.X();
  prevY = motionController.Y();
  prevZ = motionController.Z();

  const uint32_t steps = motionController.NbSteps();
  const bool stepped = steps != prevSteps;
  prevSteps = steps;

  if (dx + dy + dz > kMotionThreshold || stepped) {
    lastMotion = now;
    return;
  }
  if (Elapsed(now, lastMotion) >= kStillExitMs) {
    ExitPrime(now, ExitReason::Still);
  }
}

void WatchFaceEngine::UpdateBattery(uint32_t now) {
  if (batteryController.IsPowerPresent()) {
    ExitPrime(now, ExitReason::Charger);
    return;
  }

  if (batteryPendingSince != 0) {
    if (Elapsed(now, batteryPendingSince) < kBattSettleMs) {
      return; // the SAADC read is asynchronous
    }
    batteryPendingSince = 0;
    const uint8_t pct = batteryController.PercentRemaining();
    if (pct < kBattLow) {
      // two consecutive low reads, so one voltage sag under the motor cannot end a session
      if (++lowBattStreak >= 2) {
        ExitPrime(now, ExitReason::Batt);
        return;
      }
    } else {
      lowBattStreak = 0;
    }
    if (pct < kBattTight && Elapsed(now, primeStart) >= kPrimeLowBattS * 1000) {
      ExitPrime(now, ExitReason::Batt);
      return;
    }
  }

  if (batteryPendingSince == 0 && Elapsed(now, lastBattRequest) >= kBattRefreshMs) {
    RequestBatteryRead(now);
  }
}

void WatchFaceEngine::RequestBatteryRead(uint32_t now) {
  lastBattRequest = now;
  batteryPendingSince = now;
  // Battery percent is only refreshed every 10 minutes otherwise, so ask for a fresh one.
  systemTask.PushMessage(System::Messages::MeasureBatteryTimerExpired);
}

void WatchFaceEngine::EnterPrime(uint32_t now, uint32_t capSeconds) {
  state = State::Prime;
  primeStart = now;
  primeCapS = capSeconds;
  editing = false;
  editTarget = EditTarget::None;
  editDirty = false;

  hrLocked = false;
  lostActive = false;
  zeroSince = 0;
  lostSince = 0;
  primeWaitShown = true;
  pendingBand = band;
  pendingSince = now;
  lowBattStreak = 0;
  batteryPendingSince = 0;
  lastBattRequest = now;
  paintedBpm = 0xFFU;
  paintedBandText = nullptr;

  prevX = motionController.X();
  prevY = motionController.Y();
  prevZ = motionController.Z();
  prevSteps = motionController.NbSteps();
  lastMotion = now;

  displayedRemaining = 0xFFFFFFFFU; // force the countdown to be drawn on the first tick

  // Hold the screen on with the same WakeLock the stock Heart Rate app uses. This does NOT
  // write the HR setting to flash; screen off (or another screen taking the display) ends PRIME.
  if (!wakeLockHeld) {
    wakeLock.Lock();
    wakeLockHeld = true;
  }
  // Defensive only: with the screen on the controller is already in ForegroundMeasuring.
  if (heartRateController.State() == HrStates::Stopped) {
    heartRateController.Enable();
  }

  ShowEverydayObjects(false);
  ShowPrimeObjects(true);
  lv_obj_set_hidden(labelMsg, true);
  currentBpm = 0;
  PaintPrime();
  Buzz(1, kBuzzPrimeEntryMs, 0, now);
  lv_disp_trig_activity(nullptr);
}

void WatchFaceEngine::ExitPrime(uint32_t now, ExitReason reason) {
  exitReason = reason;
  LeaveEdit(true);
  if (wakeLockHeld) {
    wakeLock.Release();
    wakeLockHeld = false;
  }
  state = State::Everyday;
  lostActive = false;
  zeroSince = 0;
  pendingBand = band;
  pendingSince = now;
  everydayColourKey = 0xFFU;
  lv_obj_set_hidden(labelMsg, true);
  ShowPrimeObjects(false);
  ShowEverydayObjects(true);
  SetScreenBackground(LV_COLOR_BLACK);
  // One long double buzz: "PRIME is over".
  Buzz(2, kBuzzPrimeExitMs, kBuzzPrimeExitGapMs, now);
  // Restart the normal screen timeout from zero so the watch does not sleep immediately.
  lv_disp_trig_activity(nullptr);
  RefreshEveryday(now);
}

void WatchFaceEngine::Refuse(uint32_t now, const char* message) {
  state = State::Refused;
  ShowEverydayObjects(false);
  ShowPrimeObjects(false);
  lv_label_set_text_static(labelMsg, message);
  lv_obj_set_hidden(labelMsg, false);
  SetScreenBackground(LV_COLOR_BLACK);
  Buzz(2, kBuzzRefusedMs, kBuzzRefusedGapMs, now);
  ScheduleOneShot(kRefusedMs);
}

void WatchFaceEngine::OnArmingElapsed(uint32_t now) {
  if (state != State::Arming) {
    return;
  }
  // The battery measurement was forced when the long press was accepted, 500 ms ago.
  if (batteryController.IsPowerPresent()) {
    Refuse(now, "ON CHARGER");
    return;
  }
  const uint8_t pct = batteryController.PercentRemaining();
  if (pct < kBattLow) {
    Refuse(now, "LOW BATT");
    return;
  }
  EnterPrime(now, pct < kBattTight ? kPrimeLowBattS : kPrimeDefaultS);
}

void WatchFaceEngine::OnRefusedElapsed(uint32_t now) {
  if (state != State::Refused) {
    return;
  }
  state = State::Everyday;
  lv_obj_set_hidden(labelMsg, true);
  ShowEverydayObjects(true);
  SetScreenBackground(LV_COLOR_BLACK);
  everydayColourKey = 0xFFU;
  RefreshEveryday(now);
}

bool WatchFaceEngine::OnButtonLongerPressed() {
  const uint32_t now = lv_tick_get();
  switch (state) {
    case State::Everyday:
      // DisplayApp has already checked that the clock is the current app and that the screen
      // has been on for at least 2 s (a press in a kit bag must not start PRIME).
      state = State::Arming;
      RequestBatteryRead(now);
      ScheduleOneShot(kArmingMs);
      return true;
    case State::Arming:
    case State::Prime:
    case State::Refused:
      // Swallow: no SysInfo in the middle of a session.
      return true;
  }
  return false;
}

bool WatchFaceEngine::OnButtonPushed() {
  if (state == State::Prime) {
    ExitPrime(lv_tick_get(), ExitReason::User);
    return true; // do not sleep here; the normal screen timeout takes over
  }
  return false;
}

bool WatchFaceEngine::OnTouchEvent(TouchEvents event) {
  // Swallow every gesture in PRIME: a stray tap must not sleep the screen or open a screen.
  // EVERYDAY keeps the stock behaviour. Long tap toggles EDIT; inside EDIT tap/swipes adjust
  // the selected threshold, while outside EDIT they still do nothing.
  if (state != State::Prime) {
    return false;
  }
  const uint32_t now = lv_tick_get();
  if (event == TouchEvents::LongTap) {
    if (editing) {
      LeaveEdit(true);
    } else {
      EnterEdit(now);
    }
    return true;
  }
  if (!editing) {
    return true;
  }
  lastEditInput = now;
  switch (event) {
    case TouchEvents::Tap:
      CycleEditTarget();
      PaintPrime();
      break;
    case TouchEvents::SwipeUp:
      AdjustEditTarget(1, now);
      break;
    case TouchEvents::SwipeDown:
      AdjustEditTarget(-1, now);
      break;
    default:
      break;
  }
  return true;
}

void WatchFaceEngine::ShowEverydayObjects(bool show) {
  const bool hide = !show;
  lv_obj_set_hidden(labelSteps, hide);
  lv_obj_set_hidden(labelBatt, hide);
  lv_obj_set_hidden(labelTime, hide);
  lv_obj_set_hidden(labelDate, hide);
  lv_obj_set_hidden(labelHr, hide);
  lv_obj_set_hidden(iconHeart, hide);
  lv_obj_set_hidden(barHeat, hide);
  lv_obj_set_hidden(tick120, hide);
  lv_obj_set_hidden(tick140, hide);
  lv_obj_set_hidden(tick190, hide);
}

void WatchFaceEngine::ShowPrimeObjects(bool show) {
  const bool hide = !show;
  lv_obj_set_hidden(labelPrimeHr, hide);
  lv_obj_set_hidden(labelBand, hide);
  lv_obj_set_hidden(labelLeft, hide);
  if (!show) {
    lv_obj_set_hidden(labelMsg, true);
  }
}

void WatchFaceEngine::SetScreenBackground(lv_color_t colour) {
  lv_obj_t* screen = lv_scr_act();
  lv_obj_set_style_local_bg_color(screen, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, colour);
  lv_obj_set_style_local_bg_opa(screen, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_COVER);
  lv_obj_invalidate(screen);
}

void WatchFaceEngine::SetHrLabel(uint8_t bpm) {
  displayedBpm = bpm;
  if (!displayedBpm.IsUpdated()) {
    return;
  }
  const uint8_t value = displayedBpm.Get();
  if (value == 0) {
    lv_label_set_text_static(labelHr, "--");
  } else {
    lv_label_set_text_fmt(labelHr, "%d", static_cast<int>(value));
  }
  // auto_realign re-centres labelHr, so the icon has to follow the new width.
  lv_obj_align(iconHeart, labelHr, LV_ALIGN_OUT_LEFT_MID, -6, 0);
}

void WatchFaceEngine::Buzz(uint8_t count, uint8_t ms, uint16_t gapMs, uint32_t now) {
  pendingBuzzes = count;
  buzzMs = ms;
  buzzGapMs = gapMs;
  buzzNext = now;
}

void WatchFaceEngine::ScheduleOneShot(uint32_t ms) {
  if (taskOneShot != nullptr) {
    lv_task_del(taskOneShot);
    taskOneShot = nullptr;
  }
  taskOneShot = lv_task_create(OneShotCallback, ms, LV_TASK_PRIO_MID, this);
  lv_task_set_repeat_count(taskOneShot, 1);
}

void WatchFaceEngine::OneShotCallback(lv_task_t* task) {
  auto* face = static_cast<WatchFaceEngine*>(task->user_data);
  // LVGL deletes a task once its repeat count reaches 0, so forget the pointer here.
  face->taskOneShot = nullptr;
  face->OnOneShot();
}

void WatchFaceEngine::OnOneShot() {
  const uint32_t now = lv_tick_get();
  switch (state) {
    case State::Arming:
      OnArmingElapsed(now);
      break;
    case State::Refused:
      OnRefusedElapsed(now);
      break;
    case State::Everyday:
    case State::Prime:
      break;
  }
}

void WatchFaceEngine::PublishSnapshot(uint32_t now) {
  switch (state) {
    case State::Everyday:
      snapshotState = "everyday";
      snapshotBand = BandName(band);
      snapshotRemaining = 0;
      break;
    case State::Arming:
      snapshotState = "arming";
      snapshotRemaining = 0;
      break;
    case State::Refused:
      snapshotState = "refused";
      snapshotBand = "none";
      snapshotRemaining = 0;
      break;
    case State::Prime: {
      snapshotState = "prime";
      const uint32_t elapsedMs = Elapsed(now, primeStart);
      const uint32_t capMs = primeCapS * 1000;
      snapshotRemaining = elapsedMs < capMs ? (capMs - elapsedMs) / 1000 : 0;
      if (lostActive) {
        snapshotBand = "lost";
      } else if (!hrLocked) {
        snapshotBand = "wait";
      } else {
        snapshotBand = BandName(band);
      }
      break;
    }
  }
  snapshotBpm = heartRateController.HeartRate();
  snapshotExit = ExitReasonName(exitReason);
  snapshotEditing = editing;
  snapshotWarmUp = warmUp;
  snapshotWorkUp = workUp;
  snapshotRedUp = redUp;
  snapshotEditTarget = EditTargetKey(editTarget);
}

WatchFaceEngine::Snapshot WatchFaceEngine::GetSnapshot() {
  Snapshot s {};
  if (active == nullptr) {
    s.state = "gone";
    s.band = "none";
    s.exitReason = "none";
    s.editTarget = "none";
    return s;
  }
  s.state = active->snapshotState;
  s.band = active->snapshotBand;
  s.exitReason = active->snapshotExit;
  s.remainingS = active->snapshotRemaining;
  s.bpm = active->snapshotBpm;
  s.wakeLockHeld = active->wakeLockHeld;
  s.editing = active->snapshotEditing;
  s.warmUp = active->snapshotWarmUp;
  s.workUp = active->snapshotWorkUp;
  s.redUp = active->snapshotRedUp;
  s.editTarget = active->snapshotEditTarget;
  return s;
}

Screen::HeartRateView WatchFaceEngine::GetHeartRateView() const {
  if (state != State::Everyday || heartRateController.State() == HrStates::Stopped) {
    return HeartRateView::None;
  }
  const uint8_t bpm = heartRateController.HeartRate();
  const bool valid = heartRateController.State() == HrStates::Running && ValidBpm(bpm);
  return valid ? HeartRateView::Shown : HeartRateView::Waiting;
}

bool WatchFaceEngine::ValidBpm(uint8_t bpm) {
  return bpm >= 30 && bpm <= 230;
}

lv_color_t WatchFaceEngine::BandColour(Band value) {
  switch (value) {
    case Band::Cold:
      return lv_color_hex(kColourCold);
    case Band::Warm:
      return lv_color_hex(kColourWarm);
    case Band::Work:
      return lv_color_hex(kColourWork);
    case Band::Red:
      return lv_color_hex(kColourRed);
    case Band::NoData:
      break;
  }
  return lv_color_hex(kColourNoData);
}

lv_color_t WatchFaceEngine::PrimeTextColour(Band value) {
  // Black on amber/green/red, white on blue and on the grey NO DATA background.
  return value == Band::Warm || value == Band::Work || value == Band::Red ? lv_color_hex(0x000000) : LV_COLOR_WHITE;
}

const char* WatchFaceEngine::BandName(Band value) {
  switch (value) {
    case Band::Cold:
      return "COLD";
    case Band::Warm:
      return "WARM";
    case Band::Work:
      return "WORK";
    case Band::Red:
      return "RED";
    case Band::NoData:
      break;
  }
  return "WAIT";
}

const char* WatchFaceEngine::EditTargetName(EditTarget target) {
  switch (target) {
    case EditTarget::Warm:
      return "SET WARM";
    case EditTarget::Work:
      return "SET WORK";
    case EditTarget::Red:
      return "SET RED";
    case EditTarget::None:
      break;
  }
  return "none";
}

const char* WatchFaceEngine::EditTargetKey(EditTarget target) {
  switch (target) {
    case EditTarget::Warm:
      return "warm";
    case EditTarget::Work:
      return "work";
    case EditTarget::Red:
      return "red";
    case EditTarget::None:
      break;
  }
  return "none";
}

const char* WatchFaceEngine::ExitReasonName(ExitReason reason) {
  switch (reason) {
    case ExitReason::Time:
      return "time";
    case ExitReason::Still:
      return "still";
    case ExitReason::OffWrist:
      return "offwrist";
    case ExitReason::Batt:
      return "batt";
    case ExitReason::Charger:
      return "charger";
    case ExitReason::User:
      return "user";
    case ExitReason::None:
      break;
  }
  return "none";
}
