#include "WriteDebugLog.h"

#include <HalStorage.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>

// Bounded so a long chain of boots cannot grow the file forever: once the
// cap is reached the file is removed and logging starts over. If removal
// fails, this call logs nothing rather than growing the file unbounded.
constexpr size_t kDebugLogMaxBytes = 4096;

void writeDebugLog(const char* line) {
  if (!line || *line == '\0' || !Storage.ready()) return;

  HalFile out = Storage.open("/debug.log", O_WRONLY | O_CREAT | O_APPEND);
  if (!out) return;
  if (out.fileSize64() >= kDebugLogMaxBytes) {
    out.close();
    if (!Storage.remove("/debug.log")) return;
    out = Storage.open("/debug.log", O_WRONLY | O_CREAT | O_APPEND);
    if (!out) return;
  }

  char buf[256];
  size_t len = strlen(line);
  if (len > sizeof(buf) - 2) len = sizeof(buf) - 2;
  memcpy(buf, line, len);
  buf[len] = '\n';
  out.write(reinterpret_cast<const uint8_t*>(buf), len + 1);
  out.flush();
  out.close();
}

void writeDebugLogf(const char* format, ...) {
  char line[192];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  writeDebugLog(line);
}
