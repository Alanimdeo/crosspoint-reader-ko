#include "AudioBridge.h"

#include <BoardConfig.h>

namespace audiobridge {

#if defined(FREEINK_CAP_BLE_HID_HOST) && FREEINK_CAP_BLE_HID_HOST

}  // namespace audiobridge

#include <Arduino.h>
#include <Logging.h>
#include <NimBLEDevice.h>
#include <Preferences.h>

#include <atomic>
#include <cstring>
#include <string>

namespace audiobridge {
namespace {

constexpr uint8_t kMaxFound = 12;
constexpr uint32_t kConnectTimeoutMs = 8000;
constexpr uint32_t kTeardownPollMs = 10;
constexpr uint32_t kMaxTeardownMs = 2000;
constexpr size_t kMaxChunkOverhead = 7;  // 3 ATT + 4 data header
constexpr uint8_t kMaxBurstPackets = 4;
constexpr uint8_t kMaxDoneEvents = 4;
constexpr uint8_t kMaxMediaEvents = 8;
constexpr uint32_t kVolumeSendDebounceMs = 150;

portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

struct FoundSlot {
  FoundDevice device;
  bool used;
};

FoundSlot g_found[kMaxFound] = {};
uint8_t g_foundCount = 0;

bool g_begun = false;
State g_state = State::Idle;
NimBLEClient* g_client = nullptr;
NimBLERemoteCharacteristic* g_controlChar = nullptr;
NimBLERemoteCharacteristic* g_dataChar = nullptr;
NimBLERemoteCharacteristic* g_statusChar = nullptr;
uint16_t g_mtu = 0;
uint16_t g_maxPayload = 0;
uint16_t g_seq = 0;
uint8_t g_localError = AB_ERROR_NONE;
uint8_t g_localErrorDetail = 0;
bool g_writeBackpressureLogged = false;
char g_peerAddr[18] = "";
char g_peerName[32] = "";
char g_savedAddr[18] = "";
char g_savedName[32] = "";
uint8_t g_savedType = 0;

std::atomic<bool> g_scanning{false};
std::atomic<bool> g_connectDone{false};
std::atomic<bool> g_connectFailed{false};
std::atomic<bool> g_disconnectObserved{true};
std::atomic<bool> g_disconnected{false};
std::atomic<bool> g_intentionalDisconnect{false};
std::atomic<uint16_t> g_credits{0};
std::atomic<uint8_t> g_a2dpState{AB_A2DP_IDLE};
std::atomic<uint8_t> g_remoteError{AB_ERROR_NONE};
std::atomic<uint8_t> g_remoteErrorDetail{0};
std::atomic<uint32_t> g_pong{0};
std::atomic<uint16_t> g_streamId{0};
std::atomic<uint32_t> g_positionMs{0};
std::atomic<uint8_t> g_volumeEvent{0xFF};
std::atomic<uint32_t> g_volumeEpoch{0};
bool g_linkActive = false;
uint8_t g_pendingVolume = 0;
bool g_volumeBurstActive = false;
bool g_volumeDirty = false;
uint32_t g_volumeLastChangeMs = 0;
StreamDone g_doneQueue[kMaxDoneEvents] = {};
uint8_t g_doneHead = 0;
uint8_t g_doneTail = 0;
uint8_t g_doneCount = 0;
uint8_t g_mediaQueue[kMaxMediaEvents] = {};
uint8_t g_mediaHead = 0;
uint8_t g_mediaTail = 0;
uint8_t g_mediaCount = 0;

void clearStreamFeedback() {
  g_positionMs.store(0, std::memory_order_relaxed);
  portENTER_CRITICAL(&g_mux);
  g_doneHead = 0;
  g_doneTail = 0;
  g_doneCount = 0;
  portEXIT_CRITICAL(&g_mux);
}

void copyText(char* dst, size_t cap, const std::string& src) {
  if (cap == 0) return;
  const size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
  std::memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

void copyText(char* dst, size_t cap, const char* src) {
  if (cap == 0) return;
  if (src == nullptr) {
    dst[0] = '\0';
    return;
  }
  const size_t n = std::strlen(src);
  const size_t take = n < cap - 1 ? n : cap - 1;
  std::memcpy(dst, src, take);
  dst[take] = '\0';
}

void reportError(const uint8_t code, const uint8_t detail = 0) {
  if (g_localError == AB_ERROR_NONE) {
    g_localError = code;
    g_localErrorDetail = detail;
  }
}

void clearError() {
  g_localError = AB_ERROR_NONE;
  g_localErrorDetail = 0;
  g_remoteError.store(AB_ERROR_NONE, std::memory_order_relaxed);
  g_remoteErrorDetail.store(0, std::memory_order_relaxed);
}

void clearLink() {
  g_controlChar = nullptr;
  g_dataChar = nullptr;
  g_statusChar = nullptr;
  g_mtu = 0;
  g_maxPayload = 0;
  g_credits.store(0, std::memory_order_relaxed);
  g_a2dpState.store(AB_A2DP_IDLE, std::memory_order_relaxed);
  portENTER_CRITICAL(&g_mux);
  g_linkActive = false;
  g_volumeEvent.store(0xFF, std::memory_order_relaxed);
  g_volumeEpoch.fetch_add(1, std::memory_order_acq_rel);
  g_volumeBurstActive = false;
  g_volumeDirty = false;
  g_mediaHead = 0;
  g_mediaTail = 0;
  g_mediaCount = 0;
  portEXIT_CRITICAL(&g_mux);
  clearStreamFeedback();
}

class ScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* device) override {
    if (device == nullptr) return;
    static const NimBLEUUID serviceUuid(std::string(AB_SERVICE_UUID));
    if (!device->isAdvertisingService(serviceUuid)) return;
    const std::string addr = device->getAddress().toString();
    const std::string name = device->getName();
    const uint8_t addrType = device->getAddressType();
    const int8_t rssi = device->getRSSI();

