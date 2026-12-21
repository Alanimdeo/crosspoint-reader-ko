#include "AiSessionActivity.h"

#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include "AskAiActivity.h"
#include "ai/AiConversation.h"
#include "ai/LlmConfig.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {
constexpr size_t MAX_HISTORY = 30;

struct Entry {
  unsigned index;
  std::string path;
  std::string title;
};

const char* taskStatusLabel(const std::string& status) {
  if (status == "running" || status == "downloading") return tr(STR_AI_TASK_RUNNING);
  if (status == "permission") return tr(STR_AI_TASK_PERMISSION);
  if (status == "done") return tr(STR_AI_TASK_DONE);
  if (status == "failed") return tr(STR_AI_TASK_FAILED);
  return "";
}

std::string conversationTitle(const std::string& path) {
  std::string title = FsHelpers::getFileNameWithoutExtension(path);
  if (title.compare(0, 3, "ai-") == 0) {
    const size_t space = title.find(' ');
    if (space != std::string::npos && space + 1 < title.size()) title = title.substr(space + 1);
  }
  if (title.empty()) title = FsHelpers::getFileNameWithoutExtension(path);
  return title;
}
}  // namespace

void AiSessionActivity::onEnter() {
  UiListActivity::onEnter();
  refresh();
}

void AiSessionActivity::refresh() {
  LLM_CONFIG.loadFromFile();
  configured = LLM_CONFIG.hasUsableEndpoint();

  std::vector<Entry> entries;
  if (configured) {
    const auto files = Storage.listFiles("/ai");
    entries.reserve(files.size());
    for (const auto& file : files) {
      const std::string name = file.c_str();
      if (name.size() < 8 || name.compare(0, 3, "ai-") != 0 || name.compare(name.size() - 4, 4, ".txt") != 0) {
        continue;
      }
      char* end = nullptr;
      const unsigned index = strtoul(name.c_str() + 3, &end, 10);
      if (end == name.c_str() + 3) continue;
      const std::string path = "/ai/" + name;
      entries.push_back({index, path, conversationTitle(path)});
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
      if (a.index != b.index) return a.index > b.index;
      return a.path < b.path;
    });
  }

  {
    RenderLock lock(*this);
    rows.clear();
    rowLabels.clear();
    rowValues.clear();
    historyPaths.clear();
    continuePath.clear();

    if (!configured) {
      nav.selected = 0;
    } else {
      const std::string configuredPath = LLM_CONFIG.getSessionTxt();
      bool configuredExists = !configuredPath.empty() && Storage.exists(configuredPath.c_str());
      if (configuredExists) {
        continuePath = configuredPath;
      } else if (!entries.empty()) {
        continuePath = entries.front().path;
      }

      std::string continueTitle;
      std::string continueStatus;
      if (!continuePath.empty()) {
        const auto found = std::find_if(entries.begin(), entries.end(),
                                        [&](const Entry& entry) { return entry.path == continuePath; });
        continueTitle = found != entries.end() ? found->title : conversationTitle(continuePath);
        std::string job;
        std::string question;
        ai::Conversation::readTaskFor(continuePath, job, continueStatus, question);
      }

      rows.reserve(3 + std::min(entries.size(), MAX_HISTORY));
      rowLabels.reserve(3 + std::min(entries.size(), MAX_HISTORY));
      rowValues.reserve(3 + std::min(entries.size(), MAX_HISTORY));

      const auto addRow = [&](std::string label, std::string value, const int action) {
        rowLabels.push_back(std::move(label));
        rowValues.push_back(std::move(value));
        rows.emplace_back();
        rows.back().actionValue = static_cast<int16_t>(action);
      };

      addRow(tr(STR_AI_NEW), "", 0);
      if (!continuePath.empty()) {
        std::string continueValue = continueTitle;
        const char* statusLabel = taskStatusLabel(continueStatus);
        if (*statusLabel != '\0') {
          if (!continueValue.empty()) continueValue += " - ";
          continueValue += statusLabel;
        }
        addRow(tr(STR_AI_CONTINUE), std::move(continueValue), 1);
      }
      addRow(tr(STR_AI_NEW_TASK), "", 2);

      size_t historyCount = 0;
      for (const auto& entry : entries) {
        if (entry.path == continuePath) continue;
        if (historyCount >= MAX_HISTORY) break;
        historyPaths.push_back(entry.path);
        std::string job;
        std::string status;
        std::string question;
        ai::Conversation::readTaskFor(entry.path, job, status, question);
        addRow(entry.title, taskStatusLabel(status), static_cast<int>(3 + historyCount));
        ++historyCount;
      }

      // Point every row at storage that remains stable until the next refresh.
      for (size_t i = 0; i < rows.size(); ++i) {
        rows[i].label = rowLabels[i].c_str();
        rows[i].value = rowValues[i].empty() ? nullptr : rowValues[i].c_str();
      }
      nav.selected = 0;
    }
  }
  requestUpdate();
}

const char* AiSessionActivity::headerTitle() const { return tr(STR_ASK_AI); }

void AiSessionActivity::activateIndex(const int index) {
  app.clearTapFlash();
  if (index < 0 || index >= static_cast<int>(rows.size())) return;

  const int action = rows[index].actionValue;
  std::string path;
  if (action == 1) {
    path = continuePath;
  } else if (action >= 3) {
    const size_t history = static_cast<size_t>(action - 3);
    if (history >= historyPaths.size()) return;
    path = historyPaths[history];
  }

  const bool newConversation = action == 0 || action == 2;
  const bool taskMode = action == 2;
  auto activity = makeUniqueNoThrow<AskAiActivity>(renderer, mappedInput, newConversation, path, taskMode);
  if (!activity) {
    LOG_ERR("AI", "OOM: AskAiActivity");
    return;
  }
  startActivityForResult(std::move(activity), [this](const ActivityResult&) { refresh(); });
}

void AiSessionActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  screen.setContentMarginFromScreen(
      fui::Insets{static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight),
                  static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
                  static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height) + metrics.buttonHintsHeight),
                  static_cast<int16_t>(safe.x)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  if (!configured) {
    screen.centeredText(tr(STR_AI_NOT_CONFIGURED), screen.theme().bodyText);
    return;
  }

  fui::ListProps props;
  props.items = rows.data();
  props.count = static_cast<uint16_t>(rows.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  syncListViewport(screen, props);
  screen.list(props);
}
