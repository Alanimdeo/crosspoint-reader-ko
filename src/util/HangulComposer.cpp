#include "HangulComposer.h"

#include <cstddef>

namespace hangul {
namespace {

// Unicode order, U+1100..U+1112.
enum Lead : int {
  L_G,
  L_GG,
  L_N,
  L_D,
  L_DD,
  L_R,
  L_M,
  L_B,
  L_BB,
  L_S,
  L_SS,
  L_NG,
  L_J,
  L_JJ,
  L_CH,
  L_K,
  L_T,
  L_P,
  L_H
};
// Unicode order, U+1161..U+1175.
enum Vowel : int {
  V_A,
  V_AE,
  V_YA,
  V_YAE,
  V_EO,
  V_E,
  V_YEO,
  V_YE,
  V_O,
  V_WA,
  V_WAE,
  V_OE,
  V_YO,
  V_U,
  V_WEO,
  V_WE,
  V_WI,
  V_YU,
  V_EU,
  V_UI,
  V_I
};
// U+11A8..U+11C2; T_NONE is the no-tail slot.
enum Tail : int {
  T_NONE,
  T_G,
  T_GG,
  T_GS,
  T_N,
  T_NJ,
  T_NH,
  T_D,
  T_R,
  T_RG,
  T_RM,
  T_RB,
  T_RS,
  T_RT,
  T_RP,
  T_RH,
  T_M,
  T_B,
  T_BS,
  T_S,
  T_SS,
  T_NG,
  T_J,
  T_CH,
  T_K,
  T_T,
  T_P,
  T_H
};

// Compatibility jamo, the glyph the font already carries; used while a
// syllable has no vowel (or no lead) and therefore has no precomposed form.
constexpr uint32_t LEAD_COMPAT[19] = {0x3131, 0x3132, 0x3134, 0x3137, 0x3138, 0x3139, 0x3141, 0x3142, 0x3143, 0x3145,
                                      0x3146, 0x3147, 0x3148, 0x3149, 0x314A, 0x314B, 0x314C, 0x314D, 0x314E};
constexpr uint32_t VOWEL_COMPAT[21] = {0x314F, 0x3150, 0x3151, 0x3152, 0x3153, 0x3154, 0x3155,
                                       0x3156, 0x3157, 0x3158, 0x3159, 0x315A, 0x315B, 0x315C,
                                       0x315D, 0x315E, 0x315F, 0x3160, 0x3161, 0x3162, 0x3163};

// The 2-beolsik letter under each QWERTY key. Lower case is the normal layer;
// upper case is Shift (five double consonants, ㅒ and ㅖ). Vowels are offset by
// 100 so one table entry names both the kind and the index.
constexpr int8_t LOWER_MAP[26] = {6,   117, 14,  11, 3, 5, 18, 108, 102, 104, 100, 120, 118,
                                  113, 101, 105, 7,  0, 2, 9,  106, 17,  12,  16,  112, 15};
constexpr int8_t UPPER_MAP[26] = {6,   117, 14,  11, 4, 5, 18, 108, 102, 104, 100, 120, 118,
                                  113, 103, 107, 8,  1, 2, 10, 106, 17,  13,  16,  112, 15};
constexpr int kVowelFlag = 100;

int jamoFor(const char c) {
  if (c >= 'a' && c <= 'z') return LOWER_MAP[c - 'a'];
  if (c >= 'A' && c <= 'Z') return UPPER_MAP[c - 'A'];
  return -1;
}

int tailForLead(const int lead) {
  switch (lead) {
    case L_G:
      return T_G;
    case L_GG:
      return T_GG;
    case L_N:
      return T_N;
    case L_D:
      return T_D;
    case L_R:
      return T_R;
    case L_M:
      return T_M;
    case L_B:
      return T_B;
    case L_S:
      return T_S;
    case L_SS:
      return T_SS;
    case L_NG:
      return T_NG;
    case L_J:
      return T_J;
    case L_CH:
      return T_CH;
    case L_K:
      return T_K;
    case L_T:
      return T_T;
    case L_P:
      return T_P;
    case L_H:
      return T_H;
    default:
      return T_NONE;  // ㄸ, ㅃ, ㅉ never end a syllable
  }
}

int leadForTail(const int tail) {
  switch (tail) {
    case T_G:
      return L_G;
    case T_GG:
      return L_GG;
    case T_N:
      return L_N;
    case T_D:
      return L_D;
    case T_R:
      return L_R;
    case T_M:
      return L_M;
    case T_B:
      return L_B;
    case T_S:
      return L_S;
    case T_SS:
      return L_SS;
    case T_NG:
      return L_NG;
    case T_J:
      return L_J;
    case T_CH:
      return L_CH;
    case T_K:
      return L_K;
    case T_T:
      return L_T;
    case T_P:
      return L_P;
    case T_H:
      return L_H;
    default:
      return -1;  // compound tails split before they move
  }
}

struct Pair {
  int8_t first;
  int8_t second;
  int8_t result;
};

constexpr Pair TAIL_PAIRS[] = {
    {T_G, T_S, T_GS}, {T_N, T_J, T_NJ}, {T_N, T_H, T_NH}, {T_R, T_G, T_RG}, {T_R, T_M, T_RM}, {T_R, T_B, T_RB},
    {T_R, T_S, T_RS}, {T_R, T_T, T_RT}, {T_R, T_P, T_RP}, {T_R, T_H, T_RH}, {T_B, T_S, T_BS},
};

constexpr Pair VOWEL_PAIRS[] = {
    {V_O, V_A, V_WA}, {V_O, V_AE, V_WAE}, {V_O, V_I, V_OE},  {V_U, V_EO, V_WEO},
    {V_U, V_E, V_WE}, {V_U, V_I, V_WI},   {V_EU, V_I, V_UI},
};

int combineTail(const int tail, const int lead) {
  const int next = tailForLead(lead);
  if (next == T_NONE) return T_NONE;
  for (const Pair& pair : TAIL_PAIRS) {
    if (pair.first == tail && pair.second == next) return pair.result;
  }
  return T_NONE;
}

// Split a compound tail for a vowel that pulls its second half into the next
// syllable (값 + ㅏ -> 갑사). Simple tails move whole; the caller returns the
// first half (none) and the lead of the new syllable.
bool splitTailForMove(const int tail, int& firstTail, int& secondLead) {
  for (const Pair& pair : TAIL_PAIRS) {
    if (pair.result != tail) continue;
    firstTail = pair.first;
    secondLead = leadForTail(pair.second);
    return secondLead >= 0;
  }
  firstTail = T_NONE;
  secondLead = leadForTail(tail);
  return secondLead >= 0;
}

int splitTailForBackspace(const int tail) {
  for (const Pair& pair : TAIL_PAIRS) {
    if (pair.result == tail) return pair.first;
  }
  return T_NONE;
}

int combineVowel(const int vowel, const int added) {
  for (const Pair& pair : VOWEL_PAIRS) {
    if (pair.first == vowel && pair.second == added) return pair.result;
  }
  return -1;
}

int splitVowelForBackspace(const int vowel) {
  for (const Pair& pair : VOWEL_PAIRS) {
    if (pair.result == vowel) return pair.first;
  }
  return -1;
}

}  // namespace

void Composer::appendUtf8(const uint32_t cp, std::string& out) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

void Composer::rebuild() {
  current_.clear();
  if (lead_ >= 0 && vowel_ >= 0) {
    const uint32_t syllable = 0xAC00u + static_cast<uint32_t>((lead_ * 21 + vowel_) * 28 + tail_);
    appendUtf8(syllable, current_);
  } else if (lead_ >= 0) {
    appendUtf8(LEAD_COMPAT[lead_], current_);
  } else if (vowel_ >= 0) {
    appendUtf8(VOWEL_COMPAT[vowel_], current_);
  }
  text_.clear();
  text_.reserve(committed_.size() + current_.size());
  text_ += committed_;
  text_ += current_;
}

void Composer::commitCurrent() {
  if (!current_.empty()) committed_ += current_;
  current_.clear();
  lead_ = -1;
  vowel_ = -1;
  tail_ = 0;
}

void Composer::feedLead(const int lead) {
  if (lead_ < 0) {
    // A medial cannot take an initial: the standalone vowel is already a
    // syllable of its own.
    if (vowel_ >= 0) commitCurrent();
    lead_ = lead;
    rebuild();
    return;
  }
  if (vowel_ < 0) {
    // Two consonants without a vowel: the first is a standalone jamo.
    commitCurrent();
    lead_ = lead;
    rebuild();
    return;
  }
  if (tail_ == T_NONE) {
    const int nextTail = tailForLead(lead);
    if (nextTail != T_NONE) {
      tail_ = nextTail;
      rebuild();
      return;
    }
    commitCurrent();
    lead_ = lead;
    rebuild();
    return;
  }
  const int combined = combineTail(tail_, lead);
  if (combined != T_NONE) {
    tail_ = combined;
    rebuild();
    return;
  }
  commitCurrent();
  lead_ = lead;
  rebuild();
}

void Composer::feedVowel(const int vowel) {
  if (lead_ < 0) {
    if (vowel_ < 0) {
      vowel_ = vowel;
      rebuild();
      return;
    }
    const int combined = combineVowel(vowel_, vowel);
    if (combined >= 0) {
      vowel_ = combined;
      rebuild();
      return;
    }
    commitCurrent();
    vowel_ = vowel;
    rebuild();
    return;
  }
  if (vowel_ < 0) {
    vowel_ = vowel;
    rebuild();
    return;
  }
  if (tail_ == T_NONE) {
    const int combined = combineVowel(vowel_, vowel);
    if (combined >= 0) {
      vowel_ = combined;
      rebuild();
      return;
    }
    commitCurrent();
    vowel_ = vowel;
    rebuild();
    return;
  }

  // A vowel after a closed syllable pulls the tail (or its second half) into
  // the next syllable: 값 + ㅏ -> 갑사.
  int firstTail = T_NONE;
  int secondLead = -1;
  if (splitTailForMove(tail_, firstTail, secondLead) && secondLead >= 0) {
    tail_ = firstTail;
    rebuild();  // refresh current_ with the tail that stays behind
    commitCurrent();
    lead_ = secondLead;
    vowel_ = vowel;
    tail_ = T_NONE;
    rebuild();
    return;
  }
  commitCurrent();
  vowel_ = vowel;
  rebuild();
}

bool Composer::feedLatin(const char key) {
  const int jamo = jamoFor(key);
  if (jamo < 0) return false;
  if (jamo >= kVowelFlag) {
    feedVowel(jamo - kVowelFlag);
  } else {
    feedLead(jamo);
  }
  return true;
}

void Composer::commit() {
  committed_.clear();
  current_.clear();
  text_.clear();
  lead_ = -1;
  vowel_ = -1;
  tail_ = 0;
}

bool Composer::backspace() {
  if (text_.empty()) return false;

  if (tail_ != T_NONE) {
    tail_ = splitTailForBackspace(tail_);
    rebuild();
    return true;
  }
  if (vowel_ >= 0) {
    const int base = splitVowelForBackspace(vowel_);
    vowel_ = base >= 0 ? base : -1;
    rebuild();
    return true;
  }
  if (lead_ >= 0) {
    lead_ = -1;
    rebuild();
    return true;
  }

  // The current syllable is gone. Re-open the previous one in the run so its
  // jamo come apart one backspace at a time, as a Korean IME does.
  if (!committed_.empty()) {
    size_t start = committed_.size() - 1;
    while (start > 0 && (static_cast<uint8_t>(committed_[start]) & 0xC0) == 0x80) --start;
    const std::string last = committed_.substr(start);
    committed_.resize(start);
    const uint32_t cp = decodeUtf8(last);
    if (cp >= 0xAC00 && cp <= 0xD7A3) {
      const int index = static_cast<int>(cp - 0xAC00);
      lead_ = index / (21 * 28);
      vowel_ = (index % (21 * 28)) / 28;
      tail_ = index % 28;
      // Re-open and take one step apart, so the first backspace on the
      // previous syllable is visible immediately.
      if (tail_ != T_NONE) {
        tail_ = splitTailForBackspace(tail_);
      } else if (vowel_ >= 0) {
        const int base = splitVowelForBackspace(vowel_);
        vowel_ = base >= 0 ? base : -1;
      } else {
        lead_ = -1;
      }
    } else {
      // A standalone compatibility jamo left in the run: remove it whole.
      lead_ = -1;
      vowel_ = -1;
      tail_ = 0;
    }
    rebuild();
    return true;
  }
  return false;
}

uint32_t Composer::decodeUtf8(const std::string& s) {
  if (s.empty()) return 0;
  const auto b0 = static_cast<uint8_t>(s[0]);
  if (b0 < 0x80) return b0;
  if ((b0 & 0xE0) == 0xC0 && s.size() >= 2) {
    return ((b0 & 0x1F) << 6) | (static_cast<uint8_t>(s[1]) & 0x3F);
  }
  if ((b0 & 0xF0) == 0xE0 && s.size() >= 3) {
    return ((b0 & 0x0F) << 12) | ((static_cast<uint8_t>(s[1]) & 0x3F) << 6) | (static_cast<uint8_t>(s[2]) & 0x3F);
  }
  return 0;
}

}  // namespace hangul
