#pragma once

// Son's "ENGINE" watch face (INFINITIME_SON_BUILD only).
//
// Two modes on one screen:
//  * EVERYDAY: 24h time, date, battery, heart rate in the HR-band colour, band bar, step count.
//  * PRIME: long press on the clock holds the screen on (WakeLock) for a short, capped
//    pre-race window with a big band-coloured HR readout and a countdown.
//
// PRIME also has an EDIT sub-mode (long tap toggles it): Tap cycles the target
// WORK -> RED -> WARM -> WORK, SwipeUp/SwipeDown change the selected threshold by 1 bpm
// (clamped to the band constraints), and a second long tap or 10 s without a touch leaves
// EDIT and saves the thresholds to flash. The band snaps immediately to the new thresholds
// without buzzing.
//
// Nothing in this file is compiled unless INFINITIME_SON_BUILD is defined (the source file is
// gated in src/CMakeLists.txt), so the stock build keeps its exact binary.

#include <lvgl/src/lv_core/lv_obj.h>
#include <chrono>
#include <cstdint>
#include <FreeRTOS.h>
#include "displayapp/screens/Screen.h"
#include "components/settings/Settings.h"
#include "systemtask/WakeLock.h"
#include "utility/DirtyValue.h"

namespace Pinetime {
  namespace Controllers {
    class DateTime;
    class Battery;
    class HeartRateController;
    class MotionController;
    class MotorController;
    class Settings;
  }

  namespace System {
    class SystemTask;
  }

  namespace Applications {
    namespace Screens {

      class WatchFaceEngine : public Screen {
      public:
        // HR band edges in bpm. Each edge needs >= 5 bpm of hysteresis because one PPG FFT bin
        // is 9.375 bpm and the averaged reading jitters by about +-5 bpm. Thresholds are
        // editable in PRIME and persisted in Settings; the lower edge is always upper - 5.
        static constexpr uint8_t kHysteresis = Controllers::Settings::hrHysteresis;
        static constexpr uint8_t kMinWarmUp = Controllers::Settings::hrMinWarmUp;
        static constexpr uint8_t kMaxWarmUp = Controllers::Settings::hrMaxWarmUp;
        static constexpr uint8_t kMinBandGap = Controllers::Settings::hrMinBandGap;
        static constexpr uint8_t kMaxRedUp = Controllers::Settings::hrMaxRedUp;
        // REDLINE 190/185 is an UNVERIFIED PLACEHOLDER: his true maximum heart rate has never
        // been measured. Do not treat it as a training zone. It is visual only (plus the two
        // buzzes on arrival) and never makes a sound or a repeated buzz.
        static constexpr uint8_t kDefaultWarmUp = Controllers::Settings::hrDefaultWarmUp;
        static constexpr uint8_t kDefaultWorkUp = Controllers::Settings::hrDefaultWorkUp;
        static constexpr uint8_t kDefaultRedUp = Controllers::Settings::hrDefaultRedUp;
        // A band change only commits after the new band has held this long.
        static constexpr uint32_t kDwellMs = 4000;
        // EDIT leaves itself (and saves) after this long without a touch.
        static constexpr uint32_t kEditIdleMs = 10000;

        // PRIME timings.
        static constexpr uint32_t kArmingMs = 500;   // one forced battery measurement before deciding
        static constexpr uint32_t kRefusedMs = 2000; // message shown, then back to EVERYDAY
        // 8 minutes at the default (not maximum) brightness: the builder's cap, shorter than the
        // 10 min in the first draft. PRIME never changes the brightness level.
        static constexpr uint32_t kPrimeDefaultS = 8 * 60;
        static constexpr uint32_t kPrimeLowBattS = 8 * 60;
        // Compile-time ceiling only; there is no extend gesture.
        static constexpr uint32_t kPrimeHardCapS = 15 * 60;
        static_assert(kPrimeDefaultS <= kPrimeHardCapS);
        static_assert(kPrimeLowBattS <= kPrimeHardCapS);

