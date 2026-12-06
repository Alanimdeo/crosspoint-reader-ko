#include "AskAiActivity.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdio>
#include <vector>

#include "MappedInputManager.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "ai/AiConversation.h"
#include "ai/LlmClient.h"
#include "ai/LlmConfig.h"
#include "ai/LlmProtocol.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/HttpDownloader.h"
#include "network/WifiPowerSaveGuard.h"

namespace {
constexpr char ANSWER_PATH[] = "/.crosspoint/ai_answer.tmp";
// The chat view keeps a bounded preview; the full answer stays in the TXT.
constexpr size_t CHAT_PREVIEW_BYTES = 16 * 1024;
constexpr size_t MAX_CHAT_LINES = 512;
}  // namespace

void AskAiActivity::onEnter() {
  Activity::onEnter();

  LLM_CONFIG.loadFromFile();
  if (!LLM_CONFIG.isConfigured() || !ai::validEndpoint(LLM_CONFIG.getEndpoint())) {
    fail(tr(STR_AI_NOT_CONFIGURED));
    return;
  }

  if (!newConversation) {
    const bool opened = sessionPath.empty() ? conversation.resume() : conversation.open(sessionPath);
    if (opened) {
      if (!sessionPath.empty() && !conversation.commitSession()) {
        LOG_ERR("AI", "Could not persist the selected conversation session");
      }
      state = State::Chat;
      loadLatestChat();
      requestUpdate();
      return;
    }
    if (!sessionPath.empty()) {
      fail(tr(STR_AI_FAILED), tr(STR_AI_CONVERSATION_FAILED));
      return;
    }
  }

  state = State::Chat;
  launchKeyboard();
}

void AskAiActivity::launchKeyboard() {
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_AI_QUESTION), std::string(),
                                                           500, InputType::Text);
  if (!keyboard) {
    fail(tr(STR_AI_FAILED), tr(STR_MEMORY_ERROR));
    return;
  }
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    if (result.isCancelled) {
      if (conversation.valid() || !chatLines.empty()) {
        state = State::Chat;
        requestUpdate();
      } else {
        finish();
      }
      return;
    }
    const auto& text = std::get<KeyboardResult>(result.data).text;
    if (text.empty()) {
      if (conversation.valid() || !chatLines.empty()) {
        state = State::Chat;
        requestUpdate();
      } else {
        finish();
      }
      return;
    }
    question = text;
    startWifiOrSend();
  });
}

void AskAiActivity::startWifiOrSend() {
  if (WiFi.status() == WL_CONNECTED) {
    send();
    return;
  }

  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!wifi) {
    fail(tr(STR_AI_FAILED), tr(STR_MEMORY_ERROR));
    return;
  }
  startActivityForResult(std::move(wifi), [this](const ActivityResult& result) {
    if (result.isCancelled) {
      // The picker does not own the radio; Ask AI started it for this request.
      // Leave it off rather than retaining the driver heap or blocking BLE.
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
      if (conversation.valid() || !chatLines.empty()) {
        state = State::Chat;
        requestUpdate();
      } else {
        finish();
      }
      return;
    }
    send();
  });
}

