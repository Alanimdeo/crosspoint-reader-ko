#include "LlmClient.h"

#include <ArduinoJson.h>
#include <Logging.h>

#include <algorithm>
#include <cctype>
#include <cstring>

#include "LlmConfig.h"
#include "LlmProtocol.h"

namespace ai {
namespace {

bool isStandardHeader(const std::string& name) {
  std::string lower = name;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return lower == "content-type" || lower == "content-length" || lower == "authorization" || lower == "accept" ||
         lower == "user-agent" || lower == "host" || lower == "connection";
}

std::string shortError(std::string text) {
  truncateUtf8InPlace(text, 180, false);
  trimToUtf8End(text);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r')) text.pop_back();
  return text;
}

bool safeHeaderText(const std::string& text) { return text.find_first_of("\r\n") == std::string::npos; }

// Control responses are a job id or a status document; cap them so a broken or
// hostile backend cannot grow the keep-alive buffer without bound.
constexpr size_t kMaxControlResponseBytes = 4096;

bool appendControl(const uint8_t* data, const size_t length, std::string& out) {
  if (out.size() + length > kMaxControlResponseBytes) return false;
  out.append(reinterpret_cast<const char*>(data), length);
  return true;
}

}  // namespace

LlmClient::LlmClient(std::string endpoint, std::string token, std::span<const HttpHeader> headers)
    : token_(std::move(token)), headers_(headers.begin(), headers.end()) {
  while (!endpoint.empty() && endpoint.back() == '/') endpoint.pop_back();
  apiBase_ = std::move(endpoint);
  if (apiBase_.size() < 3 || apiBase_.compare(apiBase_.size() - 3, 3, "/v1") != 0) {
    apiBase_ += "/v1";
  }
}

std::string LlmClient::askUrl() const { return apiBase_ + "/ask"; }

std::string LlmClient::jobUrl(const std::string& job) const { return apiBase_ + "/jobs/" + job; }

std::string LlmClient::chunkUrl(const std::string& job, const uint32_t offset, const uint32_t length) const {
  return jobUrl(job) + "/chunk?offset=" + std::to_string(offset) + "&len=" + std::to_string(length);
}

bool LlmClient::prepare(const std::string& url, const std::function<bool()>& shouldAbort, std::string& error,
                        const uint32_t connectTimeoutMs, const uint32_t readTimeoutMs) {
  http_.setUserAgent("CrossPoint-ESP32-" CROSSPOINT_VERSION);
  http_.setInsecure();
  http_.setFollowRedirects(0);
  http_.setTimeout(connectTimeoutMs);
  if (!http_.begin(url)) {
    error = "invalid backend URL";
    return false;
  }
  if (!http_.connect(shouldAbort)) {
    error = http_.aborted() || (shouldAbort && shouldAbort()) ? "cancelled" : "connection failed";
    return false;
  }
  http_.setTimeout(readTimeoutMs);
  http_.addHeader("Accept", "application/json, application/octet-stream");
  if (!token_.empty() && safeHeaderText(token_)) http_.addHeader("Authorization", "Bearer " + token_);
  for (const auto& header : headers_) {
    if (header.name.empty() || !safeHeaderText(header.name) || !safeHeaderText(header.value)) continue;
    if (isStandardHeader(header.name)) continue;
    http_.addHeader(header.name, header.value);
  }
  return true;
}

StartResult LlmClient::start(const std::string& body, const std::function<bool()>& shouldAbort) {
  StartResult result;
  std::string error;
  if (!prepare(askUrl(), shouldAbort, error, kConnectTimeoutMs, kControlTimeoutMs)) {
    result.localError = true;
    result.message = std::move(error);
    return result;
  }
  http_.addHeader("Content-Type", "application/json");
  std::string response;
  const int status = http_.sendRequest(
      "POST", reinterpret_cast<const uint8_t*>(body.data()), body.size(),
      [&response](const uint8_t* data, const size_t length) { return appendControl(data, length, response); },
      shouldAbort);
  result.httpStatus = status;
  if (status < 200 || status >= 300) {
    result.localError = false;
    result.message = response.empty() ? "" : errorFromBody(response);
    return result;
  }

  JsonDocument doc;
  if (deserializeJson(doc, response) != DeserializationError::Ok) {
    result.localError = true;
    result.message = "invalid backend response";
    return result;
  }
  const char* job = doc["job"] | "";
  if (*job == '\0') {
    result.localError = true;
    result.message = "backend did not return a job";
    return result;
  }
  result.ok = true;
  result.job = job;
  return result;
}

JobStatus LlmClient::status(const std::string& job, const std::function<bool()>& shouldAbort) {
  JobStatus result;
  std::string error;
  if (!prepare(jobUrl(job), shouldAbort, error, kConnectTimeoutMs, kControlTimeoutMs)) {
    result.localError = true;
    result.message = std::move(error);
    return result;
  }
  std::string response;
  const int status =
      http_.GET([&response](const uint8_t* data, const size_t length) { return appendControl(data, length, response); },
                shouldAbort);
  result.httpStatus = status;
  if (status == 404) {
    result.localError = true;
    result.message = "no such job";
    return result;
  }
  if (status != 200) {
    result.localError = false;
    result.message = response.empty() ? "" : errorFromBody(response);
    return result;
  }

  JsonDocument doc;
  if (deserializeJson(doc, response) != DeserializationError::Ok) {
    result.localError = true;
    result.message = "invalid backend response";
    return result;
  }
  const char* permissionId = doc["permission"]["id"] | "";
  if (*permissionId != '\0') {
    result.ok = true;
    result.permission = true;
    result.permissionId = permissionId;
    result.permissionAction = static_cast<const char*>(doc["permission"]["action"] | "");
    result.permissionResource = static_cast<const char*>(doc["permission"]["resource"] | "");
    return result;
  }
  const char* state = doc["status"] | "";
  if (strcmp(state, "ready") == 0) {
    result.ok = true;
    result.ready = true;
    result.bytes = doc["bytes"] | 0U;
    return result;
  }
  if (strcmp(state, "error") == 0) {
    result.ok = true;
    result.failed = true;
    const char* message = doc["message"] | "";
    if (*message != '\0') {
      result.message = shortError(message);
    } else {
      result.localError = true;
    }
    return result;
  }
  if (strcmp(state, "pending") == 0) {
    result.ok = true;
    return result;
  }
  result.localError = true;
  result.message = "invalid backend status";
  return result;
}

bool LlmClient::replyPermission(const std::string& job, const std::string& requestId, const char* decision,
                                const std::function<bool()>& shouldAbort) {
  if (requestId.empty() ||
      (strcmp(decision, "once") != 0 && strcmp(decision, "always") != 0 && strcmp(decision, "reject") != 0)) {
    return false;
  }
  std::string error;
  if (!prepare(jobUrl(job) + "/permission", shouldAbort, error, kConnectTimeoutMs, kControlTimeoutMs)) {
    return false;
  }
  // The request id is generated by the proxy (URL-safe) and the decision is a
  // fixed token, so no JSON escaping of user input is needed here.
  std::string body = "{\"requestId\":\"";
  body += requestId;
  body += "\",\"decision\":\"";
  body += decision;
  body += "\"}";
  http_.addHeader("Content-Type", "application/json");
  std::string response;
  const int status = http_.sendRequest(
      "POST", reinterpret_cast<const uint8_t*>(body.data()), body.size(),
      [&response](const uint8_t* data, const size_t length) { return appendControl(data, length, response); },
      shouldAbort);
  http_.end();
  return status == 204 || status == 200;
}

bool LlmClient::models(std::vector<ModelInfo>& out, std::string& error) {
  out.clear();
  if (!prepare(apiBase_ + "/models", nullptr, error, 2500, 2500)) {
    http_.end();
    return false;
  }
  constexpr size_t kMaxModelsResponseBytes = 12 * 1024;
  std::string response;
  response.reserve(4096);
  const int status = http_.GET(
      [&response](const uint8_t* data, const size_t length) {
        if (response.size() + length > kMaxModelsResponseBytes) return false;
        response.append(reinterpret_cast<const char*>(data), length);
        return true;
      },
      nullptr);
  http_.end();
  if (status != 200) {
    error = "model list unavailable";
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, response) != DeserializationError::Ok) {
    error = "invalid model list";
    return false;
  }
  JsonArrayConst list = doc["models"].as<JsonArrayConst>();
  if (list.isNull()) {
    error = "invalid model list";
    return false;
  }
  out.reserve(std::min<size_t>(list.size(), 40));
  for (JsonObjectConst item : list) {
    if (out.size() >= 40) break;
    const char* id = item["id"] | "";
    if (*id == '\0') continue;
    const char* name = item["name"] | "";
    ModelInfo info;
    info.id = id;
    info.name = *name == '\0' ? id : name;
    if (info.id.size() > LlmConfig::MAX_MODEL) continue;
    if (info.name.size() > LlmConfig::MAX_MODEL) info.name = truncateUtf8(info.name, LlmConfig::MAX_MODEL, false);
    out.push_back(std::move(info));
  }
  if (out.empty()) {
    error = "no models";
    return false;
  }
  return true;
}