        static constexpr uint32_t kBattRefreshMs = 60000; // force a fresh reading every minute in PRIME
        static constexpr uint32_t kBattSettleMs = 500;    // SAADC is asynchronous
        static constexpr uint32_t kStillExitMs = 30000;   // no motion for 30 s ends PRIME
        // LOST: no lock yet -> this long after entry; after a lock -> this long with no reading.
        static constexpr uint32_t kLostFromEntryMs = 20000;
        static constexpr uint32_t kLostAfterLockMs = 8000;
        // Off-wrist cannot be detected (1.16.0 never sets HeartRateController::States::NoTouch),
        // so "off wrist" is LOST held this long.
        static constexpr uint32_t kOffWristExitMs = 60000;

        WatchFaceEngine(Controllers::DateTime& dateTimeController,
                        const Controllers::Battery& batteryController,
                        Controllers::HeartRateController& heartRateController,
                        Controllers::MotionController& motionController,
                        Controllers::MotorController& motorController,
                        Controllers::Settings& settingsController,
                        System::SystemTask& systemTask);
        ~WatchFaceEngine() override;

        void Refresh() override;
        bool OnButtonPushed() override;
        bool OnButtonLongerPressed() override;
        bool OnTouchEvent(TouchEvents event) override;
        HeartRateView GetHeartRateView() const override;

        // Read-only view of the face for the simulator harness (state/band/exit reason are
        // asserted by scripts instead of by screenshots). Costs 25 bytes of snapshot state.
        struct Snapshot {
          const char* state;
          const char* band;
          const char* exitReason;
          uint32_t remainingS;
          uint8_t bpm;
          bool wakeLockHeld;
          bool editing;
          uint8_t warmUp;
          uint8_t workUp;
          uint8_t redUp;
          const char* editTarget;
        };
        static Snapshot GetSnapshot();

      private:
        enum class State : uint8_t { Everyday, Arming, Prime, Refused };

        enum class Band : uint8_t {
          NoData = 0,
          Cold = 1,
          Warm = 2,
          Work = 3,
          Red = 4,
        };

        enum class ExitReason : uint8_t {
          None = 0,
          Time,
          Still,
          OffWrist,
          Batt,
          Charger,
          User,
        };

        enum class EditTarget : uint8_t { None = 0, Warm, Work, Red };

        void RefreshEveryday(uint32_t now);
        void RefreshPrime(uint32_t now);
        void OnArmingElapsed(uint32_t now);
        void OnRefusedElapsed(uint32_t now);
        void EnterPrime(uint32_t now, uint32_t capSeconds);
        void ExitPrime(uint32_t now, ExitReason reason);
        void Refuse(uint32_t now, const char* message);

        void UpdateClock();
        void UpdateHeartRate(uint32_t now); // PRIME only: LOST bookkeeping + readout
        void UpdateBands(uint32_t now, uint8_t bpm);
        void SnapBand(uint32_t now, uint8_t bpm);
        void CommitBand(uint32_t now, Band newBand, bool buzz = true);
        void SnapBandForThresholds(uint32_t now);
        void UpdateMotion(uint32_t now);
        void UpdateBattery(uint32_t now);
        void RequestBatteryRead(uint32_t now);

        void EnterEdit(uint32_t now);
        void LeaveEdit(bool save);
        void CycleEditTarget();
        void AdjustEditTarget(int8_t delta, uint32_t now);
        void UpdateTicks();
        void ApplyEverydayColours();
        void PaintPrime();
        void PaintPrimeDigits(uint8_t bpm);
        void ShowEverydayObjects(bool show);
        void ShowPrimeObjects(bool show);
        void SetScreenBackground(lv_color_t colour);
        void SetHrLabel(uint8_t bpm);
        void Buzz(uint8_t count, uint8_t ms, uint16_t gapMs, uint32_t now);
        void ScheduleOneShot(uint32_t ms);
        void OnOneShot();

        static void OneShotCallback(lv_task_t* task);
        Band NextBand(Band current, uint8_t bpm) const;
        static lv_color_t BandColour(Band band);
        static const char* BandName(Band band);
        static const char* ExitReasonName(ExitReason reason);
        static const char* EditTargetName(EditTarget target);
        static const char* EditTargetKey(EditTarget target);
        static lv_color_t PrimeTextColour(Band band);
        static bool ValidBpm(uint8_t bpm);
        void PublishSnapshot(uint32_t now);

