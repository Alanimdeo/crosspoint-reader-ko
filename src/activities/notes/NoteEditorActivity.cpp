#include "NoteEditorActivity.h"

#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <utility>

#include "HapticFeedback.h"
#include "MappedInputManager.h"
#include "activities/util/KeyboardLayoutSet.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "notes/NoteStore.h"

namespace {
constexpr int LINE_GAP = 4;
constexpr int SIDE_HINT_MARGIN = 8;  // the hint's own 4 px margin and the same gap to the text
constexpr size_t SIZE_WARNING_BYTES = notes::MAX_BYTES * 9 / 10;

int advanceOf(const void* context, const char* codePoint) {
  return static_cast<const GfxRenderer*>(context)->getTextAdvanceX(UI_12_FONT_ID, codePoint, EpdFontFamily::REGULAR);
}
}  // namespace

NoteEditorActivity::NoteEditorActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string noteName,
                                       std::string text)
    : KeyboardEntryActivity(renderer, mappedInput, tr(STR_NOTES), std::move(text), notes::MAX_BYTES),
      noteName(std::move(noteName)) {}

void NoteEditorActivity::onEnter() {
  savedRevision = seenRevision = notes::revisionOf(text);
  lastEditMs = lastInputMs = millis();
  viewTop = 0;
  columnPos = notes::LineLayout::npos;
  saveFailed = false;
  textView = !text.empty();  // an existing note opens for reading, a new one for typing
  KeyboardEntryActivity::onEnter();
}

void NoteEditorActivity::onExit() {
  if (!saveNote()) LOG_ERR("NOTE", "Closed without saving");
  KeyboardEntryActivity::onExit();
}

void NoteEditorActivity::prepareForSleep() {
  const std::lock_guard<std::mutex> lock(textMutex);
  saveNote();
}

bool NoteEditorActivity::preventAutoSleep() { return millis() - lastInputMs < KEEP_AWAKE_MS; }

void NoteEditorActivity::requestUpdate(const bool immediate) {
  // Every edit and cursor move of the base ends here, so loop() looks for changes only after one.
  inputSeen = true;
  Activity::requestUpdate(immediate);
}

bool NoteEditorActivity::saveNote() {
  const uint32_t revision = notes::revisionOf(text);
  if (revision == savedRevision) return true;
  if (noteName.empty()) {
    if (notes::titleOf(text, 1 + notes::MAX_TITLE_BYTES).empty()) return true;  // nothing written yet
    noteName = notes::newName();
  }
  if (!notes::save(noteName, text)) return false;
  savedRevision = revision;
  return true;
}

void NoteEditorActivity::noteEdits() {
  if (inputSeen) {
    inputSeen = false;
    lastInputMs = millis();
    const uint32_t revision = notes::revisionOf(text);
    if (revision != seenRevision) {
      seenRevision = revision;
      lastEditMs = lastInputMs;
    }
  }
  if (seenRevision == savedRevision || millis() - lastEditMs < AUTOSAVE_IDLE_MS) return;
  const bool failed = !saveNote();
  lastEditMs = millis();  // a failed save is tried again after the same pause
  if (failed != saveFailed) {
    saveFailed = failed;
    Activity::requestUpdate();
  }
}

// --- input ---------------------------------------------------------------------

void NoteEditorActivity::loop() {
  const std::lock_guard<std::mutex> lock(textMutex);
  if (closing) return;

  // Typing on a real keyboard needs no on-screen keys: give their space to the text.
  if (applyRemoteKeys() && !textView) showTextView(true);
  if (!closing) {
    if (textView) {
      handleTextView();
    } else if (!handleSwipe()) {
      KeyboardEntryActivity::loop();
      // Holding Up opens the one-line field's cursor mode; here it opens the text view.
      if (cursorMode) {
        cursorMode = false;
        hintVisible = false;
        showTextView(true);
      }
    }
  }
  if (!closing) noteEdits();
}

void NoteEditorActivity::showTextView(const bool show) {
  commitComposition();
  textView = show;
  touchRouter.reset();
  requestUpdate();
}

bool NoteEditorActivity::handleSwipe() {
  if (!mappedInput.hasTouch()) return false;
  int x = 0;
  int y = 0;
  const auto swipe = mappedInput.wasSwipe(&x, &y);
  const bool up = swipe == MappedInputManager::SwipeDir::Up;
  if (!up && swipe != MappedInputManager::SwipeDir::Down) return false;
  if (!textView && y >= keyboardRect().y) {
    if (up) return false;
    showTextView(true);
    return true;
  }
  commitComposition();
  touchRouter.reset();
  if (moveCursorLines(up ? 1 : -1, /*page=*/true)) requestUpdate();
  return true;
}

