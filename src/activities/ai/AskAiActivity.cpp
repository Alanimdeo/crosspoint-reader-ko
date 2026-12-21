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
  if (!LLM_CONFIG.hasUsableEndpoint()) {
    fail(tr(STR_AI_NOT_CONFIGURED));
    return;
  }

  if (!newConversation) {
    const bool opened = sessionPath.empty() ? conversation.resume() : conversation.open(sessionPath);
    if (opened) {
      if (!sessionPath.empty() && !conversation.commitSession()) {
        LOG_ERR("AI", "Could not persist the selected conversation session");
      }
      std::string taskJobValue;
      std::string taskStatusValue;
      std::string taskQuestionValue;
      if (conversation.loadTask(taskJobValue, taskStatusValue, taskQuestionValue) && !taskJobValue.empty() &&
          taskStatusValue != "done") {
        taskConversation = true;
        taskJob = taskJobValue;
        taskStatus = taskStatusValue;
        taskQuestion = taskQuestionValue;
        question = taskQuestionValue;
        if (taskStatusValue == "downloading") {
          if (conversation.taskTurnComplete()) {
            conversation.saveTask(taskJobValue, "done", taskQuestionValue);
            taskConversation = false;
            taskJob.clear();
            taskQuestion.clear();
            taskStatus = "done";
            loadLatestChat();
            state = State::Chat;
            requestUpdate();
            return;
          }
          size_t offset = 0;
          size_t end = 0;
          if (conversation.lastTurn(offset, end, CHAT_PREVIEW_BYTES) && !conversation.resetTranscript()) {
            taskDetail = tr(STR_AI_SAVE_FAILED);
            state = State::Task;
            requestUpdate();
            return;
          }
        }
        state = State::Task;
        loadLatestChat();
        requestUpdate();
        return;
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
                                                           500, InputType::Text, false, true);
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
    if (taskMode) {
      startTaskWifi();
    } else {
      startWifiOrSend();
    }
  });
}

void AskAiActivity::startWifiOrSend() {
  // WIFI_OFF clears the mode before the queued status event; do not reuse a
  // connected-looking status after the retry disconnect.
  if (WiFi.status() == WL_CONNECTED && WiFi.getMode() != WIFI_MODE_NULL) {
    send();
    return;
  }

  wifiTouched = true;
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

bool AskAiActivity::resolveEndpoint(std::string& endpoint) {
  endpoint = LLM_CONFIG.getEndpoint();
  if (endpoint.empty()) {
    const String gateway = WiFi.gatewayIP().toString();
    if (!ai::buildGatewayEndpoint(gateway.c_str(), endpoint)) {
      LOG_ERR("AI", "No usable Wi-Fi gateway for the automatic backend");
      reconnectOnRetry = true;
      fail(tr(STR_AI_FAILED), tr(STR_AI_NO_GATEWAY));
      return false;
    }
    LOG_DBG("AI", "Using gateway backend %s", endpoint.c_str());
  }
  if (!ai::validEndpoint(endpoint)) {
    fail(tr(STR_AI_NOT_CONFIGURED));
    return false;
  }
  return true;
}

void AskAiActivity::startTaskWifi() {
  reconnectOnRetry = false;
  if (WiFi.status() == WL_CONNECTED && WiFi.getMode() != WIFI_MODE_NULL) {
    submitTask();
    return;
  }
  wifiTouched = true;
  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!wifi) {
    fail(tr(STR_AI_FAILED), tr(STR_MEMORY_ERROR));
    return;
  }
  startActivityForResult(std::move(wifi), [this](const ActivityResult& result) {
    if (result.isCancelled) {
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
      finish();
      return;
    }
    submitTask();
  });
}

