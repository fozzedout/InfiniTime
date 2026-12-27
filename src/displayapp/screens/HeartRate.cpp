#include "displayapp/screens/HeartRate.h"
#include <lvgl/lvgl.h>
#include <components/heartrate/HeartRateController.h>
#ifdef INFINITIME_SON_BUILD
#include "components/motor/MotorController.h"
#include "components/settings/Settings.h"
#endif

#include "displayapp/DisplayApp.h"
#include "displayapp/InfiniTimeTheme.h"

using namespace Pinetime::Applications::Screens;

namespace {
  const char* ToString(Pinetime::Controllers::HeartRateController::States s) {
    switch (s) {
      case Pinetime::Controllers::HeartRateController::States::NotEnoughData:
        return "Not enough data,\nplease wait...";
      case Pinetime::Controllers::HeartRateController::States::NoTouch:
        return "No touch detected";
      case Pinetime::Controllers::HeartRateController::States::Running:
        return "Measuring...";
      case Pinetime::Controllers::HeartRateController::States::Stopped:
        return "Stopped";
    }
    return "";
  }

  void btnStartStopEventHandler(lv_obj_t* obj, lv_event_t event) {
    auto* screen = static_cast<HeartRate*>(obj->user_data);
    screen->OnStartStopEvent(event);
  }

#ifdef INFINITIME_SON_BUILD
  constexpr TickType_t kDwell = pdMS_TO_TICKS(4000);
  constexpr uint16_t kReachedPulseMs = 400;
  constexpr uint16_t kReachedGapMs = 200;   // motor off time between pulses
  constexpr uint8_t kReachedPulseCount = 6;
  constexpr TickType_t kReachedPulsePeriod = pdMS_TO_TICKS(kReachedPulseMs + kReachedGapMs);  // start to start
  constexpr TickType_t kReachedRepeat = pdMS_TO_TICKS(20 * 1000);  // burst start to burst start
  static_assert(kReachedPulseCount * kReachedPulseMs + (kReachedPulseCount - 1) * kReachedGapMs < 4000,
                "motor burst must stay under 4 s");
  constexpr TickType_t kEditIdle = pdMS_TO_TICKS(10 * 1000);
  constexpr TickType_t kResumeWindow = pdMS_TO_TICKS(2 * 60 * 1000);
  constexpr int kTargetStep = 5;
  constexpr int kTargetTop = 160;
  constexpr int kTargetPadX = 40;
  constexpr int kTargetPadTop = 15;
  constexpr int kStatusOffset = 6;

  enum class RunPhase : uint8_t { WarmingUp, Reached };
  struct RunState {
    bool active = false;
    RunPhase phase = RunPhase::WarmingUp;
    bool sensorWasOn = false;
    TickType_t closedAt = 0;
  };
  // File-scope so a notification/alarm destroying the screen does not cancel an active run.
  RunState runState;
  // The minute the screen stays on in normal use and after the target is reached.
  constexpr TickType_t kScreenHold = pdMS_TO_TICKS(60 * 1000);
  bool screenOpen;
  bool holdActive;
  TickType_t holdStart;

  void RestartScreenHold() {
    holdActive = true;
    holdStart = xTaskGetTickCount();
  }

  enum : uint8_t { kColourLightGray, kColourHighlight, kColourOrange, kColourGray, kColourWhite };

  void SetLabelColour(lv_obj_t* label, lv_color_t colour, uint8_t& cached, uint8_t key) {
    if (cached == key) {
      return;
    }
    cached = key;
    lv_obj_set_style_local_text_color(label, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, colour);
  }

  void btnWarmUpEventHandler(lv_obj_t* obj, lv_event_t event) {
    auto* screen = static_cast<HeartRate*>(obj->user_data);
    screen->OnWarmUpEvent(event);
  }

  void targetEventHandler(lv_obj_t* obj, lv_event_t event) {
    auto* screen = static_cast<HeartRate*>(obj->user_data);
    screen->OnTargetEvent(event);
  }
#endif
}

