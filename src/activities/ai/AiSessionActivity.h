#pragma once

#include <string>
#include <vector>

#include "activities/UiListActivity.h"

// Entry screen for Ask AI: start a new conversation, continue the current one,
// or reopen an archived transcript under /ai.
class AiSessionActivity final : public UiListActivity {
 public:
  explicit AiSessionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("AiSession", renderer, mappedInput) {}

  void onEnter() override;

 private:
  void refresh();
  int listCount() const override { return configured ? static_cast<int>(rows.size()) : 0; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;

  bool configured = false;
  std::string continuePath;
  std::vector<std::string> historyPaths;
  // The ListItem pointers must stay valid until the next refresh; build all
  // strings first, then point the rows at them.
  std::vector<std::string> rowLabels;
  std::vector<std::string> rowValues;
  std::vector<freeink::ui::ListItem> rows;
};
