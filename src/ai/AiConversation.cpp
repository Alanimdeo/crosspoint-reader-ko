#include "AiConversation.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Txt.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "LlmConfig.h"
#include "LlmProtocol.h"
#include "activities/reader/ProgressFile.h"
#include "util/StringUtils.h"

namespace ai {
namespace {
constexpr char AI_DIR[] = "/ai";
constexpr char AI_CACHE_DIR[] = "/.crosspoint/ai";
constexpr size_t kContextTailBytes = 6144;
constexpr size_t kContextMessages = 4;  // two Q&A turns
constexpr size_t kContextAnswerBytes = 2048;

bool ensureDirs() {
  if (!Storage.exists(AI_DIR) && !Storage.mkdir(AI_DIR)) return false;
  if (!Storage.exists(AI_CACHE_DIR) && !Storage.mkdir(AI_CACHE_DIR, true)) return false;
  return true;
}

unsigned highestIndexIn(const char* dir) {
  unsigned highest = 0;
  const auto files = Storage.listFiles(dir);
  for (const auto& file : files) {
    const char* name = file.c_str();
    if (name[0] != 'a' || name[1] != 'i' || name[2] != '-') continue;
    char* end = nullptr;
    const unsigned value = strtoul(name + 3, &end, 10);
    if (end == name + 3) continue;
    highest = std::max(highest, value);
  }
  return highest;
}

// The TXT path is the session identity. Scan both directories so a deleted TXT
// cannot make a new conversation inherit the old context file, and skip an
// index whose context exists even when the directory listing cap hid it.
unsigned nextIndex() {
  unsigned index = std::max(highestIndexIn(AI_DIR), highestIndexIn(AI_CACHE_DIR)) + 1;
  while (true) {
    char ctx[96];
    snprintf(ctx, sizeof(ctx), "%s/ai-%04u.ctx.jsonl", AI_CACHE_DIR, index);
    if (!Storage.exists(ctx)) break;
    ++index;
  }
  return index;
}

std::string deriveCtxPath(const std::string& txtPath) {
  const size_t slash = txtPath.rfind('/');
  const std::string name = slash == std::string::npos ? txtPath : txtPath.substr(slash + 1);
  if (name.size() < 4 || name.compare(0, 3, "ai-") != 0) return {};

  char* end = nullptr;
  const unsigned index = strtoul(name.c_str() + 3, &end, 10);
  if (end == name.c_str() + 3) return {};

  char ctx[96];
  snprintf(ctx, sizeof(ctx), "%s/ai-%04u.ctx.jsonl", AI_CACHE_DIR, index);
  return ctx;
}

std::string deriveTaskPath(const std::string& txtPath) {
  const size_t slash = txtPath.rfind('/');
  const std::string name = slash == std::string::npos ? txtPath : txtPath.substr(slash + 1);
  if (name.size() < 4 || name.compare(0, 3, "ai-") != 0) return {};

  char* end = nullptr;
  const unsigned index = strtoul(name.c_str() + 3, &end, 10);
  if (end == name.c_str() + 3) return {};

  char task[96];
  snprintf(task, sizeof(task), "%s/ai-%04u.task.json", AI_DIR, index);
  return task;
}

bool readTaskFile(const std::string& path, std::string& job, std::string& status, std::string& question) {
  job.clear();
  status.clear();
  question.clear();
  if (path.empty()) return false;
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) return false;
  const size_t size = file.size();
  if (size == 0 || size > 4096) {
    file.close();
    return false;
  }
  std::string text;
  text.resize(size);
  const int got = file.read(&text[0], size);
  file.close();
  if (got <= 0) return false;
  text.resize(static_cast<size_t>(got));

  JsonDocument doc;
  if (deserializeJson(doc, text) != DeserializationError::Ok) return false;
  job = doc["job"] | "";
  status = doc["status"] | "";
  question = doc["question"] | "";
  if (job.empty() || status.empty()) return false;
  return true;
}

bool writeTaskFile(const std::string& path, const std::string& job, const char* status, const std::string& question) {
  if (path.empty() || job.empty() || status == nullptr || *status == '\0') return false;
  JsonDocument doc;
  doc["job"] = job;
  doc["status"] = status;
  std::string clipped = truncateUtf8(question, 500, false);
  doc["question"] = clipped;
  String out;
  serializeJson(doc, out);

  const std::string tmp = path + ".tmp";
  HalFile file = Storage.open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return false;
  const bool ok = file.write(reinterpret_cast<const uint8_t*>(out.c_str()), out.length()) == out.length();
  file.close();
  if (!ok) {
    Storage.remove(tmp.c_str());
    return false;
  }
  if (!Storage.rename(tmp.c_str(), path.c_str())) {
    Storage.remove(path.c_str());
    if (!Storage.rename(tmp.c_str(), path.c_str())) {
      Storage.remove(tmp.c_str());
      return false;
    }
  }
  return true;
}

bool writeAll(HalFile& file, const std::string& text) {
  if (text.empty()) return true;
  return file.write(reinterpret_cast<const uint8_t*>(text.data()), text.size()) == text.size();
}

std::string bracketLine(const char* label) { return std::string("[") + label + "]\n"; }

}  // namespace

