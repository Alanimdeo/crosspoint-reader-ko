#pragma once

// Minimal debug log for devices whose USB serial may be unavailable. Appends
// one line to /debug.log on the SD card through HalStorage, so sleep/wake
// diagnostics (which happen before or without serial output) can be read
// back after the fact. No-op when storage is not ready. Diagnostic only:
// remove this file and its call sites once the diagnosis is confirmed.

void writeDebugLog(const char* line);
void writeDebugLogf(const char* format, ...);
