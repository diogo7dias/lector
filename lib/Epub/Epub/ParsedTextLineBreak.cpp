// Hot translation unit: compiled -O2 instead of the global -Os. Its layout and
// pixel loops dominate chapter builds and page renders on the flash-cache-starved
// ESP32-C3; the size cost is confined to this file.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2")
#endif

#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <limits>
#include <vector>

#include "JustifySpacing.h"
#include "ParsedText.h"
#include "ParsedTextInternal.h"
#include "TokenBoundary.h"

using namespace parsed_text_detail;

namespace {
constexpr uint32_t DP_INF = std::numeric_limits<uint32_t>::max();
constexpr uint32_t DP_SAT = DP_INF - 1u;
// Soft-flush caps EPUB paragraphs at 750 words; bound DP scratch (8 B/word) to <= 8 KB on C3.
constexpr size_t MAX_DP_WORDS = 1024;
}  // namespace

std::vector<size_t> ParsedText::computeLineBreaks(const GfxRenderer& renderer, const int fontId, const int pageWidth,
                                                  std::vector<uint16_t>& wordWidths, std::vector<bool>& continuesVec,
                                                  std::vector<bool>& noSpaceBeforeVec) {
  if (words.empty()) {
    return {};
  }

  const int firstLineIndent = resolveFirstLineIndent(true, renderer, fontId);
  const size_t totalWordCount = words.size();

  // Guide dots only apply to pure-LTR paragraphs (they never coexist with BiDi
  // reordering). A fresh-token word (not a continuation, not a no-space break) that
  // is not line-leading gets a widened gap that holds the dot.
  const bool guideOk = guideDotsMode != GUIDE_DOTS_OFF && !blockStyle.isRtl && !hasRtlWord;
  const bool isJustified = blockStyle.alignment == CssTextAlign::Justify;
  const bool allowShrink = isJustified && !guideOk && !blockStyle.isRtl && !hasRtlWord;

  const auto gapAt = [&](const size_t j) -> int16_t {
    if (continuesVec[j]) {
      // Attached and breakable-attached boundaries both use kerning when kept on one line.
      return static_cast<int16_t>(
          renderer.getKerning(fontId, lastCodepoint(words[j - 1]), firstCodepoint(words[j]), wordStyles[j - 1]));
    }
    if (!noSpaceBeforeVec[j]) {
      return static_cast<int16_t>(guideOk
                                      ? guideDotNaturalGap(renderer, fontId, words[j - 1], words[j], wordStyles[j - 1])
                                      : spaceAdvance(renderer, fontId, lastCodepoint(words[j - 1]),
                                                     firstCodepoint(words[j]), wordStyles[j - 1]));
    }
    return 0;
  };

  // Fast path: single-line paragraphs allocate no DP tables.
  {
    const int firstLineWidth = pageWidth - firstLineIndent;
    int totalLen = calculateRubyExtraStartOffset(0, totalWordCount, renderer, fontId);
    bool fitsSingleLine = true;
    for (size_t j = 0; j < totalWordCount; ++j) {
      totalLen += wordWidths[j] + (j > 0 ? gapAt(j) : 0);
      if (totalLen > firstLineWidth) {
        fitsSingleLine = false;
        break;
      }
    }
    if (fitsSingleLine &&
        totalLen + calculateRubyExtraEndOffset(0, totalWordCount, renderer, fontId) <= firstLineWidth) {
      return {totalWordCount};
    }
  }

  const auto greedyFallback = [&]() {
    std::vector<size_t> breaks;
    size_t i = 0;
    while (i < totalWordCount) {
      size_t lineStart = i;
      if (i > 0) {
        while (lineStart + 1 < totalWordCount && continuesVec[lineStart] && words[lineStart] == " ") ++lineStart;
      }
      const int effectivePageWidth = i == 0 ? pageWidth - firstLineIndent : pageWidth;
      int currlen = calculateRubyExtraStartOffset(lineStart, totalWordCount, renderer, fontId);
      size_t bestEnd = 0;
      for (size_t j = lineStart; j < totalWordCount; ++j) {
        currlen += wordWidths[j] + (j > lineStart ? gapAt(j) : 0);
        if (currlen > effectivePageWidth) break;
        if (j + 1 < totalWordCount && !TokenBoundary::allowsBreak(continuesVec[j + 1], noSpaceBeforeVec[j + 1])) {
          continue;
        }
        if (currlen + calculateRubyExtraEndOffset(lineStart, j + 1, renderer, fontId) <= effectivePageWidth) {
          bestEnd = j + 1;
        }
      }
      if (bestEnd == 0) {
        bestEnd = lineStart + 1;
        while (bestEnd < totalWordCount &&
               !TokenBoundary::allowsBreak(continuesVec[bestEnd], noSpaceBeforeVec[bestEnd])) {
          ++bestEnd;
        }
      }
      breaks.push_back(bestEnd);
      i = bestEnd;
    }
    return breaks;
  };

  if (totalWordCount > MAX_DP_WORDS) {
    return greedyFallback();
  }

  // Compact nothrow DP scratch (8 B/word + 4 B; <= 6 KB at soft-flush cap, <= 8 KB max).
  // Falls back to zero-scratch greedy wrapping on OOM instead of abort()ing under -fno-exceptions.
  auto gaps = makeUniqueNoThrow<int16_t[]>(totalWordCount);
  auto dp = makeUniqueNoThrow<uint32_t[]>(totalWordCount + 1);
  auto ans = makeUniqueNoThrow<uint16_t[]>(totalWordCount);
  if (!gaps || !dp || !ans) {
    LOG_ERR("PTX", "OOM: DP (%u B)", static_cast<unsigned>(totalWordCount * 8 + 4));
    return greedyFallback();
  }

  // The gap before word j depends only on words j-1 and j, never on the line start, so it is
  // computed once here rather than once per candidate line. gaps[0] is unused.
  gaps[0] = 0;
  for (size_t j = 1; j < totalWordCount; ++j) {
    gaps[j] = gapAt(j);
  }

  const auto satAdd = [](const uint32_t a, const uint32_t b) -> uint32_t {
    return (b >= DP_SAT || a >= DP_SAT - b) ? DP_SAT : a + b;
  };

  const int unscaledSpaceW = std::max(1, renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR));
  const int baseSpaceW = std::max(1, (unscaledSpaceW * wordSpacing + 50) / 100);
  // CJK inter-character stretchability is independent of the Latin wordSpacing setting.
  const int cjkGapStretch = std::max(1, unscaledSpaceW / 2);

  dp[totalWordCount] = 0;

  for (size_t i = totalWordCount; i-- > 0;) {
    size_t lineStart = i;
    if (i > 0) {
      while (lineStart + 1 < totalWordCount && continuesVec[lineStart] && words[lineStart] == " ") ++lineStart;
    }
    const int effectivePageWidth = i == 0 ? pageWidth - firstLineIndent : pageWidth;
    int currlen = calculateRubyExtraStartOffset(lineStart, totalWordCount, renderer, fontId);
    size_t gapsCount = 0;
    size_t spaceGapCount = 0;
    int totalSpaceW = 0;
    dp[i] = DP_INF;
    ans[i] = static_cast<uint16_t>(totalWordCount);

    for (size_t j = lineStart; j < totalWordCount; ++j) {
      if (j > lineStart) {
        const int gap = gaps[j];
        currlen += gap;
        if (!continuesVec[j]) {
          ++gapsCount;
          if (!noSpaceBeforeVec[j]) {
            ++spaceGapCount;
            totalSpaceW += gap;
          }
        } else if (j > lineStart + 1 && continuesVec[j - 1] && words[j - 1] == " ") {
          ++gapsCount;
          ++spaceGapCount;
          totalSpaceW += wordWidths[j - 1];
        }
      }
      currlen += wordWidths[j];

      const bool isLast = j + 1 == totalWordCount;
      const int shrink =
          isLast ? 0 : JustifySpacing::maxShrinkForLine(allowShrink, gapsCount, spaceGapCount, totalSpaceW, baseSpaceW);

      // A normal continuation is unbreakable. continues=true + noSpaceBefore=true is the compact
      // breakable-attachment state used after explicit hyphen characters.
      if (!isLast && !TokenBoundary::allowsBreak(continuesVec[j + 1], noSpaceBeforeVec[j + 1])) {
        if (currlen - shrink > effectivePageWidth + (allowShrink ? baseSpaceW : 0)) {
          break;
        }
        continue;
      }

      const int extraEndOffset = calculateRubyExtraEndOffset(lineStart, j + 1, renderer, fontId);
      const int lineWidth = currlen + extraEndOffset;
      if (lineWidth - shrink > effectivePageWidth) {
        if (extraEndOffset == 0) {
          break;
        }
        continue;
      }

      uint32_t lineCost;
      if (isJustified) {
        // Strictly convex Knuth-Plass cubic badness in pure 32-bit integer math (no FPU / no 64-bit div).
        // Keeping the cost convex over the full unhyphenated ratio range prevents concave "sacrificial" rivers.
        lineCost = 10u;
        if (!isLast) {
          const int spare = effectivePageWidth - lineWidth;
          if (spare != 0) {
            const uint32_t absSpare = static_cast<uint32_t>(spare < 0 ? -spare : spare);
            uint32_t cap;
            if (spare < 0) {
              cap = static_cast<uint32_t>(std::max(1, shrink));
            } else if (gapsCount > 0) {
              const size_t cjkGaps = gapsCount - spaceGapCount;
              const int stretch = (totalSpaceW + static_cast<int>(cjkGaps) * cjkGapStretch + 1) / 2;
              cap = static_cast<uint32_t>(std::max(1, stretch));
            } else {
              cap = 1u;
            }
            const uint32_t r = (std::min<uint32_t>(absSpare, 4096u) << 6) / cap;  // 64 = 1.0
            const uint32_t rc = std::min<uint32_t>(r, 4096u);                     // ratio <= 64.0
            const uint32_t r2 = (rc * rc) >> 6;
            const uint32_t r3 = (r2 * rc) >> 6;
            uint32_t bad = ((spare < 0 ? 150u : 100u) * r3) >> 6;
            if (gapsCount == 0) {
              const uint32_t clamped = std::min<uint32_t>(absSpare, 1000u);
              bad = satAdd(bad, 500000u + clamped * clamped);
            }
            lineCost = satAdd(lineCost, bad);
          }
        }
      } else {
        lineCost = 0u;
        if (!isLast) {
          const int remainingSpace = effectivePageWidth - currlen;
          const uint32_t clamped = static_cast<uint32_t>(std::clamp(remainingSpace, 0, 8192));
          lineCost = clamped * clamped;
        }
      }

      const uint32_t totalCost = satAdd(lineCost, dp[j + 1]);
      // Favor longer lines when line-breaking costs are equal, to avoid unnecessary short lines in Chinese and Japanese
      // text.
      if (totalCost <= dp[i]) {
        dp[i] = totalCost;
        ans[i] = static_cast<uint16_t>(j + 1);
      }
    }

    // Handle oversized word: if no valid configuration found, force it onto its own line
    // so one oversized token does not cascade-break preceding words.
    if (dp[i] == DP_INF) {
      size_t endIdx = lineStart + 1;
      if (isJustified) {
        while (endIdx < totalWordCount && !TokenBoundary::allowsBreak(continuesVec[endIdx], noSpaceBeforeVec[endIdx])) {
          ++endIdx;
        }
        dp[i] = satAdd(1000000u, dp[endIdx]);
      } else {
        dp[i] = dp[endIdx];
      }
      ans[i] = static_cast<uint16_t>(endIdx);
    }
  }

  // Stores the index of the word that starts the next line (last_word_index + 1)
  std::vector<size_t> lineBreakIndices;
  size_t currentWordIndex = 0;

  while (currentWordIndex < totalWordCount) {
    size_t nextBreakIndex = ans[currentWordIndex];

    // Safety check: prevent infinite loop if nextBreakIndex doesn't advance
    if (nextBreakIndex <= currentWordIndex) {
      nextBreakIndex = currentWordIndex + 1;
    }

    lineBreakIndices.push_back(nextBreakIndex);
    currentWordIndex = nextBreakIndex;
  }

  return lineBreakIndices;
}