    portENTER_CRITICAL(&g_mux);
    for (uint8_t i = 0; i < g_foundCount; ++i) {
      if (std::strcmp(g_found[i].device.addr, addr.c_str()) == 0) {
        if (!name.empty()) copyText(g_found[i].device.name, sizeof(g_found[i].device.name), name);
        g_found[i].device.rssi = rssi;
        g_found[i].device.addrType = addrType;
        portEXIT_CRITICAL(&g_mux);
        return;
      }
    }
    if (g_foundCount < kMaxFound) {
      FoundSlot& slot = g_found[g_foundCount++];
      slot.used = true;
      copyText(slot.device.addr, sizeof(slot.device.addr), addr);
      copyText(slot.device.name, sizeof(slot.device.name), name);
      slot.device.addrType = addrType;
      slot.device.rssi = rssi;
    }
    portEXIT_CRITICAL(&g_mux);
  }

  void onScanEnd(const NimBLEScanResults&, int) override { g_scanning.store(false, std::memory_order_release); }
};

class ClientCallbacks : public NimBLEClientCallbacks {
  void onConnect(NimBLEClient*) override {
    g_connectDone.store(true, std::memory_order_release);
    g_connectFailed.store(false, std::memory_order_release);
  }

  void onConnectFail(NimBLEClient*, int) override {
    g_connectFailed.store(true, std::memory_order_release);
    g_connectDone.store(false, std::memory_order_release);
    g_disconnectObserved.store(true, std::memory_order_release);
  }

