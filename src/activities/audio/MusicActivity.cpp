#include "MusicActivity.h"

#include <Arduino.h>
#include <BoardConfig.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <SdFont.h>
#include <Utf8.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <utility>

#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "fontIds.h"

namespace fui = freeink::ui;

namespace {

constexpr uint32_t kLongPressMs = 800;
constexpr uint32_t kUiTickMs = 3000;
constexpr uint32_t kLinkRetryMs = 500;
constexpr uint32_t kScanPollMs = 250;
constexpr uint32_t kScanDurationMs = 10000;
constexpr uint32_t kDrainTimeoutMs = 15000;
constexpr size_t kSdGlyphCacheClearBytes = 8u * 1024u;
constexpr int kVolumeStep = 5;
constexpr size_t kMaxQueueItems = audio::kMaxTracks;
constexpr int kTitleScale256 = 333;
constexpr int kMarqueeStepPx = 24;
constexpr uint8_t kSleepTimerChoices[] = {0, 1, 5, 10, 15, 30, 45, 60, 90, 120};

uint8_t nextSleepTimerMinutes(const uint8_t current) {
  constexpr size_t count = sizeof(kSleepTimerChoices) / sizeof(kSleepTimerChoices[0]);
  for (size_t i = 0; i < count; ++i) {
    if (kSleepTimerChoices[i] == current) return kSleepTimerChoices[(i + 1) % count];
  }
  return kSleepTimerChoices[0];
}

const char* headphonesLabel(const audiobridge::A2dpState state) {
  switch (state) {
    case audiobridge::A2dpState::Idle:
      return tr(STR_MUSIC_HP_IDLE);
    case audiobridge::A2dpState::Pairing:
      return tr(STR_MUSIC_HP_PAIRING);
    case audiobridge::A2dpState::Connected:
      return tr(STR_MUSIC_HP_CONNECTED);
    case audiobridge::A2dpState::Streaming:
      return tr(STR_MUSIC_HP_STREAMING);
    case audiobridge::A2dpState::Error:
      return tr(STR_MUSIC_HP_ERROR);
  }
  return tr(STR_MUSIC_HP_IDLE);
}

const char* repeatLabel(const audio::RepeatMode mode) {
  switch (mode) {
    case audio::RepeatMode::Off:
      return tr(STR_MUSIC_MENU_REPEAT_OFF);
    case audio::RepeatMode::All:
      return tr(STR_MUSIC_MENU_REPEAT_ALL);
    case audio::RepeatMode::One:
      return tr(STR_MUSIC_MENU_REPEAT_ONE);
  }
  return tr(STR_MUSIC_MENU_REPEAT_OFF);
}

void formatBridgeLabel(const audiobridge::State state, const uint8_t error, const bool bridgeRunning, char* out,
                       const size_t cap) {
  switch (state) {
    case audiobridge::State::Idle:
      std::snprintf(out, cap, "%s", bridgeRunning ? tr(STR_MUSIC_BRIDGE_IDLE) : tr(STR_MUSIC_BRIDGE_STARTING));
      break;
    case audiobridge::State::Scanning:
      std::snprintf(out, cap, "%s", tr(STR_MUSIC_BRIDGE_SCANNING));
      break;
    case audiobridge::State::Connecting:
    case audiobridge::State::Discovering:
      std::snprintf(out, cap, "%s", tr(STR_MUSIC_BRIDGE_CONNECTING));
      break;
    case audiobridge::State::Ready:
      std::snprintf(out, cap, "%s", tr(STR_MUSIC_BRIDGE_READY));
      break;
    case audiobridge::State::Error:
      std::snprintf(out, cap, tr(STR_MUSIC_BRIDGE_ERROR), static_cast<unsigned>(error));
      break;
  }
}

void formatTime(const uint32_t ms, char* out, const size_t cap) {
  const uint32_t totalSeconds = ms / 1000u;
  const uint32_t hours = totalSeconds / 3600u;
  const uint32_t minutes = (totalSeconds % 3600u) / 60u;
  const uint32_t seconds = totalSeconds % 60u;
  if (hours > 0) {
    std::snprintf(out, cap, "%u:%02u:%02u", static_cast<unsigned>(hours), static_cast<unsigned>(minutes),
                  static_cast<unsigned>(seconds));
  } else {
    std::snprintf(out, cap, "%u:%02u", static_cast<unsigned>(minutes), static_cast<unsigned>(seconds));
  }
}

void formatError(const uint8_t code, char* out, const size_t cap) {
  switch (code) {
    case AB_ERROR_NO_HEADPHONES:
      std::snprintf(out, cap, "%s", tr(STR_MUSIC_ERR_NO_HEADPHONES));
      break;
    case AB_ERROR_LINK:
      std::snprintf(out, cap, "%s", tr(STR_MUSIC_ERR_LINK));
      break;
    case AB_ERROR_A2DP:
      std::snprintf(out, cap, "%s", tr(STR_MUSIC_ERR_A2DP));
      break;
    default:
      std::snprintf(out, cap, tr(STR_MUSIC_ERROR), static_cast<unsigned>(code));
      break;
  }
}

void releaseFontCacheIfLarge(GfxRenderer& renderer) {
  if (SdFontData::getCacheUsedSize() <= kSdGlyphCacheClearBytes) return;
  if (auto* fontCache = renderer.getFontCacheManager()) fontCache->releaseSdFontCaches();
}

void drawScaledTitle(GfxRenderer& renderer, const int fontId, const fui::Rect rect, const char* text,
                     const uint32_t tick, const int scale256) {
  if (text == nullptr || text[0] == '\0' || rect.width <= 0 || rect.height <= 0) return;
  const int baseWidth = renderer.getTextWidth(fontId, text);
  const int totalWidth = (baseWidth * scale256 + 128) / 256;
  int offset = 0;
  if (totalWidth > rect.width) {
    const int maxOffset = totalWidth - rect.width;
    const int steps = (maxOffset + kMarqueeStepPx - 1) / kMarqueeStepPx;
    const int cycle = steps + 2;
    const int phase = static_cast<int>(tick % static_cast<uint32_t>(cycle));
    offset = phase == 0 ? 0 : std::min(maxOffset, phase * kMarqueeStepPx);
  }

  const auto oldClip = renderer.getClipRect();
  renderer.setClipRect(rect.x, rect.y, rect.width, rect.height);
  const int baseline = rect.y + (renderer.getFontAscenderSize(fontId) * scale256) / 256;
  int x = rect.x - offset;
  const unsigned char* p = reinterpret_cast<const unsigned char*>(text);
  while (*p != 0) {
    const uint32_t cp = utf8NextCodepoint(&p);
    if (cp == 0) break;
    x += renderer.drawScaledCodepoint(fontId, cp, EpdFontFamily::REGULAR, x, baseline, scale256);
    if (x > rect.right()) break;
  }
  renderer.setClipRect(oldClip[0], oldClip[1], oldClip[2], oldClip[3]);
}

void drawProgressBar(fui::DrawTarget& target, const fui::Rect rect, const uint32_t value, const uint32_t max) {
  target.fill(rect, fui::Paint::solid(fui::Color::White));
  target.stroke(rect, fui::Paint::solid(fui::Color::Black), 1, 0);
  if (max == 0 || value == 0 || rect.width <= 2 || rect.height <= 2) return;
  const int innerWidth = rect.width - 2;
  const uint32_t clamped = std::min(value, max);
  int fillWidth = static_cast<int>((static_cast<uint64_t>(innerWidth) * clamped) / max);
  if (fillWidth < 1) fillWidth = 1;
  if (fillWidth > innerWidth) fillWidth = innerWidth;
  target.fill(fui::Rect{static_cast<int16_t>(rect.x + 1), static_cast<int16_t>(rect.y + 1),
                        static_cast<int16_t>(fillWidth), static_cast<int16_t>(rect.height - 2)},
              fui::Paint::solid(fui::Color::Black));
}

}  // namespace

void MusicActivity::screenTrampoline(UiScreen& screen, void* user) {
  static_cast<MusicActivity*>(user)->buildScreen(screen);
}

void MusicActivity::onQueueRow(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<MusicActivity*>(user);
  if (self->overlay != Overlay::None) return;
  if (self->mode == UiMode::QueueEdit) {
    if (event.value < 0 || event.value >= static_cast<int>(self->queue.size())) return;
    self->queueNav.requestSelection(event.value);
    self->openQueueItemMenu();
    return;
  }
  if (self->mode != UiMode::Player) return;
  if (event.value < 0 || event.value >= static_cast<int>(self->queue.size())) return;
  self->startTrack(event.value);
}

void MusicActivity::onExplorerRow(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<MusicActivity*>(user);
  if (self->overlay != Overlay::None || self->mode != UiMode::Explorer) return;
  if (event.value < 0 || event.value >= static_cast<int>(self->explorerEntries.size())) return;
  self->explorerNav.requestSelection(event.value);
  if (event.longPress) {
    self->openExplorerItemMenu();
    return;
  }
  self->activateExplorerSelection();
}

void MusicActivity::onMenuItem(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<MusicActivity*>(user);
  if (self->overlay == Overlay::None || self->overlay == Overlay::BridgeScan) return;
  const int count = self->overlayItemCount();
  if (event.value < 0 || event.value >= count) return;
  self->menuSelected.store(event.value);
  self->activateOverlayItem(event.value);
}

void MusicActivity::onScanRow(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<MusicActivity*>(user);
  if (self->overlay != Overlay::BridgeScan) return;
  if (event.value < 0 || event.value >= static_cast<int>(self->found.size())) return;
  self->connectFoundBridge(event.value);
}

