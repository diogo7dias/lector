#pragma once

// Private helpers shared across the ParsedText*.cpp translation units.

#include <GfxRenderer.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "CjkPunctuation.h"
#include "TokenBoundary.h"

namespace parsed_text_detail {

// Soft hyphen byte pattern used throughout EPUBs (UTF-8 for U+00AD).
constexpr char SOFT_HYPHEN_UTF8[] = "\xC2\xAD";
constexpr size_t SOFT_HYPHEN_BYTES = 2;
// Paragraph-level direction: scan the first N words to find base direction.
constexpr size_t RTL_PARAGRAPH_PROBE_WORDS = 3;
// Per-word: scan enough chars to see through leading neutrals (quotes, numbers)
// before giving up. 64 is a hedge for pathological cases like long numeric tokens.
constexpr int RTL_PER_WORD_PROBE_DEPTH = 64;

// Byte-level pre-check: Hebrew UTF-8 lead bytes 0xD6-0xD7, Arabic/Syriac 0xD8-0xDB.
inline bool mayContainRtlBytes(const char* str) {
  for (const auto* p = reinterpret_cast<const unsigned char*>(str); *p; ++p) {
    if (*p >= 0xD6 && *p <= 0xDB) return true;
  }
  return false;
}

// Returns the first rendered codepoint of a word (skipping leading soft hyphens).
inline uint32_t firstCodepoint(const std::string& word) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(word.c_str());
  while (true) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    if (cp == 0) return 0;
    if (cp != 0x00AD) return cp;  // skip soft hyphens
  }
}

// Returns the last codepoint of a word by scanning backward for the start of the last UTF-8 sequence.
inline uint32_t lastCodepoint(const std::string& word) {
  if (word.empty()) return 0;
  // UTF-8 continuation bytes start with 10xxxxxx; scan backward to find the leading byte.
  size_t i = word.size() - 1;
  while (i > 0 && (static_cast<uint8_t>(word[i]) & 0xC0) == 0x80) {
    --i;
  }
  const auto* ptr = reinterpret_cast<const unsigned char*>(word.c_str() + i);
  return utf8NextCodepoint(&ptr);
}

inline bool containsSoftHyphen(const std::string& word) { return word.find(SOFT_HYPHEN_UTF8) != std::string::npos; }

// Guide dot: a middle dot (U+00B7) drawn in the widened gap between words.
constexpr char GUIDE_DOT_UTF8[] = "\xC2\xB7";
constexpr uint32_t GUIDE_DOT_CODEPOINT = 0x00B7;

// Advance width of the guide dot glyph itself (always drawn in the regular style).
inline int guideDotAdvance(const GfxRenderer& renderer, const int fontId) {
  return renderer.getTextAdvanceX(fontId, GUIDE_DOT_UTF8, EpdFontFamily::REGULAR);
}

inline bool containsCjkBreakableCodepoint(const std::string& text) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(text.c_str());
  while (*ptr) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    if (utf8IsCjkBreakable(cp)) {
      return true;
    }
  }
  return false;
}

inline uint32_t countCodepoints(const std::string_view text) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(text.data());
  const auto* const end = ptr + text.size();
  uint32_t count = 0;
  while (ptr < end) {
    utf8NextCodepoint(&ptr);
    count++;
  }
  return count;
}

inline bool cjkBoundaryAllowsBreak(const uint32_t leftCp, const uint32_t rightCp) {
  if (!utf8IsCjkBreakable(leftCp) && !utf8IsCjkBreakable(rightCp)) return false;
  if (isNoBreakAfterCjkPunctuation(leftCp) || isNoBreakBeforeCjkPunctuation(rightCp)) return false;
  if (utf8IsCombiningMark(rightCp)) return false;
  return true;
}

// Korean separates words with spaces, so a boundary touching Hangul is never a gap-less break.
inline bool hasCjkBreakOpportunityBetween(const uint32_t leftCp, const uint32_t rightCp) {
  if (utf8IsHangul(leftCp) || utf8IsHangul(rightCp)) return false;
  return cjkBoundaryAllowsBreak(leftCp, rightCp);
}

