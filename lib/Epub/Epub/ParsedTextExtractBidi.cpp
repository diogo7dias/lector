// Hot translation unit: compiled -O2 instead of the global -Os. Its layout and
// pixel loops dominate chapter builds and page renders on the flash-cache-starved
// ESP32-C3; the size cost is confined to this file.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2")
#endif

#include <GfxRenderer.h>

#include <vector>

#include "JustifySpacing.h"
#include "ParsedText.h"
#include "ParsedTextInternal.h"

using namespace parsed_text_detail;

void ParsedText::positionReorderedLine(const size_t lastBreakAt, const int effectivePageWidth,
                                       const int firstLineIndent, const int extraStartOffset, const int extraEndOffset,
                                       const bool isLastLine, const CssTextAlign effectiveAlignment,
                                       const std::vector<uint16_t>& wordWidths, const std::vector<bool>& continuesVec,
                                       const std::vector<bool>& noSpaceBeforeVec, const GfxRenderer& renderer,
                                       const int fontId, std::vector<std::string>& lineWords,
                                       std::vector<EpdFontFamily::Style>& lineWordStyles,
                                       std::vector<int16_t>& lineXPos) {
  reorderedWordsScratch.clear();
  reorderedStylesScratch.clear();
  reorderedWidthsScratch.clear();
  reorderedContinuesScratch.clear();
  reorderedNoSpaceBeforeScratch.clear();
  reorderedFocusBoundaryScratch.clear();
  reorderedWordsScratch.reserve(visualOrderScratch.size());
  reorderedStylesScratch.reserve(visualOrderScratch.size());
  reorderedWidthsScratch.reserve(visualOrderScratch.size());
  reorderedContinuesScratch.reserve(visualOrderScratch.size());
  reorderedNoSpaceBeforeScratch.reserve(visualOrderScratch.size());
  reorderedFocusBoundaryScratch.reserve(visualOrderScratch.size());

  for (size_t i = 0; i < visualOrderScratch.size(); ++i) {
    const uint16_t src = visualOrderScratch[i];
    reorderedWordsScratch.push_back(std::move(lineWords[src]));
    reorderedStylesScratch.push_back(lineWordStyles[src]);
    reorderedWidthsScratch.push_back(wordWidths[lastBreakAt + src]);
    reorderedFocusBoundaryScratch.push_back(wordFocusBoundary[lastBreakAt + src]);

    // Continuation means "no break/gap between two adjacent logical tokens".
    // After visual reordering (common in RTL), an adjacent logical pair can appear
    // as either (prev -> curr) or (curr -> prev) in visual order; preserve both.
    bool continues = false;
    if (i > 0) {
      const size_t prevSrc = visualOrderScratch[i - 1];
      const size_t currSrc = src;
      const bool forwardAdjacent = currSrc == prevSrc + 1;
      const bool reverseAdjacent = prevSrc == currSrc + 1;

      if (forwardAdjacent && continuesVec[lastBreakAt + currSrc]) {
        continues = true;
      } else if (reverseAdjacent && continuesVec[lastBreakAt + prevSrc]) {
        continues = true;
      }
    }
    reorderedContinuesScratch.push_back(continues);
    reorderedNoSpaceBeforeScratch.push_back(!continues && noSpaceBeforeVec[lastBreakAt + src]);
  }

  int reorderedWordWidthSum = 0;
  size_t reorderedGapCount = 0;
  int reorderedNaturalGaps = 0;
  for (size_t wordIdx = 0; wordIdx < reorderedWidthsScratch.size(); wordIdx++) {
    reorderedWordWidthSum += reorderedWidthsScratch[wordIdx];
    if (wordIdx > 0 && reorderedNoSpaceBeforeScratch[wordIdx]) {
      // Unicode break opportunity with no inserted Latin-style space. It is still
      // a stretchable gap for justified CJK text.
      reorderedGapCount++;
    } else if (wordIdx > 0 && !reorderedContinuesScratch[wordIdx]) {
      reorderedGapCount++;
      reorderedNaturalGaps +=
          spaceAdvance(renderer, fontId, lastCodepoint(reorderedWordsScratch[wordIdx - 1]),
                       firstCodepoint(reorderedWordsScratch[wordIdx]), reorderedStylesScratch[wordIdx - 1]);
    } else if (wordIdx > 0 && reorderedContinuesScratch[wordIdx]) {
      if (reorderedWordsScratch[wordIdx] == " " && wordIdx + 1 < reorderedWidthsScratch.size() &&
          reorderedContinuesScratch[wordIdx + 1]) {
        reorderedGapCount++;
      }
      reorderedNaturalGaps +=
          renderer.getKerning(fontId, lastCodepoint(reorderedWordsScratch[wordIdx - 1]),
                              firstCodepoint(reorderedWordsScratch[wordIdx]), reorderedStylesScratch[wordIdx - 1]);
    }
  }

  const int reorderedSpare =
      effectivePageWidth - extraStartOffset - extraEndOffset - reorderedWordWidthSum - reorderedNaturalGaps;
  JustifySpacing reorderedJustifySpacing(
      effectiveAlignment == CssTextAlign::Justify && !isLastLine ? reorderedSpare : 0, reorderedGapCount);
  const int contentWidth = reorderedWordWidthSum + reorderedNaturalGaps + reorderedJustifySpacing.totalExtra;

  int xpos = 0;
  if (blockStyle.isRtl) {
    if (effectiveAlignment == CssTextAlign::Right || effectiveAlignment == CssTextAlign::Justify) {
      xpos = effectivePageWidth - contentWidth;
    } else if (effectiveAlignment == CssTextAlign::Center) {
      xpos = (effectivePageWidth - contentWidth) / 2;
    }
  } else {
    xpos = firstLineIndent;
    if (effectiveAlignment == CssTextAlign::Right) {
      xpos = effectivePageWidth - contentWidth;
    } else if (effectiveAlignment == CssTextAlign::Center) {
      xpos = (effectivePageWidth - contentWidth) / 2;
    }
  }

  for (size_t wordIdx = 0; wordIdx < reorderedWidthsScratch.size(); wordIdx++) {
    lineXPos.push_back(static_cast<int16_t>(xpos));
    xpos += reorderedWidthsScratch[wordIdx];

    const bool nextIsContinuation =
        wordIdx + 1 < reorderedWidthsScratch.size() && reorderedContinuesScratch[wordIdx + 1];
    if (nextIsContinuation) {
      int advance =
          renderer.getKerning(fontId, lastCodepoint(reorderedWordsScratch[wordIdx]),
                              firstCodepoint(reorderedWordsScratch[wordIdx + 1]), reorderedStylesScratch[wordIdx]);
      // wordIdx > 0 mirrors the gap accounting above (which skips index 0): a leading
      // no-break space must not receive justifyExtra, or the line over-stretches by one
      // gap and the last word is pushed past the right margin (issue #2185).
      if (wordIdx > 0 && reorderedWordsScratch[wordIdx] == " " && reorderedContinuesScratch[wordIdx] &&
          effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
        advance += reorderedJustifySpacing.nextExtra();
      }
      xpos += advance;
    } else if (wordIdx + 1 < reorderedWidthsScratch.size()) {
      const bool nextNoSpace = reorderedNoSpaceBeforeScratch[wordIdx + 1];
      int gap = nextNoSpace
                    ? 0
                    : spaceAdvance(renderer, fontId, lastCodepoint(reorderedWordsScratch[wordIdx]),
                                   firstCodepoint(reorderedWordsScratch[wordIdx + 1]), reorderedStylesScratch[wordIdx]);
      if (effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
        gap += reorderedJustifySpacing.nextExtra();
      }
      xpos += gap;
    }
  }

  lineWords.swap(reorderedWordsScratch);
  lineWordStyles.swap(reorderedStylesScratch);
}