void MusicActivity::onEnter() {
  Activity::onEnter();
  resetUi();
  app.on(ACTION_QUEUE_ROW, &MusicActivity::onQueueRow, this);
  app.on(ACTION_EXPLORER_ROW, &MusicActivity::onExplorerRow, this);
  app.on(ACTION_MENU_ITEM, &MusicActivity::onMenuItem, this);
  app.on(ACTION_SCAN_ROW, &MusicActivity::onScanRow, this);
  app.setScreen(&MusicActivity::screenTrampoline, this, fui::RefreshHint::Fast);

  mode = UiMode::Player;
  overlay = Overlay::None;
  menuSelected = 0;
  repeatMode = audio::RepeatMode::Off;
  transport = Transport::Stopped;
  uiTransport.store(static_cast<uint8_t>(transport));
  uiError.store(AB_ERROR_NONE);
  uiA2dp.store(AB_A2DP_IDLE);
  uiBridgeState.store(static_cast<uint8_t>(audiobridge::State::Idle));
  uiBridgeRunning.store(false);
  positionMs.store(0);
  marqueeTick.store(0);
  volume.store(100);
  currentMetadata = {};
  wasReady = false;
  autoConnectTried = false;
  scanPending = false;
  scanActive = false;
  lastLinkAttemptMs = 0;
  lastScanPollMs = 0;
  lastUiTickMs = millis();
  noticeUntilMs = 0;
  sleepTimerMinutes = 0;
  sleepTimerDeadlineMs = 0;
  sleepRequested = false;
  resumeAfterSearch = false;
  deletePath.clear();
  deleteName.clear();
  queue.clear();
  queue.setShuffle(false, 0);
  found.clear();
  explorerEntries.clear();
  explorerPath = audio::kMusicDirectory;
  explorerSearchQuery.clear();
  queueNav.reset();
  explorerNav.reset();
  scanNav.reset();
  {
    RenderLock lock(*this);
    titleText = tr(STR_MUSIC_NO_TRACK);
    artistText.clear();
    noticeText.clear();
    uiDurationMs = 0;
    uiHasDuration = false;
  }

  // Initial queue mirrors the old /Music root listing so Confirm can start
  // playback immediately; the explorer can replace or extend it later.
  auto entries = audio::listDirectory(audio::kMusicDirectory);
  std::vector<audio::QueueItem> items;
  items.reserve(entries.size());
  for (auto& entry : entries) {
    if (entry.isDirectory) continue;
    audio::QueueItem item;
    item.path = std::move(entry.path);
    items.push_back(std::move(item));
  }
  if (!items.empty()) {
    RenderLock lock(*this);
    queue.replaceWith(std::move(items), 0);
    queueNav.requestSelection(0);
  }
  refreshCurrentUi();
  requestUpdate();
}

void MusicActivity::onExit() {
  sleepTimerMinutes = 0;
  sleepTimerDeadlineMs = 0;
  sleepRequested = false;
  resumeAfterSearch = false;
  stopPlayback(AB_STOP_USER, true);
  if (audiobridge::running()) {
    audiobridge::disconnect();
    if (!audiobridge::end(1500)) LOG_ERR("AUD", "Audio BLE teardown incomplete");
  }
  if (auto* fontCache = renderer.getFontCacheManager()) fontCache->releaseSdFontCaches();
  Activity::onExit();
}

// Keep the system awake only while audio is actually playing (or draining at
// EOF). Once paused or stopped, the main loop's inactivity timer and system
// sleep-timeout setting take over and put the device to sleep.
bool MusicActivity::preventAutoSleep() { return transport == Transport::Active || transport == Transport::Draining; }

bool MusicActivity::consumeSleepRequest() {
  if (!sleepRequested) return false;
  sleepRequested = false;
  return true;
}

bool MusicActivity::skipLoopDelay() { return transport == Transport::Active; }

void MusicActivity::loop() {
  pumpLink();
  pollRemoteVolume();
  pollMediaControl();
  pumpAudio();
  pumpUiTick();

  uint8_t code = 0;
  uint8_t detail = 0;
  if (audiobridge::takeError(code, detail)) {
    uiError.store(code);
    clearNotice();
    if (transport != Transport::Stopped) stopPlayback(AB_STOP_ERROR, true);
    requestUpdate();
  }
  if (noticeUntilMs != 0 && millis() >= noticeUntilMs) {
    clearNotice();
    requestUpdate();
  }

  handleInput();
  routeTouchInput();
  pumpSleepTimer();
}

void MusicActivity::pumpSleepTimer() {
  if (sleepTimerMinutes == 0) return;
  if (static_cast<int32_t>(millis() - sleepTimerDeadlineMs) < 0) return;
  LOG_INF("AUD", "Sleep timer expired (%u min); stopping playback", static_cast<unsigned>(sleepTimerMinutes));
  sleepTimerMinutes = 0;
  sleepTimerDeadlineMs = 0;
  stopPlayback(AB_STOP_USER, true);
  sleepRequested = true;
}

void MusicActivity::pumpLink() {
  if (!audiobridge::compiledIn()) return;
  if (!audiobridge::running()) {
    const uint32_t now = millis();
    if (now - lastLinkAttemptMs < kLinkRetryMs) return;
    lastLinkAttemptMs = now;
    if (!audiobridge::begin("CrossPoint")) return;
    if (audiobridge::savedPeerAddr()[0] != '\0' && !autoConnectTried) {
      autoConnectTried = true;
      audiobridge::connect(audiobridge::savedPeerAddr(), audiobridge::savedPeerType());
    }
  }
  audiobridge::poll();

  const auto st = audiobridge::status();
  uiBridgeRunning.store(audiobridge::running());
  uiA2dp.store(static_cast<uint8_t>(st.a2dp));
  uiBridgeState.store(static_cast<uint8_t>(st.state));
  if (st.ready && !wasReady) {
    uiError.store(AB_ERROR_NONE);
    requestUpdate();
  }
  wasReady = st.ready;

  if (overlay == Overlay::BridgeScan) {
    if (scanPending && !audiobridge::scanning() && !audiobridge::connected()) {
      if (audiobridge::startScan(kScanDurationMs)) scanPending = false;
    }
    const bool scanningNow = audiobridge::scanning();
    if (scanningNow != scanActive) {
      scanActive = scanningNow;
      requestUpdate();
    }
    const uint32_t now = millis();
    if (now - lastScanPollMs >= kScanPollMs) {
      lastScanPollMs = now;
      const uint8_t count = audiobridge::foundCount();
      bool changed = count != found.size();
      if (!changed) {
        for (uint8_t i = 0; i < count; ++i) {
          const auto device = audiobridge::found(i);
          if (std::strcmp(device.addr, found[i].addr) != 0 || std::strcmp(device.name, found[i].name) != 0 ||
              device.rssi != found[i].rssi) {
            changed = true;
            break;
          }
        }
      }
      if (changed) {
        std::vector<audiobridge::FoundDevice> next;
        next.reserve(count);
        for (uint8_t i = 0; i < count; ++i) next.push_back(audiobridge::found(i));
        {
          RenderLock lock(*this);
          found = std::move(next);
          if (!found.empty()) {
            const int selected = scanNav.selected.load();
            if (selected >= static_cast<int>(found.size()))
              scanNav.requestSelection(static_cast<int>(found.size()) - 1);
          }
        }
        requestUpdate();
      }
    }
  }
}

void MusicActivity::pumpAudio() {
  audiobridge::StreamDone done{};
  while (audiobridge::takeStreamDone(done)) {
    if (done.streamId != audiobridge::currentStreamId()) continue;
    if (transport != Transport::Draining) continue;
    if (done.reason == AB_DONE_EOS) {
      positionMs.store(done.finalPositionMs);
      finishTrackAndAdvance();
      return;
    }
    if (done.reason == AB_DONE_ERROR) {
      uiError.store(AB_ERROR_A2DP);
      clearNotice();
      stopPlayback(AB_STOP_ERROR, true);
      requestUpdate();
      return;
    }
  }

  if (transport == Transport::Stopped || transport == Transport::Paused) return;
  const uint32_t now = millis();

  if (transport == Transport::Draining) {
    const auto st = audiobridge::status();
    if (st.a2dp == audiobridge::A2dpState::Error) {
      uiError.store(AB_ERROR_A2DP);
      clearNotice();
      stopPlayback(AB_STOP_ERROR, true);
      requestUpdate();
      return;
    }
    if (now - drainStartMs >= kDrainTimeoutMs) {
      uiError.store(AB_ERROR_LINK);
      clearNotice();
      stopPlayback(AB_STOP_ERROR, true);
      requestUpdate();
    }
    return;
  }

  if (!audiobridge::ready()) {
    uiError.store(AB_ERROR_LINK);
    clearNotice();
    stopPlayback(AB_STOP_ERROR, true);
    return;
  }

  uint32_t reported = audiobridge::playbackPositionMs();
  if (currentMetadata.hasDuration && reported > currentMetadata.durationMs) reported = currentMetadata.durationMs;
  positionMs.store(reported);

  if (bufferPos >= bufferLen) {
    if (eof) {
      beginDrain();
      return;
    }
    const int read = file.read(buffer.data(), buffer.size());
    if (read <= 0) {
      eof = true;
      beginDrain();
      return;
    }
    bufferLen = static_cast<size_t>(read);
    bufferPos = 0;
  }

  const size_t sent = audiobridge::sendAudio(buffer.data() + bufferPos, bufferLen - bufferPos);
  if (sent > 0) {
    bufferPos += sent;
    return;
  }
  delay(1);
}

void MusicActivity::pumpUiTick() {
  const bool active = transport == Transport::Active && mode == UiMode::Player && overlay == Overlay::None;
  const uint32_t now = millis();
  if (!active) {
    lastUiTickMs = now;
    return;
  }
  if (now - lastUiTickMs >= kUiTickMs) {
    lastUiTickMs = now;
    marqueeTick.fetch_add(1);
    requestUpdate();
  }
}