  void onDisconnect(NimBLEClient*, int) override {
    g_disconnectObserved.store(true, std::memory_order_release);
    g_disconnected.store(true, std::memory_order_release);
  }
};

ScanCallbacks g_scanCallbacks;
ClientCallbacks g_clientCallbacks;

void onStatusNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t length, bool) {
  if (data == nullptr || length == 0) return;
  uint8_t event = 0;
  const uint8_t* payload = nullptr;
  size_t payloadLen = 0;
  if (!ab_decode_event_packet(data, length, &event, &payload, &payloadLen)) return;
  switch (event) {
    case AB_EVENT_STATUS:
      if (payloadLen >= 4) {
        g_a2dpState.store(payload[2], std::memory_order_relaxed);
        if (payload[3] != AB_ERROR_NONE) {
          g_remoteError.store(payload[3], std::memory_order_relaxed);
          g_remoteErrorDetail.store(0, std::memory_order_relaxed);
        }
      }
      break;
    case AB_EVENT_CREDIT:
      if (payloadLen >= 2) {
        const uint16_t granted = ab_get_u16_le(payload);
        uint16_t current = g_credits.load(std::memory_order_relaxed);
        while (current != 0xffffu &&
               !g_credits.compare_exchange_weak(current, static_cast<uint16_t>(current + granted),
                                                std::memory_order_acq_rel, std::memory_order_relaxed)) {
        }
      }
      break;
    case AB_EVENT_ERROR:
      if (payloadLen >= 1) {
        g_remoteError.store(payload[0], std::memory_order_relaxed);
        g_remoteErrorDetail.store(payloadLen >= 2 ? payload[1] : 0, std::memory_order_relaxed);
      }
      break;
    case AB_EVENT_PONG:
      if (payloadLen >= 4) g_pong.store(ab_get_u32_le(payload), std::memory_order_relaxed);
      break;
    case AB_EVENT_POSITION:
      if (payloadLen >= 8 && ab_get_u16_le(payload) == g_streamId.load(std::memory_order_relaxed)) {
        g_positionMs.store(ab_get_u32_le(payload + 4), std::memory_order_relaxed);
      }
      break;
    case AB_EVENT_STREAM_DONE:
      if (payloadLen >= 8 && ab_get_u16_le(payload) == g_streamId.load(std::memory_order_relaxed)) {
        const StreamDone done{ab_get_u16_le(payload), payload[2], ab_get_u32_le(payload + 4)};
        portENTER_CRITICAL(&g_mux);
        if (g_doneCount < kMaxDoneEvents) {
          g_doneQueue[g_doneTail] = done;
          g_doneTail = static_cast<uint8_t>((g_doneTail + 1) % kMaxDoneEvents);
          ++g_doneCount;
        }
        portEXIT_CRITICAL(&g_mux);
      }
      break;
    case AB_EVENT_VOLUME:
      if (payloadLen >= 1 && payload[0] <= 100) {
        portENTER_CRITICAL(&g_mux);
        if (g_linkActive) {
          g_volumeEvent.store(payload[0], std::memory_order_relaxed);
          g_volumeEpoch.fetch_add(1, std::memory_order_acq_rel);
          g_volumeBurstActive = false;
          g_volumeDirty = false;
        }
        portEXIT_CRITICAL(&g_mux);
      }
      break;
    case AB_EVENT_MEDIA_CONTROL:
      if (payloadLen >= 1 && payload[0] >= AB_MEDIA_ACTION_PLAY && payload[0] <= AB_MEDIA_ACTION_STOP) {
        portENTER_CRITICAL(&g_mux);
        if (g_linkActive && g_mediaCount < kMaxMediaEvents) {
          g_mediaQueue[g_mediaTail] = payload[0];
          g_mediaTail = static_cast<uint8_t>((g_mediaTail + 1) % kMaxMediaEvents);
          ++g_mediaCount;
        }
        portEXIT_CRITICAL(&g_mux);
      }
      break;
    default:
      break;
  }
}

void handleDisconnect() {
  clearLink();
  g_state = State::Idle;
  LOG_INF("AUD", "BLE disconnected");
  if (!g_intentionalDisconnect.exchange(false, std::memory_order_acq_rel)) reportError(AB_ERROR_LINK, 0);
}

bool writeControl(const uint8_t opcode, const uint8_t* payload, const size_t payloadLen) {
  if (!g_begun || g_controlChar == nullptr) return false;
  uint8_t packet[AB_MAX_CONTROL_PACKET];
  const size_t size = ab_encode_control_packet(packet, sizeof(packet), opcode, payload, payloadLen);
  if (size == 0) {
    reportError(AB_ERROR_BAD_PACKET, opcode);
    return false;
  }
  if (!g_controlChar->writeValue(packet, size, true)) {
    reportError(AB_ERROR_LINK, opcode);
    return false;
  }
  return true;
}