void AskAiActivity::send() {
  wifiTouched = true;
  // Polling and chunk fetches are idle-heavy; modem sleep would add multi-second
  // DTIM stalls to the TLS session. Restore the previous mode on every exit.
  WifiPowerSaveGuard psGuard;
  {
    RenderLock lock(*this);
    state = State::Sending;
    received = 0;
    error.clear();
    detail.clear();
    // The chat preview is rebuilt after the answer; release it while the TLS
    // session and request body compete for the C3 heap.
    std::vector<std::string>().swap(chatLines);
    chatScrollLine.store(0);
  }
  cancelRequested = false;
  cancelHome = false;
  requestUpdateAndWait();

  if (auto* fontCache = renderer.getFontCacheManager()) fontCache->releaseSdFontCaches();
  // Context parsing and the request body allocate before the TLS floor check.
  // Leave room for them so a low-heap entry fails with the error screen rather
  // than aborting inside an allocation.
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP + 8192 ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("AI", "Low heap before context: free=%u max=%u", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    fail(tr(STR_AI_FAILED), tr(STR_MEMORY_ERROR));
    return;
  }

  std::string context;
  if (conversation.valid()) conversation.context(context);

  std::string body;
  ai::buildChatRequest(LLM_CONFIG.getModel(), context, question, body);

  const size_t needed = static_cast<size_t>(HttpDownloader::MIN_TLS_FREE_HEAP) + body.size() + 4096;
  if (ESP.getFreeHeap() < needed || ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("AI", "Low heap for request: free=%u max=%u needed=%u", ESP.getFreeHeap(), ESP.getMaxAllocHeap(),
            static_cast<unsigned>(needed));
    fail(tr(STR_AI_FAILED), tr(STR_MEMORY_ERROR));
    return;
  }
  std::string().swap(context);

  Storage.remove(ANSWER_PATH);
  ai::LlmClient client(LLM_CONFIG.getEndpoint(), LLM_CONFIG.getApiKey(), LLM_CONFIG.getHeaders());
  const auto abort = [this] { return checkCancel(); };

  const ai::StartResult start = client.start(body, abort);
  std::string().swap(body);
  if (!start.ok) {
    if (cancelRequested) {
      handleCancelled();
    } else if (start.httpStatus == 401) {
      fail(tr(STR_AI_FAILED), tr(STR_AI_AUTH_FAILED));
    } else if (start.httpStatus <= 0) {
      fail(tr(STR_AI_FAILED), tr(STR_AI_CONNECTION_FAILED));
    } else if (start.localError) {
      fail(tr(STR_AI_FAILED), tr(STR_AI_INVALID_RESPONSE));
    } else {
      fail(tr(STR_AI_FAILED), start.message.empty() ? tr(STR_AI_CONNECTION_FAILED) : start.message);
    }
    return;
  }

  const uint32_t deadline = millis() + ai::kJobTimeoutMs;
  uint32_t lastProgressRender = millis();
  size_t lastRenderedBytes = received;
  const auto renderProgress = [&] {
    if (received == lastRenderedBytes) return;
    const uint32_t now = millis();
    if (now - lastProgressRender < 1000) return;
    lastRenderedBytes = received;
    lastProgressRender = now;
    requestUpdate(true);
  };
  ai::JobStatus status;
  while (true) {
    if (checkCancel()) {
      client.remove(start.job);
      handleCancelled();
      return;
    }
    status = client.status(start.job, abort);
    if (!status.ok) {
      client.remove(start.job);
      if (cancelRequested) {
        handleCancelled();
      } else if (status.httpStatus == 404) {
        fail(tr(STR_AI_FAILED), tr(STR_AI_JOB_LOST));
      } else if (status.httpStatus <= 0) {
        fail(tr(STR_AI_FAILED), tr(STR_AI_CONNECTION_FAILED));
      } else if (status.localError) {
        fail(tr(STR_AI_FAILED), tr(STR_AI_INVALID_RESPONSE));
      } else {
        fail(tr(STR_AI_FAILED), status.message.empty() ? tr(STR_AI_CONNECTION_FAILED) : status.message);
      }
      return;
    }
    if (status.failed) {
      client.remove(start.job);
      if (status.localError) {
        fail(tr(STR_AI_FAILED), tr(STR_AI_INVALID_RESPONSE));
      } else {
        fail(tr(STR_AI_FAILED), status.message.empty() ? tr(STR_AI_INCOMPLETE_RESPONSE) : status.message);
      }
      return;
    }
    if (status.ready) break;
    if (static_cast<int32_t>(millis() - deadline) >= 0) {
      client.remove(start.job);
      fail(tr(STR_AI_FAILED), tr(STR_AI_TIMEOUT));
      return;
    }
    // Keep Back/Home responsive between status polls. The e-ink status page is
    // refreshed at most once a second; a repaint per poll would dwarf the wait.
    const uint32_t until = millis() + 250;
    while (millis() < until) {
      if (checkCancel()) {
        client.remove(start.job);
        handleCancelled();
        return;
      }
      delay(20);
    }
    renderProgress();
  }

  if (status.bytes == 0) {
    client.remove(start.job);
    fail(tr(STR_AI_FAILED), tr(STR_AI_EMPTY_ANSWER));
    return;
  }
  if (status.bytes > ai::kMaxAnswerBytes) {
    client.remove(start.job);
    fail(tr(STR_AI_FAILED), tr(STR_AI_TOO_LONG));
    return;
  }

  HalFile answer = Storage.open(ANSWER_PATH, O_WRONLY | O_CREAT | O_TRUNC);
  if (!answer) {
    client.remove(start.job);
    fail(tr(STR_AI_FAILED), tr(STR_AI_SD_WRITE_FAILED));
    return;
  }

  uint32_t offset = 0;
  while (offset < status.bytes) {
    if (checkCancel()) {
      answer.close();
      Storage.remove(ANSWER_PATH);
      client.remove(start.job);
      handleCancelled();
      return;
    }
    const uint32_t want = std::min<uint32_t>(ai::kChunkBytes, status.bytes - offset);
    size_t got = 0;
    std::string chunkError;
    if (!client.fetchChunk(start.job, offset, want, answer, got, abort, chunkError) || got == 0) {
      answer.close();
      Storage.remove(ANSWER_PATH);
      client.remove(start.job);
      if (cancelRequested) {
        handleCancelled();
      } else if (chunkError == "SD write failed") {
        fail(tr(STR_AI_FAILED), tr(STR_AI_SD_WRITE_FAILED));
      } else {
        fail(tr(STR_AI_FAILED), tr(STR_AI_INCOMPLETE_RESPONSE));
      }
      return;
    }
    offset += static_cast<uint32_t>(got);
    received = offset;
    renderProgress();
  }
  answer.flush();
  answer.close();
  client.remove(start.job);

  const bool wasValid = conversation.valid();
  if (!wasValid) {
    if (!conversation.startNew(question)) {
      Storage.remove(ANSWER_PATH);
      fail(tr(STR_AI_FAILED), tr(STR_AI_CONVERSATION_FAILED));
      return;
    }
  }
  size_t turnOffset = 0;
  size_t newSize = 0;
  if (!conversation.appendTurnFromFile(question, ANSWER_PATH, status.bytes, turnOffset, newSize)) {
    Storage.remove(ANSWER_PATH);
    if (!wasValid) {
      Storage.remove(conversation.getTxtPath().c_str());
      conversation.discard();
    }
    fail(tr(STR_AI_FAILED), tr(STR_AI_SAVE_FAILED));
    return;
  }
  Storage.remove(ANSWER_PATH);
  if (!wasValid && !conversation.commitSession()) {
    LOG_ERR("AI", "Could not persist the new conversation session");
  }
  // The TXT remains an archive and can still be opened from the file browser,
  // but the chat view is the primary surface.
  if (!conversation.writeStartProgress(turnOffset, newSize)) {
    LOG_ERR("AI", "Could not set the transcript start offset");
  }
  newConversation = false;
  loadLatestChat();
  {
    RenderLock lock(*this);
    state = State::Chat;
    received = 0;
    error.clear();
    detail.clear();
  }
  requestUpdate();
}

