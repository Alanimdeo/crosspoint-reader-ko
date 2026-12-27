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

// Sleep-clock boot diagnosis in RTC_NOINIT (survives deep sleep, unlike RAM):
// setup() records how far each boot progressed and why it woke, so a later
// boot that reaches storage can dump the previous boot's last stage to
// /debug.log even when the failing boot never got there itself.
struct SleepClockDiagSnapshot {
  uint32_t boots = 0;
  uint32_t bootsAtArm = 0;
  uint8_t stage = 0;
  int wakeupCause = -1;
  int resetReason = -1;
};

// Snapshots the previous boot's diag into `prev`, then starts a new boot
// (bumps the boot counter, stage = 1). Call first thing in setup().
void beginSleepClockDiagBoot(int wakeupCause, int resetReason, SleepClockDiagSnapshot& prev);
void setSleepClockDiagStage(uint8_t stage);
void noteSleepClockArmed();
