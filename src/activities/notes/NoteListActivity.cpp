#include "NoteListActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <utility>

#include "MappedInputManager.h"
#include "NoteEditorActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {
constexpr unsigned long DELETE_HOLD_MS = 1000;

const char* loadMessage(const notes::LoadResult result) {
  switch (result) {
    case notes::LoadResult::TooLarge:
      return tr(STR_NOTE_TOO_LARGE);
    case notes::LoadResult::NotText:
      return tr(STR_NOTE_NOT_TEXT);
    case notes::LoadResult::NoMemory:
      return tr(STR_MEMORY_ERROR);
    default:
      return tr(STR_NOTE_OPEN_FAILED);
  }
}
}  // namespace

void NoteListActivity::onEnter() {
  UiListActivity::onEnter();
  refresh({});
}

void NoteListActivity::refresh(const std::string& selectName, const char* message) {
  {
    // Two lists at once would double the peak.
    RenderLock lock(*this);
    std::vector<notes::Entry>().swap(entries);
  }
  auto found = notes::list();
  {
    RenderLock lock(*this);
    entries = std::move(found);
    notice = message;
    const auto selected = std::find_if(entries.begin(), entries.end(),
                                       [&](const notes::Entry& entry) { return entry.name == selectName; });
    nav.selected = selected == entries.end() ? 0 : 1 + static_cast<int>(selected - entries.begin());
    nav.follow(listCount());
  }
  requestUpdate();
}

const char* NoteListActivity::headerTitle() const { return tr(STR_NOTES); }

void NoteListActivity::activateIndex(const int index) {
  app.clearTapFlash();
  if (index < 0 || index >= listCount()) return;
  std::string name = index == 0 ? std::string() : entries[index - 1].name;

  {
    // The editor may share the heap with the Bluetooth stack: give the list's share back first.
    RenderLock lock(*this);
    std::vector<notes::Entry>().swap(entries);
  }
  std::string text;
  const auto result = notes::load(name, text);
  if (result != notes::LoadResult::Ok) {
    refresh(name, loadMessage(result));
    return;
  }
  auto editor = makeUniqueNoThrow<NoteEditorActivity>(renderer, mappedInput, name, std::move(text));
  if (!editor) {
    LOG_ERR("NOTE", "OOM: NoteEditorActivity");
    refresh(name, tr(STR_MEMORY_ERROR));
    return;
  }
  startActivityForResult(std::move(editor), [this, name](const ActivityResult&) { refresh(name); });
}

bool NoteListActivity::handleButtons() {
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, DELETE_HOLD_MS)) {
    confirmDelete(nav.selected);
    return true;
  }
  return UiListActivity::handleButtons();
}

void NoteListActivity::confirmDelete(const int index) {
  app.clearTapFlash();
  if (index < 1 || index >= listCount()) return;
  const auto& entry = entries[index - 1];
  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE_ITEM_CONFIRM),
                                                              entry.title.empty() ? tr(STR_NOTE_BLANK) : entry.title);
  if (!confirmation) {
    LOG_ERR("NOTE", "OOM: delete confirmation");
    return;
  }
  startActivityForResult(std::move(confirmation), [this, name = entry.name](const ActivityResult& result) {
    if (result.isCancelled) {
      requestUpdate();
      return;
    }
    const bool removed = notes::remove(name);
    if (!removed) LOG_ERR("NOTE", "Cannot delete %s", name.c_str());
    refresh(removed ? std::string() : name, removed ? nullptr : tr(STR_NOTE_DELETE_FAILED));
  });
}

void NoteListActivity::provideRow(void* context, const uint16_t index, fui::ListItem& item) {
  const auto* self = static_cast<const NoteListActivity*>(context);
  item.actionValue = static_cast<int16_t>(index);
  if (index == 0) {
    item.label = tr(STR_NOTE_NEW);
    item.bold = true;
    return;
  }
  if (index > self->entries.size()) return;
  const std::string& title = self->entries[index - 1].title;
  item.label = title.empty() ? tr(STR_NOTE_BLANK) : title.c_str();
}

void NoteListActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  screen.setContentMarginFromScreen(
      fui::Insets{static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight),
                  static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
                  static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height) + metrics.buttonHintsHeight),
                  static_cast<int16_t>(safe.x)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  if (notice || !entries.empty()) {
    auto style = screen.theme().smallText;
    style.align = fui::TextAlign::Center;
    style.maxLines = 2;
    const auto height = static_cast<int16_t>(screen.target().lineHeight(style.font) * 2);
    screen.target().text(screen.takeBottom(height, screen.theme().spaceSm), notice ? notice : tr(STR_NOTE_HINT_DELETE),
                         style);
  }

  fui::ListProps props;
  props.rowProvider = &NoteListActivity::provideRow;
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(listCount());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;  // physical buttons stay in loop()
  syncListViewport(screen, props);
  screen.list(props);
}
