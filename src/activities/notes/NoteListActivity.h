#pragma once

#include <string>
#include <vector>

#include "activities/UiListActivity.h"
#include "notes/NoteStore.h"

// The notes in /notes, with a "new note" row first. Opens NoteEditorActivity.
class NoteListActivity final : public UiListActivity {
 public:
  explicit NoteListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("NoteList", renderer, mappedInput, /*wantsTouchLongPress=*/true) {}

  void onEnter() override;

 private:
  int listCount() const override { return 1 + static_cast<int>(entries.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowLongPress(int index) override { confirmDelete(index); }
  bool handleButtons() override;
  const char* headerTitle() const override;
  static void provideRow(void* context, uint16_t index, freeink::ui::ListItem& item);

  // Reads the folder again and selects `selectName`, or the first row.
  void refresh(const std::string& selectName, const char* message = nullptr);
  void confirmDelete(int index);

  std::vector<notes::Entry> entries;
  const char* notice = nullptr;  // why a note did not open; replaces the hint line
};
