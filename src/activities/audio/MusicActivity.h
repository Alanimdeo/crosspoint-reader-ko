#pragma once

#include <GfxRenderer.h>
#include <HalStorage.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "AudioBridge.h"
#include "activities/Activity.h"
#include "audio/AudioLibrary.h"
#include "audio/Mp3Metadata.h"
#include "audio/PlayQueue.h"
#include "components/UiAppHost.h"
#include "util/ButtonNavigator.h"

// Music screen: persistent bottom playback controls, with either the queue or
// the folder explorer in the upper band. All overlays stay inside this
// activity so the BLE/audio pump in loop() keeps running.
class MusicActivity final : public Activity, private UiAppHost {
 public:
  explicit MusicActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Music", renderer, mappedInput), UiAppHost(renderer) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override;
  bool consumeSleepRequest() override;
  bool skipLoopDelay() override;

 private:
  using UiScreen = UiAppHost::UiScreen;
  using ActionId = freeink::ui::ActionId;

  enum class UiMode : uint8_t { Player, Explorer, QueueEdit };
  enum class Overlay : uint8_t {
    None,
    PlayerMenu,
    ExplorerItemMenu,
    QueueItemMenu,
    DeleteConfirm,
    Bluetooth,
    BridgeScan
  };
  enum class Transport : uint8_t { Stopped, Active, Paused, Draining };

  static constexpr ActionId ACTION_QUEUE_ROW = 1;
  static constexpr ActionId ACTION_EXPLORER_ROW = 2;
  static constexpr ActionId ACTION_MENU_ITEM = 3;
  static constexpr ActionId ACTION_SCAN_ROW = 4;

  // UI action callbacks (touch routes through FreeInkUI's interaction table).
  static void onQueueRow(const freeink::ui::ActionEvent& event, void* user);
  static void onExplorerRow(const freeink::ui::ActionEvent& event, void* user);
  static void onMenuItem(const freeink::ui::ActionEvent& event, void* user);
  static void onScanRow(const freeink::ui::ActionEvent& event, void* user);
  static void screenTrampoline(UiScreen& screen, void* user);
  void buildScreen(UiScreen& screen);
  static void provideQueueRow(void* ctx, uint16_t index, freeink::ui::ListItem& item);
  static void provideExplorerRow(void* ctx, uint16_t index, freeink::ui::ListItem& item);
  static void provideScanRow(void* ctx, uint16_t index, freeink::ui::ListItem& item);

  void pumpLink();
  void pumpAudio();
  void pumpSleepTimer();
  void pumpUiTick();
  void pollRemoteVolume();
  void pollMediaControl();
  void handleInput();
  bool handleOverlayInput();
  bool handlePlayerInput();
  bool handleExplorerInput();
  bool handleQueueEditInput();
  bool routeTouchInput();
  void moveMenuSelection(int delta, int count);
  void adjustVolume(int delta);
  void setNotice(const char* text, uint32_t durationMs);
  void clearNotice();
  void refreshCurrentUi();

  void startTrack(int index);
  void playCurrentOrFirst();
  void togglePause();
  void stopPlayback(uint8_t reason, bool closeFile);
  void skipTrack(int delta);
  void beginDrain();
  void finishTrackAndAdvance();

  void openExplorer();
  void loadExplorerDirectory(const std::string& path, const std::string& selectPath);
  void runExplorerSearch(const std::string& query, const std::string& selectPath);
  void openSearch();
  void activateExplorerSelection();
  void playFromExplorer(const audio::DirectoryEntry& entry);
  void playFolder(const std::string& folderPath);
  int addToQueue(std::vector<audio::DirectoryEntry> entries);
  void addFolderToQueue(const std::string& folderPath);
  void openExplorerItemMenu();
  void openDeleteConfirm(const audio::DirectoryEntry& entry);
  void deletePendingFile();

  void enterQueueEdit();
  void exitQueueEdit();
  void openQueueItemMenu();
  void activateQueueItem(int index);

  void openPlayerMenu();
  void openBluetoothMenu();
  void openBridgeScan();
  void closeOverlay();
  int overlayItemCount() const;
  const char* overlayTitle() const;
  const char* overlayOptionLabel(int index);
  void activateOverlayItem(int index);
  void connectFoundBridge(int index);

  // UI state (mutated from the loop task under RenderLock, read by render).
  audio::PlayQueue queue;
  audio::RepeatMode repeatMode = audio::RepeatMode::Off;
  std::vector<audio::DirectoryEntry> explorerEntries;
  std::string explorerPath = audio::kMusicDirectory;
  std::string explorerSearchQuery;
  std::vector<audiobridge::FoundDevice> found;
  std::string noticeText;
  std::string titleText;
  std::string artistText;
  std::string deletePath;
  std::string deleteName;
  uint32_t uiDurationMs = 0;
  bool uiHasDuration = false;
  UiMode mode = UiMode::Player;
  Overlay overlay = Overlay::None;
  std::atomic<int> menuSelected{0};

  // Render-task scratch buffers (reused by row providers).
  char rowNameBuf[512]{};
  char rowValueBuf[64]{};
  char sleepTimerLabelBuf[40]{};

  freeink::ui::ListNav queueNav;
  freeink::ui::ListNav explorerNav;
  freeink::ui::ListNav scanNav;
  ButtonNavigator sideNav;

  // Playback/transport state (loop task).
  HalFile file;
  std::array<uint8_t, 2048> buffer{};
  size_t bufferPos = 0;
  size_t bufferLen = 0;
  bool eof = false;
  Transport transport = Transport::Stopped;
  uint32_t drainStartMs = 0;
  uint32_t noticeUntilMs = 0;
  uint32_t lastUiTickMs = 0;
  uint8_t sleepTimerMinutes = 0;
  uint32_t sleepTimerDeadlineMs = 0;
  bool sleepRequested = false;
  bool resumeAfterSearch = false;
  audio::Mp3Metadata currentMetadata;

  // Link/scan state (loop task).
  bool autoConnectTried = false;
  bool scanPending = false;
  bool scanActive = false;
  bool wasReady = false;
  uint32_t lastLinkAttemptMs = 0;
  uint32_t lastScanPollMs = 0;

  // Render-visible atomics.
  std::atomic<uint32_t> positionMs{0};
  std::atomic<uint32_t> marqueeTick{0};
  std::atomic<uint8_t> volume{100};
  std::atomic<uint8_t> uiTransport{static_cast<uint8_t>(Transport::Stopped)};
  std::atomic<uint8_t> uiA2dp{AB_A2DP_IDLE};
  std::atomic<uint8_t> uiBridgeState{static_cast<uint8_t>(audiobridge::State::Idle)};
  std::atomic<uint8_t> uiError{AB_ERROR_NONE};
  std::atomic<bool> uiBridgeRunning{false};
};
