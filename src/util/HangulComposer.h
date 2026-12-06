#pragma once

#include <cstdint>
#include <string>

namespace hangul {

// Incremental 2-beolsik Hangul composer.
//
// The caller owns the text field. feedLatin() takes the QWERTY letter a key
// carries (lower case, or upper case while Shift is held) and returns true for
// every Korean layout letter. text() is the current Korean run in UTF-8: the
// syllable being edited plus the earlier syllables typed without a break.
// The caller replaces its composition range with text() after each call and
// keeps the bytes when commit() ends the run.
//
// backspace() edits the last syllable (tail, vowel, then lead). False means the
// run is empty and the caller should delete the previous, non-Korean character.
class Composer {
 public:
  bool feedLatin(char key);
  void commit();
  bool backspace();

  const std::string& text() const { return text_; }
  bool active() const { return !text_.empty(); }

 private:
  // -1 none, 0..18 lead consonant, 0..20 vowel.
  int lead_ = -1;
  int vowel_ = -1;
  // 0 none, 1..27 trailing consonant (Unicode order).
  int tail_ = 0;
  std::string committed_;  // earlier syllables in this run
  std::string current_;    // the syllable being edited
  std::string text_;       // committed_ + current_

  void feedLead(int lead);
  void feedVowel(int vowel);
  void commitCurrent();
  void rebuild();

  static void appendUtf8(uint32_t cp, std::string& out);
  static uint32_t decodeUtf8(const std::string& text);
};

}  // namespace hangul