bool Conversation::startNew(const std::string& question) {
  if (!ensureDirs()) return false;

  const unsigned index = nextIndex();
  const std::string stem = StringUtils::sanitizeFilename(question, 48);
  char base[80];
  snprintf(base, sizeof(base), "ai-%04u %s", index, stem.c_str());
  txtPath = std::string(AI_DIR) + "/" + base + ".txt";
  ctxPath = deriveCtxPath(txtPath);
  taskPath = deriveTaskPath(txtPath);

  if (txtPath.size() > LlmConfig::MAX_SESSION_PATH || ctxPath.empty() || ctxPath.size() > LlmConfig::MAX_SESSION_PATH ||
      taskPath.empty() || taskPath.size() > LlmConfig::MAX_SESSION_PATH) {
    LOG_ERR("AI", "Conversation path too long");
    txtPath.clear();
    ctxPath.clear();
    taskPath.clear();
    return false;
  }
  return true;
}

bool Conversation::commitSession() {
  if (!valid()) return false;
  LLM_CONFIG.setSession(txtPath);
  return LLM_CONFIG.saveToFile();
}

void Conversation::discard() {
  txtPath.clear();
  ctxPath.clear();
  taskPath.clear();
}

bool Conversation::open(const std::string& path) {
  txtPath.clear();
  ctxPath.clear();
  taskPath.clear();
  if (path.empty() || !Storage.exists(path.c_str())) return false;
  txtPath = path;
  ctxPath = deriveCtxPath(txtPath);
  taskPath = deriveTaskPath(txtPath);
  if (!ctxPath.empty() && !repairContextTail()) {
    LOG_ERR("AI", "Could not repair the conversation context tail");
  }
  return true;
}

bool Conversation::resume() { return open(LLM_CONFIG.getSessionTxt()); }

bool Conversation::startTask(const std::string& question) {
  if (!startNew(question)) return false;
  if (taskPath.empty()) {
    discard();
    return false;
  }
  HalFile file = Storage.open(txtPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) {
    discard();
    return false;
  }
  file.close();
  return true;
}

bool Conversation::saveTask(const std::string& job, const char* status, const std::string& question) {
  if (!valid()) return false;
  if (taskPath.empty()) taskPath = deriveTaskPath(txtPath);
  return writeTaskFile(taskPath, job, status, question);
}

bool Conversation::loadTask(std::string& job, std::string& status, std::string& question) const {
  const std::string& path = taskPath.empty() ? deriveTaskPath(txtPath) : taskPath;
  return readTaskFile(path, job, status, question);
}

bool Conversation::hasTask() const { return !taskPath.empty() && Storage.exists(taskPath.c_str()); }

bool Conversation::readTaskFor(const std::string& txtPath, std::string& job, std::string& status,
                               std::string& question) {
  return readTaskFile(deriveTaskPath(txtPath), job, status, question);
}

bool Conversation::repairContextTail() {
  if (ctxPath.empty()) return true;

  HalFile file = Storage.open(ctxPath.c_str(), O_RDWR);
  if (!file) return true;  // missing is fine
  const size_t size = file.size();
  if (size == 0) return true;
  if (!file.seek(size - 1)) return false;
  if (file.read() == '\n') return true;

  // The last append was cut mid-line. Keep through the previous newline so the
  // next write starts a new JSONL record instead of merging into the partial.
  const size_t window = std::min<size_t>(size, 4096);
  if (!file.seek(size - window)) return false;
  std::string tail;
  tail.resize(window);
  const int got = file.read(&tail[0], tail.size());
  if (got <= 0) return false;
  tail.resize(static_cast<size_t>(got));
  const size_t newline = tail.rfind('\n');
  const size_t keep = newline == std::string::npos ? (size > window ? size - window : 0) : size - window + newline + 1;
  if (!file.truncate(keep)) {
    LOG_ERR("AI", "Could not truncate the partial context tail");
    return false;
  }
  return true;
}