void AskAiActivity::handleCancelled() {
  if (cancelHome) {
    onGoHome();
    return;
  }
  if (conversation.valid()) {
    loadLatestChat();
    {
      RenderLock lock(*this);
      state = State::Chat;
      received = 0;
    }
    requestUpdate();
    return;
  }
  finish();
}

bool AskAiActivity::checkCancel() {
  if (cancelRequested) return true;
  mappedInput.update(true);
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
      mappedInput.wasPressed(MappedInputManager::Button::Back) ||
      mappedInput.isPressed(MappedInputManager::Button::Back)) {
    cancelRequested = true;
  }
  if (mappedInput.wasHomeGesture()) {
    cancelHome = true;
    cancelRequested = true;
  }
  return cancelRequested;
}

void AskAiActivity::fail(const std::string& message, const std::string& detailMessage) {
  {
    RenderLock lock(*this);
    state = State::Error;
    error = message;
    detail = detailMessage;
  }
  requestUpdate();
}

void AskAiActivity::loop() {
  if (state == State::Chat) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      finish();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      launchKeyboard();
      return;
    }

    int delta = 0;
    if (mappedInput.wasPressed(MappedInputManager::Button::Up)) delta = -1;
    if (mappedInput.wasPressed(MappedInputManager::Button::Down)) delta = 1;
    const auto swipe = mappedInput.wasSwipe();
    if (swipe == MappedInputManager::SwipeDir::Up) delta = -chatVisibleLines();
    if (swipe == MappedInputManager::SwipeDir::Down) delta = chatVisibleLines();
    if (delta != 0 && !chatLines.empty()) {
      const int visible = chatVisibleLines();
      const int maxScroll = std::max(0, static_cast<int>(chatLines.size()) - visible);
      const int next = std::clamp(chatScrollLine.load() + delta, 0, maxScroll);
      if (next != chatScrollLine.load()) {
        chatScrollLine.store(next);
        requestUpdate();
      }
    }
    return;
  }

  if (state == State::Error) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && !question.empty()) {
      startWifiOrSend();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      if (conversation.valid() || !chatLines.empty()) {
        if (chatLines.empty()) loadLatestChat();
        state = State::Chat;
        requestUpdate();
      } else {
        finish();
      }
    }
  }
}

