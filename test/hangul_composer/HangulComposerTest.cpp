#include <gtest/gtest.h>

#include "src/util/HangulComposer.h"

namespace {

std::string type(const char* keys) {
  hangul::Composer composer;
  for (const char* p = keys; *p; ++p) {
    if (*p == '|') {
      composer.commit();
    } else {
      EXPECT_TRUE(composer.feedLatin(*p)) << "key " << *p;
    }
  }
  return composer.text();
}

}  // namespace

TEST(HangulComposer, BasicSyllables) {
  EXPECT_EQ(type("rk"), "가");
  EXPECT_EQ(type("rks"), "간");
  EXPECT_EQ(type("rksk"), "가나");
  EXPECT_EQ(type("dkssud"), "안녕");
  EXPECT_EQ(type("rkqt"), "값");
  EXPECT_EQ(type("rkqtk"), "갑사");
  EXPECT_EQ(type("rkrt"), "갃");
  EXPECT_EQ(type("rhk"), "과");
  EXPECT_EQ(type("dml"), "의");
}

TEST(HangulComposer, DoubleConsonants) {
  EXPECT_EQ(type("Rk"), "까");
  EXPECT_EQ(type("Ek"), "따");
  EXPECT_EQ(type("Qk"), "빠");
  EXPECT_EQ(type("Tk"), "싸");
  EXPECT_EQ(type("Wk"), "짜");
}

TEST(HangulComposer, CompoundVowels) {
  EXPECT_EQ(type("dhk"), "와");
  EXPECT_EQ(type("dho"), "왜");
  EXPECT_EQ(type("dhl"), "외");
  EXPECT_EQ(type("dnj"), "워");
  EXPECT_EQ(type("dnp"), "웨");
  EXPECT_EQ(type("dnl"), "위");
  EXPECT_EQ(type("dml"), "의");
}

TEST(HangulComposer, VowelAfterClosedSyllableMovesTail) {
  EXPECT_EQ(type("rkqtk"), "갑사");
  EXPECT_EQ(type("rkrk"), "가가");
  EXPECT_EQ(type("rkrtk"), "각사");
  EXPECT_EQ(type("rkfrk"), "갈가");
}

TEST(HangulComposer, StandaloneJamo) {
  EXPECT_EQ(type("r"), "ㄱ");
  EXPECT_EQ(type("k"), "ㅏ");
  EXPECT_EQ(type("rk"), "가");
  EXPECT_EQ(type("kr"), "ㅏㄱ");
  EXPECT_EQ(type("hkr"), "ㅘㄱ");
}

TEST(HangulComposer, CommitEndsTheRun) {
  hangul::Composer composer;
  for (const char* p = "rk"; *p; ++p) composer.feedLatin(*p);
  EXPECT_EQ(composer.text(), "가");
  composer.commit();
  EXPECT_TRUE(composer.text().empty());
  composer.feedLatin('s');
  EXPECT_EQ(composer.text(), "ㄴ");
}

TEST(HangulComposer, BackspaceDecomposes) {
  hangul::Composer composer;
  for (const char* p = "rkqt"; *p; ++p) composer.feedLatin(*p);
  ASSERT_EQ(composer.text(), "값");

  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "갑");
  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "가");
  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "ㄱ");
  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "");
  EXPECT_FALSE(composer.backspace());
}

TEST(HangulComposer, BackspaceAfterRunDecomposesPreviousSyllable) {
  hangul::Composer composer;
  for (const char* p = "rksk"; *p; ++p) composer.feedLatin(*p);
  ASSERT_EQ(composer.text(), "가나");

  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "가ㄴ");
  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "가");
  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "ㄱ");
  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "");
  EXPECT_FALSE(composer.backspace());
}

TEST(HangulComposer, CompoundTailBackspace) {
  hangul::Composer composer;
  for (const char* p = "rkrt"; *p; ++p) composer.feedLatin(*p);
  ASSERT_EQ(composer.text(), "갃");

  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "각");
}

TEST(HangulComposer, StandaloneJamoInRunBackspacesWhole) {
  hangul::Composer composer;
  for (const char* p = "rr"; *p; ++p) composer.feedLatin(*p);
  ASSERT_EQ(composer.text(), "ㄱㄱ");

  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "ㄱ");
  ASSERT_TRUE(composer.backspace());
  EXPECT_EQ(composer.text(), "");
  EXPECT_FALSE(composer.backspace());
}
