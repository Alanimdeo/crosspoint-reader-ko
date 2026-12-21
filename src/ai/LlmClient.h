#pragma once

#include <HalStorage.h>
#include <HttpHeader.h>
#include <SecureHttpClient.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace ai {

// The device fetches the answer from the home proxy in small chunks; the full
// answer lives on the server and on the SD card, never in one RAM string.
inline constexpr size_t kChunkBytes = 4096;
// Device-side guard for a misbehaving server; the proxy's AI_MAX_ANSWER_BYTES
// is the authoritative limit. 256 KB is roughly 80 reader pages.
inline constexpr size_t kMaxAnswerBytes = 256 * 1024;
inline constexpr uint32_t kConnectTimeoutMs = 15000;
inline constexpr uint32_t kControlTimeoutMs = 15000;
inline constexpr uint32_t kReadTimeoutMs = 120000;
inline constexpr uint32_t kCleanupTimeoutMs = 3000;
inline constexpr uint32_t kJobTimeoutMs = 180000;

struct StartResult {
  bool ok = false;
  bool localError = false;  // synthesized here; message is not user-facing
  std::string job;
  std::string message;
  int httpStatus = 0;
};

struct JobStatus {
  bool ok = false;
  bool ready = false;
  bool failed = false;
  bool localError = false;  // synthesized here; message is not user-facing
  bool permission = false;
  uint32_t bytes = 0;
  std::string message;
  std::string permissionId;
  std::string permissionAction;
  std::string permissionResource;
  int httpStatus = 0;
};

struct ModelInfo {
  std::string id;
  std::string name;
};

// Talks to the companion proxy in server/ai-proxy:
//   POST <base>/v1/ask              -> {"job": "..."}
//   GET  <base>/v1/jobs/<job>       -> {"status","bytes","message","permission"}
//   GET  <base>/v1/jobs/<job>/chunk -> bytes
//   POST <base>/v1/jobs/<job>/permission -> approve/reject a tool request
//   DELETE <base>/v1/jobs/<job>
//   GET  <base>/v1/models           -> {"models":[...]}
// The transport is deliberately separate from HttpDownloader/pluginhttp: it
// needs a short connect window, a long poll/read deadline, readable backend
// errors, and a keep-alive TLS session across many small requests. Keep the
// insecure/UA posture aligned with HttpDownloader when that changes.
class LlmClient {
 public:
  LlmClient(std::string endpoint, std::string token, std::span<const HttpHeader> headers);

  StartResult start(const std::string& body, const std::function<bool()>& shouldAbort);
  JobStatus status(const std::string& job, const std::function<bool()>& shouldAbort);
  bool replyPermission(const std::string& job, const std::string& requestId, const char* decision,
                       const std::function<bool()>& shouldAbort);
  bool models(std::vector<ModelInfo>& out, std::string& error);
  bool fetchChunk(const std::string& job, uint32_t offset, uint32_t length, HalFile& out, size_t& received,
                  const std::function<bool()>& shouldAbort, std::string& error);
  // Close the keep-alive TLS session before SD/transcript work that competes
  // for the C3 heap. The next request calls prepare() and reconnects.
  void close();
  void remove(const std::string& job);

 private:
  bool prepare(const std::string& url, const std::function<bool()>& shouldAbort, std::string& error,
               uint32_t connectTimeoutMs = kConnectTimeoutMs, uint32_t readTimeoutMs = kReadTimeoutMs);
  std::string askUrl() const;
  std::string jobUrl(const std::string& job) const;
  std::string chunkUrl(const std::string& job, uint32_t offset, uint32_t length) const;
  static std::string errorFromBody(const std::string& body);

  std::string apiBase_;
  std::string token_;
  std::vector<HttpHeader> headers_;
  freeink::SecureHttpClient http_;
};

}  // namespace ai
