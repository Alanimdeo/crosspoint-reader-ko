#include "SleepClockHandoff.h"

#include <Arduino.h>

namespace {
constexpr uint32_t SLEEP_CLOCK_FRAME_MAGIC = 0x5C10C0DEu;
// Plain struct and no initializers: RTC_NOINIT globals must not receive startup
// initialization on a cold boot.
RTC_NOINIT_ATTR uint32_t sleepClockFrameMagic;
RTC_NOINIT_ATTR SleepClockFrame sleepClockFrame;
}  // namespace

bool hasSavedSleepClockFrame() { return sleepClockFrameMagic == SLEEP_CLOCK_FRAME_MAGIC; }

bool loadSavedSleepClockFrame(SleepClockFrame& out) {
  if (!hasSavedSleepClockFrame()) return false;
  out = sleepClockFrame;
  return true;
}

void saveSleepClockFrame(const SleepClockFrame& frame) {
  sleepClockFrame = frame;
  sleepClockFrameMagic = SLEEP_CLOCK_FRAME_MAGIC;
}

void clearSavedSleepClockFrame() { sleepClockFrameMagic = 0; }

namespace {
constexpr uint32_t SLEEP_CLOCK_DIAG_MAGIC = 0x5D1A6005u;

struct SleepClockDiagRtc {
  uint32_t boots;
  uint32_t bootsAtArm;
  uint8_t stage;
  int32_t wakeupCause;
  int32_t resetReason;
};

RTC_NOINIT_ATTR uint32_t sleepClockDiagMagic;
RTC_NOINIT_ATTR SleepClockDiagRtc sleepClockDiag;

bool diagReady() { return sleepClockDiagMagic == SLEEP_CLOCK_DIAG_MAGIC; }
}  // namespace

void beginSleepClockDiagBoot(int wakeupCause, int resetReason, SleepClockDiagSnapshot& prev) {
  if (!diagReady()) {
    sleepClockDiag = {};
    sleepClockDiagMagic = SLEEP_CLOCK_DIAG_MAGIC;
  }
  prev.boots = sleepClockDiag.boots;
  prev.bootsAtArm = sleepClockDiag.bootsAtArm;
  prev.stage = sleepClockDiag.stage;
  prev.wakeupCause = sleepClockDiag.wakeupCause;
  prev.resetReason = sleepClockDiag.resetReason;

  sleepClockDiag.boots += 1;
  sleepClockDiag.stage = 1;
  sleepClockDiag.wakeupCause = wakeupCause;
  sleepClockDiag.resetReason = resetReason;
}

void setSleepClockDiagStage(uint8_t stage) {
  if (diagReady()) sleepClockDiag.stage = stage;
}

void noteSleepClockArmed() {
  if (diagReady()) sleepClockDiag.bootsAtArm = sleepClockDiag.boots;
}
