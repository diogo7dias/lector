// Hot translation unit: compiled -O2 instead of the global -Os. Its layout and
// pixel loops dominate chapter builds and page renders on the flash-cache-starved
// ESP32-C3; the size cost is confined to this file.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2")
#endif

#include <BidiUtils.h>
#include <GfxRenderer.h>
#include <Utf8.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>

#include "InlineImageToken.h"
#include "ParsedText.h"
#include "ParsedTextInternal.h"

using namespace parsed_text_detail;

void ParsedText::layoutAndExtractLines(const GfxRenderer& renderer, const int fontId, const uint16_t viewportWidth,
                                       const LineSinkFn processLine, void* const processLineCtx,
                                       const bool includeLastLine, const size_t maxLines) {
  if (words.empty()) {
    return;
  }

  // Per-paragraph RTL auto-detection: only when CSS/HTML didn't explicitly set direction.
  // Explicit dir="ltr" must be respected and not overridden by content heuristic.
  if (!blockStyle.directionDefined && hasRtlWord) {
    // Check the first few words for RTL letter codepoints (no heap allocation).
    const size_t wordsToScan = std::min(words.size(), RTL_PARAGRAPH_PROBE_WORDS);
    for (size_t i = 0; i < wordsToScan; ++i) {
      if (BidiUtils::startsWithRtl(words[i].c_str(), BidiUtils::RTL_PARAGRAPH_PROBE_DEPTH)) {
        blockStyle.isRtl = true;
        break;
      }
    }
  }

  isNaturalAlign =
      blockStyle.alignment == CssTextAlign::Justify ||
      (blockStyle.isRtl ? blockStyle.alignment == CssTextAlign::Right : blockStyle.alignment == CssTextAlign::Left);

  // Ensure SD card font glyph metrics are loaded before measuring word widths.
  // For flash-based fonts isSdCardFont() returns false and this block is skipped
  // entirely — no heap allocation. For SD card fonts this reads glyph metadata
  // (advanceX only, no bitmaps) for all unique codepoints in this paragraph so
  // that calculateWordWidths() can measure text without on-demand SD I/O.
  // Every size in the paragraph measures through its own font: the block font plus any
  // inline-size slots resolved by the parser.
  int32_t paragraphFonts[MAX_SIZE_SLOTS] = {fontId};
  size_t paragraphFontCount = 1;
  for (uint8_t slot = 1; slot < sizeSlotCount; ++slot) {
    const int32_t slotFont = sizeSlotFontIds[slot];
    if (slotFont != 0 && std::find(paragraphFonts, paragraphFonts + paragraphFontCount, slotFont) ==
                             paragraphFonts + paragraphFontCount) {
      paragraphFonts[paragraphFontCount++] = slotFont;
    }
  }
  if (renderer.isSdCardFont(fontId) ||
      std::any_of(paragraphFonts + 1, paragraphFonts + paragraphFontCount,
                  [&renderer](const int32_t font) { return renderer.isSdCardFont(font); })) {
    // Style mask: only ask the SD font to load advances for styles actually
    // used in this paragraph. Style index is the low two bits (regular/bold/
    // italic/bold-italic); the underline bit is irrelevant to advance metrics.
    uint8_t styleMask = 0;
    for (auto s : wordStyles) {
      styleMask |= static_cast<uint8_t>(1u << (static_cast<uint8_t>(s) & 0x03));
    }
    if (styleMask == 0) styleMask = 0x01;  // defensive: regular only
    const bool includeSmallCaps = std::any_of(wordSizeSlots.begin(), wordSizeSlots.end(), [](const uint8_t slot) {
      return (slot & TextBlock::SMALL_CAPS_SLOT_FLAG) != 0;
    });
    for (size_t i = 0; i < paragraphFontCount; ++i) {
      if (renderer.isSdCardFont(paragraphFonts[i])) {
        renderer.ensureSdCardFontReady(paragraphFonts[i], words, styleMask, includeSmallCaps);
      }
    }
    // The guide dot glyph is always drawn in the regular style; preload it too so
    // the widened-gap measurement and draw never trigger on-demand SD I/O.
    // Needed in hidden mode too: the widened gap is measured from the dot's advance.
    if (guideDotsMode != GUIDE_DOTS_OFF && renderer.isSdCardFont(fontId)) {
      renderer.ensureSdCardFontReady(fontId, GUIDE_DOT_UTF8, 0x01);
    }
  }

  const int pageWidth = viewportWidth;
  auto wordWidths = calculateWordWidths(renderer, fontId);
  if (splitOverwideHangulRuns(pageWidth, wordWidths, renderer, fontId)) {
    wordWidths = calculateWordWidths(renderer, fontId);
  }

  const auto lineBreakIndices =
      computeLineBreaks(renderer, fontId, pageWidth, wordWidths, wordContinues, wordNoSpaceBefore);
  const size_t lineCount = std::min(maxLines, includeLastLine ? lineBreakIndices.size() : lineBreakIndices.size() - 1);

  const bool endIsKnown = includeLastLine && lineCount == lineBreakIndices.size();
  for (size_t i = 0; i < lineCount; ++i) {
    linesAfterCurrent = endIsKnown ? static_cast<int>(lineCount - 1 - i) : -1;
    extractLine(i, pageWidth, wordWidths, wordContinues, wordNoSpaceBefore, lineBreakIndices, processLine,
                processLineCtx, renderer, fontId);
  }
  linesAfterCurrent = -1;
  // A full pass ends the paragraph; the block may then be reused for the next one.
  paragraphContinues =
      (!includeLastLine || lineCount < lineBreakIndices.size()) && (paragraphContinues || lineCount > 0);

  // Remove consumed words so size() reflects only remaining words
  if (lineCount > 0) {
    const size_t consumed = lineBreakIndices[lineCount - 1];
    words.erase(words.begin(), words.begin() + consumed);
    wordStyles.erase(wordStyles.begin(), wordStyles.begin() + consumed);
    wordContinues.erase(wordContinues.begin(), wordContinues.begin() + consumed);
    wordNoSpaceBefore.erase(wordNoSpaceBefore.begin(), wordNoSpaceBefore.begin() + consumed);
    wordFocusBoundary.erase(wordFocusBoundary.begin(), wordFocusBoundary.begin() + consumed);
    wordSizeSlots.erase(wordSizeSlots.begin(), wordSizeSlots.begin() + consumed);
    eraseVisibleOffsetPrefix(consumed);
    if (!rubyTexts.empty()) {
      const size_t rtConsumed = std::min(consumed, rubyTexts.size());
      rubyTexts.erase(rubyTexts.begin(), rubyTexts.begin() + rtConsumed);
    }
  }
}

