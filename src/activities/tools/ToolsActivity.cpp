#include "ToolsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <iterator>
#include <memory>
#include <utility>

#include "activities/ai/AiSessionActivity.h"
#include "activities/audio/MusicActivity.h"
#include "activities/notes/NoteListActivity.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {
template <typename T>
std::unique_ptr<Activity> create(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return makeUniqueNoThrow<T>(renderer, mappedInput);
}

struct Tool {
  StrId label;
  std::unique_ptr<Activity> (*create)(GfxRenderer&, MappedInputManager&);
};
constexpr Tool TOOLS[] = {
    {StrId::STR_ASK_AI, &create<AiSessionActivity>},
    {StrId::STR_NOTES, &create<NoteListActivity>},
    {StrId::STR_MUSIC, &create<MusicActivity>},
};
}  // namespace

int ToolsActivity::listCount() const { return static_cast<int>(std::size(TOOLS)); }

const char* ToolsActivity::headerTitle() const { return tr(STR_TOOLS); }

void ToolsActivity::activateIndex(const int index) {
  app.clearTapFlash();
  if (index < 0 || index >= listCount()) return;
  auto activity = TOOLS[index].create(renderer, mappedInput);
  if (!activity) {
    LOG_ERR("TOOLS", "OOM: tool activity");
    return;
  }
  startActivityForResult(std::move(activity), [this](const ActivityResult&) { requestUpdate(); });
}

void ToolsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  screen.setContentMarginFromScreen(
      fui::Insets{static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight),
                  static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
                  static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height) + metrics.buttonHintsHeight),
                  static_cast<int16_t>(safe.x)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  fui::ListProps props;
  props.rowProvider = [](void*, const uint16_t index, fui::ListItem& item) {
    if (index >= std::size(TOOLS)) return;
    item.label = I18N.get(TOOLS[index].label);
    item.actionValue = static_cast<int16_t>(index);
  };
  props.count = static_cast<uint16_t>(listCount());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  syncListViewport(screen, props);
  screen.list(props);
}
