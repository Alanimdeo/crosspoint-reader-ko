#pragma once

#include <HttpHeader.h>
#include <PersistableStore.h>

#include <array>
#include <string>

// Fork-only AI backend configuration. Lives on the SD card next to the other
// stores; the API key and header values are obfuscated with the device MAC,
// like OPDS and KOReader credentials.
class LlmConfig : public PersistableStore<LlmConfig> {
 public:
  static constexpr size_t MAX_ENDPOINT = 256;
  static constexpr size_t MAX_MODEL = 96;
  static constexpr size_t MAX_KEY = 256;
  static constexpr size_t MAX_HEADERS = 2;
  static constexpr size_t MAX_HEADER_NAME = 64;
  static constexpr size_t MAX_HEADER_VALUE = 256;
  static constexpr size_t MAX_SESSION_PATH = 160;

  static const char* getFilePath() { return "/.crosspoint/ai.json"; }
  void toJson(JsonDocument& doc) const;
  bool fromJson(JsonVariantConst doc);

  // The proxy can supply the model (AI_MODEL); the device only needs a backend.
  // An empty endpoint selects the Wi-Fi gateway at request time.
  bool usesAutoEndpoint() const { return endpoint.empty(); }
  // True when the configured value is usable: empty selects the gateway.
  bool hasUsableEndpoint() const;

  const std::string& getEndpoint() const { return endpoint; }
  const std::string& getModel() const { return model; }
  const std::string& getApiKey() const { return apiKey; }
  const std::array<HttpHeader, MAX_HEADERS>& getHeaders() const { return headers; }
  bool getAutoAccept() const { return autoAccept; }

  void setEndpoint(const std::string& value);
  void setModel(const std::string& value);
  void setApiKey(const std::string& value);
  void setHeader(size_t index, const std::string& name, const std::string& value);
  void setAutoAccept(bool value) { autoAccept = value; }

  // Current conversation TXT path. The JSONL context path is derived from its
  // ai-NNNN index by AiConversation, so the pair cannot drift apart.
  const std::string& getSessionTxt() const { return sessionTxt; }
  void setSession(const std::string& txt);
  void clearSession();

 private:
  LlmConfig() = default;
  friend class PersistableStore<LlmConfig>;

  static std::string clamp(std::string value, size_t maxLength);

  std::string endpoint;
  std::string model;
  std::string apiKey;
  std::array<HttpHeader, MAX_HEADERS> headers;
  std::string sessionTxt;
  bool autoAccept = false;
};

#define LLM_CONFIG LlmConfig::getInstance()