// splitHangul is only for a Korean word too wide for the line; any other word holding Hangul stays whole.
inline std::vector<size_t> cjkCharacterBreakByteOffsets(const std::string& text, const bool splitHangul = false) {
  // A word holding Hangul is a Korean word, Hanja and all, so it stays one token. Runs for every
  // word in a book, so Latin and Korean words leave before anything is allocated.
  bool hasCjkBreakable = false;
  for (const auto* p = reinterpret_cast<const unsigned char*>(text.c_str()); *p;) {
    const uint32_t cp = utf8NextCodepoint(&p);
    if (!splitHangul && utf8IsHangul(cp)) return {};
    if (utf8IsCjkBreakable(cp)) hasCjkBreakable = true;
  }
  if (!hasCjkBreakable) return {};

  const auto allowsBreak = [splitHangul](const uint32_t current, const uint32_t next) {
    return splitHangul ? cjkBoundaryAllowsBreak(current, next) : hasCjkBreakOpportunityBetween(current, next);
  };
  // Two passes over the UTF-8, counting first, so no per-codepoint staging buffer is needed and
  // a word without an accepted boundary allocates nothing.
  const auto* const start = reinterpret_cast<const unsigned char*>(text.c_str());
  size_t boundaryCount = 0;
  const auto* ptr = start;
  uint32_t previous = utf8NextCodepoint(&ptr);
  while (previous != 0 && *ptr) {
    const uint32_t current = utf8NextCodepoint(&ptr);
    if (current == 0) break;
    if (allowsBreak(previous, current)) ++boundaryCount;
    previous = current;
  }
  if (boundaryCount == 0) return {};

  std::vector<size_t> allowedOffsets;
  allowedOffsets.reserve(boundaryCount);
  ptr = start;
  previous = utf8NextCodepoint(&ptr);
  while (previous != 0 && *ptr) {
    const size_t offset = static_cast<size_t>(ptr - start);
    const uint32_t current = utf8NextCodepoint(&ptr);
    if (current == 0) break;
    if (allowsBreak(previous, current)) allowedOffsets.push_back(offset);
    previous = current;
  }
  return allowedOffsets;
}

// Byte offsets right after each visible hyphen or dash run where a line may break. A run such as
// "——" stays whole, and a dash that opens the word ("-5") is no break point.
inline std::vector<size_t> explicitHyphenBreakByteOffsets(const std::string& text, const bool attachToPrevious) {
  std::vector<size_t> breakOffsets;
  const auto* ptr = reinterpret_cast<const unsigned char*>(text.c_str());
  const auto* const start = ptr;
  const auto* const end = ptr + text.size();
  bool hasLeadingContent = attachToPrevious;
  while (ptr < end) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    if (cp == 0) break;
    if (TokenBoundary::allowsBreakAfterExplicitHyphen(cp)) {
      while (ptr < end) {
        const auto* const nextStart = ptr;
        if (!TokenBoundary::allowsBreakAfterExplicitHyphen(utf8NextCodepoint(&ptr))) {
          ptr = nextStart;
          break;
        }
      }
      if (hasLeadingContent && ptr < end) breakOffsets.push_back(static_cast<size_t>(ptr - start));
    }
    hasLeadingContent = true;
  }
  return breakOffsets;
}

// Removes every soft hyphen in-place so rendered glyphs match measured widths.
inline void stripSoftHyphensInPlace(std::string& word) {
  size_t pos = 0;
  while ((pos = word.find(SOFT_HYPHEN_UTF8, pos)) != std::string::npos) {
    word.erase(pos, SOFT_HYPHEN_BYTES);
  }
}

// Returns the advance width for a word while ignoring soft hyphen glyphs.
// Uses advance width (sum of glyph advances + kerning) rather than bounding box width so that italic glyph overhangs
// don't inflate inter-word spacing.
inline uint16_t measureWordWidth(const GfxRenderer& renderer, const int fontId, const std::string& word,
                                 const EpdFontFamily::Style style) {
  if (word.size() == 1 && word[0] == ' ') {
    return renderer.getSpaceWidth(fontId, style);
  }
  const bool hasSoftHyphen = containsSoftHyphen(word);
  if (!hasSoftHyphen) {
    return renderer.getTextAdvanceX(fontId, word.c_str(), style);
  }

  std::string sanitized = word;
  stripSoftHyphensInPlace(sanitized);
  return renderer.getTextAdvanceX(fontId, sanitized.c_str(), style);
}