        Controllers::DateTime& dateTimeController;
        const Controllers::Battery& batteryController;
        Controllers::HeartRateController& heartRateController;
        Controllers::MotionController& motionController;
        Controllers::MotorController& motorController;
        Controllers::Settings& settingsController;
        System::SystemTask& systemTask;

        System::WakeLock wakeLock;
        bool wakeLockHeld = false;

        lv_obj_t* labelSteps;
        lv_obj_t* labelBatt;
        lv_obj_t* labelTime;
        lv_obj_t* labelDate;
        lv_obj_t* labelHr;
        lv_obj_t* iconHeart;
        lv_obj_t* barHeat;
        lv_obj_t* tick120;
        lv_obj_t* tick140;
        lv_obj_t* tick190;
        lv_obj_t* labelPrimeHr;
        lv_obj_t* labelBand;
        lv_obj_t* labelLeft;
        lv_obj_t* labelMsg;

        lv_task_t* taskRefresh = nullptr;
        lv_task_t* taskOneShot = nullptr;

        State state = State::Everyday;
        Band band = Band::NoData;
        Band pendingBand = Band::NoData;
        uint32_t pendingSince = 0;
        ExitReason exitReason = ExitReason::None;

        uint32_t primeStart = 0;
        uint32_t primeCapS = kPrimeDefaultS;

        // Battery
        uint32_t lastBattRequest = 0;
        uint32_t batteryPendingSince = 0;
        uint8_t lowBattStreak = 0;

        // HR lock / LOST
        bool hrLocked = false;
        bool lostActive = false;
        bool primeWaitShown = false;
        uint32_t zeroSince = 0;
        uint32_t lostSince = 0;
        bool blinkPhase = false;

        // Which colours are already on screen (255 = no reading)
        uint8_t everydayColourKey = 0xFFU;
        uint8_t paintedBpm = 0xFFU;
        uint8_t currentBpm = 0;
        const char* paintedBandText = nullptr;

        // Editable HR band thresholds (bpm), loaded from Settings.
        uint8_t warmUp = kDefaultWarmUp;
        uint8_t workUp = kDefaultWorkUp;
        uint8_t redUp = kDefaultRedUp;
        bool editing = false;
        EditTarget editTarget = EditTarget::None;
        bool editDirty = false;
        uint32_t lastEditInput = 0;

        // Motion
        int16_t prevX = 0;
        int16_t prevY = 0;
        int16_t prevZ = 0;
        uint32_t prevSteps = 0;
        uint32_t lastMotion = 0;

        // Haptic sequencer
        uint8_t pendingBuzzes = 0;
        uint8_t buzzMs = 0;
        uint16_t buzzGapMs = 0;
        uint32_t buzzNext = 0;

        Utility::DirtyValue<uint16_t> displayedMinutes {};
        Utility::DirtyValue<uint8_t> displayedBattery {};
        Utility::DirtyValue<uint32_t> displayedSteps {};
        Utility::DirtyValue<uint8_t> displayedBpm {};
        Utility::DirtyValue<uint32_t> displayedRemaining {};

        // snapshot values (for the simulator harness)
        const char* snapshotState = "everyday";
        const char* snapshotBand = "wait";
        const char* snapshotExit = "none";
        uint32_t snapshotRemaining = 0;
        uint8_t snapshotBpm = 0;
        bool snapshotEditing = false;
        uint8_t snapshotWarmUp = kDefaultWarmUp;
        uint8_t snapshotWorkUp = kDefaultWorkUp;
        uint8_t snapshotRedUp = kDefaultRedUp;
        const char* snapshotEditTarget = "none";

        static WatchFaceEngine* active;
      };
    }

    template <>
    struct WatchFaceTraits<WatchFace::Engine> {
      static constexpr WatchFace watchFace = WatchFace::Engine;
      static constexpr const char* name = "Engine";

      static Screens::Screen* Create(AppControllers& controllers) {
        return new Screens::WatchFaceEngine(controllers.dateTimeController,
                                            controllers.batteryController,
                                            controllers.heartRateController,
                                            controllers.motionController,
                                            controllers.motorController,
                                            controllers.settingsController,
                                            *controllers.systemTask);
      };

      static bool IsAvailable(Pinetime::Controllers::FS& /*filesystem*/) {
        return true;
      }
    };
  }
}