#ifdef INFINITIME_SON_BUILD
HeartRate::HeartRate(Controllers::HeartRateController& heartRateController,
                     Controllers::Settings& settingsController,
                     Controllers::MotorController& motorController)
  : heartRateController {heartRateController},
    settingsController {settingsController},
    motorController {motorController} {
#else
HeartRate::HeartRate(Controllers::HeartRateController& heartRateController, System::SystemTask& systemTask)
  : heartRateController {heartRateController}, wakeLock(systemTask) {
#endif
  bool isHrRunning = heartRateController.State() != Controllers::HeartRateController::States::Stopped;
#ifdef INFINITIME_SON_BUILD
  const TickType_t now = xTaskGetTickCount();
  if (runState.active && (now - runState.closedAt) < kResumeWindow &&
      heartRateController.State() != Controllers::HeartRateController::States::Stopped) {
    // Resume after a screen teardown; start the dwell timer fresh, keeping the phase.
    ResumeRun(now);
  } else {
    runState = RunState {};
  }
#endif
  label_hr = lv_label_create(lv_scr_act(), nullptr);

  lv_obj_set_style_local_text_font(label_hr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, &jetbrains_mono_76);

  if (isHrRunning) {
    lv_obj_set_style_local_text_color(label_hr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, Colors::highlight);
  } else {
    lv_obj_set_style_local_text_color(label_hr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, Colors::lightGray);
  }

  lv_label_set_text_static(label_hr, "---");
#ifdef INFINITIME_SON_BUILD
  lv_obj_align(label_hr, nullptr, LV_ALIGN_CENTER, 0, -54);
#else
  lv_obj_align(label_hr, nullptr, LV_ALIGN_CENTER, 0, -40);
#endif

  label_bpm = lv_label_create(lv_scr_act(), nullptr);
  lv_label_set_text_static(label_bpm, "Heart rate BPM");
#ifdef INFINITIME_SON_BUILD
  lv_obj_align(label_bpm, label_hr, LV_ALIGN_OUT_TOP_MID, 0, -6);
#else
  lv_obj_align(label_bpm, label_hr, LV_ALIGN_OUT_TOP_MID, 0, -20);
#endif

  label_status = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_style_local_text_color(label_status, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, LV_COLOR_GRAY);
  lv_label_set_text_static(label_status, ToString(Pinetime::Controllers::HeartRateController::States::NotEnoughData));

#ifdef INFINITIME_SON_BUILD
  lv_obj_align(label_status, label_hr, LV_ALIGN_OUT_BOTTOM_MID, 0, kStatusOffset);

  label_target = lv_label_create(lv_scr_act(), nullptr);
  lv_obj_set_click(label_target, false);
  // A transparent hit box extends the tap area 40 px sideways and 15 px up, not down onto
  // the buttons (LVGL's tiny extended-click mode would also extend it downward).
  targetHit = lv_obj_create(lv_scr_act(), nullptr);
  targetHit->user_data = this;
  lv_obj_set_style_local_bg_opa(targetHit, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, LV_OPA_TRANSP);
  lv_obj_set_style_local_border_width(targetHit, LV_OBJ_PART_MAIN, LV_STATE_DEFAULT, 0);
  lv_obj_set_click(targetHit, true);
  lv_obj_set_event_cb(targetHit, targetEventHandler);
  UpdateTargetLabel();
#else
  lv_obj_align(label_status, label_hr, LV_ALIGN_OUT_BOTTOM_MID, 0, 10);
#endif

  btn_startStop = lv_btn_create(lv_scr_act(), nullptr);
  btn_startStop->user_data = this;
  lv_obj_set_height(btn_startStop, 50);
#ifdef INFINITIME_SON_BUILD
  lv_obj_set_width(btn_startStop, 110);
#endif
  lv_obj_set_event_cb(btn_startStop, btnStartStopEventHandler);
#ifdef INFINITIME_SON_BUILD
  lv_obj_align(btn_startStop, nullptr, LV_ALIGN_IN_BOTTOM_LEFT, 0, 0);
#else
  lv_obj_align(btn_startStop, nullptr, LV_ALIGN_IN_BOTTOM_MID, 0, 0);
#endif

  label_startStop = lv_label_create(btn_startStop, nullptr);
  UpdateStartStopButton(isHrRunning);
#ifdef INFINITIME_SON_BUILD
  screenOpen = true;
  if (isHrRunning) {
    RestartScreenHold();
  }
#else
  if (isHrRunning) {
    wakeLock.Lock();
  }
#endif

#ifdef INFINITIME_SON_BUILD
  btn_warmUp = lv_btn_create(lv_scr_act(), nullptr);
  btn_warmUp->user_data = this;
  lv_obj_set_height(btn_warmUp, 50);
  lv_obj_set_width(btn_warmUp, 124);
  lv_obj_set_event_cb(btn_warmUp, btnWarmUpEventHandler);
  lv_obj_align(btn_warmUp, nullptr, LV_ALIGN_IN_BOTTOM_RIGHT, 0, 0);
  label_warmUp = lv_label_create(btn_warmUp, nullptr);
  UpdateWarmUpButton();
  if (runState.active) {
    lv_obj_set_hidden(btn_startStop, true);
  }
#endif

  taskRefresh = lv_task_create(RefreshTaskCallback, 100, LV_TASK_PRIO_MID, this);
#ifdef INFINITIME_SON_BUILD
  Refresh();
#endif
}

HeartRate::~HeartRate() {
  lv_task_del(taskRefresh);
#ifdef INFINITIME_SON_BUILD
  if (editing) {
    LeaveEdit();
  }
  if (runState.active) {
    runState.closedAt = xTaskGetTickCount();
  }
  screenOpen = false;
  holdActive = false;
  CancelReachedBurst();
#endif
  lv_obj_clean(lv_scr_act());
}

#ifdef INFINITIME_SON_BUILD
void HeartRate::StartReachedBurst(TickType_t now) {
  burstReadings = heartRateController.ForegroundReadings();
  motorController.RunForDuration(kReachedPulseMs);
  pulseCount = kReachedPulseCount - 1;
  nextPulseTime = now + kReachedPulsePeriod;
  nextBurstTime = now + kReachedRepeat;
  repeatArmed = true;
}

void HeartRate::CancelReachedBurst() {
  pulseCount = 0;
  nextBurstTime = 0;
  repeatArmed = false;
}

void HeartRate::ResumeRun(TickType_t now) {
  dwellActive = false;
  dwellStart = 0;
  pulseCount = 0;
  if (runState.phase == RunPhase::Reached) {
    burstReadings = heartRateController.ForegroundReadings();
    repeatArmed = true;
    nextPulseTime = now;
    nextBurstTime = now + kReachedRepeat;
  }
}

bool HeartRate::WantsScreenOn() {
  const TickType_t now = xTaskGetTickCount();
  if (runState.active && runState.phase == RunPhase::WarmingUp) {
    if (screenOpen || (now - runState.closedAt) < kResumeWindow) {
      return true;
    }
    runState = RunState {};
  }
  if (holdActive && (now - holdStart) >= kScreenHold) {
    holdActive = false;
  }
  return holdActive;
}

void HeartRate::OnWake() {
  if (runState.active) {
    ResumeRun(xTaskGetTickCount());
  }
  if (heartRateController.State() != Controllers::HeartRateController::States::Stopped) {
    RestartScreenHold();
  }
}
#endif

void HeartRate::Refresh() {

  auto state = heartRateController.State();
  UpdateStartStopButton(state != Controllers::HeartRateController::States::Stopped);
  switch (state) {
    case Controllers::HeartRateController::States::NoTouch:
    case Controllers::HeartRateController::States::NotEnoughData:
      // case Controllers::HeartRateController::States::Stopped:
      lv_label_set_text_static(label_hr, "---");
      break;
    default:
      if (heartRateController.HeartRate() == 0) {
        lv_label_set_text_static(label_hr, "---");
      } else {
        lv_label_set_text_fmt(label_hr, "%03d", heartRateController.HeartRate());
      }
  }

#ifdef INFINITIME_SON_BUILD
  const uint8_t bpm = heartRateController.HeartRate();
  const bool valid = state == Controllers::HeartRateController::States::Running && bpm != 0;
  const TickType_t now = xTaskGetTickCount();

  if (editing && (now - lastEditInput) >= kEditIdle) {
    LeaveEdit();
  }

  if (pulseCount > 0 && static_cast<int32_t>(now - nextPulseTime) >= 0) {
    motorController.RunForDuration(kReachedPulseMs);
    pulseCount--;
    nextPulseTime = now + kReachedPulsePeriod;
  }

  if (runState.active) {
    const uint8_t target = settingsController.GetHrWarmUpTarget();
    if (runState.phase == RunPhase::WarmingUp) {
      if (valid && bpm >= target) {
        if (!dwellActive) {
          dwellActive = true;
          dwellStart = now;
          dwellReadings = heartRateController.ForegroundReadings();
        } else if ((now - dwellStart) >= kDwell && heartRateController.ForegroundReadings() != dwellReadings) {
          runState.phase = RunPhase::Reached;
          dwellActive = false;
          StartReachedBurst(now);
          RestartScreenHold();
        }
      } else {
        dwellActive = false;
      }
    } else {
      const uint8_t lowThreshold = static_cast<uint8_t>(target - Controllers::Settings::hrWarmUpHysteresis);
      if (!valid) {
        // A dropout restarts the dwell timer but must never re-arm the buzz.
        dwellActive = false;
      } else if (bpm < lowThreshold) {
        if (!dwellActive) {
          dwellActive = true;
          dwellStart = now;
          dwellReadings = heartRateController.ForegroundReadings();
        } else if ((now - dwellStart) >= kDwell && heartRateController.ForegroundReadings() != dwellReadings) {
          runState.phase = RunPhase::WarmingUp;
          dwellActive = false;
          CancelReachedBurst();
        }
      } else {
        dwellActive = false;
      }
      // No repeat without a new reading: the always-on display refreshes with the last one.
      if (valid && bpm >= target && repeatArmed && pulseCount == 0 &&
          heartRateController.ForegroundReadings() != burstReadings &&
          static_cast<int32_t>(now - nextBurstTime) >= 0 &&
          static_cast<int32_t>(now - nextPulseTime) >= 0) {
        StartReachedBurst(now);
      }
    }
  }

  lv_color_t hrColour;
  uint8_t hrKey;
  lv_color_t statusColour;
  uint8_t statusKey;
  const char* statusText;
  if (runState.active) {
    if (runState.phase == RunPhase::Reached) {
      hrColour = Colors::highlight;
      hrKey = kColourHighlight;
      statusText = "Target reached";
      statusColour = Colors::highlight;
      statusKey = kColourHighlight;
    } else {
      hrColour = Colors::orange;
      hrKey = kColourOrange;
      statusText = valid ? "Warming up" : ToString(state);
      statusColour = LV_COLOR_GRAY;
      statusKey = kColourGray;
    }
  } else {
    const bool hrRunning = state != Controllers::HeartRateController::States::Stopped;
    hrColour = hrRunning ? Colors::highlight : Colors::lightGray;
    hrKey = hrRunning ? kColourHighlight : kColourLightGray;
    statusText = editing ? "Swipe up/down,\ntap to save" : ToString(state);
    statusColour = LV_COLOR_GRAY;
    statusKey = kColourGray;
  }
  SetLabelColour(label_hr, hrColour, hrColourKey, hrKey);
  SetLabelColour(label_status, statusColour, statusColourKey, statusKey);
  SetLabelColour(label_target,
                 editing ? Colors::orange : LV_COLOR_WHITE,
                 targetColourKey,
                 editing ? kColourOrange : kColourWhite);
  lv_label_set_text_static(label_status, statusText);
  lv_obj_align(label_status, label_hr, LV_ALIGN_OUT_BOTTOM_MID, 0, kStatusOffset);
#else
  lv_label_set_text_static(label_status, ToString(state));
  lv_obj_align(label_status, label_hr, LV_ALIGN_OUT_BOTTOM_MID, 0, 10);
#endif
}

void HeartRate::OnStartStopEvent(lv_event_t event) {
  if (event == LV_EVENT_CLICKED) {
#ifdef INFINITIME_SON_BUILD
    if (editing) {
      LeaveEdit();
    }
#endif
    if (heartRateController.State() == Controllers::HeartRateController::States::Stopped) {
      if (!heartRateController.Enable()) {
        return;
      }
      UpdateStartStopButton(true);
#ifdef INFINITIME_SON_BUILD
      RestartScreenHold();
#else
      wakeLock.Lock();
#endif
#ifndef INFINITIME_SON_BUILD
      lv_obj_set_style_local_text_color(label_hr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, Colors::highlight);
#else
      Refresh();
#endif
    } else {
      if (!heartRateController.Disable()) {
        return;
      }
      UpdateStartStopButton(false);
#ifdef INFINITIME_SON_BUILD
      holdActive = false;
#else
      wakeLock.Release();
#endif
#ifndef INFINITIME_SON_BUILD
      lv_obj_set_style_local_text_color(label_hr, LV_LABEL_PART_MAIN, LV_STATE_DEFAULT, Colors::lightGray);
#else
      Refresh();
#endif
    }
  }
}

void HeartRate::UpdateStartStopButton(bool isRunning) {
  if (startStopShown.has_value() && startStopShown.value() == isRunning) {
    return;
  }
  startStopShown = isRunning;
  if (isRunning) {
    lv_label_set_text_static(label_startStop, "Stop");
  } else {
    lv_label_set_text_static(label_startStop, "Start");
  }
}

#ifdef INFINITIME_SON_BUILD
void HeartRate::UpdateWarmUpButton() {
  lv_label_set_text_static(label_warmUp, runState.active ? "Stop" : "Warm-up");
}

void HeartRate::UpdateTargetLabel() {
  const uint8_t value = editing ? editTarget : settingsController.GetHrWarmUpTarget();
  lv_label_set_text_fmt(label_target, "Target %d bpm", static_cast<int>(value));
  lv_obj_align(label_target, nullptr, LV_ALIGN_IN_TOP_MID, 0, kTargetTop);
  if (targetHit != nullptr) {
    lv_obj_set_size(targetHit,
                    lv_obj_get_width(label_target) + 2 * kTargetPadX,
                    lv_obj_get_height(label_target) + kTargetPadTop);
    lv_obj_align(targetHit, nullptr, LV_ALIGN_IN_TOP_MID, 0, kTargetTop - kTargetPadTop);
  }
}

void HeartRate::EnterEdit() {
  if (editing || runState.active) {
    return;
  }
  editing = true;
  editTarget = settingsController.GetHrWarmUpTarget();
  lastEditInput = xTaskGetTickCount();
  UpdateTargetLabel();
}

void HeartRate::LeaveEdit() {
  if (!editing) {
    return;
  }
  editing = false;
  settingsController.SetHrWarmUpTarget(editTarget);
  settingsController.SaveSettings();
  UpdateTargetLabel();
}

void HeartRate::AdjustTarget(int delta) {
  if (!editing) {
    return;
  }
  int value = static_cast<int>(editTarget) + delta;
  if (value < Controllers::Settings::hrMinWarmUpTarget) {
    value = Controllers::Settings::hrMinWarmUpTarget;
  } else if (value > Controllers::Settings::hrMaxWarmUpTarget) {
    value = Controllers::Settings::hrMaxWarmUpTarget;
  }
  if (value != editTarget) {
    editTarget = static_cast<uint8_t>(value);
    UpdateTargetLabel();
    lastEditInput = xTaskGetTickCount();
  }
}

void HeartRate::StartRun() {
  if (runState.active) {
    return;
  }
  const bool sensorWasOn = heartRateController.State() != Controllers::HeartRateController::States::Stopped;
  if (!sensorWasOn && !heartRateController.Enable()) {
    return;
  }
  runState.active = true;
  runState.phase = RunPhase::WarmingUp;
  runState.sensorWasOn = sensorWasOn;
  dwellActive = false;
  if (!sensorWasOn) {
    UpdateStartStopButton(true);
  }
  lv_obj_set_hidden(btn_startStop, true);
  UpdateWarmUpButton();
  Refresh();
}

void HeartRate::StopRun() {
  if (!runState.active) {
    return;
  }
  const bool sensorWasOn = runState.sensorWasOn;
  runState = RunState {};
  dwellActive = false;
  CancelReachedBurst();
  RestartScreenHold();
  lv_obj_set_hidden(btn_startStop, false);
  UpdateWarmUpButton();
  if (!sensorWasOn) {
    const bool stopped = heartRateController.Disable();
    UpdateStartStopButton(!stopped);
  } else {
    UpdateStartStopButton(heartRateController.State() != Controllers::HeartRateController::States::Stopped);
  }
  Refresh();
}

void HeartRate::OnWarmUpEvent(lv_event_t event) {
  if (event == LV_EVENT_CLICKED) {
    if (editing) {
      LeaveEdit();
    }
    if (runState.active) {
      StopRun();
    } else {
      StartRun();
    }
  }
}

void HeartRate::OnTargetEvent(lv_event_t event) {
  if (event != LV_EVENT_CLICKED || runState.active) {
    return;
  }
  if (editing) {
    LeaveEdit();
  } else {
    EnterEdit();
  }
  Refresh();
}

bool HeartRate::OnTouchEvent(TouchEvents event) {
  if (!editing) {
    return false;
  }
  switch (event) {
    case TouchEvents::SwipeUp:
      AdjustTarget(kTargetStep);
      return true;
    case TouchEvents::SwipeDown:
      AdjustTarget(-kTargetStep);
      return true;
    case TouchEvents::SwipeLeft:
    case TouchEvents::SwipeRight:
      return true;
    default:
      return false;
  }
}
#endif