// True when a token ends with a hyphen or dash that allows a line break after it. U+00AD is
// excluded because it renders as nothing; U+2011 because forbidding that break is its purpose.
inline bool endsWithBreakableHyphen(const std::string& token) {
  if (token.empty()) return false;
  return TokenBoundary::allowsBreakAfterExplicitHyphen(lastCodepoint(token));
}

// Focus Reading renders the first `focusBoundary` bytes of a token bold and the rest at the
// token's own style; 0 means no emphasis. The bold run is at most 9 codepoints (see addWord),
// so it is copied to a stack buffer rather than a substring: this runs once per word during
// pagination and must not allocate.
constexpr size_t FOCUS_PREFIX_BUF_SIZE = 40;

// Advance from the token origin to the start of its regular-weight suffix: the bold prefix plus
// the kerning across the weight change. Doubles as the suffix's x offset inside the word.
inline uint16_t measureFocusPrefixAdvance(const GfxRenderer& renderer, const int fontId, const std::string& word,
                                          const EpdFontFamily::Style style, const uint8_t focusBoundary) {
  char prefixBuf[FOCUS_PREFIX_BUF_SIZE];
  const size_t prefixLen = std::min<size_t>(focusBoundary, FOCUS_PREFIX_BUF_SIZE - 1);
  memcpy(prefixBuf, word.data(), prefixLen);
  prefixBuf[prefixLen] = '\0';

  const auto boldStyle = static_cast<EpdFontFamily::Style>(style | EpdFontFamily::BOLD);
  const auto* suffixPtr = reinterpret_cast<const unsigned char*>(word.c_str() + focusBoundary);
  const int kerning = renderer.getKerning(fontId, lastCodepoint(prefixBuf), utf8NextCodepoint(&suffixPtr), boldStyle);
  return static_cast<uint16_t>(renderer.getTextAdvanceX(fontId, prefixBuf, boldStyle) + kerning);
}

// Advance width of a whole token, accounting for a bold focus prefix when it has one.
inline uint16_t measureFocusWordWidth(const GfxRenderer& renderer, const int fontId, const std::string& word,
                                      const EpdFontFamily::Style style, const uint8_t focusBoundary) {
  if (focusBoundary == 0) {
    return measureWordWidth(renderer, fontId, word, style);
  }
  if (focusBoundary >= word.size()) {
    // The bold run covers the whole token.
    return measureWordWidth(renderer, fontId, word, static_cast<EpdFontFamily::Style>(style | EpdFontFamily::BOLD));
  }
  const uint16_t suffixWidth =
      static_cast<uint16_t>(renderer.getTextAdvanceX(fontId, word.c_str() + focusBoundary, style));
  return measureFocusPrefixAdvance(renderer, fontId, word, style, focusBoundary) + suffixWidth;
}

// Checks if a UTF-8 codepoint should be counted as part of a word for Focus Reading
inline bool isWordCharacter(uint32_t cp) {
  // ASCII range (Catches 95%+ of characters immediately)
  if (cp < 128) {
    // Bitwise trick: (cp | 0x20) converts uppercase ASCII to lowercase.
    // This checks for A-Z and a-z mathematically, avoiding memory lookups and <cctype>
    return ((cp | 0x20) >= 'a' && (cp | 0x20) <= 'z') || cp == '\'';
  }

  // General Punctuation Block, Currency, Math, Arrows, & Symbols (0x2000 - 0x2BFF)
  if (cp >= 0x2000 && cp <= 0x2BFF) {
    // Explicitly allow smart quotes, reject all other general punctuation (em-dashes, etc.)
    return cp == 0x2018 || cp == 0x2019;
  }

  // Latin-1 Punctuation Block (0x00A1 - 0x00BF)
  if (cp >= 0x00A1 && cp <= 0x00BF) {
    // Allow ordinal indicators and micro sign, reject the rest (¡, ¿, «, », etc.)
    return cp == 0x00AA || cp == 0x00B5 || cp == 0x00BA;
  }

  // Rejects Two-em dash, Three-em dash, Double oblique hyphen, etc.
  if (cp >= 0x2E00 && cp <= 0x2E7F) return false;

  // Rejects Modifier Minus (0x02D7), Small Hyphen (0xFE63), and Fullwidth Hyphen (0xFF0D)
  if (cp == 0x02D7 || cp == 0xFE63 || cp == 0xFF0D) return false;
  // Assume all other Unicode ranges (accented letters, Cyrillic, Greek, etc.) are valid

  return true;
}

}  // namespace parsed_text_detail
