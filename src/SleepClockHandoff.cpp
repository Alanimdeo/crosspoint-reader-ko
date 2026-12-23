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
