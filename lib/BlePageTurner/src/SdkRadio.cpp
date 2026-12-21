// RadioPort over the SDK's BleKeyboardHost, with the radio start on a FreeRTOS task. The only
// file of the module that includes the SDK or the chip's headers.
#if defined(FREEINK_CAP_BLE_HID_HOST) && FREEINK_CAP_BLE_HID_HOST

#include <BleKeyboardHost.h>
#include <esp_attr.h>
#include <esp_timer.h>

#include <atomic>

#include "RadioPort.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Counted by scripts/patch_nimble.py's guard in NimBLE's ble_hs_stop.c.
extern "C" volatile uint32_t ble_hs_stop_dup_registrations;

namespace bleturner::port {
namespace {

// Looked up once: every call below is then a plain member call.
freeink::BleKeyboardHost& radioHost = freeink::BleKeyboardHost::getInstance();
freeink::BleKeyboardHost& hid() { return radioHost; }

// Outlives ESP.restart: the one heap restart already spent since the radio last came up.
RTC_NOINIT_ATTR Memo memo;

#ifdef BLE_PAGE_TURNER_STACK_PROBE
std::atomic<uint32_t> startStackMinimum{0};
#endif

void startTaskEntry(void*) {
  detail::startTask();
#ifdef BLE_PAGE_TURNER_STACK_PROBE
  startStackMinimum.store(uxTaskGetStackHighWaterMark(nullptr), std::memory_order_release);
#endif
  vTaskDelete(nullptr);
}

Peer peerOf(const char* addr, const char* name) { return Peer{addr, name}; }

// The SDK's special keys, in the module's own numbering (RadioPort.h).
SpecialKey specialOf(const freeink::SpecialKey key) {
  switch (key) {
    case freeink::SpecialKey::None:
      return SpecialKey::None;
    case freeink::SpecialKey::Enter:
      return SpecialKey::Enter;
    case freeink::SpecialKey::Backspace:
      return SpecialKey::Backspace;
    case freeink::SpecialKey::Tab:
      return SpecialKey::Tab;
    case freeink::SpecialKey::Escape:
      return SpecialKey::Escape;
    case freeink::SpecialKey::Delete:
      return SpecialKey::Delete;
    case freeink::SpecialKey::Left:
      return SpecialKey::Left;
    case freeink::SpecialKey::Right:
      return SpecialKey::Right;
    case freeink::SpecialKey::Up:
      return SpecialKey::Up;
    case freeink::SpecialKey::Down:
      return SpecialKey::Down;
    case freeink::SpecialKey::Home:
      return SpecialKey::Home;
    case freeink::SpecialKey::End:
      return SpecialKey::End;
    case freeink::SpecialKey::PageUp:
      return SpecialKey::PageUp;
    case freeink::SpecialKey::PageDown:
      return SpecialKey::PageDown;
  }
  return SpecialKey::None;
}

}  // namespace

bool compiledIn() { return true; }
bool begin() { return hid().begin("FreeInk"); }
bool end(const uint32_t timeoutMs) { return hid().end(timeoutMs); }
bool running() { return hid().isRunning(); }
bool stopping() { return hid().isStopping(); }
uint32_t stopRepairs() { return ble_hs_stop_dup_registrations; }
bool connected() { return hid().isConnected(); }
bool connecting() { return hid().isConnecting(); }
// The SDK reports no advertisement count: a connection attempt in flight is the only activity.
ConnectionActivity connectionActivity() { return {hid().isConnecting(), 0}; }
bool scanning() { return hid().isScanning(); }
void poll() { hid().poll(); }

bool popRaw(RawEdge& out) {
  freeink::RawButtonEvent ev;
  if (!hid().popRawButton(ev)) return false;
  out.reportId = ev.reportId;
  out.byteIndex = ev.byteIndex;
  out.value = ev.value;
  out.pressed = ev.pressed;
  out.keycode = ev.keycode;
  out.mods = ev.mods;
  out.wasRest = ev.wasRest;
  out.atMs = ev.atMs;
  return true;
}

bool popKey(KeyPress& out) {
  freeink::KeyEvent ev;
  if (!hid().popKey(ev)) return false;
  out.keycode = ev.keycode;
  out.mods = ev.mods;
  out.pressed = ev.pressed;
  out.ch = ev.ch;
  out.special = specialOf(ev.special);
  return true;
}

// pick 1 ("the first remote to come up"): no plan, so the SDK's auto-reconnect tries every bond in
// turn. pick 0: only the chosen remote is armed (the SDK's selected plan never tries another bond).
bool armBondedReconnect(const uint8_t pick, const char* priorityAddr) {
  if (pick != 0) return false;
  return priorityAddr != nullptr && priorityAddr[0] != '\0' && hid().armSelectedPeerReconnect(priorityAddr);
}
Peer linked() { return peerOf(hid().connectedAddr(), hid().connectedName()); }

void scan(const uint32_t durationMs) {
  if (durationMs == 0) {
    hid().stopScan();
  } else {
    hid().startScan(durationMs);
  }
}

bool connect(const char* addr) { return hid().connect(addr); }
void disconnect() { hid().disconnect(); }
void forget(const char* addr) { hid().forget(addr); }
bool takeConnectFailure(char* out, const size_t outLen) { return hid().takeConnectFailure(out, outLen); }
bool takePairingPasskey(uint32_t& passkey) { return hid().takePairingPasskey(passkey); }
uint8_t bondCount() { return hid().pairedCount(); }
Peer bond(const uint8_t index) { return peerOf(hid().paired(index).addr, hid().paired(index).name); }
uint8_t foundCount() { return hid().deviceCount(); }
Peer found(const uint8_t index) { return peerOf(hid().device(index).addr, hid().device(index).name); }

bool spawnStart() { return xTaskCreate(startTaskEntry, "ble-start", 3072, nullptr, 2, nullptr) == pdPASS; }
uint32_t nowMs() { return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL); }
void sleepMs(const uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
Memo& restartMemo() { return memo; }

#ifdef BLE_PAGE_TURNER_PROBE
void inject(const uint8_t* frame, const size_t len) { hid().onReportIngest(frame, len); }
unsigned rawOverflows() { return hid().rawOverflows(); }
#endif
#ifdef BLE_PAGE_TURNER_STACK_PROBE
uint32_t startStackLeft() { return startStackMinimum.load(std::memory_order_acquire); }
#endif

}  // namespace bleturner::port

#endif