void MusicActivity::refreshCurrentUi() {
  std::string title;
  std::string artist;
  uint32_t duration = 0;
  bool hasDuration = false;
  {
    RenderLock lock(*this);
    const auto* current = queue.current();
    if (current != nullptr) {
      title = !currentMetadata.title.empty() ? currentMetadata.title : audio::trackTitle(current->path);
      artist = currentMetadata.artist;
      duration = currentMetadata.durationMs;
      hasDuration = currentMetadata.hasDuration;
    } else {
      title = tr(STR_MUSIC_NO_TRACK);
    }
    titleText = std::move(title);
    artistText = std::move(artist);
    uiDurationMs = duration;
    uiHasDuration = hasDuration;
  }
}

void MusicActivity::setNotice(const char* text, const uint32_t durationMs) {
  {
    RenderLock lock(*this);
    noticeText = text != nullptr ? text : "";
  }
  noticeUntilMs = durationMs != 0 ? millis() + durationMs : 0;
}

void MusicActivity::clearNotice() {
  {
    RenderLock lock(*this);
    noticeText.clear();
  }
  noticeUntilMs = 0;
}

void MusicActivity::handleInput() {
  if (overlay != Overlay::None) {
    handleOverlayInput();
    return;
  }
  switch (mode) {
    case UiMode::Player:
      handlePlayerInput();
      break;
    case UiMode::Explorer:
      handleExplorerInput();
      break;
    case UiMode::QueueEdit:
      handleQueueEditInput();
      break;
  }
}

bool MusicActivity::routeTouchInput() {
  const auto route = routeTouch(mappedInput, true);
  if (!route.routed) return false;
  if (app.invalidated()) requestUpdate();
  return true;
}

void MusicActivity::moveMenuSelection(const int delta, const int count) {
  if (count <= 0) return;
  menuSelected.store((menuSelected.load() + delta + count) % count);
  requestUpdate();
}

bool MusicActivity::handleOverlayInput() {
  if (overlay == Overlay::BridgeScan) {
    const int count = static_cast<int>(found.size());
    auto moveScan = [this, count](const int delta) {
      if (count <= 0) return;
      const int next = (scanNav.selected.load() + delta + count) % count;
      scanNav.requestSelection(next);
      requestUpdate();
    };
    sideNav.onPress({MappedInputManager::Button::Up}, [moveScan] { moveScan(-1); });
    sideNav.onContinuous({MappedInputManager::Button::Up}, [moveScan] { moveScan(-1); });
    sideNav.onPress({MappedInputManager::Button::Down}, [moveScan] { moveScan(1); });
    sideNav.onContinuous({MappedInputManager::Button::Down}, [moveScan] { moveScan(1); });
    if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, kLongPressMs)) {
      closeOverlay();
      return true;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      closeOverlay();
      return true;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && count > 0) {
      connectFoundBridge(scanNav.selected.load());
      return true;
    }
    return true;
  }

  const int count = overlayItemCount();
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, kLongPressMs)) {
    closeOverlay();
    return true;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    closeOverlay();
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Up) ||
      mappedInput.wasPressed(MappedInputManager::Button::Left)) {
    moveMenuSelection(-1, count);
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Down) ||
      mappedInput.wasPressed(MappedInputManager::Button::Right)) {
    moveMenuSelection(1, count);
  }
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, kLongPressMs)) return true;
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && count > 0) {
    const int selected = std::min(menuSelected.load(), count - 1);
    menuSelected.store(selected);
    activateOverlayItem(selected);
    return true;
  }
  return true;
}

bool MusicActivity::handlePlayerInput() {
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, kLongPressMs)) {
    stopPlayback(AB_STOP_USER, true);
    finish();
    return true;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    openExplorer();
    return true;
  }
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, kLongPressMs)) {
    openPlayerMenu();
    return true;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    togglePause();
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Left)) {
    adjustVolume(-1);
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Right)) {
    adjustVolume(1);
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Up)) {
    skipTrack(-1);
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Down)) {
    skipTrack(1);
    return true;
  }
  return false;
}

bool MusicActivity::handleExplorerInput() {
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, kLongPressMs)) {
    {
      RenderLock lock(*this);
      mode = UiMode::Player;
      overlay = Overlay::None;
      menuSelected = 0;
      std::vector<audio::DirectoryEntry>().swap(explorerEntries);
      explorerSearchQuery.clear();
      releaseFontCacheIfLarge(renderer);
    }
    requestUpdate();
    return true;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (!explorerSearchQuery.empty()) {
      loadExplorerDirectory(explorerPath, "");
      return true;
    }
    if (audio::isRootPath(explorerPath)) {
      setNotice(tr(STR_MUSIC_EXPLORER_ROOT_HINT), 2000);
      requestUpdate();
    } else {
      loadExplorerDirectory(audio::parentPath(explorerPath), explorerPath);
    }
    return true;
  }
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, kLongPressMs)) {
    openExplorerItemMenu();
    return true;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateExplorerSelection();
    return true;
  }

  // Explorer navigation: side Up/Down and front Left/Right both move the
  // selection (previous/next), matching the list navigation convention.
  auto moveSelection = [this](const int delta) {
    const int count = static_cast<int>(explorerEntries.size());
    if (count <= 0) return;
    const int next = (explorerNav.selected.load() + delta + count) % count;
    explorerNav.requestSelection(next);
    requestUpdate();
  };
  sideNav.onPress(ButtonNavigator::getPreviousButtons(), [moveSelection] { moveSelection(-1); });
  sideNav.onContinuous(ButtonNavigator::getPreviousButtons(), [moveSelection] { moveSelection(-1); });
  sideNav.onPress(ButtonNavigator::getNextButtons(), [moveSelection] { moveSelection(1); });
  sideNav.onContinuous(ButtonNavigator::getNextButtons(), [moveSelection] { moveSelection(1); });
  return false;
}

bool MusicActivity::handleQueueEditInput() {
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, kLongPressMs) ||
      mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    exitQueueEdit();
    return true;
  }
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, kLongPressMs)) return true;
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    openQueueItemMenu();
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Left)) {
    adjustVolume(-1);
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Right)) {
    adjustVolume(1);
    return true;
  }

  auto moveSelection = [this](const int delta) {
    const int count = static_cast<int>(queue.size());
    if (count <= 0) return;
    const int next = (queueNav.selected.load() + delta + count) % count;
    queueNav.requestSelection(next);
    requestUpdate();
  };
  sideNav.onPress({MappedInputManager::Button::Up}, [moveSelection] { moveSelection(-1); });
  sideNav.onContinuous({MappedInputManager::Button::Up}, [moveSelection] { moveSelection(-1); });
  sideNav.onPress({MappedInputManager::Button::Down}, [moveSelection] { moveSelection(1); });
  sideNav.onContinuous({MappedInputManager::Button::Down}, [moveSelection] { moveSelection(1); });
  return false;
}

void MusicActivity::adjustVolume(const int delta) {
  int next = static_cast<int>(volume.load()) + delta * kVolumeStep;
  next = std::max(0, std::min(100, next));
  volume.store(static_cast<uint8_t>(next));
  audiobridge::requestVolume(static_cast<uint8_t>(next));
  requestUpdate();
}

void MusicActivity::pollRemoteVolume() {
  uint8_t remoteVolume = 0;
  if (!audiobridge::takeVolumeEvent(remoteVolume) || remoteVolume == volume.load()) return;
  volume.store(remoteVolume);
  requestUpdate();
}

void MusicActivity::pollMediaControl() {
  uint8_t action = 0;
  while (audiobridge::takeMediaControlEvent(action)) {
    switch (action) {
      case AB_MEDIA_ACTION_PLAY:
        if (transport == Transport::Paused) {
          togglePause();
        } else if (transport == Transport::Stopped) {
          playCurrentOrFirst();
        }
        break;
      case AB_MEDIA_ACTION_PAUSE:
        if (transport == Transport::Active) togglePause();
        break;
      case AB_MEDIA_ACTION_STOP:
        if (transport != Transport::Stopped) stopPlayback(AB_STOP_USER, true);
        break;
      case AB_MEDIA_ACTION_NEXT:
        if (transport != Transport::Draining) skipTrack(1);
        break;
      case AB_MEDIA_ACTION_PREV:
        if (transport != Transport::Draining) skipTrack(-1);
        break;
      default:
        break;
    }
  }
}

void MusicActivity::startTrack(const int index) {
  audio::QueueItem item;
  {
    RenderLock lock(*this);
    if (index < 0 || index >= static_cast<int>(queue.size())) return;
    item = queue.items()[static_cast<size_t>(index)];
  }
  if (!audiobridge::ready()) {
    setNotice(tr(STR_MUSIC_NO_BRIDGE), 3000);
    requestUpdate();
    return;
  }

  const audio::Mp3Metadata metadata = audio::readMp3Metadata(item.path);
  HalFile next;
  if (!Storage.openFileForRead("AUD", item.path, next) || next.isDirectory()) {
    setNotice(tr(STR_MUSIC_OPEN_FAILED), 3000);
    requestUpdate();
    return;
  }
  // Skip leading ID3v2 tags (embedded cover art can be hundreds of KB) so the
  // Pico reaches decoded audio immediately instead of waiting for tag bytes.
  if (metadata.audioOffset > 0 && !next.seek64(metadata.audioOffset)) {
    next.seek64(0);
  }
  if (transport == Transport::Active || transport == Transport::Paused) {
    audiobridge::stopStream(AB_STOP_USER);
  }
  if (file.isOpen()) file.close();
  if (!audiobridge::startStream(AB_CODEC_MP3)) {
    next.close();
    stopPlayback(AB_STOP_ERROR, true);
    setNotice(tr(STR_MUSIC_OPEN_FAILED), 3000);
    requestUpdate();
    return;
  }

  file = std::move(next);
  bufferPos = 0;
  bufferLen = 0;
  eof = false;
  currentMetadata = metadata;
  uiError.store(AB_ERROR_NONE);
  transport = Transport::Active;
  uiTransport.store(static_cast<uint8_t>(transport));
  lastUiTickMs = millis();
  positionMs.store(0);
  marqueeTick.store(0);
  {
    RenderLock lock(*this);
    queue.setCurrent(index);
    queueNav.requestSelection(index);
    mode = UiMode::Player;
    overlay = Overlay::None;
    menuSelected = 0;
    // Explorer rows are not shown in Player and are reloaded by openExplorer();
    // free their path strings before rendering starts.
    std::vector<audio::DirectoryEntry>().swap(explorerEntries);
    explorerSearchQuery.clear();
    releaseFontCacheIfLarge(renderer);
  }
  refreshCurrentUi();
  clearNotice();
  requestUpdate();
}

