#pragma once

#include <cstdint>

// Local wall-clock fields that produced the clock sleep frame currently on the
// panel. RTC_NOINIT keeps them across deep sleep so a timer wake can rebuild the
// displayed frame as the display controller's previous-frame baseline.
struct SleepClockFrame {
  uint16_t year;
  uint8_t month;
  uint8_t day;
  uint8_t hour;
  uint8_t minute;
  uint8_t weekday;
};

bool hasSavedSleepClockFrame();
bool loadSavedSleepClockFrame(SleepClockFrame& out);
void saveSleepClockFrame(const SleepClockFrame& frame);
void clearSavedSleepClockFrame();
