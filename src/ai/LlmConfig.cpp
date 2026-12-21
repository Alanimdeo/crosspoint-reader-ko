#include "LlmConfig.h"

#include <Logging.h>
#include <ObfuscationUtils.h>

#include <algorithm>

#include "LlmProtocol.h"

namespace {
constexpr char CONFIG_VERSION_KEY[] = "cfgVersion";
constexpr uint8_t CONFIG_VERSION = 1;
}  // namespace

std::string LlmConfig::clamp(std::string value, const size_t maxLength) {
  if (value.size() > maxLength) value.resize(maxLength);
  return value;
}

void LlmConfig::toJson(JsonDocument& doc) const {
  doc[CONFIG_VERSION_KEY] = CONFIG_VERSION;
  doc["endpoint"] = endpoint;
  doc["model"] = model;
  doc["apiKey_obf"] = obfuscation::obfuscateToBase64(apiKey);

  JsonArray headerArray = doc["headers"].to<JsonArray>();
  for (const auto& header : headers) {
    JsonObject object = headerArray.add<JsonObject>();
    object["name"] = header.name;
    object["value_obf"] = obfuscation::obfuscateToBase64(header.value);
  }

  doc["sessionTxt"] = sessionTxt;
  doc["autoAccept"] = autoAccept;
}

bool LlmConfig::fromJson(JsonVariantConst doc) {
  endpoint = clamp(doc["endpoint"] | "", MAX_ENDPOINT);
  model = clamp(doc["model"] | "", MAX_MODEL);

  bool ok = false;
  bool tooLong = false;
  apiKey = obfuscation::deobfuscateFromBase64(doc["apiKey_obf"] | "", MAX_KEY, &ok, &tooLong);
  if (tooLong) {
    LOG_ERR("AI", "Oversized obfuscated API key; cleared");
    apiKey.clear();
  }

  size_t index = 0;
  for (JsonObjectConst object : doc["headers"].as<JsonArrayConst>()) {
    if (index >= MAX_HEADERS) break;
    headers[index].name = clamp(object["name"] | "", MAX_HEADER_NAME);
    ok = false;
    tooLong = false;
    headers[index].value =
        obfuscation::deobfuscateFromBase64(object["value_obf"] | "", MAX_HEADER_VALUE, &ok, &tooLong);
    if (tooLong) {
      LOG_ERR("AI", "Oversized obfuscated header value; cleared");
      headers[index].value.clear();
    }
    ++index;
  }
  for (; index < MAX_HEADERS; ++index) headers[index] = HttpHeader{};

  sessionTxt = clamp(doc["sessionTxt"] | "", MAX_SESSION_PATH);
  autoAccept = doc["autoAccept"] | false;
  return true;
}

void LlmConfig::setEndpoint(const std::string& value) { endpoint = clamp(value, MAX_ENDPOINT); }

bool LlmConfig::hasUsableEndpoint() const { return endpoint.empty() || ai::validEndpoint(endpoint); }

void LlmConfig::setModel(const std::string& value) { model = clamp(value, MAX_MODEL); }

void LlmConfig::setApiKey(const std::string& value) { apiKey = clamp(value, MAX_KEY); }

void LlmConfig::setHeader(const size_t index, const std::string& name, const std::string& value) {
  if (index >= MAX_HEADERS) return;
  headers[index].name = clamp(name, MAX_HEADER_NAME);
  headers[index].value = clamp(value, MAX_HEADER_VALUE);
}

void LlmConfig::setSession(const std::string& txt) { sessionTxt = clamp(txt, MAX_SESSION_PATH); }

void LlmConfig::clearSession() { sessionTxt.clear(); }