void MusicActivity::togglePause() {
  switch (transport) {
    case Transport::Active:
      if (audiobridge::setPaused(true)) {
        transport = Transport::Paused;
        uiTransport.store(static_cast<uint8_t>(transport));
        requestUpdate();
      }
      break;
    case Transport::Paused:
      if (audiobridge::setPaused(false)) {
        transport = Transport::Active;
        uiTransport.store(static_cast<uint8_t>(transport));
        requestUpdate();
      }
      break;
    case Transport::Stopped:
      playCurrentOrFirst();
      break;
    case Transport::Draining:
      break;
  }
}

void MusicActivity::playCurrentOrFirst() {
  if (queue.hasCurrent()) {
    startTrack(queue.currentIndex());
  } else if (!queue.empty()) {
    {
      RenderLock lock(*this);
      queue.setCurrent(0);
      queueNav.requestSelection(0);
    }
    currentMetadata = {};
    refreshCurrentUi();
    startTrack(0);
  } else {
    setNotice(tr(STR_MUSIC_QUEUE_EMPTY), 2000);
    requestUpdate();
  }
}

void MusicActivity::stopPlayback(const uint8_t reason, const bool closeFile) {
  if (audiobridge::ready() && transport != Transport::Stopped) audiobridge::stopStream(reason);
  if (closeFile && file.isOpen()) file.close();
  bufferPos = 0;
  bufferLen = 0;
  eof = false;
  transport = Transport::Stopped;
  uiTransport.store(static_cast<uint8_t>(transport));
  positionMs.store(0);
  requestUpdate();
}

void MusicActivity::skipTrack(const int delta) {
  if (queue.empty()) return;
  const int next = delta > 0 ? queue.nextIndex(true) : queue.previousIndex(true);
  if (next < 0) return;
  startTrack(next);
}

void MusicActivity::beginDrain() {
  if (file.isOpen()) file.close();
  transport = Transport::Draining;
  uiTransport.store(static_cast<uint8_t>(transport));
  drainStartMs = millis();
  audiobridge::stopStream(AB_STOP_EOF);
  const uint32_t reported = audiobridge::playbackPositionMs();
  positionMs.store(currentMetadata.hasDuration ? std::min(reported, currentMetadata.durationMs) : reported);
  requestUpdate();
}

void MusicActivity::finishTrackAndAdvance() {
  const int current = queue.currentIndex();
  if (repeatMode == audio::RepeatMode::One && current >= 0) {
    startTrack(current);
    return;
  }
  const int next = queue.nextIndex(repeatMode == audio::RepeatMode::All);
  if (next >= 0) {
    startTrack(next);
    return;
  }
  transport = Transport::Stopped;
  uiTransport.store(static_cast<uint8_t>(transport));
  if (currentMetadata.hasDuration) positionMs.store(currentMetadata.durationMs);
  requestUpdate();
}

void MusicActivity::openExplorer() {
  {
    RenderLock lock(*this);
    mode = UiMode::Explorer;
    overlay = Overlay::None;
    menuSelected = 0;
    releaseFontCacheIfLarge(renderer);
  }
  clearNotice();
  loadExplorerDirectory(audio::kMusicDirectory, "");
}

void MusicActivity::loadExplorerDirectory(const std::string& path, const std::string& selectPath) {
  std::string target = path.empty() ? "/" : path;
  // Release the old rows before reading the next directory so old and new
  // path strings never coexist at peak heap. selectPath can alias
  // explorerPath (Back navigation), so leave explorerPath untouched until
  // the selection index has been resolved.
  {
    RenderLock lock(*this);
    std::vector<audio::DirectoryEntry>().swap(explorerEntries);
    explorerSearchQuery.clear();
  }
  auto entries = audio::listDirectory(target);
  bool fallback = false;
  if (target == audio::kMusicDirectory && entries.empty() && !Storage.exists(audio::kMusicDirectory)) {
    target = "/";
    entries = audio::listDirectory(target);
    fallback = true;
  }
  {
    RenderLock lock(*this);
    explorerEntries = std::move(entries);
    int select = 0;
    if (!selectPath.empty()) {
      for (size_t i = 0; i < explorerEntries.size(); ++i) {
        if (explorerEntries[i].path == selectPath) {
          select = static_cast<int>(i);
          break;
        }
      }
    }
    explorerPath = target;
    explorerNav.reset();
    explorerNav.requestSelection(select);
  }
  if (fallback) setNotice(tr(STR_MUSIC_NO_MUSIC_DIR), 0);
  requestUpdate();
}

void MusicActivity::runExplorerSearch(const std::string& query, const std::string& selectPath) {
  if (query.empty()) return;
  {
    RenderLock lock(*this);
    std::vector<audio::DirectoryEntry>().swap(explorerEntries);
    if (mode != UiMode::Explorer) explorerPath = audio::kMusicDirectory;
  }
  auto entries = audio::searchMp3Files(audio::kMusicDirectory, query, audio::kMaxTracks);
  {
    RenderLock lock(*this);
    explorerEntries = std::move(entries);
    explorerSearchQuery = query;
    int select = 0;
    if (!selectPath.empty()) {
      for (size_t i = 0; i < explorerEntries.size(); ++i) {
        if (explorerEntries[i].path == selectPath) {
          select = static_cast<int>(i);
          break;
        }
      }
    }
    explorerNav.reset();
    explorerNav.requestSelection(select);
    mode = UiMode::Explorer;
    overlay = Overlay::None;
    menuSelected = 0;
    releaseFontCacheIfLarge(renderer);
  }
  requestUpdate();
}

void MusicActivity::openSearch() {
  if (transport == Transport::Draining) return;
  {
    RenderLock lock(*this);
    overlay = Overlay::None;
    menuSelected = 0;
  }

  bool resume = false;
  if (transport == Transport::Active) {
    if (!audiobridge::setPaused(true)) {
      setNotice(tr(STR_MUSIC_ERR_LINK), 3000);
      requestUpdate();
      return;
    }
    transport = Transport::Paused;
    uiTransport.store(static_cast<uint8_t>(transport));
    resume = true;
  }
  resumeAfterSearch = resume;

  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_MUSIC_MENU_SEARCH),
                                                           explorerSearchQuery, 48, InputType::Text);
  if (!keyboard) {
    LOG_ERR("AUD", "OOM: music search keyboard");
    if (resumeAfterSearch) {
      resumeAfterSearch = false;
      if (audiobridge::ready() && audiobridge::setPaused(false)) {
        transport = Transport::Active;
        uiTransport.store(static_cast<uint8_t>(transport));
      }
    }
    setNotice(tr(STR_LIBRARY_SEARCH_UNAVAILABLE), 3000);
    requestUpdate();
    return;
  }

  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    if (!result.isCancelled) {
      std::string query = std::get<KeyboardResult>(result.data).text;
      size_t begin = 0;
      size_t end = query.size();
      while (begin < end && std::isspace(static_cast<unsigned char>(query[begin]))) ++begin;
      while (end > begin && std::isspace(static_cast<unsigned char>(query[end - 1]))) --end;
      query = query.substr(begin, end - begin);
      if (query.empty()) {
        loadExplorerDirectory(audio::kMusicDirectory, "");
      } else {
        runExplorerSearch(query, "");
      }
    }
    if (resumeAfterSearch) {
      resumeAfterSearch = false;
      if (transport == Transport::Paused && audiobridge::ready() && audiobridge::setPaused(false)) {
        transport = Transport::Active;
        uiTransport.store(static_cast<uint8_t>(transport));
      }
      requestUpdate();
    }
  });
}

void MusicActivity::activateExplorerSelection() {
  audio::DirectoryEntry entry;
  {
    RenderLock lock(*this);
    const int index = explorerNav.selected.load();
    if (index < 0 || index >= static_cast<int>(explorerEntries.size())) return;
    entry = explorerEntries[static_cast<size_t>(index)];
  }
  if (entry.isDirectory) {
    loadExplorerDirectory(entry.path, "");
    return;
  }
  playFromExplorer(entry);
}

void MusicActivity::playFromExplorer(const audio::DirectoryEntry& entry) {
  if (!audiobridge::ready()) {
    setNotice(tr(STR_MUSIC_NO_BRIDGE), 3000);
    requestUpdate();
    return;
  }
  int start = -1;
  {
    RenderLock lock(*this);
    // Pre-scan without allocating or mutating, so a stale entry cannot
    // destroy the current queue/explorer state.
    size_t fileCount = 0;
    for (const auto& item : explorerEntries) {
      if (item.isDirectory) continue;
      if (item.path == entry.path) start = static_cast<int>(fileCount);
      ++fileCount;
    }
    if (start < 0) return;
    // Build the new queue in place by moving paths out of explorerEntries.
    // Clearing the old queue first frees its path strings (capacity is
    // retained), so peak heap no longer holds the old queue, the explorer,
    // and a deep copy of every path at once. Deep-copying 200 paths here
    // exhausted the heap and aborted in std::string assignment. Returning
    // to the explorer reloads the directory (openExplorer), so the
    // moved-from explorer paths are never read again.
    const bool shuffle = queue.shuffleEnabled();
    queue.clear();
    if (shuffle) queue.setShuffle(false, 0);
    queue.reserve(fileCount);
    for (auto& item : explorerEntries) {
      if (item.isDirectory) continue;
      queue.add(audio::QueueItem{std::move(item.path)});
    }
    std::vector<audio::DirectoryEntry>().swap(explorerEntries);
    explorerSearchQuery.clear();
    queue.setCurrent(start);
    if (shuffle) queue.setShuffle(true, millis());
    queueNav.requestSelection(start);
    mode = UiMode::Player;
    overlay = Overlay::None;
    menuSelected = 0;
  }
  startTrack(start);
}