void AskAiActivity::onExit() {
  Activity::onExit();
  if (wifiTouched && WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    WiFi.mode(WIFI_OFF);
  }
}

int AskAiActivity::chatVisibleLines() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int top = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int bottom = renderer.getScreenHeight() - metrics.buttonHintsHeight;
  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  return std::max(1, (bottom - top) / std::max(1, lineHeight));
}

void AskAiActivity::rebuildChatLines(const std::string& text, const bool toBottom) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth() - metrics.contentSidePadding * 2;
  std::vector<std::string> lines;
  // Wrapping measures SD-font glyphs; hold the render lock, like other
  // activities that touch font data from the main task.
  RenderLock lock(*this);
  if (width > 0) {
    bool capped = false;
    size_t pos = 0;
    while (true) {
      const size_t newline = text.find('\n', pos);
      const size_t end = newline == std::string::npos ? text.size() : newline;
      const std::string segment = text.substr(pos, end - pos);
      if (segment.empty()) {
        lines.emplace_back();
      } else {
        auto wrapped = renderer.wrappedText(UI_10_FONT_ID, segment.c_str(), width, 1000);
        for (auto& line : wrapped) {
          if (lines.size() >= MAX_CHAT_LINES) {
            capped = true;
            break;
          }
          lines.push_back(std::move(line));
        }
      }
      if (capped || newline == std::string::npos) break;
      pos = newline + 1;
    }
    if (capped) lines.push_back("\xE2\x80\xA6");
  }

  chatLines = std::move(lines);
  const int visible = chatVisibleLines();
  const int maxScroll = std::max(0, static_cast<int>(chatLines.size()) - visible);
  chatScrollLine.store(toBottom ? maxScroll : 0);
}

