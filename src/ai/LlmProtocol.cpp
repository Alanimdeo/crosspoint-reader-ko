#include "LlmProtocol.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ai {
namespace {

constexpr char HEX[] = "0123456789abcdef";

bool isUtf8Continuation(const unsigned char c) { return (c & 0xC0) == 0x80; }

// A JSONL line this reader wrote: exactly {"role":"...","content":"..."}.
// The strict shape rejects both a closed-object merge and a power-loss cut
// inside the content string, which a brace/quote scan alone can accept.
bool looksLikeMessage(const std::string& line) {
  size_t pos = 0;
  const auto expect = [&](const char* text) {
    const size_t length = strlen(text);
    if (line.size() - pos < length || line.compare(pos, length, text) != 0) return false;
    pos += length;
    return true;
  };
  const auto string = [&]() {
    if (pos >= line.size() || line[pos] != '"') return false;
    ++pos;
    while (pos < line.size()) {
      const char ch = line[pos++];
      if (ch == '"') return true;
      if (ch == '\\') {
        if (pos >= line.size()) return false;
        ++pos;
      }
    }
    return false;
  };

  if (!expect("{\"role\":")) return false;
  if (!string()) return false;
  if (!expect(",\"content\":")) return false;
  if (!string()) return false;
  if (!expect("}")) return false;
  return pos == line.size();
}

// First byte index at or below `pos` that starts a codepoint.
size_t utf8Boundary(const std::string& text, size_t pos) {
  if (pos > text.size()) pos = text.size();
  while (pos > 0 && pos < text.size() && isUtf8Continuation(static_cast<unsigned char>(text[pos]))) --pos;
  return pos;
}

}  // namespace

const char* const kSystemPrompt =
    "You are a helpful, concise assistant. Answer in the same language as the user's question. "
    "Reply in plain text without Markdown formatting.";

void appendJsonEscaped(std::string& out, const std::string& in) {
  out.reserve(out.size() + in.size() + 8);
  for (const char ch : in) {
    switch (ch) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(ch) < 0x20) {
          out += "\\u00";
          out += HEX[(static_cast<unsigned char>(ch) >> 4) & 0x0F];
          out += HEX[static_cast<unsigned char>(ch) & 0x0F];
        } else {
          out += ch;
        }
        break;
    }
  }
}

std::string truncateUtf8(const std::string& in, const size_t maxBytes, const bool ellipsis) {
  std::string out = in;
  truncateUtf8InPlace(out, maxBytes, ellipsis);
  return out;
}

void truncateUtf8InPlace(std::string& text, const size_t maxBytes, const bool ellipsis) {
  if (text.size() <= maxBytes) return;
  const size_t ellipsisBytes = ellipsis ? 3 : 0;
  const size_t budget = maxBytes > ellipsisBytes ? maxBytes - ellipsisBytes : 0;
  text.resize(utf8Boundary(text, budget));
  if (ellipsis && maxBytes >= 3) text += "\xE2\x80\xA6";
}

void trimToUtf8End(std::string& text) {
  if (text.empty()) return;
  size_t lead = text.size();
  while (lead > 0 && isUtf8Continuation(static_cast<unsigned char>(text[lead - 1]))) --lead;
  if (lead == 0) {
    text.clear();
    return;
  }
  const unsigned char first = static_cast<unsigned char>(text[lead - 1]);
  size_t expected = 1;
  if ((first & 0xE0) == 0xC0) {
    expected = 2;
  } else if ((first & 0xF0) == 0xE0) {
    expected = 3;
  } else if ((first & 0xF8) == 0xF0) {
    expected = 4;
  }
  if (text.size() - (lead - 1) < expected) text.resize(lead - 1);
}

bool buildChatRequest(const std::string& model, const std::string& contextJsonLines, const std::string& question,
                      std::string& out, const bool autoAccept, const bool task) {
  out.clear();
  out.reserve(512 + contextJsonLines.size() + question.size() + model.size() * 2);
  out += "{\"model\":\"";
  appendJsonEscaped(out, model);
  out += "\",\"messages\":[{\"role\":\"system\",\"content\":\"";
  appendJsonEscaped(out, kSystemPrompt);
  out += "\"}";
  if (!contextJsonLines.empty()) {
    out += ',';
    out += contextJsonLines;
  }
  out += ",{\"role\":\"user\",\"content\":\"";
  appendJsonEscaped(out, question);
  out += "\"}],\"stream\":false,\"max_tokens\":1200,\"auto_accept\":";
  out += autoAccept ? "true" : "false";
  out += ",\"task\":";
  out += task ? "true" : "false";
  out += "}";
  return true;
}

bool validEndpoint(const std::string& url) {
  if (url.empty() || url.size() > 256) return false;
  // The path goes into the HTTP request line; reject raw whitespace and
  // control bytes before the transport sees them.
  for (const unsigned char ch : url) {
    if (ch <= 0x20 || ch == 0x7F) return false;
  }
  const size_t scheme = url.find("://");
  if (scheme == std::string::npos) return false;
  const std::string prefix = url.substr(0, scheme);
  if (prefix != "http" && prefix != "https") return false;
  const size_t hostStart = scheme + 3;
  if (hostStart >= url.size()) return false;
  const size_t path = url.find('/', hostStart);
  const std::string host = path == std::string::npos ? url.substr(hostStart) : url.substr(hostStart, path - hostStart);
  return !host.empty() && host.find(' ') == std::string::npos;
}

bool buildGatewayEndpoint(const std::string& gatewayIp, std::string& out) {
  out.clear();
  if (gatewayIp.empty() || gatewayIp == "0.0.0.0") return false;

  // WiFi.gatewayIP() prints a dotted quad; accept only that shape so the value
  // cannot inject a path, port, or request-line character.
  unsigned octet = 0;
  unsigned digits = 0;
  unsigned dots = 0;
  for (const char ch : gatewayIp) {
    if (ch >= '0' && ch <= '9') {
      octet = octet * 10 + static_cast<unsigned>(ch - '0');
      if (++digits > 3 || octet > 255) return false;
    } else if (ch == '.' && digits > 0) {
      ++dots;
      if (dots > 3) return false;
      octet = 0;
      digits = 0;
    } else {
      return false;
    }
  }
  if (dots != 3 || digits == 0) return false;

  char port[8];
  snprintf(port, sizeof(port), ":%u", static_cast<unsigned>(kGatewayBackendPort));
  out.reserve(7 + gatewayIp.size() + 5);
  out = "http://";
  out += gatewayIp;
  out += port;
  return true;
}

bool selectContextLines(const std::string& tail, const bool dropFirstPartial, const size_t maxMessages,
                        std::string& out) {
  out.clear();
  if (tail.empty() || maxMessages == 0) return false;

  std::vector<std::string> lines;
  const auto isMessage = [](const std::string& line) { return looksLikeMessage(line); };
  size_t pos = 0;
  if (dropFirstPartial) {
    const size_t newline = tail.find('\n');
    if (newline == std::string::npos) return false;
    pos = newline + 1;
  }
  while (pos < tail.size()) {
    const size_t newline = tail.find('\n', pos);
    if (newline == std::string::npos) break;  // incomplete trailing line
    if (newline > pos) {
      std::string line(tail, pos, newline - pos);
      if (isMessage(line)) lines.push_back(std::move(line));
    }
    pos = newline + 1;
  }
  if (lines.empty()) return false;
  const size_t first = lines.size() > maxMessages ? lines.size() - maxMessages : 0;
  for (size_t i = first; i < lines.size(); ++i) {
    if (i != first) out += ',';
    out += lines[i];
  }
  return !out.empty();
}

}  // namespace ai