void MusicActivity::playFolder(const std::string& folderPath) {
  if (!audio::hasMp3File(folderPath)) {
    setNotice(tr(STR_MUSIC_EXPLORER_EMPTY), 2000);
    requestUpdate();
    return;
  }
  if (!audiobridge::ready()) {
    setNotice(tr(STR_MUSIC_NO_BRIDGE), 3000);
    requestUpdate();
    return;
  }
  bool shuffle = false;
  {
    RenderLock lock(*this);
    // Release the old explorer and queue before reading the new folder so
    // only one 500-path listing exists on the heap while it is built.
    std::vector<audio::DirectoryEntry>().swap(explorerEntries);
    explorerSearchQuery.clear();
    shuffle = queue.shuffleEnabled();
    queue.clear();
    if (shuffle) queue.setShuffle(false, 0);
  }
  {
    auto entries = audio::listDirectory(folderPath);
    size_t fileCount = 0;
    for (const auto& entry : entries) {
      if (!entry.isDirectory) ++fileCount;
    }
    if (fileCount == 0) {
      setNotice(tr(STR_MUSIC_EXPLORER_EMPTY), 2000);
      requestUpdate();
      return;
    }
    {
      RenderLock lock(*this);
      queue.reserve(fileCount);
      for (auto& entry : entries) {
        if (entry.isDirectory) continue;
        queue.add(audio::QueueItem{std::move(entry.path)});
      }
      queue.setCurrent(0);
      if (shuffle) queue.setShuffle(true, millis());
      queueNav.requestSelection(0);
      mode = UiMode::Player;
      overlay = Overlay::None;
      menuSelected = 0;
    }
  }
  startTrack(0);
}

int MusicActivity::addToQueue(std::vector<audio::DirectoryEntry> entries) {
  int added = 0;
  bool full = false;
  bool selectedFirst = false;
  {
    RenderLock lock(*this);
    const size_t target = std::min(kMaxQueueItems, queue.size() + entries.size());
    queue.reserve(target);
    for (auto& entry : entries) {
      if (entry.isDirectory) continue;
      if (queue.size() >= kMaxQueueItems) {
        full = true;
        break;
      }
      queue.add(audio::QueueItem{std::move(entry.path)});
      ++added;
    }
    if (added > 0 && !queue.hasCurrent()) {
      queue.setCurrent(0);
      queueNav.requestSelection(0);
      selectedFirst = true;
    }
  }
  if (selectedFirst) currentMetadata = {};
  if (added > 0) refreshCurrentUi();
  if (full) {
    setNotice(tr(STR_MUSIC_QUEUE_FULL), 2500);
  } else if (added > 0) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), tr(STR_MUSIC_ADDED_QUEUE), static_cast<unsigned>(added));
    setNotice(buf, 2500);
  } else {
    setNotice(tr(STR_MUSIC_EXPLORER_EMPTY), 2500);
  }
  requestUpdate();
  return added;
}

void MusicActivity::addFolderToQueue(const std::string& folderPath) {
  if (!audio::hasMp3File(folderPath)) {
    setNotice(tr(STR_MUSIC_EXPLORER_EMPTY), 2500);
    requestUpdate();
    return;
  }
  size_t remaining = 0;
  {
    RenderLock lock(*this);
    remaining = queue.size() < kMaxQueueItems ? kMaxQueueItems - queue.size() : 0;
  }
  if (remaining == 0) {
    setNotice(tr(STR_MUSIC_QUEUE_FULL), 2500);
    requestUpdate();
    return;
  }
  std::string explorerDir;
  std::string selectedPath;
  {
    RenderLock lock(*this);
    explorerDir = explorerPath;
    const int selected = explorerNav.selected.load();
    if (selected >= 0 && selected < static_cast<int>(explorerEntries.size())) {
      selectedPath = explorerEntries[static_cast<size_t>(selected)].path;
    }
    // Release explorer rows before listing only the MP3 paths that still fit
    // in the queue (remaining + 1 to detect truncation), so the old queue and
    // the temporary listing never exceed the 500-path budget together.
    std::vector<audio::DirectoryEntry>().swap(explorerEntries);
  }
  auto files = audio::listMp3Files(folderPath, remaining + 1);
  if (files.empty()) {
    loadExplorerDirectory(explorerDir, selectedPath);
    setNotice(tr(STR_MUSIC_EXPLORER_EMPTY), 2500);
    requestUpdate();
    return;
  }
  const bool full = files.size() > remaining;
  int added = 0;
  bool selectedFirst = false;
  {
    RenderLock lock(*this);
    queue.reserve(std::min(kMaxQueueItems, queue.size() + files.size()));
    const size_t take = std::min(remaining, files.size());
    for (size_t i = 0; i < take; ++i) {
      queue.add(audio::QueueItem{std::move(files[i])});
      ++added;
    }
    if (added > 0 && !queue.hasCurrent()) {
      queue.setCurrent(0);
      queueNav.requestSelection(0);
      selectedFirst = true;
    }
  }
  if (selectedFirst) currentMetadata = {};
  if (added > 0) refreshCurrentUi();
  if (full) {
    setNotice(tr(STR_MUSIC_QUEUE_FULL), 2500);
  } else if (added > 0) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), tr(STR_MUSIC_ADDED_QUEUE), static_cast<unsigned>(added));
    setNotice(buf, 2500);
  } else {
    setNotice(tr(STR_MUSIC_EXPLORER_EMPTY), 2500);
  }
  loadExplorerDirectory(explorerDir, selectedPath);
}

void MusicActivity::openExplorerItemMenu() {
  const int index = explorerNav.selected.load();
  if (index < 0 || index >= static_cast<int>(explorerEntries.size())) return;
  {
    RenderLock lock(*this);
    overlay = Overlay::ExplorerItemMenu;
    menuSelected = 0;
  }
  requestUpdate();
}

void MusicActivity::openDeleteConfirm(const audio::DirectoryEntry& entry) {
  if (entry.isDirectory) return;
  {
    RenderLock lock(*this);
    deletePath = entry.path;
    deleteName = audio::trackTitle(audio::baseName(entry.path));
    overlay = Overlay::DeleteConfirm;
    menuSelected = 1;  // Default to Cancel.
  }
  requestUpdate();
}

void MusicActivity::deletePendingFile() {
  std::string path;
  std::string nextSelection;
  int oldSelection = 0;
  {
    RenderLock lock(*this);
    path = deletePath;
    oldSelection = explorerNav.selected.load();
    if (oldSelection >= 0 && oldSelection < static_cast<int>(explorerEntries.size())) {
      const int count = static_cast<int>(explorerEntries.size());
      for (int step = 1; step < count; ++step) {
        const int candidate = (oldSelection + step) % count;
        if (explorerEntries[static_cast<size_t>(candidate)].path != path) {
          nextSelection = explorerEntries[static_cast<size_t>(candidate)].path;
          break;
        }
      }
    }
  }
  if (path.empty()) return;

  const bool deletingCurrent = queue.hasCurrent() && queue.current()->path == path;
  if (deletingCurrent) stopPlayback(AB_STOP_USER, true);

  if (!Storage.remove(path.c_str())) {
    setNotice(tr(STR_MUSIC_DELETE_FAILED), 3000);
    requestUpdate();
    return;
  }

  bool currentCleared = false;
  {
    RenderLock lock(*this);
    queue.removeAllByPath(path);
    currentCleared = deletingCurrent;
    if (mode != UiMode::QueueEdit && queue.hasCurrent()) queueNav.requestSelection(queue.currentIndex());
  }
  if (currentCleared) {
    currentMetadata = {};
    refreshCurrentUi();
  }
  setNotice(tr(STR_MUSIC_DELETED), 2000);
  if (!explorerSearchQuery.empty()) {
    runExplorerSearch(explorerSearchQuery, nextSelection);
  } else {
    loadExplorerDirectory(explorerPath, nextSelection);
  }
}

void MusicActivity::enterQueueEdit() {
  if (queue.empty()) {
    setNotice(tr(STR_MUSIC_QUEUE_EMPTY), 2000);
    requestUpdate();
    return;
  }
  {
    RenderLock lock(*this);
    mode = UiMode::QueueEdit;
    overlay = Overlay::None;
    menuSelected = 0;
    queueNav.requestSelection(queue.hasCurrent() ? queue.currentIndex() : 0);
  }
  requestUpdate();
}

void MusicActivity::exitQueueEdit() {
  {
    RenderLock lock(*this);
    mode = UiMode::Player;
    overlay = Overlay::None;
    menuSelected = 0;
    if (queue.hasCurrent()) queueNav.requestSelection(queue.currentIndex());
  }
  requestUpdate();
}

void MusicActivity::openQueueItemMenu() {
  if (queue.empty()) return;
  {
    RenderLock lock(*this);
    overlay = Overlay::QueueItemMenu;
    menuSelected = 0;
  }
  requestUpdate();
}

