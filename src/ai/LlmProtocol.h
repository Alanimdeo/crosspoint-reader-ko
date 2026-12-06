#pragma once

#include <cstddef>
#include <string>

namespace ai {

// Fixed behavior instruction. Plain text keeps the answer readable in the TXT
// reader; the language follows the question so a Korean prompt gets a Korean
// answer without a second setting.
extern const char* const kSystemPrompt;

// Append `in` as the contents of a JSON string (without the surrounding quotes).
// UTF-8 passes through; control bytes become \u00XX.
void appendJsonEscaped(std::string& out, const std::string& in);

// Cut `in` to at most maxBytes on a UTF-8 boundary. With ellipsis, reserve room
// for a trailing U+2026 so readers can tell the text was shortened.
std::string truncateUtf8(const std::string& in, size_t maxBytes, bool ellipsis);

// In-place form for hot paths that already own the string (answer extraction).
void truncateUtf8InPlace(std::string& text, size_t maxBytes, bool ellipsis);

// Remove a trailing incomplete UTF-8 sequence (used after a byte-capped copy).
void trimToUtf8End(std::string& text);

// Build the OpenAI-compatible /v1/chat/completions body. contextJsonLines is a
// comma-separated list of complete JSON message objects (raw JSONL lines from
// the conversation context file); empty means no history.
bool buildChatRequest(const std::string& model, const std::string& contextJsonLines, const std::string& question,
                      std::string& out);

// True for an absolute http(s) URL with a host. The transport parses the rest.
bool validEndpoint(const std::string& url);

// Keep the last maxMessages complete lines of a JSONL context tail, joined with
// commas. dropFirstPartial drops the first line when the tail started in the
// middle of a line. False when no complete line remains.
bool selectContextLines(const std::string& tail, bool dropFirstPartial, size_t maxMessages, std::string& out);

}  // namespace ai