void AskAiActivity::submitTask() {
  std::string endpoint;
  if (!resolveEndpoint(endpoint)) return;

  std::string body;
  ai::buildChatRequest(LLM_CONFIG.getModel(), "", question, body, LLM_CONFIG.getAutoAccept(), true);
  {
    RenderLock lock(*this);
    state = State::Sending;
    received = 0;
  }
  requestUpdateAndWait();
  if (auto* fontCache = renderer.getFontCacheManager()) fontCache->releaseSdFontCaches();
  const size_t needed = static_cast<size_t>(HttpDownloader::MIN_TLS_FREE_HEAP) + body.size() + 4096;
  if (ESP.getFreeHeap() < needed || ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    fail(tr(STR_AI_FAILED), tr(STR_MEMORY_ERROR));
    return;
  }
  WifiPowerSaveGuard psGuard;
  ai::LlmClient client(std::move(endpoint), LLM_CONFIG.getApiKey(), LLM_CONFIG.getHeaders());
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

  client.close();
  if (!conversation.startTask(question)) {
    client.remove(start.job);
    fail(tr(STR_AI_FAILED), tr(STR_AI_CONVERSATION_FAILED));
    return;
  }
  if (!conversation.commitSession() || !conversation.saveTask(start.job, "running", question)) {
    client.remove(start.job);
    Storage.remove(conversation.getTxtPath().c_str());
    if (!conversation.getTaskPath().empty()) Storage.remove(conversation.getTaskPath().c_str());
    conversation.discard();
    LLM_CONFIG.clearSession();
    LLM_CONFIG.saveToFile();
    fail(tr(STR_AI_FAILED), tr(STR_AI_SAVE_FAILED));
    return;
  }
  taskJob = start.job;
  taskStatus = "running";
  taskQuestion = question;
  finish();
}

void AskAiActivity::startTaskCheckWifi() {
  reconnectOnRetry = false;
  if (WiFi.status() == WL_CONNECTED && WiFi.getMode() != WIFI_MODE_NULL) {
    checkTask();
    return;
  }
  wifiTouched = true;
  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!wifi) {
    taskDetail = tr(STR_MEMORY_ERROR);
    state = State::Task;
    requestUpdate();
    return;
  }
  startActivityForResult(std::move(wifi), [this](const ActivityResult& result) {
    if (result.isCancelled) {
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
      state = State::Task;
      requestUpdate();
      return;
    }
    checkTask();
  });
}

