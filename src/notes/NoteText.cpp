#include "NoteText.h"

#include <algorithm>
#include <cstring>

namespace notes {
namespace {

constexpr char BOM[] = "\xEF\xBB\xBF";

bool isContinuation(const char c) { return (static_cast<uint8_t>(c) & 0xC0) == 0x80; }

// Byte length of the valid sequence at `pos`, or 0 when it is malformed.
size_t sequenceLength(const std::string_view text, const size_t pos) {
  const auto byte = [&](const size_t i) { return static_cast<uint8_t>(text[pos + i]); };
  const uint8_t lead = byte(0);
  if (lead < 0x80) return 1;
  const size_t length = lead >= 0xC2 && lead <= 0xDF   ? 2
                        : lead >= 0xE0 && lead <= 0xEF ? 3
                        : lead >= 0xF0 && lead <= 0xF4 ? 4
                                                       : 0;
  if (length == 0 || pos + length > text.size()) return 0;
  for (size_t i = 1; i < length; ++i) {
    if (!isContinuation(text[pos + i])) return 0;
  }
  // Overlong forms, surrogates, and values above U+10FFFF.
  if ((lead == 0xE0 && byte(1) < 0xA0) || (lead == 0xED && byte(1) > 0x9F) || (lead == 0xF0 && byte(1) < 0x90) ||
      (lead == 0xF4 && byte(1) > 0x8F)) {
    return 0;
  }
  return length;
}

char lower(const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

}  // namespace

bool isEditableText(const std::string_view text) {
  for (size_t pos = 0; pos < text.size();) {
    const size_t length = sequenceLength(text, pos);
    if (length == 0 || text[pos] == '\0') return false;
    pos += length;
  }
  return true;
}

void normalizeText(std::string& text) {
  if (text.compare(0, 3, BOM) == 0) text.erase(0, 3);
  size_t out = 0;
  for (size_t in = 0; in < text.size(); ++in) {
    if (text[in] == '\r' && in + 1 < text.size() && text[in + 1] == '\n') continue;
    text[out++] = text[in];
  }
  text.resize(out);
}

std::string titleOf(std::string_view text, const size_t maxBytes) {
  if (text.substr(0, 3) == BOM) text.remove_prefix(3);
  constexpr std::string_view BLANK = " \t\r\n";
  const size_t start = text.find_first_not_of(BLANK);
  if (start == std::string_view::npos) return {};
  std::string_view line = text.substr(start);
  line = line.substr(0, line.find('\n'));
  if (line.size() > maxBytes) {
    size_t end = maxBytes;
    while (end > 0 && isContinuation(line[end])) --end;
    line = line.substr(0, end);
  }
  line = line.substr(0, line.find_last_not_of(BLANK) + 1);
  return std::string(line);
}

bool isNoteName(const std::string_view name) {
  constexpr std::string_view EXTENSION = ".txt";
  if (name.size() <= EXTENSION.size() || name.size() > MAX_NAME_BYTES || name.front() == '.') return false;
  const std::string_view tail = name.substr(name.size() - EXTENSION.size());
  if (!std::equal(tail.begin(), tail.end(), EXTENSION.begin(), [](char a, char b) { return lower(a) == b; })) {
    return false;
  }
  return std::none_of(name.begin(), name.end(), [](const char c) {
    return static_cast<uint8_t>(c) < 0x20 || strchr("/\\:*?\"<>|", c) != nullptr;
  });
}

uint32_t revisionOf(const std::string_view text) {
  uint32_t hash = 2166136261u;  // FNV-1a
  for (const char c : text) hash = (hash ^ static_cast<uint8_t>(c)) * 16777619u;
  return hash;
}

int LineLayout::advanceAt(const size_t position, size_t& next) const {
  char codePoint[5] = {};
  size_t length = 0;
  do {
    codePoint[length] = text[position + length];
    ++length;
  } while (length < 4 && position + length < text.size() && isContinuation(text[position + length]));
  next = position + length;
  if (static_cast<uint8_t>(codePoint[0]) < 0x20) codePoint[0] = ' ';  // a tab is drawn as a space
  return advance(context, codePoint);
}

size_t LineLayout::paragraphStart(const size_t position) const {
  if (position == 0) return 0;
  const size_t newline = text.rfind('\n', position - 1);
  return newline == std::string_view::npos ? 0 : newline + 1;
}

LineLayout::Line LineLayout::lineAt(const size_t start) const {
  int width = 0;
  size_t wrap = npos;  // after the last space that fits
  for (size_t pos = start; pos < text.size();) {
    if (text[pos] == '\n') return {start, pos, pos + 1};
    size_t next = pos;
    width += advanceAt(pos, next);
    const bool space = text[pos] == ' ' || text[pos] == '\t';
    // Spaces may hang past the margin, so a wrapped line never starts with one.
    if (width > maxWidth && !space && pos > start) {
      const size_t end = wrap == npos ? pos : wrap;
      return {start, end, end};
    }
    if (space) wrap = next;
    pos = next;
  }
  return {start, text.size(), npos};
}

LineLayout::Line LineLayout::lineOf(size_t position) const {
  position = std::min(position, text.size());
  Line line = lineAt(paragraphStart(position));
  while (line.next != npos && line.next <= position) line = lineAt(line.next);
  return line;
}

size_t LineLayout::windowTop(const size_t position, size_t rows) const {
  rows = std::clamp<size_t>(rows, 1, MAX_ROWS);
  uint16_t starts[MAX_ROWS];  // ring of the latest line starts in one paragraph
  static_assert(MAX_BYTES < UINT16_MAX);

  size_t last = lineOf(position).start;
  while (true) {
    const size_t paragraph = paragraphStart(last);
    size_t count = 0;
    for (size_t start = paragraph;; start = lineAt(start).next) {
      starts[count++ % MAX_ROWS] = static_cast<uint16_t>(start);
      if (start >= last) break;
    }
    if (count >= rows) return starts[(count - rows) % MAX_ROWS];
    if (paragraph == 0) return 0;
    rows -= count;
    last = lineOf(paragraph - 1).start;  // the last line of the paragraph above
  }
}

size_t LineLayout::moveLines(const size_t position, int rows) const {
  Line line = lineOf(position);
  if (rows < 0) return windowTop(position, static_cast<size_t>(-rows) + 1);
  for (; rows > 0 && line.next != npos; --rows) line = lineAt(line.next);
  return line.start;
}

int LineLayout::widthOf(const size_t start, const size_t end) const {
  int width = 0;
  for (size_t pos = start; pos < end;) width += advanceAt(pos, pos);
  return width;
}

size_t LineLayout::positionAt(const Line& line, const int x) const {
  int left = 0;
  size_t pos = line.start;
  while (pos < line.end) {
    size_t next = pos;
    const int width = advanceAt(pos, next);
    // The end of a soft-wrapped line is the next line's first position: stay before it.
    if (x < left + width / 2 || (next == line.end && line.next == line.end)) return pos;
    left += width;
    pos = next;
  }
  return pos;
}

}  // namespace notes
