#pragma once

#include <cstddef>
#include <string>

namespace ai {

// Stable transcript markers. The UI language may change after a conversation is
// written, so these on-disk labels must not come from tr().
namespace transcript {
inline constexpr char QUESTION_MARKER[] = "[Question]\n";
inline constexpr char ANSWER_MARKER[] = "[Answer]\n";
// Transcripts written before the fixed markers used the UI language.
inline constexpr char LEGACY_KOREAN_QUESTION_MARKER[] = "[질문]\n";
inline constexpr char LEGACY_KOREAN_ANSWER_MARKER[] = "[답변]\n";
}  // namespace transcript

// One conversation on SD:
//   /ai/ai-0001 <first question>.txt       readable transcript archive
//   /.crosspoint/ai/ai-0001.ctx.jsonl      bounded JSONL context for follow-ups
//
// The TXT is append-only and is filtered out of Home/Library as a book. The chat
// view reads a bounded preview of the last two turns from it. writeStartProgress()
// also leaves a TXT-reader start record for users who open the archive manually.
class Conversation {
 public:
  bool startNew(const std::string& question);
  // Persist the path reserved by startNew() only after the first turn is on SD.
  bool commitSession();
  void discard();
  bool open(const std::string& path);
  bool resume();
  bool appendTurnFromFile(const std::string& question, const char* answerPath, size_t answerSize, size_t& turnOffset,
                          size_t& newSize);
  bool context(std::string& out) const;
  bool writeStartProgress(size_t offset, size_t newSize) const;
  // Locate the last turn in the TXT transcript and read a bounded preview of
  // it for the chat view. The full answer remains on the SD card.
  bool lastTurn(size_t& offset, size_t& end, size_t maxSpan) const;
  bool readTurn(size_t offset, size_t end, size_t maxBytes, std::string& out, bool& truncated) const;

  bool valid() const { return !txtPath.empty(); }
  const std::string& getTxtPath() const { return txtPath; }
  const std::string& getCtxPath() const { return ctxPath; }

 private:
  // Drop a trailing partial JSONL line left by power loss before the next
  // append or context read. A missing file is fine.
  bool repairContextTail();

  std::string txtPath;
  std::string ctxPath;
};

}  // namespace ai