void MusicActivity::activateQueueItem(const int index) {
  const int selected = queueNav.selected.load();
  if (selected < 0 || selected >= static_cast<int>(queue.size())) return;
  switch (index) {
    case 0: {
      {
        RenderLock lock(*this);
        overlay = Overlay::None;
        mode = UiMode::Player;
      }
      startTrack(selected);
      break;
    }
    case 1:
    case 2: {
      const int delta = index == 1 ? -1 : 1;
      {
        RenderLock lock(*this);
        if (queue.move(selected, delta)) queueNav.requestSelection(selected + delta);
        overlay = Overlay::None;
      }
      requestUpdate();
      break;
    }
    case 3: {
      if (selected == queue.currentIndex() && transport != Transport::Stopped) {
        {
          RenderLock lock(*this);
          overlay = Overlay::None;
        }
        setNotice(tr(STR_MUSIC_QUEUE_CURRENT_CANNOT_REMOVE), 2500);
        requestUpdate();
        break;
      }
      const bool removingCurrent = selected == queue.currentIndex();
      bool empty = false;
      {
        RenderLock lock(*this);
        if (!queue.removeAt(selected)) {
          overlay = Overlay::None;
          break;
        }
        overlay = Overlay::None;
        if (queue.empty()) {
          empty = true;
          mode = UiMode::Player;
        } else {
          const int next = std::min(selected, static_cast<int>(queue.size()) - 1);
          queueNav.requestSelection(queue.hasCurrent() ? queue.currentIndex() : next);
        }
      }
      if (empty || removingCurrent) {
        currentMetadata = {};
        refreshCurrentUi();
      }
      requestUpdate();
      break;
    }
    default:
      break;
  }
}

void MusicActivity::openPlayerMenu() {
  {
    RenderLock lock(*this);
    overlay = Overlay::PlayerMenu;
    menuSelected = 0;
  }
  requestUpdate();
}

void MusicActivity::openBluetoothMenu() {
  {
    RenderLock lock(*this);
    overlay = Overlay::Bluetooth;
    menuSelected = 0;
  }
  requestUpdate();
}

void MusicActivity::openBridgeScan() {
  stopPlayback(AB_STOP_USER, true);
  const auto st = audiobridge::status();
  if (st.scanning) audiobridge::stopScan();
  if (st.connected || st.scanning || st.state == audiobridge::State::Connecting ||
      st.state == audiobridge::State::Discovering) {
    audiobridge::disconnect();
  }
  {
    RenderLock lock(*this);
    overlay = Overlay::BridgeScan;
    found.clear();
    scanNav.reset();
    menuSelected = 0;
  }
  scanPending = true;
  scanActive = false;
  lastScanPollMs = 0;
  requestUpdate();
}

void MusicActivity::connectFoundBridge(const int index) {
  audiobridge::FoundDevice device{};
  {
    RenderLock lock(*this);
    if (index < 0 || index >= static_cast<int>(found.size())) return;
    device = found[static_cast<size_t>(index)];
  }
  audiobridge::savePeer(device.addr, device.name, device.addrType);
  {
    RenderLock lock(*this);
    overlay = Overlay::None;
    menuSelected = 0;
  }
  scanPending = false;
  scanActive = false;
  autoConnectTried = true;
  uiError.store(AB_ERROR_NONE);
  if (!audiobridge::connect(device.addr, device.addrType)) {
    setNotice(tr(STR_MUSIC_ERR_LINK), 3000);
  }
  requestUpdate();
}

void MusicActivity::closeOverlay() {
  if (overlay == Overlay::BridgeScan) {
    audiobridge::stopScan();
    scanPending = false;
    scanActive = false;
  }
  {
    RenderLock lock(*this);
    overlay = Overlay::None;
    menuSelected = 0;
  }
  requestUpdate();
}

int MusicActivity::overlayItemCount() const {
  switch (overlay) {
    case Overlay::None:
    case Overlay::BridgeScan:
      return 0;
    case Overlay::PlayerMenu:
      return 6;
    case Overlay::ExplorerItemMenu: {
      const int index = explorerNav.selected.load();
      if (index < 0 || index >= static_cast<int>(explorerEntries.size())) return 0;
      return explorerEntries[static_cast<size_t>(index)].isDirectory ? 3 : 4;
    }
    case Overlay::QueueItemMenu:
      return 4;
    case Overlay::DeleteConfirm:
      return 2;
    case Overlay::Bluetooth:
      return 3;
  }
  return 0;
}

const char* MusicActivity::overlayTitle() const {
  switch (overlay) {
    case Overlay::None:
      return "";
    case Overlay::PlayerMenu:
      return tr(STR_MUSIC_MENU);
    case Overlay::ExplorerItemMenu:
      return tr(STR_MUSIC_MENU);
    case Overlay::QueueItemMenu:
      return tr(STR_MUSIC_MENU_EDIT_QUEUE);
    case Overlay::DeleteConfirm:
      return tr(STR_MUSIC_DELETE_CONFIRM_TITLE);
    case Overlay::Bluetooth:
      return tr(STR_MUSIC_MENU_BLUETOOTH);
    case Overlay::BridgeScan:
      return tr(STR_MUSIC_SCAN);
  }
  return "";
}

const char* MusicActivity::overlayOptionLabel(const int index) {
  switch (overlay) {
    case Overlay::None:
    case Overlay::BridgeScan:
      return "";
    case Overlay::PlayerMenu:
      switch (index) {
        case 0:
          return queue.shuffleEnabled() ? tr(STR_MUSIC_MENU_SHUFFLE_ON) : tr(STR_MUSIC_MENU_SHUFFLE_OFF);
        case 1:
          return repeatLabel(repeatMode);
        case 2:
          if (sleepTimerMinutes == 0) return tr(STR_MUSIC_MENU_SLEEP_TIMER_OFF);
          std::snprintf(sleepTimerLabelBuf, sizeof(sleepTimerLabelBuf), tr(STR_MUSIC_MENU_SLEEP_TIMER_ON),
                        static_cast<unsigned>(sleepTimerMinutes));
          return sleepTimerLabelBuf;
        case 3:
          return tr(STR_MUSIC_MENU_SEARCH);
        case 4:
          return tr(STR_MUSIC_MENU_EDIT_QUEUE);
        case 5:
          return tr(STR_MUSIC_MENU_BLUETOOTH);
        default:
          return "";
      }
    case Overlay::ExplorerItemMenu: {
      const int selected = explorerNav.selected.load();
      const bool directory = selected >= 0 && selected < static_cast<int>(explorerEntries.size()) &&
                             explorerEntries[static_cast<size_t>(selected)].isDirectory;
      switch (index) {
        case 0:
          return tr(STR_MUSIC_MENU_PLAY_NOW);
        case 1:
          return tr(STR_MUSIC_MENU_ADD_QUEUE);
        case 2:
          return directory ? tr(STR_MUSIC_MENU_SEARCH) : tr(STR_MUSIC_MENU_DELETE_FILE);
        case 3:
          return directory ? "" : tr(STR_MUSIC_MENU_SEARCH);
        default:
          return "";
      }
    }
    case Overlay::QueueItemMenu:
      switch (index) {
        case 0:
          return tr(STR_MUSIC_MENU_PLAY_NOW);
        case 1:
          return tr(STR_MUSIC_MENU_MOVE_UP);
        case 2:
          return tr(STR_MUSIC_MENU_MOVE_DOWN);
        case 3:
          return tr(STR_MUSIC_MENU_REMOVE_QUEUE);
        default:
          return "";
      }
    case Overlay::DeleteConfirm:
      return index == 0 ? tr(STR_DELETE) : tr(STR_CANCEL);
    case Overlay::Bluetooth:
      switch (index) {
        case 0:
          return tr(STR_MUSIC_BT_FIND_BRIDGE);
        case 1:
          return uiA2dp.load() == AB_A2DP_PAIRING ? tr(STR_MUSIC_BT_PAIR_OFF) : tr(STR_MUSIC_BT_PAIR_ON);
        case 2:
          return tr(STR_MUSIC_MENU_CLOSE);
        default:
          return "";
      }
  }
  return "";
}

void MusicActivity::activateOverlayItem(const int index) {
  switch (overlay) {
    case Overlay::None:
    case Overlay::BridgeScan:
      return;
    case Overlay::PlayerMenu:
      if (index == 0) {
        {
          RenderLock lock(*this);
          queue.setShuffle(!queue.shuffleEnabled(), millis());
        }
        requestUpdate();
      } else if (index == 1) {
        {
          RenderLock lock(*this);
          repeatMode = audio::nextRepeatMode(repeatMode);
        }
        requestUpdate();
      } else if (index == 2) {
        {
          RenderLock lock(*this);
          sleepTimerMinutes = nextSleepTimerMinutes(sleepTimerMinutes);
          sleepTimerDeadlineMs =
              sleepTimerMinutes == 0 ? 0 : millis() + static_cast<uint32_t>(sleepTimerMinutes) * 60000u;
          sleepRequested = false;
        }
        requestUpdate();
      } else if (index == 3) {
        openSearch();
      } else if (index == 4) {
        {
          RenderLock lock(*this);
          overlay = Overlay::None;
          menuSelected = 0;
        }
        enterQueueEdit();
      } else if (index == 5) {
        openBluetoothMenu();
      }
      return;
    case Overlay::ExplorerItemMenu: {
      audio::DirectoryEntry entry;
      {
        RenderLock lock(*this);
        const int selected = explorerNav.selected.load();
        if (selected < 0 || selected >= static_cast<int>(explorerEntries.size())) return;
        entry = explorerEntries[static_cast<size_t>(selected)];
        overlay = Overlay::None;
        menuSelected = 0;
      }
      if (index == 0) {
        if (entry.isDirectory) {
          playFolder(entry.path);
        } else {
          playFromExplorer(entry);
        }
      } else if (index == 1) {
        if (entry.isDirectory) {
          addFolderToQueue(entry.path);
        } else {
          std::vector<audio::DirectoryEntry> one;
          one.push_back(std::move(entry));
          addToQueue(std::move(one));
        }
      } else if (index == 2) {
        if (entry.isDirectory) {
          openSearch();
        } else {
          openDeleteConfirm(entry);
        }
      } else if (index == 3 && !entry.isDirectory) {
        openSearch();
      }
      return;
    }
    case Overlay::QueueItemMenu:
      activateQueueItem(index);
      return;
    case Overlay::DeleteConfirm:
      if (index == 0) {
        {
          RenderLock lock(*this);
          overlay = Overlay::None;
          menuSelected = 0;
        }
        deletePendingFile();
      } else {
        closeOverlay();
      }
      return;
    case Overlay::Bluetooth:
      if (index == 0) {
        openBridgeScan();
      } else if (index == 1) {
        const bool enable = uiA2dp.load() != AB_A2DP_PAIRING;
        if (audiobridge::requestPairing(enable)) {
          setNotice(enable ? tr(STR_MUSIC_PAIRING_ON) : tr(STR_MUSIC_PAIRING_OFF), 2000);
        } else {
          setNotice(tr(STR_MUSIC_ERR_LINK), 3000);
        }
        {
          RenderLock lock(*this);
          overlay = Overlay::None;
          menuSelected = 0;
        }
        requestUpdate();
      } else {
        closeOverlay();
      }
      return;
  }
}