// Keep-all has one exception: a Korean word wider than the line (or table cell) would run off
// the edge, so its run is split between syllables. The pieces are breakable, non-stretching
// attachments, so the line breaker fills each line greedily and justification never spreads them.
bool ParsedText::splitOverwideHangulRuns(const int pageWidth, const std::vector<uint16_t>& wordWidths,
                                         const GfxRenderer& renderer, const int fontId) {
  const int firstLineWidth = pageWidth - resolveFirstLineIndent(true, renderer, fontId);
  bool split = false;
  for (size_t end = words.size(); end > 0;) {
    size_t start = end - 1;
    int runWidth = wordWidths[start];
    while (start > 0 && !TokenBoundary::allowsBreak(wordContinues[start], wordNoSpaceBefore[start])) {
      runWidth += wordWidths[--start];
    }
    if (runWidth > (start == 0 ? firstLineWidth : pageWidth)) {
      for (size_t i = end; i-- > start;) split |= splitHangulToken(i);
    }
    end = start;
  }
  return split;
}

bool ParsedText::splitHangulToken(const size_t index) {
  if (index < rubyTexts.size() && !rubyTexts[index].empty()) return false;
  const auto offsets = cjkCharacterBreakByteOffsets(words[index], /*splitHangul=*/true);
  if (offsets.empty()) return false;

  const std::string word = std::move(words[index]);
  std::vector<std::string> pieces;
  pieces.reserve(offsets.size() + 1);
  size_t pieceStart = 0;
  for (const size_t offset : offsets) {
    pieces.emplace_back(word, pieceStart, offset - pieceStart);
    pieceStart = offset;
  }
  pieces.emplace_back(word, pieceStart);

  uint32_t visibleOffset = visibleOffsetAt(index);
  for (size_t k = 1; k < pieces.size(); ++k) {
    visibleOffset += countCodepoints(pieces[k - 1]);
    insertVisibleOffset(index + k, visibleOffset);
  }
  const size_t added = pieces.size() - 1;
  const auto pos = static_cast<std::ptrdiff_t>(index + 1);
  const EpdFontFamily::Style style = wordStyles[index];
  wordStyles.insert(wordStyles.begin() + pos, added, style);
  wordContinues.insert(wordContinues.begin() + pos, added, true);
  wordNoSpaceBefore.insert(wordNoSpaceBefore.begin() + pos, added, true);
  wordFocusBoundary.insert(wordFocusBoundary.begin() + pos, added, 0);
  wordSizeSlots.insert(wordSizeSlots.begin() + pos, added, wordSizeSlots[index]);
  if (!rubyTexts.empty()) rubyTexts.insert(rubyTexts.begin() + pos, added, std::string());
  words[index] = std::move(pieces[0]);
  words.insert(words.begin() + pos, std::make_move_iterator(pieces.begin() + 1), std::make_move_iterator(pieces.end()));
  return true;
}

