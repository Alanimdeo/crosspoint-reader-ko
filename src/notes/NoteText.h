#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// Text rules for notes, free of hardware so the host tests can run them.
namespace notes {

// A note is edited in RAM beside the Bluetooth stack, so its size is fixed.
constexpr size_t MAX_BYTES = 8192;
constexpr size_t MAX_NAME_BYTES = 96;

// Rejects malformed UTF-8 and NUL: the editor moves by code point and would corrupt such a file.
bool isEditableText(std::string_view text);

// Drops a UTF-8 BOM and the CR of CRLF line ends, in place.
void normalizeText(std::string& text);

// First non-blank line without surrounding spaces, cut to maxBytes on a code point boundary.
std::string titleOf(std::string_view text, size_t maxBytes);

// A plain "<name>.txt" directly in the notes folder; hidden names are refused.
bool isNoteName(std::string_view name);

// Changes when the content does; the web editor sends it back to detect a stale copy.
uint32_t revisionOf(std::string_view text);

// Line layout over a caller-measured font. Nothing is cached: every call lays out only the
// paragraph it needs. A visual line starts at a paragraph start or a soft wrap.
class LineLayout {
 public:
  // Advance in pixels of one code point given as a NUL-terminated string.
  using Advance = int (*)(const void* context, const char* codePoint);

  struct Line {
    size_t start;
    size_t end;   // end of the drawn text, without the newline
    size_t next;  // start of the next line, or npos on the last line
  };
  static constexpr size_t npos = static_cast<size_t>(-1);
  static constexpr size_t MAX_ROWS = 64;

  LineLayout(std::string_view text, int maxWidth, Advance advance, const void* context)
      : text(text), maxWidth(maxWidth), advance(advance), context(context) {}

  // The line that begins at `start`, which must be a line start.
  Line lineAt(size_t start) const;
  // The line holding `position`. A soft-wrap boundary belongs to the line after it.
  Line lineOf(size_t position) const;
  // Start of the line `rows - 1` lines above the one holding `position`, or 0.
  size_t windowTop(size_t position, size_t rows) const;
  // Start of the line `rows` away from the one holding `position`, stopping at either end.
  size_t moveLines(size_t position, int rows) const;

  int widthOf(size_t start, size_t end) const;
  // The position in `line` closest to pixel `x`.
  size_t positionAt(const Line& line, int x) const;

 private:
  size_t paragraphStart(size_t position) const;
  int advanceAt(size_t position, size_t& next) const;

  std::string_view text;
  int maxWidth;
  Advance advance;
  const void* context;
};

}  // namespace notes