bool discoverLink() {
  if (g_client == nullptr || !g_client->isConnected()) {
    reportError(AB_ERROR_LINK, 0);
    g_state = State::Error;
    return false;
  }
  NimBLERemoteService* service = g_client->getService(NimBLEUUID(std::string(AB_SERVICE_UUID)));
  if (service == nullptr) {
    LOG_ERR("AUD", "GATT service not found (err=%d)", g_client->getLastError());
    reportError(AB_ERROR_NOT_READY, 0);
    g_client->disconnect();
    g_state = State::Error;
    return false;
  }
  g_controlChar = service->getCharacteristic(NimBLEUUID(std::string(AB_CONTROL_CHAR_UUID)));
  g_dataChar = service->getCharacteristic(NimBLEUUID(std::string(AB_DATA_CHAR_UUID)));
  g_statusChar = service->getCharacteristic(NimBLEUUID(std::string(AB_STATUS_CHAR_UUID)));
  if (g_controlChar == nullptr || g_dataChar == nullptr || g_statusChar == nullptr) {
    LOG_ERR("AUD", "GATT characteristic missing (err=%d)", g_client->getLastError());
    reportError(AB_ERROR_NOT_READY, 1);
    clearLink();
    g_client->disconnect();
    g_state = State::Error;
    return false;
  }
  if (!g_statusChar->subscribe(true, onStatusNotify, true)) {
    LOG_ERR("AUD", "Status notify subscribe failed (err=%d)", g_client->getLastError());
    reportError(AB_ERROR_LINK, 2);
    clearLink();
    g_client->disconnect();
    g_state = State::Error;
    return false;
  }
  g_mtu = g_client->getMTU();
  if (g_mtu <= kMaxChunkOverhead) {
    LOG_ERR("AUD", "Bad ATT MTU %u", static_cast<unsigned>(g_mtu));
    reportError(AB_ERROR_LINK, 3);
    clearLink();
    g_client->disconnect();
    g_state = State::Error;
    return false;
  }
  g_maxPayload = static_cast<uint16_t>(g_mtu - kMaxChunkOverhead);
  if (g_maxPayload > AB_MAX_DATA_PAYLOAD) g_maxPayload = AB_MAX_DATA_PAYLOAD;
  g_seq = 0;
  g_client->setDataLen(251);
  g_client->updatePhy(BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_2M_MASK, 0);
  g_client->updateConnParams(6, 12, 0, 400);
  portENTER_CRITICAL(&g_mux);
  g_linkActive = true;
  portEXIT_CRITICAL(&g_mux);
  g_state = State::Ready;
  LOG_INF("AUD", "BLE ready mtu=%u payload=%u", static_cast<unsigned>(g_mtu), static_cast<unsigned>(g_maxPayload));
  clearError();
  hello();
  return true;
}

}  // namespace

bool compiledIn() { return true; }

bool begin(const char* hostName) {
  if (g_begun) {
    if (NimBLEDevice::isInitialized()) return true;
    g_begun = false;
    g_client = nullptr;
    clearLink();
  }
  if (NimBLEDevice::isInitialized()) return false;
  if (!NimBLEDevice::init(hostName ? hostName : "CrossPoint")) return false;
  NimBLEDevice::setMTU(AB_TARGET_MTU);
  NimBLEDevice::setSecurityAuth(false, false, false);

  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(&g_scanCallbacks, true);
  scan->setMaxResults(0);
  scan->setActiveScan(true);
  scan->setInterval(160);
  scan->setWindow(160);
  scan->setDuplicateFilter(0);
#if CONFIG_BT_NIMBLE_EXT_ADV
  scan->setPhy(NimBLEScan::SCAN_ALL);
#endif

  g_client = NimBLEDevice::createClient();
  if (g_client == nullptr) {
    NimBLEDevice::deinit(true);
    return false;
  }
  g_client->setClientCallbacks(&g_clientCallbacks, false);
  g_client->setConnectTimeout(kConnectTimeoutMs);
  g_client->setConnectionParams(6, 12, 0, 400, 16, 16);

  Preferences prefs;
  if (prefs.begin("abridge", true)) {
    prefs.getString("addr", g_savedAddr, sizeof(g_savedAddr));
    prefs.getString("name", g_savedName, sizeof(g_savedName));
    g_savedType = prefs.getUChar("type", 0);
    prefs.end();
  }

  g_foundCount = 0;
  g_peerAddr[0] = '\0';
  g_peerName[0] = '\0';
  g_scanning.store(false, std::memory_order_relaxed);
  g_connectDone.store(false, std::memory_order_relaxed);
  g_connectFailed.store(false, std::memory_order_relaxed);
  g_disconnectObserved.store(true, std::memory_order_relaxed);
  g_disconnected.store(false, std::memory_order_relaxed);
  g_intentionalDisconnect.store(false, std::memory_order_relaxed);
  g_credits.store(0, std::memory_order_relaxed);
  g_a2dpState.store(AB_A2DP_IDLE, std::memory_order_relaxed);
  clearError();
  clearLink();
  g_state = State::Idle;
  g_begun = true;
  return true;
}