bool Conversation::appendTurnFromFile(const std::string& question, const char* answerPath, const size_t answerSize,
                                      size_t& turnOffset, size_t& newSize, const bool task) {
  if (!valid() || answerSize == 0) return false;
  if (!ensureDirs()) return false;
  if (!ctxPath.empty() && !repairContextTail()) LOG_ERR("AI", "Could not repair the conversation context tail");

  bool isNew = !Storage.exists(txtPath.c_str());
  bool needsNewline = false;
  if (!isNew) {
    HalFile tail;
    if (Storage.openFileForRead("AI", txtPath.c_str(), tail)) {
      const size_t size = tail.size();
      if (size == 0) {
        isNew = true;
      } else if (tail.seek(size - 1)) {
        needsNewline = tail.read() != '\n';
      }
    }
  }
  HalFile txt = Storage.open(txtPath.c_str(), O_WRONLY | O_CREAT | O_APPEND);
  if (!txt) {
    LOG_ERR("AI", "Cannot open conversation transcript: %s", txtPath.c_str());
    return false;
  }

  const size_t startSize = txt.size();
  const auto rollback = [&]() {
    if (!txt.truncate(startSize)) LOG_ERR("AI", "Could not roll back the partial transcript turn");
    return false;
  };

  if (isNew && !writeAll(txt, std::string(tr(STR_AI_TRANSCRIPT)) + "\n\n")) return rollback();
  // A power cut during the previous answer copy can leave a line without its
  // trailing newline; separate it so the new header starts on its own line.
  if (needsNewline && !writeAll(txt, "\n")) return rollback();
  turnOffset = txt.size();
  if (!writeAll(txt, transcript::QUESTION_MARKER)) return rollback();
  if (!writeAll(txt, question)) return rollback();
  if (!writeAll(txt, "\n\n")) return rollback();
  if (!writeAll(txt, transcript::ANSWER_MARKER)) return rollback();

  {
    HalFile answer;
    if (!Storage.openFileForRead("AI", answerPath, answer)) return rollback();
    uint8_t buffer[128];
    size_t copied = 0;
    while (copied < answerSize) {
      const size_t want = std::min(sizeof(buffer), answerSize - copied);
      const int got = answer.read(buffer, want);
      if (got <= 0 || txt.write(buffer, static_cast<size_t>(got)) != static_cast<size_t>(got)) {
        LOG_ERR("AI", "Could not copy the answer into the transcript");
        return rollback();
      }
      copied += static_cast<size_t>(got);
    }
  }

  if (!writeAll(txt, "\n\n")) return rollback();
  if (task && !writeAll(txt, transcript::TASK_END_MARKER)) return rollback();
  txt.flush();
  newSize = txt.size();

  // The context is best-effort: the transcript already has the full answer. A
  // short write is rolled back so the next append starts a clean JSONL line.
  if (!ctxPath.empty()) {
    HalFile ctx = Storage.open(ctxPath.c_str(), O_WRONLY | O_CREAT | O_APPEND);
    if (!ctx) {
      LOG_ERR("AI", "Could not open conversation context");
    } else {
      const size_t ctxOffset = ctx.size();
      std::string contextAnswer;
      contextAnswer.resize(std::min(answerSize, kContextAnswerBytes + 3));
      HalFile answer;
      if (Storage.openFileForRead("AI", answerPath, answer)) {
        const int got = answer.read(&contextAnswer[0], contextAnswer.size());
        if (got > 0) {
          contextAnswer.resize(static_cast<size_t>(got));
          truncateUtf8InPlace(contextAnswer, kContextAnswerBytes, true);
        } else {
          contextAnswer.clear();
        }
      } else {
        contextAnswer.clear();
      }

      std::string context;
      context.reserve(128 + question.size() + contextAnswer.size() * 2);
      context += "{\"role\":\"user\",\"content\":\"";
      appendJsonEscaped(context, question);
      context += "\"}\n{\"role\":\"assistant\",\"content\":\"";
      appendJsonEscaped(context, contextAnswer);
      context += "\"}\n";
      if (!writeAll(ctx, context)) {
        LOG_ERR("AI", "Could not append conversation context");
        if (!ctx.truncate(ctxOffset)) LOG_ERR("AI", "Could not roll back the partial context turn");
      } else {
        ctx.flush();
      }
    }
  }
  return true;
}

bool Conversation::context(std::string& out) const {
  out.clear();
  if (ctxPath.empty()) return false;

  HalFile file;
  if (!Storage.openFileForRead("AI", ctxPath, file)) return false;
  const size_t size = file.size();
  if (size == 0) return false;
  const size_t start = size > kContextTailBytes ? size - kContextTailBytes : 0;
  bool dropFirstPartial = false;
  if (start > 0) {
    if (!file.seek(start - 1)) return false;
    dropFirstPartial = file.read() != '\n';
  }
  if (!file.seek(start)) return false;

  std::string tail;
  tail.resize(size - start);
  const int got = file.read(&tail[0], tail.size());
  if (got <= 0) return false;
  tail.resize(static_cast<size_t>(got));
  return selectContextLines(tail, dropFirstPartial, kContextMessages, out);
}