bool LlmClient::fetchChunk(const std::string& job, const uint32_t offset, const uint32_t length, HalFile& out,
                           size_t& received, const std::function<bool()>& shouldAbort, std::string& error) {
  received = 0;
  if (!prepare(chunkUrl(job, offset, length), shouldAbort, error)) return false;

  size_t written = 0;
  bool writeFailed = false;
  bool tooLarge = false;
  const int status = http_.GET(
      [&](const uint8_t* data, const size_t count) {
        if (written + count > length) {
          tooLarge = true;
          return false;
        }
        if (out.write(data, count) != count) {
          writeFailed = true;
          return false;
        }
        written += count;
        return true;
      },
      shouldAbort);

  if (writeFailed) {
    error = "SD write failed";
    return false;
  }
  if (tooLarge) {
    error = "invalid chunk";
    return false;
  }
  if (status != 200) {
    error = "backend error";
    return false;
  }
  if (http_.aborted()) {
    error = "cancelled";
    return false;
  }
  if (!http_.responseComplete() || written == 0) {
    error = "incomplete chunk";
    return false;
  }
  received = written;
  return true;
}

void LlmClient::close() { http_.end(); }

void LlmClient::remove(const std::string& job) {
  std::string error;
  // Best-effort cleanup: a failed/unreachable backend must not stretch the
  // Back path. Close the TLS session afterwards so the transcript append that
  // follows works without wolfSSL's working set still allocated.
  if (!prepare(jobUrl(job), nullptr, error, kCleanupTimeoutMs, kCleanupTimeoutMs)) {
    http_.end();
    return;
  }
  http_.sendRequest("DELETE", nullptr, 0, [](const uint8_t*, size_t) { return true; }, nullptr);
  http_.end();
}

std::string LlmClient::errorFromBody(const std::string& body) {
  if (body.empty()) return "backend error";

  JsonDocument filter;
  filter["error"]["message"] = true;
  filter["message"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, body, DeserializationOption::Filter(filter)) == DeserializationError::Ok) {
    const char* message = doc["error"]["message"] | "";
    if (*message == '\0') message = doc["message"] | "";
    if (*message != '\0') return shortError(message);
  }
  return shortError(body.substr(0, 180));
}

}  // namespace ai