bool end(uint32_t timeoutMs) {
  if (!g_begun) return true;
  const uint32_t budget = timeoutMs > kMaxTeardownMs ? kMaxTeardownMs : timeoutMs;
  const uint32_t started = millis();

  NimBLEScan* scan = NimBLEDevice::getScan();
  if (scan && scan->isScanning()) scan->stop();
  g_scanning.store(false, std::memory_order_relaxed);
  g_intentionalDisconnect.store(true, std::memory_order_release);

  if (g_client != nullptr) {
    const bool wasConnected = g_client->isConnected();
    if (g_state == State::Connecting && !wasConnected) {
      g_client->cancelConnect();
      g_disconnectObserved.store(true, std::memory_order_release);
      g_state = State::Idle;
    }
    if (wasConnected) {
      g_client->disconnect();
      while (!(g_disconnectObserved.load(std::memory_order_acquire) &&
               NimBLEDevice::getDisconnectedClient() == g_client)) {
        if (g_client->isConnected()) g_client->disconnect();
        if (millis() - started >= budget) return false;
        vTaskDelay(pdMS_TO_TICKS(kTeardownPollMs));
      }
    }
    NimBLEDevice::deleteClient(g_client);
    g_client = nullptr;
  }

  NimBLEDevice::deinit(true);
  if (NimBLEDevice::isInitialized()) return false;

  g_begun = false;
  g_state = State::Idle;
  g_peerAddr[0] = '\0';
  g_peerName[0] = '\0';
  g_foundCount = 0;
  g_scanning.store(false, std::memory_order_relaxed);
  g_disconnectObserved.store(true, std::memory_order_relaxed);
  g_disconnected.store(false, std::memory_order_relaxed);
  g_intentionalDisconnect.store(false, std::memory_order_relaxed);
  clearError();
  clearLink();
  return true;
}

bool running() { return g_begun; }

bool writeVolumeControl(const uint8_t volume) {
  const uint8_t clamped = volume > 100 ? 100 : volume;
  return writeControl(AB_OP_VOLUME_SET, &clamped, 1);
}

bool sendVolumeCommandIfCurrent(uint8_t volume) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    // A pending headphone event wins over any local request.
    if (g_volumeEvent.load(std::memory_order_acquire) <= 100) return false;
    const uint32_t epoch = g_volumeEpoch.load(std::memory_order_acquire);
    if (!writeVolumeControl(volume)) return false;
    if (g_volumeEpoch.load(std::memory_order_acquire) == epoch) return true;
    // A headphone event arrived while the write was in flight; restore the
    // remote effective volume so it remains authoritative.
    const uint8_t remote = g_volumeEvent.load(std::memory_order_acquire);
    if (remote > 100) return true;
    volume = remote;
  }
  return true;
}

void flushPendingVolume() {
  if (!g_begun) return;
  const uint32_t now = millis();
  bool send = false;
  uint8_t volume = 0;
  portENTER_CRITICAL(&g_mux);
  if (g_volumeBurstActive && now - g_volumeLastChangeMs >= kVolumeSendDebounceMs) {
    send = g_volumeDirty;
    volume = g_pendingVolume;
    g_volumeDirty = false;
    g_volumeBurstActive = false;
  }
  portEXIT_CRITICAL(&g_mux);
  if (send && ready()) sendVolumeCommandIfCurrent(volume);
}

