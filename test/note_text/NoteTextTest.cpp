#include <gtest/gtest.h>

#include <climits>
#include <string>
#include <vector>

#include "../../src/notes/NoteText.h"

using notes::LineLayout;

namespace {

// Hangul is 2 units wide, everything else 1.
int advance(const void*, const char* codePoint) { return static_cast<unsigned char>(codePoint[0]) >= 0xE0 ? 2 : 1; }

LineLayout layoutOf(const std::string& text, const int width) { return {text, width, &advance, nullptr}; }

std::vector<std::string> linesOf(const std::string& text, const int width) {
  const auto layout = layoutOf(text, width);
  std::vector<std::string> lines;
  auto line = layout.lineAt(0);
  while (true) {
    lines.push_back(text.substr(line.start, line.end - line.start));
    if (line.next == LineLayout::npos) return lines;
    line = layout.lineAt(line.next);
  }
}

std::vector<size_t> startsOf(const std::string& text, const int width) {
  const auto layout = layoutOf(text, width);
  std::vector<size_t> starts;
  for (size_t start = 0; start != LineLayout::npos; start = layout.lineAt(start).next) starts.push_back(start);
  return starts;
}

const std::string MIXED = "first line\n\n한글 문장이 길게 이어집니다\nabcdefghijklmnop qr\n";

}  // namespace

TEST(NoteLayout, WrapsAtSpacesAndSplitsLongWords) {
  EXPECT_EQ(linesOf("", 5), (std::vector<std::string>{""}));
  EXPECT_EQ(linesOf("ab cd ef", 5), (std::vector<std::string>{"ab cd ", "ef"}));
  EXPECT_EQ(linesOf("abcdefg", 3), (std::vector<std::string>{"abc", "def", "g"}));
  EXPECT_EQ(linesOf("가나 다라", 6), (std::vector<std::string>{"가나 ", "다라"}));
  // Narrower than one character: still advances.
  EXPECT_EQ(linesOf("가나", 1), (std::vector<std::string>{"가", "나"}));
}

TEST(NoteLayout, KeepsEmptyLines) {
  EXPECT_EQ(linesOf("a\n\nb\n", 5), (std::vector<std::string>{"a", "", "b", ""}));
  EXPECT_EQ(linesOf("\n", 5), (std::vector<std::string>{"", ""}));
}

TEST(NoteLayout, LineOfFindsEveryPosition) {
  for (int width = 1; width <= 30; ++width) {
    const auto layout = layoutOf(MIXED, width);
    const auto starts = startsOf(MIXED, width);
    for (size_t position = 0; position <= MIXED.size(); ++position) {
      size_t expected = 0;
      for (const size_t start : starts) {
        if (start <= position) expected = start;
      }
      EXPECT_EQ(layout.lineOf(position).start, expected) << width << " at " << position;
    }
  }
}

TEST(NoteLayout, WindowTopAndMoveLinesMatchTheFullLineList) {
  for (int width = 1; width <= 30; ++width) {
    const auto layout = layoutOf(MIXED, width);
    const auto starts = startsOf(MIXED, width);
    const int last = static_cast<int>(starts.size()) - 1;
    for (int row = 0; row <= last; ++row) {
      for (int rows = 1; rows <= 12; ++rows) {
        EXPECT_EQ(layout.windowTop(starts[row], rows), starts[std::max(0, row - rows + 1)]) << width;
        EXPECT_EQ(layout.moveLines(starts[row], -rows), starts[std::max(0, row - rows)]) << width;
        EXPECT_EQ(layout.moveLines(starts[row], rows), starts[std::min(last, row + rows)]) << width;
      }
    }
  }
}

TEST(NoteLayout, WindowTopReachesPastTheRingInOneParagraph) {
  const std::string text(1000, 'a');
  EXPECT_EQ(layoutOf(text, 1).windowTop(999, 64), 936u);
  EXPECT_EQ(layoutOf(text, 1).windowTop(999, 10000), 936u);  // clamped to MAX_ROWS
}

TEST(NoteLayout, PositionAtPicksTheNearestCharacter) {
  const std::string text = "가나다 ab";
  const auto layout = layoutOf(text, 7);
  const auto first = layout.lineAt(0);
  EXPECT_EQ(first.end, 10u);
  EXPECT_EQ(layout.positionAt(first, -5), 0u);
  EXPECT_EQ(layout.positionAt(first, 1), 3u);
  EXPECT_EQ(layout.positionAt(first, 2), 3u);
  // The end of a wrapped line is the next line's start, so the cursor stays before the space.
  EXPECT_EQ(layout.positionAt(first, INT_MAX), 9u);
  EXPECT_EQ(layout.positionAt(layout.lineAt(first.next), INT_MAX), text.size());
}

TEST(NoteText, EditableTextIsStrictUtf8) {
  EXPECT_TRUE(notes::isEditableText(""));
  EXPECT_TRUE(notes::isEditableText("한글 and \xF0\x9F\x98\x80\n"));
  EXPECT_FALSE(notes::isEditableText(std::string_view("a\0b", 3)));
  EXPECT_FALSE(notes::isEditableText("\xC7\xD1\xB1\xDB"));  // "한글" in CP949
  EXPECT_FALSE(notes::isEditableText("\xED\x95"));          // cut off
  EXPECT_FALSE(notes::isEditableText("\xC0\x80"));          // overlong
  EXPECT_FALSE(notes::isEditableText("\xED\xA0\x80"));      // surrogate
  EXPECT_FALSE(notes::isEditableText("\xF4\x90\x80\x80"));  // above U+10FFFF
}

TEST(NoteText, NormalizesBomAndLineEnds) {
  std::string text = "\xEF\xBB\xBFone\r\ntwo\rthree\r\n";
  notes::normalizeText(text);
  EXPECT_EQ(text, "one\ntwo\rthree\n");
}

TEST(NoteText, TitleIsTheFirstNonBlankLine) {
  EXPECT_EQ(notes::titleOf("", 60), "");
  EXPECT_EQ(notes::titleOf(" \n\t\n", 60), "");
  EXPECT_EQ(notes::titleOf("\n  장보기 \r\n우유", 60), "장보기");
  EXPECT_EQ(notes::titleOf("가나다", 7), "가나");
  EXPECT_EQ(notes::titleOf("\xEF\xBB\xBFtitle", 60), "title");
}

TEST(NoteText, NamesStayInsideTheFolder) {
  EXPECT_TRUE(notes::isNoteName("note-0001.txt"));
  EXPECT_TRUE(notes::isNoteName("회의 메모.TXT"));
  EXPECT_FALSE(notes::isNoteName(""));
  EXPECT_FALSE(notes::isNoteName(".txt"));
  EXPECT_FALSE(notes::isNoteName(".hidden.txt"));
  EXPECT_FALSE(notes::isNoteName("../crosspoint.txt"));
  EXPECT_FALSE(notes::isNoteName("a\\b.txt"));
  EXPECT_FALSE(notes::isNoteName("note.txt.tmp"));
  EXPECT_FALSE(notes::isNoteName("note.epub"));
  EXPECT_FALSE(notes::isNoteName(std::string(100, 'a') + ".txt"));
}