void NoteEditorActivity::handleTextView() {
  using Button = MappedInputManager::Button;

  int x = 0;
  int y = 0;
  size_t touched = 0;
  if (mappedInput.wasScreenTapped(x, y) && cursorPositionFromPoint(x, y, touched)) {
    haptic_feedback::touchAction();
    cursorPos = touched;
    showTextView(false);
    return;
  }
  if (handleSwipe()) return;

  if (mappedInput.wasReleased(Button::Back)) {
    onCancel();
    return;
  }
  if (mappedInput.wasReleased(Button::Confirm)) {
    showTextView(false);
    return;
  }

  const auto move = [this](const bool changed) {
    if (changed) requestUpdate();
  };
  buttonNavigator.onPressAndContinuous({Button::Left}, [&] { move(moveCursorBy(-1)); });
  buttonNavigator.onPressAndContinuous({Button::Right}, [&] { move(moveCursorBy(1)); });
  buttonNavigator.onPressAndContinuous({Button::Down}, [&] {
    commitComposition();
    move(moveCursorLines(1, /*page=*/false));
  });
  // The hold on Up that opened this view must end before Up moves the cursor.
  if (upHeld) {
    if (!mappedInput.isPressed(Button::Up)) upHeld = upLongHandled = false;
    return;
  }
  buttonNavigator.onPressAndContinuous({Button::Up}, [&] {
    commitComposition();
    move(moveCursorLines(-1, /*page=*/false));
  });
}

bool NoteEditorActivity::onEnterKey() {
  const size_t before = text.length();
  insertUtf8("\n");
  return text.length() != before;
}

void NoteEditorActivity::onCancel() {
  if (closing) return;
  commitComposition();
  if (!saveNote() && !saveFailed) {
    saveFailed = true;
    Activity::requestUpdate();
    return;
  }
  closing = true;
  finish();
}

// Holding DEL erases the line before the cursor: an autosaved note must not vanish with one hold.
void NoteEditorActivity::clearField() {
  commitComposition();
  const size_t start = homePosition();
  if (start == cursorPos) {
    backspaceUtf8();
  } else {
    text.erase(start, cursorPos - start);
    cursorPos = start;
  }
  commitComposition();
}

bool NoteEditorActivity::moveCursorLines(const int direction, const bool page) {
  const auto lines = layout();
  const auto line = lines.lineOf(cursorPos);
  if (columnPos != cursorPos) column = lines.widthOf(line.start, cursorPos);
  const int rows = page ? std::max(1, static_cast<int>(visibleRows()) - 1) : 1;
  const auto target = lines.lineAt(lines.moveLines(cursorPos, direction * rows));

  const size_t before = cursorPos;
  if (target.start != line.start) {
    cursorPos = lines.positionAt(target, column);
  } else {
    cursorPos = direction < 0 ? line.start : line.end;  // already on the first or last line
  }
  columnPos = cursorPos;
  return cursorPos != before;
}

size_t NoteEditorActivity::homePosition() const { return layout().lineOf(cursorPos).start; }

size_t NoteEditorActivity::endPosition() const {
  const auto lines = layout();
  return lines.positionAt(lines.lineOf(cursorPos), INT_MAX);
}

// --- layout and drawing --------------------------------------------------------

const char* NoteEditorActivity::enterKeyLabel() const { return tr(STR_NOTE_NEW_LINE); }

int NoteEditorActivity::lineStep() const { return renderer.getLineHeight(UI_12_FONT_ID) + LINE_GAP; }

Rect NoteEditorActivity::textArea() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect content = UITheme::getContentArea(renderer);
  int left = metrics.contentSidePadding;
  int right = left;
  if (!mappedInput.hasTouch()) {
    // Both views keep clear of the side-button hints, so switching views does not re-wrap the text.
    const int hint = metrics.sideButtonHintsWidth + SIDE_HINT_MARGIN;
    right = std::max(right, hint);
    if (gpio.hasEdgeSideButtons()) left = std::max(left, hint);
  }
  const int top = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int bottom = (textView ? renderer.getScreenHeight() - metrics.buttonHintsHeight : keyboardRect().y) -
                     renderer.getLineHeight(SMALL_FONT_ID) - LINE_GAP;
  return Rect{content.x + left, top, std::max(1, content.width - left - right), std::max(1, bottom - top)};
}

size_t NoteEditorActivity::visibleRows() const {
  const int rows = textArea().height / std::max(1, lineStep());
  return std::clamp<size_t>(static_cast<size_t>(std::max(1, rows)), 1, notes::LineLayout::MAX_ROWS);
}

notes::LineLayout NoteEditorActivity::layout() const { return {text, textArea().width, &advanceOf, &renderer}; }

