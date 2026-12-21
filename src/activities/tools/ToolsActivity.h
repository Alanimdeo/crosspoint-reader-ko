#pragma once

#include "activities/UiListActivity.h"

// Home's Tools entry: the fork's non-reading screens behind one Home row.
class ToolsActivity final : public UiListActivity {
 public:
  explicit ToolsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("Tools", renderer, mappedInput) {}

 private:
  int listCount() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;
};