void MusicActivity::provideQueueRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  auto* self = static_cast<MusicActivity*>(ctx);
  if (index >= self->queue.size()) return;
  const auto& queued = self->queue.items()[index];
  const bool current = static_cast<int>(index) == self->queue.currentIndex();
  const char* path = queued.path.c_str();
  const char* slash = std::strrchr(path, '/');
  const char* base = slash != nullptr ? slash + 1 : path;
  const char* dot = std::strrchr(base, '.');
  const size_t nameLength = dot != nullptr ? static_cast<size_t>(dot - base) : std::strlen(base);
  std::snprintf(self->rowNameBuf, sizeof(self->rowNameBuf), "%s%.*s", current ? "▶ " : "  ",
                static_cast<int>(nameLength), base);
  item.label = self->rowNameBuf;
  item.actionValue = static_cast<int16_t>(index);
  item.bold = current;
  if (current && self->mode == UiMode::Player) item.state = fui::StateSelected;
}

void MusicActivity::provideExplorerRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  auto* self = static_cast<MusicActivity*>(ctx);
  if (index >= self->explorerEntries.size()) return;
  const auto& entry = self->explorerEntries[index];
  const std::string_view name = audio::baseName(entry.path);
  std::snprintf(self->rowNameBuf, sizeof(self->rowNameBuf), "%.*s%s", static_cast<int>(name.size()), name.data(),
                entry.isDirectory ? "/" : "");
  item.label = self->rowNameBuf;
  item.icon = listIconFor(entry.isDirectory ? UIIcon::Folder : UIIcon::File);
  item.actionValue = static_cast<int16_t>(index);
}

void MusicActivity::provideScanRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  auto* self = static_cast<MusicActivity*>(ctx);
  if (index >= self->found.size()) return;
  const auto& device = self->found[index];
  std::snprintf(self->rowNameBuf, sizeof(self->rowNameBuf), "%s", device.name[0] != '\0' ? device.name : device.addr);
  item.label = self->rowNameBuf;
  if (device.name[0] != '\0') {
    std::snprintf(self->rowValueBuf, sizeof(self->rowValueBuf), "%s", device.addr);
    item.value = self->rowValueBuf;
  }
  item.actionValue = static_cast<int16_t>(index);
}