void poll() {
  if (!g_begun) return;
  flushPendingVolume();

  if (g_state == State::Connecting) {
    if (g_connectFailed.exchange(false, std::memory_order_acq_rel)) {
      LOG_ERR("AUD", "BLE connect failed");
      clearLink();
      reportError(AB_ERROR_LINK, 4);
      g_state = State::Error;
      g_disconnectObserved.store(true, std::memory_order_relaxed);
    } else if (g_connectDone.exchange(false, std::memory_order_acq_rel)) {
      if (g_client != nullptr && g_client->isConnected()) {
        LOG_INF("AUD", "BLE connected, discovering");
        g_state = State::Discovering;
      } else {
        LOG_ERR("AUD", "BLE connect callback without live link");
        clearLink();
        reportError(AB_ERROR_LINK, 4);
        g_state = State::Error;
      }
    }
  }
  if (g_state == State::Discovering) {
    discoverLink();
  }
  if (g_disconnected.exchange(false, std::memory_order_acq_rel)) {
    if (g_state != State::Error) handleDisconnect();
  }
}

bool startScan(const uint32_t durationMs) {
  if (!g_begun || g_client == nullptr || g_client->isConnected()) return false;
  portENTER_CRITICAL(&g_mux);
  g_foundCount = 0;
  portEXIT_CRITICAL(&g_mux);
  NimBLEScan* scan = NimBLEDevice::getScan();
  if (scan == nullptr) return false;
  const bool ok = scan->start(durationMs, false, true);
  g_scanning.store(ok && scan->isScanning(), std::memory_order_release);
  return ok;
}

void stopScan() {
  if (!g_begun) return;
  NimBLEScan* scan = NimBLEDevice::getScan();
  if (scan && scan->isScanning()) scan->stop();
  g_scanning.store(false, std::memory_order_release);
}

bool scanning() { return g_scanning.load(std::memory_order_acquire); }

uint8_t foundCount() {
  portENTER_CRITICAL(&g_mux);
  const uint8_t count = g_foundCount;
  portEXIT_CRITICAL(&g_mux);
  return count;
}

FoundDevice found(const uint8_t index) {
  FoundDevice out{};
  portENTER_CRITICAL(&g_mux);
  if (index < g_foundCount) out = g_found[index].device;
  portEXIT_CRITICAL(&g_mux);
  return out;
}

bool connect(const char* addr, const uint8_t addrType) {
  if (!g_begun || g_client == nullptr || addr == nullptr || addr[0] == '\0') return false;
  if (g_client->isConnected() || g_state == State::Connecting || g_state == State::Discovering) return false;
  stopScan();
  clearError();
  clearLink();
  copyText(g_peerAddr, sizeof(g_peerAddr), addr);
  g_connectDone.store(false, std::memory_order_relaxed);
  g_connectFailed.store(false, std::memory_order_relaxed);
  g_disconnectObserved.store(false, std::memory_order_relaxed);
  g_disconnected.store(false, std::memory_order_relaxed);
  g_intentionalDisconnect.store(false, std::memory_order_relaxed);
  NimBLEAddress address(std::string(addr), addrType);
  LOG_INF("AUD", "BLE connect %s type=%u", addr, static_cast<unsigned>(addrType));
  g_state = State::Connecting;
  if (!g_client->connect(address, true, true, true)) {
    LOG_ERR("AUD", "BLE connect start failed (err=%d)", g_client->getLastError());
    reportError(AB_ERROR_LINK, 5);
    g_state = State::Error;
    g_disconnectObserved.store(true, std::memory_order_relaxed);
    return false;
  }
  return true;
}

void disconnect() {
  if (!g_begun || g_client == nullptr) return;
  g_intentionalDisconnect.store(true, std::memory_order_release);
  if (g_client->isConnected()) {
    g_client->disconnect();
  } else if (g_state == State::Connecting) {
    g_client->cancelConnect();
    g_disconnectObserved.store(true, std::memory_order_release);
    g_state = State::Idle;
  }
}

bool connected() { return g_client != nullptr && g_client->isConnected(); }
bool ready() { return g_state == State::Ready && connected(); }

const char* savedPeerAddr() { return g_savedAddr; }
const char* savedPeerName() { return g_savedName; }
uint8_t savedPeerType() { return g_savedType; }

bool savePeer(const char* addr, const char* name, const uint8_t addrType) {
  if (addr == nullptr || addr[0] == '\0') return false;
  Preferences prefs;
  if (!prefs.begin("abridge", false)) return false;
  prefs.putString("addr", addr);
  prefs.putString("name", name ? name : "");
  prefs.putUChar("type", addrType);
  prefs.end();
  copyText(g_savedAddr, sizeof(g_savedAddr), addr);
  copyText(g_savedName, sizeof(g_savedName), name);
  g_savedType = addrType;
  return true;
}

