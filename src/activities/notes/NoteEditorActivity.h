#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

#include "activities/util/KeyboardEntryActivity.h"
#include "components/themes/BaseTheme.h"
#include "notes/NoteText.h"

// Multi-line editor for one note. The keys, the Korean composer, and the Bluetooth keyboard come
// from KeyboardEntryActivity; this class owns the text area, the line cursor, and saving.
//
// It has two views: the on-screen keyboard below the text, and the text alone (hold Up, or type on
// a Bluetooth keyboard), where the buttons move the cursor.
//
// The note is saved after a typing pause, on Back, before sleep, and when the screen closes.
class NoteEditorActivity final : public KeyboardEntryActivity {
 public:
  // An empty `noteName` is a new note: it gets a file on the first save that has text. `text` comes
  // from notes::load(), which reserves the whole edit buffer.
  NoteEditorActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string noteName, std::string text);

  void onEnter() override;
  void onExit() override;
  void prepareForSleep() override;
  void loop() override;
  void render(RenderLock&&) override;
  void requestUpdate(bool immediate = false) override;
  // Nothing is lost by sleeping, so an idle note does not hold the device awake.
  bool preventAutoSleep() override;
  // A note is a writing field: the narrow Bluetooth keyboard mode covers it too.
  bool isAiTextEntry() const override { return true; }

 private:
  bool onEnterKey() override;
  void onCancel() override;
  void clearField() override;
  bool moveCursorLines(int direction, bool page) override;
  size_t homePosition() const override;
  size_t endPosition() const override;
  const char* enterKeyLabel() const override;
  bool cursorPositionFromPoint(int x, int y, size_t& position) const override;

  void handleTextView();
  bool handleSwipe();
  void showTextView(bool show);
  void noteEdits();
  bool saveNote();

  notes::LineLayout layout() const;
  // The text rows, above the status line.
  Rect textArea() const;
  int lineStep() const;
  size_t visibleRows() const;
  void drawText();
  // Walks text[start, end) from pixel x and returns the pixel after it.
  int traceText(size_t start, size_t end, int x, int y, bool draw);
  void drawStatus();

  static constexpr uint32_t AUTOSAVE_IDLE_MS = 5000;
  static constexpr uint32_t KEEP_AWAKE_MS = 5 * 60 * 1000;

  // loop() edits `text` on the main task while render() lays it out on the render task. Held only
  // while drawing, not during the panel refresh, so typing continues through a refresh. Never take
  // a RenderLock while holding it: render() takes them in the other order.
  std::mutex textMutex;

  std::string noteName;
  uint32_t savedRevision = 0;
  uint32_t seenRevision = 0;
  uint32_t lastEditMs = 0;
  uint32_t lastInputMs = 0;
  bool inputSeen = false;
  bool saveFailed = false;  // shown on the status line; a second Back then closes without saving

  bool textView = false;
  size_t viewTop = 0;  // line start of the first row
  // Pixel column kept while moving over shorter lines; valid while the cursor stays at columnPos.
  int column = 0;
  size_t columnPos = notes::LineLayout::npos;
};