void AskAiActivity::checkTask() {
  if (taskJob.empty()) {
    taskStatus = "failed";
    taskDetail = tr(STR_AI_JOB_LOST);
    state = State::Task;
    requestUpdate();
    return;
  }
  if (taskStatus == "downloading") {
    if (conversation.taskTurnComplete()) {
      conversation.saveTask(taskJob, "done", taskQuestion);
      taskConversation = false;
      taskJob.clear();
      taskQuestion.clear();
      taskStatus = "done";
      loadLatestChat();
      state = State::Chat;
      requestUpdate();
      return;
    }
    // lastTurn() reads up to a 32 KB tail; only its boolean result is used
    // here, so fail soft on low heap instead of aborting inside that allocation.
    if (ESP.getFreeHeap() < 40960 || ESP.getMaxAllocHeap() < 32768) {
      taskDetail = tr(STR_MEMORY_ERROR);
      state = State::Task;
      requestUpdate();
      return;
    }
    size_t offset = 0;
    size_t end = 0;
    if (conversation.lastTurn(offset, end, CHAT_PREVIEW_BYTES) && !conversation.resetTranscript()) {
      taskDetail = tr(STR_AI_SAVE_FAILED);
      state = State::Task;
      requestUpdate();
      return;
    }
  }

  std::string endpoint = LLM_CONFIG.getEndpoint();
  if (endpoint.empty()) {
    const String gateway = WiFi.gatewayIP().toString();
    if (!ai::buildGatewayEndpoint(gateway.c_str(), endpoint)) {
      reconnectOnRetry = true;
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
      taskDetail = tr(STR_AI_NO_GATEWAY);
      state = State::Task;
      requestUpdate();
      return;
    }
  }
  if (!ai::validEndpoint(endpoint)) {
    taskDetail = tr(STR_AI_NOT_CONFIGURED);
    state = State::Task;
    requestUpdate();
    return;
  }

  {
    RenderLock lock(*this);
    std::vector<std::string>().swap(chatLines);
    taskDetail = tr(STR_AI_TASK_CHECKING);
    state = State::Task;
  }
  requestUpdateAndWait();
  if (auto* fontCache = renderer.getFontCacheManager()) fontCache->releaseSdFontCaches();
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP + 8192 ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    {
      RenderLock lock(*this);
      taskDetail = tr(STR_MEMORY_ERROR);
      state = State::Task;
    }
    requestUpdate();
    return;
  }

  WifiPowerSaveGuard psGuard;
  ai::LlmClient client(std::move(endpoint), LLM_CONFIG.getApiKey(), LLM_CONFIG.getHeaders());
  const auto abort = [this] { return checkCancel(); };
  const ai::JobStatus status = client.status(taskJob, abort);
  if (cancelRequested) {
    client.close();
    const bool wasHome = cancelHome;
    cancelRequested = false;
    cancelHome = false;
    taskDetail.clear();
    state = State::Task;
    requestUpdate();
    if (wasHome) onGoHome();
    return;
  }

  if (!status.ok) {
    client.close();
    if (status.httpStatus == 404) {
      taskStatus = "failed";
      taskDetail = tr(STR_AI_JOB_LOST);
      conversation.saveTask(taskJob, "failed", taskQuestion);
    } else {
      taskDetail = status.message.empty() ? tr(STR_AI_CONNECTION_FAILED) : status.message;
    }
    state = State::Task;
    requestUpdate();
    return;
  }
  if (status.permission) {
    client.close();
    // Drop a button release left over from the status request before the
    // approval screen starts accepting input.
    mappedInput.update(true);
    delay(20);
    mappedInput.update(true);
    permissionId = status.permissionId;
    permissionAction = status.permissionAction;
    permissionResource = status.permissionResource;
    taskStatus = "permission";
    conversation.saveTask(taskJob, "permission", taskQuestion);
    {
      RenderLock lock(*this);
      state = State::Permission;
      detail.clear();
    }
    requestUpdate();
    return;
  }
  if (status.failed) {
    client.close();
    taskStatus = "failed";
    taskDetail = status.message.empty() ? tr(STR_AI_INCOMPLETE_RESPONSE) : status.message;
    conversation.saveTask(taskJob, "failed", taskQuestion);
    state = State::Task;
    requestUpdate();
    return;
  }
  if (status.ready) {
    if (status.bytes == 0) {
      client.close();
      client.remove(taskJob);
      taskStatus = "failed";
      taskDetail = tr(STR_AI_EMPTY_ANSWER);
      conversation.saveTask(taskJob, "failed", taskQuestion);
      state = State::Task;
      requestUpdate();
      return;
    }
    if (status.bytes > ai::kMaxAnswerBytes) {
      client.close();
      client.remove(taskJob);
      taskStatus = "failed";
      taskDetail = tr(STR_AI_TOO_LONG);
      conversation.saveTask(taskJob, "failed", taskQuestion);
      state = State::Task;
      requestUpdate();
      return;
    }
    client.close();
    if (!conversation.saveTask(taskJob, "downloading", taskQuestion)) {
      taskStatus = "failed";
      taskDetail = tr(STR_AI_SAVE_FAILED);
      state = State::Task;
      requestUpdate();
      return;
    }
    {
      RenderLock lock(*this);
      state = State::Sending;
      received = 0;
    }
    requestUpdateAndWait();
    if (auto* fontCache = renderer.getFontCacheManager()) fontCache->releaseSdFontCaches();
    if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP + 8192 ||
        ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
      taskStatus = "failed";
      taskDetail = tr(STR_MEMORY_ERROR);
      conversation.saveTask(taskJob, "failed", taskQuestion);
      state = State::Task;
      requestUpdate();
      return;
    }

    HalFile answer = Storage.open(ANSWER_PATH, O_WRONLY | O_CREAT | O_TRUNC);
    if (!answer) {
      client.close();
      taskStatus = "failed";
      taskDetail = tr(STR_AI_SD_WRITE_FAILED);
      conversation.saveTask(taskJob, "failed", taskQuestion);
      state = State::Task;
      requestUpdate();
      return;
    }
    const auto chunkAbort = [this] { return checkCancel(); };
    const uint32_t downloadDeadline = millis() + ai::kJobTimeoutMs;
    uint32_t lastProgress = millis();
    uint32_t offset = 0;
    while (offset < status.bytes) {
      if (checkCancel() || static_cast<int32_t>(millis() - downloadDeadline) >= 0) {
        answer.close();
        Storage.remove(ANSWER_PATH);
        client.close();
        const bool wasHome = cancelHome;
        cancelRequested = false;
        cancelHome = false;
        taskStatus = "running";
        taskDetail = static_cast<int32_t>(millis() - downloadDeadline) >= 0 ? tr(STR_AI_TIMEOUT) : "";
        conversation.saveTask(taskJob, "running", taskQuestion);
        state = State::Task;
        requestUpdate();
        if (wasHome) onGoHome();
        return;
      }
      const uint32_t want = std::min<uint32_t>(ai::kChunkBytes, status.bytes - offset);
      size_t got = 0;
      std::string chunkError;
      if (!client.fetchChunk(taskJob, offset, want, answer, got, chunkAbort, chunkError) || got == 0) {
        answer.close();
        Storage.remove(ANSWER_PATH);
        client.close();
        if (cancelRequested) {
          const bool wasHome = cancelHome;
          cancelRequested = false;
          cancelHome = false;
          taskStatus = "running";
          taskDetail.clear();
          conversation.saveTask(taskJob, "running", taskQuestion);
          state = State::Task;
          requestUpdate();
          if (wasHome) onGoHome();
          return;
        }
        if (chunkError == "SD write failed") {
          taskStatus = "failed";
          taskDetail = tr(STR_AI_SD_WRITE_FAILED);
          conversation.saveTask(taskJob, "failed", taskQuestion);
        } else {
          // The proxy still has the ready answer; keep the task recoverable.
          taskStatus = "downloading";
          taskDetail = tr(STR_AI_INCOMPLETE_RESPONSE);
          conversation.saveTask(taskJob, "downloading", taskQuestion);
        }
        state = State::Task;
        requestUpdate();
        return;
      }
      offset += static_cast<uint32_t>(got);
      received = offset;
      if (millis() - lastProgress >= 1000) {
        lastProgress = millis();
        requestUpdate(true);
      }
    }
    answer.flush();
    answer.close();
    client.close();

    size_t turnOffset = 0;
    size_t newSize = 0;
    if (!conversation.appendTurnFromFile(taskQuestion, ANSWER_PATH, status.bytes, turnOffset, newSize, true)) {
      Storage.remove(ANSWER_PATH);
      taskStatus = "failed";
      taskDetail = tr(STR_AI_SAVE_FAILED);
      conversation.saveTask(taskJob, "failed", taskQuestion);
      state = State::Task;
      requestUpdate();
      return;
    }
    Storage.remove(ANSWER_PATH);
    const bool saved = conversation.saveTask(taskJob, "done", taskQuestion);
    if (saved) {
      client.remove(taskJob);
    } else {
      LOG_ERR("AI", "Could not persist the completed task status");
    }
    if (!conversation.writeStartProgress(turnOffset, newSize)) {
      LOG_ERR("AI", "Could not set the transcript start offset");
    }
    taskStatus = "done";
    newConversation = false;
    taskConversation = false;
    taskJob.clear();
    taskQuestion.clear();
    loadLatestChat();
    state = State::Chat;
    received = 0;
    requestUpdate();
    return;
  }

  client.close();
  taskStatus = "running";
  taskDetail.clear();
  conversation.saveTask(taskJob, "running", taskQuestion);
  state = State::Task;
  requestUpdate();
}