void forgetPeer() {
  Preferences prefs;
  if (prefs.begin("abridge", false)) {
    prefs.remove("addr");
    prefs.remove("name");
    prefs.remove("type");
    prefs.end();
  }
  g_savedAddr[0] = '\0';
  g_savedName[0] = '\0';
  g_savedType = 0;
}

bool hello() {
  uint8_t payload[4];
  const size_t len = ab_encode_hello_payload(payload, sizeof(payload));
  return len > 0 && writeControl(AB_OP_HELLO, payload, len);
}

bool startStream(const uint8_t codec) {
  uint16_t nextId = static_cast<uint16_t>(g_streamId.load(std::memory_order_relaxed) + 1u);
  if (nextId == 0) nextId = 1;
  g_streamId.store(nextId, std::memory_order_relaxed);
  clearStreamFeedback();
  uint8_t payload[4];
  const size_t len = ab_encode_stream_start_payload(payload, sizeof(payload), codec, 0, nextId);
  if (len == 0) return false;
  g_credits.store(0, std::memory_order_release);
  g_writeBackpressureLogged = false;
  if (!writeControl(AB_OP_STREAM_START, payload, len)) return false;
  g_seq = 0;
  return true;
}

bool stopStream(const uint8_t reason) {
  const uint8_t payload[1] = {reason};
  return writeControl(AB_OP_STREAM_STOP, payload, sizeof(payload));
}

bool setPaused(const bool paused) {
  return writeControl(paused ? AB_OP_STREAM_PAUSE : AB_OP_STREAM_RESUME, nullptr, 0);
}

void requestVolume(const uint8_t volume) {
  if (!ready()) return;
  const uint8_t clamped = volume > 100 ? 100 : volume;
  const uint32_t now = millis();
  bool sendNow = false;
  portENTER_CRITICAL(&g_mux);
  g_pendingVolume = clamped;
  g_volumeLastChangeMs = now;
  if (!g_volumeBurstActive) {
    g_volumeBurstActive = true;
    g_volumeDirty = false;
    sendNow = true;
  } else {
    g_volumeDirty = true;
  }
  portEXIT_CRITICAL(&g_mux);
  if (sendNow) sendVolumeCommandIfCurrent(clamped);
}

bool requestPairing(const bool enable) {
  const uint8_t value = enable ? 1 : 0;
  return writeControl(AB_OP_PAIRING_MODE, &value, 1);
}

bool ping(const uint32_t cookie) {
  uint8_t payload[4];
  const size_t len = ab_encode_ping_payload(payload, sizeof(payload), cookie);
  return len > 0 && writeControl(AB_OP_PING, payload, len);
}

uint16_t currentStreamId() { return g_streamId.load(std::memory_order_relaxed); }

uint32_t playbackPositionMs() { return g_positionMs.load(std::memory_order_relaxed); }

bool takeStreamDone(StreamDone& out) {
  portENTER_CRITICAL(&g_mux);
  if (g_doneCount == 0) {
    portEXIT_CRITICAL(&g_mux);
    return false;
  }
  out = g_doneQueue[g_doneHead];
  g_doneHead = static_cast<uint8_t>((g_doneHead + 1) % kMaxDoneEvents);
  --g_doneCount;
  portEXIT_CRITICAL(&g_mux);
  return true;
}

bool takeVolumeEvent(uint8_t& volume) {
  portENTER_CRITICAL(&g_mux);
  const uint8_t value = g_volumeEvent.exchange(0xFF, std::memory_order_acq_rel);
  portEXIT_CRITICAL(&g_mux);
  if (value > 100) return false;
  volume = value;
  return true;
}

bool takeMediaControlEvent(uint8_t& action) {
  portENTER_CRITICAL(&g_mux);
  if (g_mediaCount == 0) {
    portEXIT_CRITICAL(&g_mux);
    return false;
  }
  action = g_mediaQueue[g_mediaHead];
  g_mediaHead = static_cast<uint8_t>((g_mediaHead + 1) % kMaxMediaEvents);
  --g_mediaCount;
  portEXIT_CRITICAL(&g_mux);
  return true;
}