bool Conversation::taskTurnComplete() const {
  if (!valid()) return false;
  HalFile file;
  if (!Storage.openFileForRead("AI", txtPath.c_str(), file)) return false;
  const size_t size = file.size();
  const size_t markerSize = strlen(transcript::TASK_END_MARKER);
  if (size < markerSize || !file.seek(size - markerSize)) return false;
  char tail[32];
  if (markerSize >= sizeof(tail)) return false;
  const int got = file.read(tail, markerSize);
  return got == static_cast<int>(markerSize) && memcmp(tail, transcript::TASK_END_MARKER, markerSize) == 0;
}

bool Conversation::resetTranscript() {
  if (!valid()) return false;
  HalFile file = Storage.open(txtPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return false;
  file.close();
  return true;
}

bool Conversation::lastTurn(size_t& offset, size_t& end, const size_t maxSpan) const {
  offset = 0;
  end = 0;
  if (!valid()) return false;

  HalFile file;
  if (!Storage.openFileForRead("AI", txtPath.c_str(), file)) return false;
  const size_t size = file.size();
  if (size == 0) return false;
  end = size;

  const size_t window = std::min<size_t>(size, 32768);
  if (!file.seek(size - window)) return false;
  std::string tail;
  tail.resize(window);
  size_t readTotal = 0;
  while (readTotal < window) {
    const int got = file.read(&tail[readTotal], window - readTotal);
    if (got <= 0) break;
    readTotal += static_cast<size_t>(got);
  }
  tail.resize(readTotal);
  const std::string localizedMarker = bracketLine(tr(STR_AI_QUESTION));
  const std::string markers[] = {transcript::QUESTION_MARKER, localizedMarker,
                                 transcript::LEGACY_KOREAN_QUESTION_MARKER};
  const auto findLast = [&](const size_t before) {
    size_t best = std::string::npos;
    for (const auto& marker : markers) {
      const size_t pos = tail.rfind(marker, before);
      if (pos != std::string::npos && (best == std::string::npos || pos > best)) best = pos;
    }
    return best;
  };
  const size_t last = findLast(std::string::npos);
  const size_t previous = (last == std::string::npos || last == 0) ? std::string::npos : findLast(last - 1);
  if (last != std::string::npos) {
    // Show the last two exchanges only when both fit in the chat preview;
    // otherwise keep the current turn so its answer is visible from the start.
    size_t start = last;
    if (previous != std::string::npos) {
      const size_t candidate = size - window + previous;
      if (end - candidate <= maxSpan) start = previous;
    }
    offset = size - window + start;
  } else {
    // The last answer is longer than the search window; show its tail rather
    // than failing to open the chat.
    offset = size > 16384 ? size - 16384 : 0;
  }
  return offset < end;
}

bool Conversation::readTurn(const size_t offset, const size_t end, const size_t maxBytes, std::string& out,
                            bool& truncated) const {
  out.clear();
  truncated = false;
  if (!valid() || maxBytes == 0 || end <= offset) return false;

  HalFile file;
  if (!Storage.openFileForRead("AI", txtPath.c_str(), file)) return false;
  const size_t fileSize = file.size();
  const size_t turnEnd = std::min(end, fileSize);
  if (offset >= turnEnd) return false;
  if (!file.seek(offset)) return false;

  const size_t want = std::min(maxBytes, turnEnd - offset);
  out.resize(want);
  size_t readTotal = 0;
  while (readTotal < want) {
    const int got = file.read(&out[readTotal], want - readTotal);
    if (got <= 0) break;
    readTotal += static_cast<size_t>(got);
  }
  out.resize(readTotal);
  if (out.empty()) return false;
  if (readTotal < turnEnd - offset) {
    trimToUtf8End(out);
    out += "\xE2\x80\xA6";
    truncated = true;
  }
  return true;
}

bool Conversation::writeStartProgress(const size_t offset, const size_t newSize) const {
  if (!valid() || newSize > UINT32_MAX) return false;

  Txt txt(txtPath, "/.crosspoint");
  txt.setupCacheDir();
  if (!ProgressFile::writeTxtStart(txt.getCachePath(), static_cast<uint32_t>(newSize), offset)) {
    LOG_ERR("AI", "Could not set the transcript start offset");
    return false;
  }
  return true;
}

}  // namespace ai