void AskAiActivity::replyTaskPermission(const bool approve) {
  std::string endpoint = LLM_CONFIG.getEndpoint();
  if (endpoint.empty()) {
    const String gateway = WiFi.gatewayIP().toString();
    if (!ai::buildGatewayEndpoint(gateway.c_str(), endpoint)) {
      taskDetail = tr(STR_AI_NO_GATEWAY);
      state = State::Task;
      requestUpdate();
      return;
    }
  }
  if (!ai::validEndpoint(endpoint)) {
    taskDetail = tr(STR_AI_NOT_CONFIGURED);
    state = State::Task;
    requestUpdate();
    return;
  }
  if (auto* fontCache = renderer.getFontCacheManager()) fontCache->releaseSdFontCaches();
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP + 8192 ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    taskDetail = tr(STR_MEMORY_ERROR);
    state = State::Task;
    requestUpdate();
    return;
  }

  WifiPowerSaveGuard psGuard;
  ai::LlmClient client(std::move(endpoint), LLM_CONFIG.getApiKey(), LLM_CONFIG.getHeaders());
  const auto abort = [this] { return checkCancel(); };
  const bool replied = client.replyPermission(taskJob, permissionId, approve ? "once" : "reject", abort);
  client.close();
  if (cancelRequested) {
    const bool wasHome = cancelHome;
    cancelRequested = false;
    cancelHome = false;
    taskDetail.clear();
    state = State::Task;
    requestUpdate();
    if (wasHome) onGoHome();
    return;
  }
  if (!replied) {
    taskDetail = tr(STR_AI_CONNECTION_FAILED);
    state = State::Task;
    requestUpdate();
    return;
  }
  {
    RenderLock lock(*this);
    permissionId.clear();
    permissionAction.clear();
    permissionResource.clear();
    taskStatus = "running";
    taskDetail = tr(STR_AI_TASK_RUNNING);
    state = State::Task;
  }
  conversation.saveTask(taskJob, "running", taskQuestion);
  requestUpdate();
}