static inline bool isCjkIdeograph(uint32_t cp) {
  return (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
         (cp >= 0x20000 && cp <= 0x3FFFF);
}

// The first word of a line may have its ruby characters wider than the word (the base text). In that case, we need to
// move the base text to the right a bit so that ruby text doesn't overflow the left border, and it is still centered
// over the base text. This function calculates how much we need to move the base text to the right.
int ParsedText::calculateRubyExtraStartOffset(const size_t wordIdx, const size_t maxWordIdx,
                                              const GfxRenderer& renderer, const int fontId) const {
  if (rubyTexts.empty() || wordIdx >= rubyTexts.size() || rubyTexts[wordIdx].empty() ||
      (wordStyles[wordIdx] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    return 0;
  }

  size_t groupWordCount = 1;
  while (wordIdx + groupWordCount < maxWordIdx &&
         (wordStyles[wordIdx + groupWordCount] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    groupWordCount++;
  }
  int groupActualWidth = 0;
  for (size_t k = 0; k < groupWordCount; ++k) {
    groupActualWidth += measureWordWidth(renderer, fontId, words[wordIdx + k], wordStyles[wordIdx + k]);
  }
  const int rubyWidth = renderer.getTextAdvanceX(fontId, rubyTexts[wordIdx].c_str(), EpdFontFamily::SUP);
  if (rubyWidth <= groupActualWidth) {
    return 0;
  }

  const int leftOverlap = (rubyWidth - groupActualWidth) / 2;

  // This function is only ever called for the first word of a line.
  // words[wordIdx - 1], if it exists, is always the last word of the *prior* line
  // and cannot absorb any left overhang on the current line.
  // The full leftOverlap must therefore be reserved as a visual indent so the
  // ruby text does not overflow the left margin.
  return leftOverlap;
}

// The last ruby group on a line may have its ruby characters wider than the group's base text.
// The right half of that overhang protrudes past the last base character. This function returns
// the amount of right-margin space that must be reserved so the ruby does not overflow the right
// border. It mirrors calculateRubyExtraStartOffset: words[lineBreak] is on the *next* line and
// cannot absorb any of the right overhang on the current line, so the full rightOverlap is returned.
int ParsedText::calculateRubyExtraEndOffset(const size_t lineStartIdx, const size_t lineBreakIdx,
                                            const GfxRenderer& renderer, const int fontId) const {
  if (rubyTexts.empty() || lineBreakIdx == 0 || lineStartIdx >= lineBreakIdx) {
    return 0;
  }

  // Walk backwards from the last word to find the leader of the last ruby group on the line.
  size_t leaderIdx = lineBreakIdx - 1;
  while (leaderIdx > lineStartIdx && (wordStyles[leaderIdx] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    leaderIdx--;
  }

  // leaderIdx must be a ruby group leader (non-empty ruby, no RUBY_CONTINUE flag).
  if (leaderIdx >= rubyTexts.size() || rubyTexts[leaderIdx].empty() ||
      (wordStyles[leaderIdx] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    return 0;
  }

  // Measure the group.
  int groupActualWidth = 0;
  for (size_t k = leaderIdx; k < lineBreakIdx; ++k) {
    groupActualWidth += measureWordWidth(renderer, fontId, words[k], wordStyles[k]);
  }
  const int rubyWidth = renderer.getTextAdvanceX(fontId, rubyTexts[leaderIdx].c_str(), EpdFontFamily::SUP);
  if (rubyWidth <= groupActualWidth) {
    return 0;
  }

  return (rubyWidth - groupActualWidth) / 2;
}

int ParsedText::wordFontId(const size_t wordIndex, const int blockFontId) const {
  const uint8_t slot = wordSizeSlots[wordIndex] & ~TextBlock::SMALL_CAPS_SLOT_FLAG;
  return slot == 0 || sizeSlotFontIds[slot] == 0 ? blockFontId : sizeSlotFontIds[slot];
}

uint8_t ParsedText::sizeSlotFor(const float scale, const bool monospace) {
  uint8_t nearest = 0;
  for (uint8_t slot = 1; slot < sizeSlotCount; ++slot) {
    if (sizeSlotMonospace[slot] != monospace) continue;
    if (std::fabs(sizeSlotScales[slot] - scale) < 0.01f) return slot;
    if (nearest == 0 || std::fabs(sizeSlotScales[slot] - scale) < std::fabs(sizeSlotScales[nearest] - scale)) {
      nearest = slot;
    }
  }
  if (sizeSlotCount < MAX_SIZE_SLOTS) {
    sizeSlotScales[sizeSlotCount] = scale;
    sizeSlotMonospace[sizeSlotCount] = monospace;
    return sizeSlotCount++;
  }
  if (nearest != 0) return nearest;
  uint8_t fallback = 1;
  for (uint8_t slot = 2; slot < sizeSlotCount; ++slot) {
    if (std::fabs(sizeSlotScales[slot] - scale) < std::fabs(sizeSlotScales[fallback] - scale)) fallback = slot;
  }
  return fallback;
}

std::vector<uint16_t> ParsedText::calculateWordWidths(const GfxRenderer& renderer, const int fontId) {
  std::vector<uint16_t> wordWidths;
  wordWidths.reserve(words.size());

  for (size_t i = 0; i < words.size(); ++i) {
    uint16_t imageId, imageWidth, imageHeight;
    if (parseInlineImageToken(words[i], imageId, imageWidth, imageHeight)) {
      wordWidths.push_back(imageWidth);
      continue;
    }
    const int width =
        measureFocusWordWidth(renderer, wordFontId(i, fontId), words[i], getWordStyleAt(i), wordFocusBoundary[i]);
    // NBSP is an attached space token, not an ordinary gap. Keep it unbreakable.
    wordWidths.push_back(words[i] == " " ? (width * wordSpacing + 50) / 100 : width);
  }

  // Adjust widths for ruby groups to comply with JLReq standards
  if (!rubyTexts.empty()) {
    struct RubyGroupInfo {
      size_t start;
      size_t count;
      int baseWidth;
      int rubyWidth;
      int leftOverlap;
      int rightOverlap;
    };

    std::vector<RubyGroupInfo> groups;
    for (size_t i = 0; i < words.size(); ++i) {
      if (i < rubyTexts.size() && !rubyTexts[i].empty() && (wordStyles[i] & EpdFontFamily::RUBY_CONTINUE) == 0) {
        RubyGroupInfo g;
        g.start = i;
        g.baseWidth = wordWidths[i];
        g.count = 1;
        while (i + g.count < words.size() && (wordStyles[i + g.count] & EpdFontFamily::RUBY_CONTINUE) != 0) {
          g.baseWidth += wordWidths[i + g.count];
          g.count++;
        }
        g.rubyWidth = renderer.getTextAdvanceX(fontId, rubyTexts[i].c_str(), EpdFontFamily::SUP);
        g.leftOverlap = std::max(0, (g.rubyWidth - g.baseWidth) / 2);
        g.rightOverlap = std::max(0, (g.rubyWidth - g.baseWidth) / 2);
        groups.push_back(g);
        i += g.count - 1;
      }
    }

    // Adjust widths based on adjacent characters and group-to-group spacing
    for (size_t gIdx = 0; gIdx < groups.size(); ++gIdx) {
      const auto& g = groups[gIdx];

      // 1. Preceding character (left overhang)
      if (g.start > 0) {
        const uint32_t cpPrev = lastCodepoint(words[g.start - 1]);
        if (isCjkIdeograph(cpPrev)) {
          wordWidths[g.start - 1] += g.leftOverlap;
        } else {
          const int maxLeftOverhang = wordWidths[g.start - 1] / 2;
          wordWidths[g.start - 1] += std::max(0, g.leftOverlap - maxLeftOverhang);
        }
      }

      // 2. Succeeding character (right overhang / group collision)
      const size_t nextIdx = g.start + g.count;
      if (nextIdx < words.size()) {
        if (gIdx + 1 < groups.size() && groups[gIdx + 1].start == nextIdx) {
          // Adjacent ruby groups: compute collision
          const auto& nextG = groups[gIdx + 1];
          const int collision = g.rightOverlap + nextG.leftOverlap;
          if (collision > 0) {
            wordWidths[g.start + g.count - 1] += collision;
          }
        } else {
          // Regular character following: check if it's Kanji
          const uint32_t cpNext = firstCodepoint(words[nextIdx]);
          if (isCjkIdeograph(cpNext)) {
            wordWidths[g.start + g.count - 1] += g.rightOverlap;
          } else {
            const int maxRightOverhang = wordWidths[nextIdx] / 2;
            wordWidths[g.start + g.count - 1] += std::max(0, g.rightOverlap - maxRightOverhang);
          }

          // Check if there is another ruby group further ahead separated only by non-ideographs
          if (gIdx + 1 < groups.size()) {
            const auto& nextG = groups[gIdx + 1];
            bool onlyNonIdeographsInBetween = true;
            int gapWidth = 0;
            for (size_t k = nextIdx; k < nextG.start; ++k) {
              const uint32_t cp = firstCodepoint(words[k]);
              if (isCjkIdeograph(cp)) {
                onlyNonIdeographsInBetween = false;
                break;
              }
              gapWidth += wordWidths[k];
            }
            if (onlyNonIdeographsInBetween) {
              const int maxRightOverhang = wordWidths[g.start + g.count - 1] / 2;
              const int maxLeftOverhang = wordWidths[nextG.start - 1] / 2;
              const int allowedRight = std::min(g.rightOverlap, maxRightOverhang);
              const int allowedLeft = std::min(nextG.leftOverlap, maxLeftOverhang);
              const int touchOverlap = allowedRight + allowedLeft - gapWidth;
              if (touchOverlap > 0) {
                wordWidths[g.start + g.count - 1] += touchOverlap;
              }
            }
          }
        }
      }
    }
  }

  return wordWidths;
}