bool NoteEditorActivity::cursorPositionFromPoint(const int x, const int y, size_t& position) const {
  const Rect area = textArea();
  if (y < area.y || y >= area.y + area.height) return false;
  const auto lines = layout();
  auto line = lines.lineOf(viewTop);
  for (int row = (y - area.y) / lineStep(); row > 0; --row) {
    if (line.next == notes::LineLayout::npos) {
      position = text.length();
      return true;
    }
    line = lines.lineAt(line.next);
  }
  position = lines.positionAt(line, x - area.x);
  return true;
}

void NoteEditorActivity::render(RenderLock&&) {
  {
    const std::lock_guard<std::mutex> lock(textMutex);
    const auto& metrics = UITheme::getInstance().getMetrics();
    renderer.clearScreen();
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                   title.c_str());
    drawText();
    drawStatus();
    if (!textView) {
      drawKeyboard();
      drawHints();
    } else {
      const auto labels =
          mappedInput.mapLabels(tr(STR_BACK), tr(STR_NOTE_KEYBOARD), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
      GUI.drawSideButtonHints(renderer, ">", "<");
    }
  }
  renderer.displayBuffer();
}

void NoteEditorActivity::drawText() {
  const Rect area = textArea();
  const size_t rows = visibleRows();
  const int step = lineStep();
  const auto lines = layout();

  // Scroll only as far as the cursor needs.
  viewTop = std::min(lines.lineOf(viewTop).start, lines.lineOf(cursorPos).start);
  viewTop = std::max(viewTop, lines.windowTop(cursorPos, rows));

  auto line = lines.lineAt(viewTop);
  const size_t cursorLine = lines.lineOf(cursorPos).start;
  for (size_t row = 0; row < rows; ++row) {
    const int y = area.y + static_cast<int>(row) * step;
    traceText(line.start, line.end, area.x, y, /*draw=*/true);
    if (line.start == cursorLine) {
      // Trailing spaces may hang past the margin; keep the cursor on the panel.
      const int x = std::min(traceText(line.start, cursorPos, area.x, y, /*draw=*/false), area.x + area.width);
      // Right against the last syllable the cursor reads as a vowel stroke.
      const int gap = cursorPos > line.start && cursorPos == line.end ? 2 : 0;
      renderer.fillRect(x + gap, y, 2, renderer.getLineHeight(UI_12_FONT_ID), true);
    }
    if (line.next == notes::LineLayout::npos) break;
    line = lines.lineAt(line.next);
  }
}

int NoteEditorActivity::traceText(const size_t start, const size_t end, int x, const int y, const bool draw) {
  for (size_t pos = start; pos < end;) {
    size_t stop = pos;
    while (stop < end && static_cast<uint8_t>(text[stop]) >= 0x20) ++stop;
    if (stop > pos) {
      if (draw) {
        // Terminate in place: lines have no bounded length, so a copy would need the heap.
        // At the very end of the text the string is already terminated; swapping
        // text[size()] would write through operator[] at size.
        if (stop < text.size()) {
          const char saved = std::exchange(text[stop], '\0');
          renderer.drawText(UI_12_FONT_ID, x, y, text.c_str() + pos);
          text[stop] = saved;
        } else {
          renderer.drawText(UI_12_FONT_ID, x, y, text.c_str() + pos);
        }
      }
      x += measureRange(text, static_cast<int>(pos), static_cast<int>(stop));
    }
    if (stop < end) {  // a control character such as a tab has no glyph: leave a space
      x += advanceOf(&renderer, " ");
      ++stop;
    }
    pos = stop;
  }
  return x;
}

void NoteEditorActivity::drawStatus() {
  const Rect area = textArea();
  const int y = area.y + area.height;

  // A Bluetooth keyboard's 한/영 key has no visible layer to show its state.
  if (layoutId == keyboard_layouts::KOREAN_LAYOUT_ID) {
    renderer.drawText(SMALL_FONT_ID, area.x, y, koreanMode ? "한" : "A");
  }
  char size[24];
  if (text.length() >= SIZE_WARNING_BYTES) {
    snprintf(size, sizeof(size), "%u/%u", static_cast<unsigned>(text.length()),
             static_cast<unsigned>(notes::MAX_BYTES));
    const int width = renderer.getTextWidth(SMALL_FONT_ID, size);
    renderer.drawText(SMALL_FONT_ID, area.x + area.width - width, y, size);
  }
  const char* message = saveFailed                             ? tr(STR_NOTE_SAVE_FAILED)
                        : !textView && !mappedInput.hasTouch() ? tr(STR_NOTE_HINT_TEXT_VIEW)
                                                               : nullptr;
  if (message) renderer.drawCenteredText(SMALL_FONT_ID, y, message, true);
}
