#pragma once

#include <atomic>
#include <cstddef>
#include <string>
#include <vector>

#include "activities/Activity.h"
#include "ai/AiConversation.h"

class AskAiActivity final : public Activity {
 public:
  explicit AskAiActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, bool newConversation,
                         std::string sessionPath = {}, bool taskMode = false)
      : Activity("AskAi", renderer, mappedInput),
        newConversation(newConversation),
        sessionPath(std::move(sessionPath)),
        taskMode(taskMode) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  enum class State { Chat, Sending, Error, Permission, Task };

  State state = State::Chat;
  bool newConversation;
  std::string sessionPath;
  bool taskMode = false;
  bool taskConversation = false;
  std::string taskJob;
  std::string taskStatus;
  std::string taskQuestion;
  std::string taskDetail;
  bool wifiTouched = false;
  // Set when auto mode could not read the gateway; the next Retry reconnects
  // so DHCP runs again instead of reusing the same lease.
  bool reconnectOnRetry = false;
  bool cancelRequested = false;
  bool cancelHome = false;
  std::string question;
  std::string error;
  std::string detail;
  std::string permissionId;
  std::string permissionAction;
  std::string permissionResource;
  size_t received = 0;
  ai::Conversation conversation;
  std::vector<std::string> chatLines;
  std::atomic<int> chatScrollLine{0};

  void launchKeyboard();
  void startWifiOrSend();
  void startTaskWifi();
  void submitTask();
  void startTaskCheckWifi();
  void checkTask();
  void replyTaskPermission(bool approve);
  bool resolveEndpoint(std::string& endpoint);
  void send();
  void fail(const std::string& message, const std::string& detail = "");
  void handleCancelled();
  bool checkCancel();
  void loadLatestChat(bool toBottom = true);
  void loadChatView(size_t offset, size_t end, bool toBottom = true);
  void rebuildChatLines(const std::string& text, bool toBottom = true);
  int chatVisibleLines() const;
};