void MusicActivity::buildScreen(UiScreen& screen) {
  const auto& theme = screen.theme();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  screen.setContentMarginFromScreen(
      fui::Insets{static_cast<int16_t>(safe.y + metrics.topPadding),
                  static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
                  static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height) + metrics.buttonHintsHeight),
                  static_cast<int16_t>(safe.x)});
  screen.insetContent(fui::Insets{0, static_cast<int16_t>(metrics.contentSidePadding), 0,
                                  static_cast<int16_t>(metrics.contentSidePadding)});

  const int16_t pad = theme.spaceSm;
  const int16_t gap = static_cast<int16_t>(theme.spaceXs + 2);
  const int16_t titleBaseH = screen.target().lineHeight(theme.titleText.font);
  const int16_t titleH = static_cast<int16_t>((titleBaseH * kTitleScale256 + 255) / 256);
  const int16_t smallH = screen.target().lineHeight(theme.smallText.font);
  const int16_t barH = std::max<int16_t>(12, static_cast<int16_t>(theme.progressHeight + 8));
  const int16_t volumeBarH = std::max<int16_t>(6, static_cast<int16_t>(barH - 4));
  const int16_t volumeRowH = std::max<int16_t>(smallH, volumeBarH);
  const int16_t progressH = std::max<int16_t>(smallH, barH);
  const int16_t controlH = static_cast<int16_t>(pad * 2 + titleH + smallH + progressH + smallH + volumeRowH + gap * 3);

  const fui::Rect controlRect = screen.takeBottom(controlH, gap);
  // headerBand() lowers the top edge by headerOffsetY and subtracts it from
  // the band height, so reserve that offset here to keep the strip full-height.
  const int16_t headerOffset = std::max<int16_t>(0, BoardConfig::ACTIVE.headerOffsetY);
  const int16_t statusBandHeight = static_cast<int16_t>(metrics.batteryBarHeight + headerOffset);
  const fui::Rect statusRect = screen.takeTop(statusBandHeight, 0);
  {
    fui::HeaderProps statusHeader;
    statusHeader.title = nullptr;
    BaseTheme::applyHeaderStatus(renderer, statusHeader);
    statusHeader.styles = theme.popup;
    statusHeader.styles.normal.background = fui::Paint::solid(fui::Color::White);
    statusHeader.styles.normal.border = fui::Paint::none();
    statusHeader.styles.normal.borderWidth = 0;
    statusHeader.styles.normal.radius = 0;
    statusHeader.borderEdges = 0;
    statusHeader.sidePadding = static_cast<int16_t>(metrics.headerSidePadding);
    const fui::Rect band = BaseTheme::headerBand(renderer, statusRect, statusHeader);
    fui::header(screen.frame(), band, statusHeader);
  }
  const fui::Rect headerRect = screen.takeTop(static_cast<int16_t>(smallH + pad), gap);

  const bool searching = mode == UiMode::Explorer && !explorerSearchQuery.empty();
  if (overlay == Overlay::BridgeScan) {
    std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s", tr(STR_MUSIC_SCAN));
  } else if (searching) {
    std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s: %s", tr(STR_SEARCH), explorerSearchQuery.c_str());
  } else if (mode == UiMode::Explorer) {
    std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s", tr(STR_MUSIC_EXPLORER));
  } else {
    std::snprintf(rowNameBuf, sizeof(rowNameBuf), tr(STR_MUSIC_QUEUE_COUNT), static_cast<unsigned>(queue.size()));
  }

  fui::TextStyle headerStyle = theme.bodyText;
  headerStyle.bold = true;
  headerStyle.maxLines = 1;
  const int16_t headerSplit = static_cast<int16_t>(headerRect.width * 55 / 100);
  screen.target().text(fui::Rect{headerRect.x, headerRect.y, headerSplit, headerRect.height}, rowNameBuf, headerStyle);
  if (overlay == Overlay::BridgeScan) {
    rowNameBuf[0] = '\0';
  } else if (searching) {
    std::snprintf(rowNameBuf, sizeof(rowNameBuf), tr(STR_MUSIC_SEARCH_COUNT),
                  static_cast<unsigned>(explorerEntries.size()));
  } else if (mode == UiMode::Explorer) {
    std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s", explorerPath.c_str());
  } else {
    const auto a2dp = static_cast<audiobridge::A2dpState>(uiA2dp.load());
    std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s", headphonesLabel(a2dp));
  }
  fui::TextStyle rightStyle = theme.smallText;
  rightStyle.align = fui::TextAlign::Right;
  rightStyle.maxLines = 1;
  screen.target().text(fui::Rect{static_cast<int16_t>(headerRect.x + headerSplit), headerRect.y,
                                 static_cast<int16_t>(headerRect.width - headerSplit), headerRect.height},
                       rowNameBuf, rightStyle);

  if (overlay == Overlay::BridgeScan) {
    const int count = static_cast<int>(found.size());
    if (count == 0) {
      fui::TextStyle emptyStyle = theme.smallText;
      emptyStyle.align = fui::TextAlign::Center;
      screen.target().text(screen.body(), audiobridge::scanning() ? tr(STR_MUSIC_SCAN_HINT) : tr(STR_MUSIC_SCAN_EMPTY),
                           emptyStyle);
    } else {
      fui::ListProps props;
      props.rowProvider = &MusicActivity::provideScanRow;
      props.rowProviderCtx = this;
      props.count = static_cast<uint16_t>(count);
      props.action = ACTION_SCAN_ROW;
      props.inputMask = fui::InputTouch;
      props.partialTrailingRow = true;
      screen.syncListViewport(scanNav, props, count);
      screen.list(props);
    }
  } else if (mode == UiMode::Explorer) {
    const int count = static_cast<int>(explorerEntries.size());
    if (count == 0) {
      fui::TextStyle emptyStyle = theme.smallText;
      emptyStyle.align = fui::TextAlign::Center;
      screen.target().text(screen.body(), searching ? tr(STR_MUSIC_SEARCH_EMPTY) : tr(STR_MUSIC_EXPLORER_EMPTY),
                           emptyStyle);
    } else {
      fui::ListProps props;
      props.rowProvider = &MusicActivity::provideExplorerRow;
      props.rowProviderCtx = this;
      props.count = static_cast<uint16_t>(count);
      props.action = ACTION_EXPLORER_ROW;
      props.inputMask = fui::InputTouch | fui::InputLongPress;
      props.partialTrailingRow = true;
      screen.syncListViewport(explorerNav, props, count);
      screen.list(props);
    }
  } else {
    const int count = static_cast<int>(queue.size());
    if (count == 0) {
      fui::TextStyle emptyStyle = theme.smallText;
      emptyStyle.align = fui::TextAlign::Center;
      screen.target().text(screen.body(), tr(STR_MUSIC_QUEUE_EMPTY), emptyStyle);
    } else {
      fui::ListProps props;
      props.rowProvider = &MusicActivity::provideQueueRow;
      props.rowProviderCtx = this;
      props.count = static_cast<uint16_t>(count);
      props.action = ACTION_QUEUE_ROW;
      props.inputMask = fui::InputTouch;
      props.partialTrailingRow = true;
      screen.syncListViewport(queueNav, props, count);
      if (mode == UiMode::Player) props.selectedIndex = -1;
      screen.list(props);
    }
  }

  // Bottom control panel.
  {
    const fui::Rect panel = controlRect;
    screen.target().fill(fui::Rect{panel.x, panel.y, panel.width, 1}, fui::Paint::solid(fui::Color::Black));
    int16_t y = static_cast<int16_t>(panel.y + pad);
    const fui::Rect titleRect{panel.x, y, panel.width, titleH};
    drawScaledTitle(renderer, uiScaleSpec().titleFontId, titleRect, titleText.c_str(), marqueeTick.load(),
                    kTitleScale256);
    y = static_cast<int16_t>(y + titleH);
    const fui::Rect artistRect{panel.x, y, panel.width, smallH};
    if (!artistText.empty()) {
      fui::TextStyle artistStyle = theme.smallText;
      artistStyle.maxLines = 1;
      screen.target().text(artistRect, artistText.c_str(), artistStyle);
    }
    y = static_cast<int16_t>(y + smallH + gap);

    char elapsed[16];
    char total[16];
    formatTime(positionMs.load(), elapsed, sizeof(elapsed));
    if (uiHasDuration) {
      formatTime(uiDurationMs, total, sizeof(total));
    } else {
      std::snprintf(total, sizeof(total), "--:--");
    }
    const int16_t timeWidth = screen.target().measureText(theme.smallText.font, "0:00:00", theme.smallText).width;
    const int16_t barWidth = static_cast<int16_t>(panel.width - (timeWidth + gap) * 2);
    const fui::Rect leftTime{panel.x, y, timeWidth, progressH};
    const fui::Rect rightTime{static_cast<int16_t>(panel.right() - timeWidth), y, timeWidth, progressH};
    fui::TextStyle timeStyle = theme.smallText;
    timeStyle.align = fui::TextAlign::Right;
    timeStyle.maxLines = 1;
    screen.target().text(leftTime, elapsed, timeStyle);
    timeStyle.align = fui::TextAlign::Left;
    screen.target().text(rightTime, total, timeStyle);
    if (barWidth > 2) {
      const fui::Rect bar{static_cast<int16_t>(leftTime.right() + gap),
                          static_cast<int16_t>(y + (progressH - barH) / 2), barWidth, barH};
      drawProgressBar(screen.target(), bar, positionMs.load(), uiHasDuration ? uiDurationMs : 0);
    }
    y = static_cast<int16_t>(y + progressH + gap);

    if (!noticeText.empty()) {
      std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s", noticeText.c_str());
    } else if (uiError.load() != AB_ERROR_NONE) {
      formatError(uiError.load(), rowNameBuf, sizeof(rowNameBuf));
    } else {
      switch (static_cast<Transport>(uiTransport.load())) {
        case Transport::Active:
          std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s",
                        (uiA2dp.load() == AB_A2DP_STREAMING || positionMs.load() > 0) ? tr(STR_MUSIC_PLAYING)
                                                                                      : tr(STR_MUSIC_BUFFERING));
          break;
        case Transport::Paused:
          std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s", tr(STR_MUSIC_PAUSED));
          break;
        case Transport::Draining:
          std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s", tr(STR_MUSIC_PLAYING));
          break;
        case Transport::Stopped:
          std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s", tr(STR_MUSIC_STOPPED));
          break;
      }
    }
    fui::TextStyle statusStyle = theme.smallText;
    statusStyle.align = fui::TextAlign::Center;
    statusStyle.maxLines = 1;
    screen.target().text(fui::Rect{panel.x, y, panel.width, smallH}, rowNameBuf, statusStyle);
    y = static_cast<int16_t>(y + smallH + gap);

    char volumePercent[8];
    std::snprintf(volumePercent, sizeof(volumePercent), "%u%%", static_cast<unsigned>(volume.load()));
    const char* volumeLabel = tr(STR_MUSIC_VOLUME_LABEL);
    const int16_t labelWidth = screen.target().measureText(theme.smallText.font, volumeLabel, theme.smallText).width;
    const int16_t percentWidth = screen.target().measureText(theme.smallText.font, "100%", theme.smallText).width;
    const int16_t availableBarWidth = static_cast<int16_t>(panel.width - labelWidth - percentWidth - gap * 2);
    const bool showVolumeText = availableBarWidth >= 80;
    const int16_t volumeBarWidth = showVolumeText ? std::min<int16_t>(360, availableBarWidth) : panel.width;
    const int16_t volumeGroupWidth =
        showVolumeText ? static_cast<int16_t>(labelWidth + gap + volumeBarWidth + gap + percentWidth) : panel.width;
    const int16_t volumeGroupX = static_cast<int16_t>(panel.x + (panel.width - volumeGroupWidth) / 2);
    fui::TextStyle volumeLabelStyle = theme.smallText;
    volumeLabelStyle.align = fui::TextAlign::Left;
    volumeLabelStyle.maxLines = 1;
    if (showVolumeText) {
      screen.target().text(fui::Rect{volumeGroupX, y, labelWidth, volumeRowH}, volumeLabel, volumeLabelStyle);
    }
    const int16_t volumeBarX = showVolumeText ? static_cast<int16_t>(volumeGroupX + labelWidth + gap) : panel.x;
    const fui::Rect volumeBar{volumeBarX, static_cast<int16_t>(y + (volumeRowH - volumeBarH) / 2), volumeBarWidth,
                              volumeBarH};
    drawProgressBar(screen.target(), volumeBar, volume.load(), 100);
    if (showVolumeText) {
      screen.target().text(fui::Rect{static_cast<int16_t>(volumeBar.right() + gap), y, percentWidth, volumeRowH},
                           volumePercent, volumeLabelStyle);
    }
  }

  // Modal menus and dialogs are drawn last over the upper area and controls.
  if (overlay != Overlay::None && overlay != Overlay::BridgeScan) {
    const int count = overlayItemCount();
    if (count <= 0) return;
    fui::DialogOption options[8];
    for (int i = 0; i < count; ++i) {
      options[i].label = overlayOptionLabel(i);
      options[i].action = ACTION_MENU_ITEM;
      options[i].value = static_cast<int16_t>(i);
      options[i].state = i == menuSelected ? fui::StateSelected : fui::StateNormal;
    }
    const fui::Rect safeRect = screen.frame().safeRect();
    const int16_t panelWidth = std::min<int16_t>(static_cast<int16_t>(safeRect.width - theme.spaceLg * 2), 460);

    if (overlay == Overlay::Bluetooth || overlay == Overlay::DeleteConfirm) {
      fui::OptionDialogProps props;
      props.title = overlayTitle();
      if (overlay == Overlay::Bluetooth) {
        const auto state = static_cast<audiobridge::State>(uiBridgeState.load());
        const auto a2dp = static_cast<audiobridge::A2dpState>(uiA2dp.load());
        char bridgeBuf[64];
        formatBridgeLabel(state, uiError.load(), uiBridgeRunning.load(), bridgeBuf, sizeof(bridgeBuf));
        std::snprintf(rowNameBuf, sizeof(rowNameBuf), "%s\n%s", bridgeBuf, headphonesLabel(a2dp));
      } else {
        std::snprintf(rowNameBuf, sizeof(rowNameBuf), tr(STR_MUSIC_DELETE_CONFIRM_BODY), deleteName.c_str());
      }
      props.message = rowNameBuf;
      props.options = options;
      props.optionCount = static_cast<uint8_t>(count);
      props.verticalOptions = true;
      props.buttonHeight = static_cast<int16_t>(std::max<int16_t>(36, theme.rowHeight - 4));
      props.gap = static_cast<int16_t>(theme.spaceXs + 2);
      props.titleText = theme.bodyText;
      props.titleText.bold = true;
      props.messageText = theme.smallText;
      props.messageText.maxLines = 3;
      props.buttonText = theme.bodyText;
      props.styles = theme.popup;
      props.buttonStyles = theme.button;
      props.inputMask = fui::InputTouch;
      props.dimBackground = true;
      const int16_t height = fui::optionDialogHeight(screen.target(), props, panelWidth);
      const fui::Rect rect = fui::centeredRect(safeRect, fui::Size{panelWidth, height});
      fui::optionDialog(screen.frame(), rect, props);
    } else {
      fui::ContextMenuProps props;
      props.title = overlayTitle();
      props.options = options;
      props.optionCount = static_cast<uint8_t>(count);
      const int16_t rowHeight = static_cast<int16_t>(std::max<int16_t>(36, theme.rowHeight - 6));
      props.rowHeight = rowHeight;
      props.gap = 2;
      props.titleText = theme.bodyText;
      props.titleText.bold = true;
      props.itemText = theme.bodyText;
      props.panelStyles = theme.popup;
      props.itemStyles = theme.button;
      props.inputMask = fui::InputTouch;
      props.dimBackground = true;
      const int16_t titleHeight = screen.target().lineHeight(theme.bodyText.font);
      const int16_t height = static_cast<int16_t>(20 + titleHeight + 2 + count * rowHeight + (count - 1) * 2);
      const fui::Rect rect = fui::centeredRect(safeRect, fui::Size{panelWidth, height});
      fui::contextMenu(screen.frame(), rect, props);
    }
  }
}

void MusicActivity::render(RenderLock&&) {
  renderer.clearScreen();
  renderUi();
  const bool overlayOpen = overlay != Overlay::None;
  const bool explorerNavigation = mode == UiMode::Explorer && !overlayOpen;
  const char* previousLabel = overlayOpen ? "" : (explorerNavigation ? tr(STR_DIR_UP) : tr(STR_MUSIC_VOLUME_DOWN));
  const char* nextLabel = overlayOpen ? "" : (explorerNavigation ? tr(STR_DIR_DOWN) : tr(STR_MUSIC_VOLUME_UP));
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), previousLabel, nextLabel);
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