void AskAiActivity::send() {
  // wifiTouched is recorded by the Wi-Fi entry points (startWifiOrSend and the
  // task Wi-Fi starters) only when this activity actually powered the radio;
  // a pre-existing Wi-Fi session must survive onExit.
  reconnectOnRetry = false;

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
  // Context parsing and the request body allocate before the TLS floor check:
  // the context tail, its selected output, and the body built from them peak
  // together. Reserve that worst case so a low-heap entry fails with the error
  // screen rather than aborting inside an allocation.
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP + 24576 ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("AI", "Low heap before context: free=%u max=%u", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    fail(tr(STR_AI_FAILED), tr(STR_MEMORY_ERROR));
    return;
  }

  // An empty backend URL follows the DHCP gateway, so a hotspot subnet change
  // needs no settings edit. Resolve it after Wi-Fi is up, not at config load.
  std::string endpoint;
  if (!resolveEndpoint(endpoint)) return;

  std::string context;
  if (conversation.valid()) conversation.context(context);

  std::string body;
  ai::buildChatRequest(LLM_CONFIG.getModel(), context, question, body, LLM_CONFIG.getAutoAccept());

  const size_t needed = static_cast<size_t>(HttpDownloader::MIN_TLS_FREE_HEAP) + body.size() + 4096;
  if (ESP.getFreeHeap() < needed || ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("AI", "Low heap for request: free=%u max=%u needed=%u", ESP.getFreeHeap(), ESP.getMaxAllocHeap(),
            static_cast<unsigned>(needed));
    fail(tr(STR_AI_FAILED), tr(STR_MEMORY_ERROR));
    return;
  }
  std::string().swap(context);

  Storage.remove(ANSWER_PATH);
  ai::LlmClient client(std::move(endpoint), LLM_CONFIG.getApiKey(), LLM_CONFIG.getHeaders());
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
    if (status.permission) {
      // Approval prompts belong to the asynchronous task UI. A normal chat
      // must not block the main loop while a person reads a shell command.
      client.close();
      client.remove(start.job);
      fail(tr(STR_AI_FAILED), tr(STR_AI_APPROVAL_TASK_ONLY));
      return;
    }
    if (status.failed) {
      client.remove(start.job);
      if (status.localError) {
        fail(tr(STR_AI_FAILED), tr(STR_AI_INVALID_RESPONSE));
      } else if (status.message.find("tool approval required") != std::string::npos) {
        fail(tr(STR_AI_FAILED), tr(STR_AI_APPROVAL_TASK_ONLY));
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
    {
      RenderLock lock(*this);
      received = offset;
    }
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
  if (state == State::Permission) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      replyTaskPermission(true);
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      replyTaskPermission(false);
      return;
    }
    if (mappedInput.wasHomeGesture()) {
      onGoHome();
      return;
    }
    return;
  }

  if (state == State::Task) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      startTaskCheckWifi();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      finish();
      return;
    }
    if (mappedInput.wasHomeGesture()) {
      onGoHome();
      return;
    }
    return;
  }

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
      if (reconnectOnRetry && (taskMode || taskConversation)) {
        reconnectOnRetry = false;
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
      }
      if (taskMode) {
        startTaskWifi();
        return;
      }
      if (taskConversation) {
        startTaskCheckWifi();
        return;
      }
      if (reconnectOnRetry) {
        reconnectOnRetry = false;
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
      }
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
        if (lines.size() >= MAX_CHAT_LINES) {
          capped = true;
          break;
        }
        lines.emplace_back();
      } else {
        // Budget the wrap by the lines still available, so one long paragraph
        // cannot allocate far past the chat cap before the cap is applied.
        const size_t remaining = MAX_CHAT_LINES - lines.size();
        if (remaining == 0) {
          capped = true;
          break;
        }
        auto wrapped = renderer.wrappedText(UI_10_FONT_ID, segment.c_str(), width, static_cast<int>(remaining));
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
  replaceAll(display, ai::transcript::TASK_END_MARKER, "");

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
  } else if (state == State::Permission) {
    renderer.drawCenteredText(UI_10_FONT_ID, y, tr(STR_AI_APPROVAL_NEEDED), true, EpdFontFamily::BOLD);
    y += lineHeight + metrics.verticalSpacing;
    std::string request = permissionAction;
    if (!permissionResource.empty()) {
      if (!request.empty()) request += ": ";
      request += permissionResource;
    }
    if (!request.empty()) {
      const int maxWidth = pageWidth - metrics.contentSidePadding * 2;
      const auto lines = renderer.wrappedText(UI_10_FONT_ID, request.c_str(), maxWidth, 5);
      for (const auto& line : lines) {
        renderer.drawCenteredText(UI_10_FONT_ID, y, line.c_str());
        y += lineHeight;
      }
    }
    const auto labels = mappedInput.mapLabels(tr(STR_AI_REJECT), tr(STR_AI_APPROVE), "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (state == State::Task) {
    const int maxWidth = pageWidth - metrics.contentSidePadding * 2;
    if (!taskQuestion.empty()) {
      const auto questionLines = renderer.wrappedText(UI_10_FONT_ID, taskQuestion.c_str(), maxWidth, 4);
      for (const auto& line : questionLines) {
        renderer.drawCenteredText(UI_10_FONT_ID, y, line.c_str());
        y += lineHeight;
      }
      y += metrics.verticalSpacing;
    }
    const char* statusLabel = tr(STR_AI_TASK_RUNNING);
    if (taskStatus == "permission") {
      statusLabel = tr(STR_AI_TASK_PERMISSION);
    } else if (taskStatus == "done") {
      statusLabel = tr(STR_AI_TASK_DONE);
    } else if (taskStatus == "failed") {
      statusLabel = tr(STR_AI_TASK_FAILED);
    }
    renderer.drawCenteredText(UI_10_FONT_ID, y, statusLabel, true, EpdFontFamily::BOLD);
    y += lineHeight + metrics.verticalSpacing;
    if (!taskDetail.empty()) {
      const auto detailLines = renderer.wrappedText(UI_10_FONT_ID, taskDetail.c_str(), maxWidth, 4);
      for (const auto& line : detailLines) {
        renderer.drawCenteredText(UI_10_FONT_ID, y, line.c_str());
        y += lineHeight;
      }
    }
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_AI_TASK_CHECK), "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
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