void AskAiActivity::loadChatView(const size_t offset, const size_t end, const bool toBottom) {
  std::string raw;
  bool truncated = false;
  if (!conversation.readTurn(offset, end, CHAT_PREVIEW_BYTES, raw, truncated)) {
    RenderLock lock(*this);
    chatLines.clear();
    chatScrollLine.store(0);
    return;
  }

  std::string display = raw;
  const std::string questionHeader = "[" + std::string(tr(STR_AI_QUESTION)) + "]\n";
  const std::string answerHeader = "[" + std::string(tr(STR_AI_ANSWER)) + "]\n";
  // The window may contain two turns; replace every label, not just the first.
  const auto replaceAll = [](std::string& text, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
      text.replace(pos, from.size(), to);
      pos += to.size();
    }
  };
  replaceAll(display, questionHeader, std::string(tr(STR_AI_QUESTION)) + "\n");
  replaceAll(display, answerHeader, std::string(tr(STR_AI_ANSWER)) + "\n");
  // Fixed markers and older Korean transcripts survive a UI-language change.
  replaceAll(display, ai::transcript::QUESTION_MARKER, std::string(tr(STR_AI_QUESTION)) + "\n");
  replaceAll(display, ai::transcript::ANSWER_MARKER, std::string(tr(STR_AI_ANSWER)) + "\n");
  replaceAll(display, ai::transcript::LEGACY_KOREAN_QUESTION_MARKER, std::string(tr(STR_AI_QUESTION)) + "\n");
  replaceAll(display, ai::transcript::LEGACY_KOREAN_ANSWER_MARKER, std::string(tr(STR_AI_ANSWER)) + "\n");

  display.erase(std::remove(display.begin(), display.end(), '\r'), display.end());
  if (truncated) {
    display += "\n\n";
    display += tr(STR_AI_CHAT_PARTIAL);
  }
  rebuildChatLines(display, toBottom && !truncated);
}

void AskAiActivity::loadLatestChat(const bool toBottom) {
  size_t offset = 0;
  size_t end = 0;
  if (conversation.lastTurn(offset, end, CHAT_PREVIEW_BYTES)) {
    loadChatView(offset, end, toBottom);
    return;
  }
  RenderLock lock(*this);
  chatLines.clear();
  chatScrollLine.store(0);
}

void AskAiActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_ASK_AI));

  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  int y = pageHeight / 3;

  if (state == State::Sending) {
    renderer.drawCenteredText(UI_10_FONT_ID, y, tr(STR_AI_SENDING), true, EpdFontFamily::BOLD);
    y += lineHeight + metrics.verticalSpacing;
    char receivedText[48];
    snprintf(receivedText, sizeof(receivedText), tr(STR_AI_RECEIVED), static_cast<unsigned>(received));
    renderer.drawCenteredText(UI_10_FONT_ID, y, receivedText);
    y += lineHeight + metrics.verticalSpacing * 2;
    renderer.drawCenteredText(SMALL_FONT_ID, y, tr(STR_BACK));
  } else if (state == State::Error) {
    renderer.drawCenteredText(UI_10_FONT_ID, y, error.c_str(), true, EpdFontFamily::BOLD);
    y += lineHeight + metrics.verticalSpacing;
    if (!detail.empty()) {
      const int maxWidth = pageWidth - metrics.contentSidePadding * 2;
      const auto lines = renderer.wrappedText(UI_10_FONT_ID, detail.c_str(), maxWidth, 4);
      for (const auto& line : lines) {
        renderer.drawCenteredText(UI_10_FONT_ID, y, line.c_str());
        y += lineHeight;
      }
    }
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), question.empty() ? "" : tr(STR_RETRY), "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else {
    const int top = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
    const int bottom = pageHeight - metrics.buttonHintsHeight;
    if (chatLines.empty()) {
      renderer.drawCenteredText(UI_10_FONT_ID, (top + bottom) / 2, tr(STR_AI_CHAT_EMPTY));
    } else {
      const int visible = std::max(1, (bottom - top) / std::max(1, lineHeight));
      const int maxScroll = std::max(0, static_cast<int>(chatLines.size()) - visible);
      const int topLine = std::min(chatScrollLine.load(), maxScroll);
      int textY = top;
      const char* const questionLabel = tr(STR_AI_QUESTION);
      const char* const answerLabel = tr(STR_AI_ANSWER);
      for (int i = topLine; i < static_cast<int>(chatLines.size()) && textY + lineHeight <= bottom; ++i) {
        if (!chatLines[i].empty()) {
          const bool label = chatLines[i] == questionLabel || chatLines[i] == answerLabel;
          renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, textY, chatLines[i].c_str(), true,
                            label ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
        }
        textY += lineHeight;
      }
    }
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_AI_ASK_AGAIN), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }

  renderer.displayBuffer();
}