uint16_t credits() { return g_credits.load(std::memory_order_acquire); }

size_t sendAudio(const uint8_t* data, size_t len) {
  if (data == nullptr || len == 0 || g_state != State::Ready || g_dataChar == nullptr || g_maxPayload == 0) return 0;
  size_t sent = 0;
  uint8_t burst = 0;
  uint8_t packet[AB_MAX_DATA_PACKET];
  while (sent < len && burst < kMaxBurstPackets) {
    const uint16_t credit = g_credits.load(std::memory_order_acquire);
    if (credit == 0) break;
    const size_t remaining = len - sent;
    const size_t chunk = remaining < g_maxPayload ? remaining : g_maxPayload;
    const size_t packetLen = ab_encode_data_packet(packet, sizeof(packet), g_seq, data + sent, chunk);
    if (packetLen == 0) break;
    if (!g_dataChar->writeValue(packet, packetLen, false)) {
      if (g_client == nullptr || !g_client->isConnected()) {
        LOG_ERR("AUD", "data write failed: link down");
        reportError(AB_ERROR_LINK, 6);
      } else if (!g_writeBackpressureLogged) {
        g_writeBackpressureLogged = true;
        LOG_INF("AUD", "data write backpressure (NimBLE buffers full)");
      }
      break;
    }
    sent += chunk;
    ++g_seq;
    g_credits.fetch_sub(1, std::memory_order_acq_rel);
    ++burst;
  }
  return sent;
}

Status status() {
  Status out{};
  out.state = g_state;
  out.a2dp = static_cast<A2dpState>(g_a2dpState.load(std::memory_order_relaxed));
  out.connected = connected();
  out.ready = g_state == State::Ready && out.connected;
  out.scanning = scanning();
  out.credits = g_credits.load(std::memory_order_acquire);
  const uint8_t remote = g_remoteError.load(std::memory_order_relaxed);
  out.error = g_localError != AB_ERROR_NONE ? g_localError : remote;
  copyText(out.peerAddr, sizeof(out.peerAddr), g_peerAddr);
  copyText(out.peerName, sizeof(out.peerName), g_peerName);
  return out;
}

bool takeError(uint8_t& code, uint8_t& detail) {
  if (g_localError != AB_ERROR_NONE) {
    code = g_localError;
    detail = g_localErrorDetail;
    g_localError = AB_ERROR_NONE;
    g_localErrorDetail = 0;
    return true;
  }
  const uint8_t remote = g_remoteError.exchange(AB_ERROR_NONE, std::memory_order_acq_rel);
  if (remote != AB_ERROR_NONE) {
    code = remote;
    detail = g_remoteErrorDetail.exchange(0, std::memory_order_acq_rel);
    return true;
  }
  return false;
}

#else

bool compiledIn() { return false; }
bool begin(const char*) { return false; }
bool end(uint32_t) { return true; }
bool running() { return false; }
void poll() {}
bool startScan(uint32_t) { return false; }
void stopScan() {}
bool scanning() { return false; }
uint8_t foundCount() { return 0; }
FoundDevice found(uint8_t) { return {}; }
bool connect(const char*, uint8_t) { return false; }
void disconnect() {}
bool connected() { return false; }
bool ready() { return false; }
const char* savedPeerAddr() { return ""; }
const char* savedPeerName() { return ""; }
uint8_t savedPeerType() { return 0; }
bool savePeer(const char*, const char*, uint8_t) { return false; }
void forgetPeer() {}
bool hello() { return false; }
bool startStream(uint8_t) { return false; }
bool stopStream(uint8_t) { return false; }
bool setPaused(bool) { return false; }
void requestVolume(uint8_t) {}
bool requestPairing(bool) { return false; }
bool ping(uint32_t) { return false; }
uint16_t currentStreamId() { return 0; }
uint32_t playbackPositionMs() { return 0; }
bool takeStreamDone(StreamDone&) { return false; }
bool takeVolumeEvent(uint8_t&) { return false; }
bool takeMediaControlEvent(uint8_t&) { return false; }
uint16_t credits() { return 0; }
size_t sendAudio(const uint8_t*, size_t) { return 0; }
Status status() { return {}; }
bool takeError(uint8_t&, uint8_t&) { return false; }

#endif

}  // namespace audiobridge
