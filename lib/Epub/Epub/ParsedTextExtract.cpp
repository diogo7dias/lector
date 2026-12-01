// Hot translation unit: compiled -O2 instead of the global -Os. Its layout and
// pixel loops dominate chapter builds and page renders on the flash-cache-starved
// ESP32-C3; the size cost is confined to this file.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2")
#endif

#include <BidiUtils.h>
#include <GfxRenderer.h>
#include <Logging.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>
#include <vector>

#include "InlineImageToken.h"
#include "JustifySpacing.h"
#include "ParsedText.h"
#include "ParsedTextInternal.h"
#include "TokenBoundary.h"

using namespace parsed_text_detail;

void ParsedText::extractLine(const size_t breakIndex, const int pageWidth, const std::vector<uint16_t>& wordWidths,
                             const std::vector<bool>& continuesVec, const std::vector<bool>& noSpaceBeforeVec,
                             const std::vector<size_t>& lineBreakIndices, const LineSinkFn processLine,
                             void* const processLineCtx, const GfxRenderer& renderer, const int fontId) {
  const size_t lineBreak = lineBreakIndices[breakIndex];
  size_t lastBreakAt = breakIndex > 0 ? lineBreakIndices[breakIndex - 1] : 0;
  // A no-break space carried across a soft wrap must not indent the next line.
  if (breakIndex > 0) {
    while (lastBreakAt + 1 < lineBreak && continuesVec[lastBreakAt] && words[lastBreakAt] == " ") ++lastBreakAt;
  }
  const size_t lineWordCount = lineBreak - lastBreakAt;
  const uint32_t lineVisibleOffset = visibleOffsetAt(lastBreakAt);

  const int firstLineIndent = resolveFirstLineIndent(breakIndex == 0, renderer, fontId);

  // Guide dots (LTR only; never with BiDi reordering). A dot sits in the gap before
  // line word k when k is a fresh-token word (not a continuation, not a no-space break)
  // and is not line-leading. Indexes the original vectors, which map 1:1 to lineWords
  // in the non-reordered LTR path (the only path where guideOk is true).
  const bool guideOk = guideDotsMode != GUIDE_DOTS_OFF && !blockStyle.isRtl && !hasRtlWord;
  const auto guideDotBeforeLine = [&](const size_t k) {
    return guideOk && k > 0 && !continuesVec[lastBreakAt + k] && !noSpaceBeforeVec[lastBreakAt + k];
  };

  // Empty unless the line has ruby: most lines would otherwise allocate a string per word.
  std::vector<std::string> lineRubyTexts;
  if (!rubyTexts.empty() && lastBreakAt < rubyTexts.size()) {
    lineRubyTexts.resize(lineWordCount);
    const size_t copyCount = std::min(lineBreak, rubyTexts.size()) - lastBreakAt;
    std::copy(rubyTexts.begin() + lastBreakAt, rubyTexts.begin() + lastBreakAt + copyCount, lineRubyTexts.begin());
  }

  const int extraStartOffset = calculateRubyExtraStartOffset(lastBreakAt, lineBreak, renderer, fontId);
  const int extraEndOffset = calculateRubyExtraEndOffset(lastBreakAt, lineBreak, renderer, fontId);

  std::vector<std::string> lineWords;
  lineWords.reserve(lineWordCount);
  std::vector<EpdFontFamily::Style> lineWordStyles;
  lineWordStyles.reserve(lineWordCount);

  for (size_t i = 0; i < lineWordCount; ++i) {
    std::string word = std::move(words[lastBreakAt + i]);
    if (containsSoftHyphen(word)) {
      stripSoftHyphensInPlace(word);
    }
    lineWords.push_back(std::move(word));
    lineWordStyles.push_back(wordStyles[lastBreakAt + i]);
  }

  // Calculate total word width for this line, count actual word gaps,
  // and accumulate total natural gap widths (including space kerning adjustments).
  int lineWordWidthSum = 0;
  size_t actualGapCount = 0;
  size_t spaceGapCount = 0;
  int totalNaturalGaps = 0;
  int totalSpaceWidth = 0;

  for (size_t wordIdx = 0; wordIdx < lineWordCount; wordIdx++) {
    lineWordWidthSum += wordWidths[lastBreakAt + wordIdx];
    if (wordIdx == 0) continue;
    const size_t boundaryIdx = lastBreakAt + wordIdx;
    const bool isStretchableSpace =
        lineWords[wordIdx] == " " && wordIdx + 1 < lineWordCount && continuesVec[boundaryIdx + 1];
    if (TokenBoundary::isJustifiableGap(continuesVec[boundaryIdx], isStretchableSpace)) {
      actualGapCount++;
    }
    if (continuesVec[boundaryIdx]) {
      if (isStretchableSpace) {
        spaceGapCount++;
        totalSpaceWidth += wordWidths[boundaryIdx];
      }
      totalNaturalGaps += renderer.getKerning(fontId, lastCodepoint(lineWords[wordIdx - 1]),
                                              firstCodepoint(lineWords[wordIdx]), lineWordStyles[wordIdx - 1]);
    } else if (!noSpaceBeforeVec[boundaryIdx]) {
      // A guide dot sits in this gap and widens it, so the natural width has to be measured
      // with the dot in place or justification distributes against the wrong baseline.
      const int gap = guideDotBeforeLine(wordIdx)
                          ? guideDotNaturalGap(renderer, fontId, lineWords[wordIdx - 1], lineWords[wordIdx],
                                               lineWordStyles[wordIdx - 1])
                          : spaceAdvance(renderer, fontId, lastCodepoint(lineWords[wordIdx - 1]),
                                         firstCodepoint(lineWords[wordIdx]), lineWordStyles[wordIdx - 1]);
      totalNaturalGaps += gap;
      spaceGapCount++;
      totalSpaceWidth += gap;
    }
  }

  // Calculate spacing (account for indent reducing effective page width on first line)
  const int effectivePageWidth = pageWidth - firstLineIndent;
  const bool isLastLine = breakIndex == lineBreakIndices.size() - 1;

  // For RTL, implicit/default Left alignment becomes Right alignment.
  // Explicit text-align:left must remain left for CSS correctness.
  const CssTextAlign effectiveAlignment =
      (blockStyle.isRtl && !blockStyle.textAlignDefined && blockStyle.alignment == CssTextAlign::Left)
          ? CssTextAlign::Right
          : blockStyle.alignment;

  // For justified text, compute per-gap extra (or conservative shrink) to reach the right margin.
  // extraEndOffset reserves space for any ruby group at the right edge of the line.
  const int spareSpace = effectivePageWidth - extraStartOffset - extraEndOffset - lineWordWidthSum - totalNaturalGaps;
  const bool allowShrink =
      effectiveAlignment == CssTextAlign::Justify && !isLastLine && !guideOk && !blockStyle.isRtl && !hasRtlWord;
  const int baseSpaceW = std::max(1, (renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR) * wordSpacing + 50) / 100);
  const int maxShrink =
      JustifySpacing::maxShrinkForLine(allowShrink, actualGapCount, spaceGapCount, totalSpaceWidth, baseSpaceW);

  JustifySpacing justifySpacing(effectiveAlignment == CssTextAlign::Justify && !isLastLine ? spareSpace : 0,
                                actualGapCount, maxShrink);

  // BiDi processing: reorder words with UAX#9 in full-line context.
  visualOrderScratch.clear();
  visualOrderScratch.reserve(lineWordCount);
  // Skip expensive visual-order resolution for pure LTR paragraphs that have no RTL words.
  const bool shouldResolveVisualOrder = blockStyle.isRtl || hasRtlWord;
  const bool willReorder =
      shouldResolveVisualOrder && BidiUtils::computeVisualWordOrder(lineWords, blockStyle.isRtl, visualOrderScratch);

  std::vector<int16_t> lineXPos;
  lineXPos.reserve(lineWordCount);

  if (willReorder) {
    positionReorderedLine(lastBreakAt, effectivePageWidth, firstLineIndent, extraStartOffset, extraEndOffset,
                          isLastLine, effectiveAlignment, wordWidths, continuesVec, noSpaceBeforeVec, renderer, fontId,
                          lineWords, lineWordStyles, lineXPos);
  } else {
    // Standard LTR/RTL positioning loop when no visual reordering is needed
    if (blockStyle.isRtl) {
      // RTL: position words from right to left
      int xpos = effectivePageWidth;
      if (effectiveAlignment == CssTextAlign::Left) {
        // Explicit left alignment in RTL context
        xpos = lineWordWidthSum + totalNaturalGaps;
      } else if (effectiveAlignment == CssTextAlign::Center) {
        xpos = (effectivePageWidth + lineWordWidthSum + totalNaturalGaps) / 2;
      }
      // For Right and Justify, start from right edge (xpos = effectivePageWidth)

      for (size_t wordIdx = 0; wordIdx < lineWordCount; wordIdx++) {
        xpos -= wordWidths[lastBreakAt + wordIdx];
        lineXPos.push_back(static_cast<int16_t>(xpos));

        const bool nextIsContinuation = wordIdx + 1 < lineWordCount && continuesVec[lastBreakAt + wordIdx + 1];
        if (nextIsContinuation) {
          // Cross-boundary kerning for continuation words
          int advance = renderer.getKerning(fontId, lastCodepoint(lineWords[wordIdx]),
                                            firstCodepoint(lineWords[wordIdx + 1]), lineWordStyles[wordIdx]);
          // wordIdx > 0: see the LTR branch — a leading no-break space is not a justifiable gap.
          if (wordIdx > 0 && lineWords[wordIdx] == " " && continuesVec[lastBreakAt + wordIdx] &&
              effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
            advance += justifySpacing.nextExtra();
          }
          xpos -= advance;
        } else {
          int gap = 0;
          bool nextNoSpace = false;
          if (wordIdx + 1 < lineWordCount) {
            nextNoSpace = noSpaceBeforeVec[lastBreakAt + wordIdx + 1];
            gap = nextNoSpace ? 0
                              : spaceAdvance(renderer, fontId, lastCodepoint(lineWords[wordIdx]),
                                             firstCodepoint(lineWords[wordIdx + 1]), lineWordStyles[wordIdx]);
          }
          if (wordIdx + 1 < lineWordCount && effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
            gap += justifySpacing.nextExtra();
          }
          xpos -= gap;
        }
      }
    } else {
      // LTR: position words from left to right
      int xpos = firstLineIndent + extraStartOffset;
      if (effectiveAlignment == CssTextAlign::Right) {
        xpos = effectivePageWidth - lineWordWidthSum - totalNaturalGaps;
      } else if (effectiveAlignment == CssTextAlign::Center) {
        xpos = (effectivePageWidth - lineWordWidthSum - totalNaturalGaps) / 2;
      }

      for (size_t wordIdx = 0; wordIdx < lineWordCount; wordIdx++) {
        lineXPos.push_back(static_cast<int16_t>(xpos));

        const bool nextIsContinuation = wordIdx + 1 < lineWordCount && continuesVec[lastBreakAt + wordIdx + 1];
        if (nextIsContinuation) {
          int advance = wordWidths[lastBreakAt + wordIdx];
          advance += renderer.getKerning(fontId, lastCodepoint(lineWords[wordIdx]),
                                         firstCodepoint(lineWords[wordIdx + 1]), lineWordStyles[wordIdx]);
          // wordIdx > 0 mirrors the gap accounting above (which skips index 0): a leading
          // no-break space must not receive justifyExtra, or the line over-stretches by one
          // gap and the last word is pushed past the right margin (issue #2185).
          if (wordIdx > 0 && lineWords[wordIdx] == " " && continuesVec[lastBreakAt + wordIdx] &&
              effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
            advance += justifySpacing.nextExtra();
          }
          xpos += advance;
        } else {
          int gap = 0;
          bool nextNoSpace = false;
          if (wordIdx + 1 < lineWordCount) {
            nextNoSpace = noSpaceBeforeVec[lastBreakAt + wordIdx + 1];
            gap = nextNoSpace ? 0
                  : guideDotBeforeLine(wordIdx + 1)
                      ? guideDotNaturalGap(renderer, fontId, lineWords[wordIdx], lineWords[wordIdx + 1],
                                           lineWordStyles[wordIdx])
                      : spaceAdvance(renderer, fontId, lastCodepoint(lineWords[wordIdx]),
                                     firstCodepoint(lineWords[wordIdx + 1]), lineWordStyles[wordIdx]);
          }
          if (wordIdx + 1 < lineWordCount && effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
            gap += justifySpacing.nextExtra();
          }
          xpos += wordWidths[lastBreakAt + wordIdx] + gap;
        }
      }
    }
  }

  // Inline images leave the line here: their positions go to lineImages for the sink, and
  // the text words close up so the TextBlock never sees a token. keptIndex maps each
  // remaining word back to its line index.
  lineImages.clear();
  std::vector<uint16_t> keptIndex;
  {
    int imagesLeft = INT16_MAX;
    int imagesRight = INT16_MIN;
    for (size_t i = 0; i < lineWordCount; ++i) {
      uint16_t id, width, height;
      if (!parseInlineImageToken(lineWords[i], id, width, height)) continue;
      lineImages.push_back({id, lineXPos[i], height});
      imagesLeft = std::min<int>(imagesLeft, lineXPos[i]);
      imagesRight = std::max<int>(imagesRight, lineXPos[i] + width);
    }
    if (!lineImages.empty()) {
      keptIndex.reserve(lineWordCount - lineImages.size());
      for (size_t i = 0; i < lineWordCount; ++i) {
        if (isInlineImageToken(lineWords[i])) continue;
        const size_t out = keptIndex.size();
        keptIndex.push_back(static_cast<uint16_t>(i));
        if (out == i) continue;
        lineWords[out] = std::move(lineWords[i]);
        lineXPos[out] = lineXPos[i];
        lineWordStyles[out] = lineWordStyles[i];
        if (!lineRubyTexts.empty()) lineRubyTexts[out] = std::move(lineRubyTexts[i]);
      }
      lineWords.resize(keptIndex.size());
      lineXPos.resize(keptIndex.size());
      lineWordStyles.resize(keptIndex.size());
      if (!lineRubyTexts.empty()) lineRubyTexts.resize(keptIndex.size());
      if (keptIndex.empty()) {
        // A line of images alone (an ornament, a row of icons) is centred like a block image.
        const int shift = (pageWidth - (imagesRight - imagesLeft)) / 2 - imagesLeft;
        for (auto& image : lineImages) image.x = static_cast<int16_t>(image.x + shift);
      }
    }
  }
  const auto lineIndex = [&](const size_t i) { return lineImages.empty() ? i : keptIndex[i]; };
  const size_t textWordCount = lineWords.size();

  const auto focusBoundaryAt = [&](const size_t idx) {
    return willReorder ? reorderedFocusBoundaryScratch[idx] : wordFocusBoundary[lastBreakAt + idx];
  };

  // Fast path: no word on this line carries focus emphasis, so pass empty boundary/suffixX
  // vectors. TextBlock pays zero per-word RAM cost for these annotations when they are empty.
  bool lineHasFocusSplit = false;
  // Hidden Dots keeps the widened gaps this line was laid out with, but stores no dot
  // offsets, so the line takes the same cheap no-annotation path a dotless line takes.
  const bool drawGuideDots = guideDotsMode == GUIDE_DOTS_VISIBLE;
  bool lineHasGuideDot = false;
  for (size_t i = 0; i < textWordCount; i++) {
    if (focusBoundaryAt(lineIndex(i)) != 0) lineHasFocusSplit = true;
    if (drawGuideDots && guideDotBeforeLine(lineIndex(i))) lineHasGuideDot = true;
    if (lineHasFocusSplit && lineHasGuideDot) break;
  }

  // Lines mixing sizes or using small caps carry per-word fonts; slots resolving to the block
  // font collapse to 0.
  const auto attachWordFonts = [&](TextBlock& block) {
    int32_t fonts[TextBlock::MAX_WORD_FONTS] = {};
    uint8_t slots[128];
    if (textWordCount > sizeof(slots)) return true;  // pathological line: keep the block font
    bool mixed = false;
    for (size_t i = 0; i < textWordCount; ++i) {
      const size_t li = lineIndex(i);
      const size_t logical = lastBreakAt + (willReorder ? visualOrderScratch[li] : li);
      const int wordFont = wordFontId(logical, fontId);
      uint8_t slot = 0;
      if (wordFont != fontId) {
        for (slot = 1; slot <= TextBlock::MAX_WORD_FONTS; ++slot) {
          if (fonts[slot - 1] == wordFont || fonts[slot - 1] == 0) break;
        }
        if (slot > TextBlock::MAX_WORD_FONTS) slot = 0;
        if (slot > 0) fonts[slot - 1] = wordFont;
      }
      slots[i] = static_cast<uint8_t>(slot | (wordSizeSlots[logical] & TextBlock::SMALL_CAPS_SLOT_FLAG));
      mixed = mixed || slots[i] != 0;
    }
    return !mixed || block.setWordFonts(slots, fonts);
  };
  const auto lineWordFont = [&](const size_t i) {
    const size_t li = lineIndex(i);
    return wordFontId(lastBreakAt + (willReorder ? visualOrderScratch[li] : li), fontId);
  };

  if (!lineHasFocusSplit && !lineHasGuideDot) {
    // TextBlock flattens the vectors into its arena; they stay owned here and die at return.
    std::unique_ptr<TextBlock> block(new (std::nothrow) TextBlock(
        lineWords, lineXPos, lineWordStyles, std::vector<uint8_t>{}, std::vector<uint16_t>{}, std::vector<uint16_t>{},
        blockStyle, std::move(lineRubyTexts)));
    if (!block || !block->valid() || !attachWordFonts(*block)) {
      LOG_ERR("PTX", "Dropping line: TextBlock arena allocation failed");
      return;
    }
    processLine(processLineCtx, std::move(block), lineVisibleOffset);
    return;
  }

  // Each word is one TextBlock entry carrying its own boundary; all that remains is the suffix x
  // offset the renderer needs to resume in regular weight, i.e. the bold prefix's advance.
  std::vector<uint8_t> outBoundaries;
  std::vector<uint16_t> outSuffixX;
  std::vector<uint16_t> outGuideDotXOffset;
  outBoundaries.reserve(textWordCount);
  outSuffixX.reserve(textWordCount);
  if (lineHasGuideDot) outGuideDotXOffset.assign(textWordCount, 0);
  const int dotAdv = lineHasGuideDot ? guideDotAdvance(renderer, fontId) : 0;

  for (size_t i = 0; i < textWordCount; i++) {
    const uint8_t boundary = focusBoundaryAt(lineIndex(i));
    outBoundaries.push_back(boundary);
    outSuffixX.push_back(boundary == 0 ? 0
                                       : measureFocusPrefixAdvance(renderer, lineWordFont(i), lineWords[i],
                                                                   lineWordStyles[i], boundary));

    // A guide dot precedes this word: centre it in the gap between the previous word and this
    // one, using the already-justified lineXPos so it stays centred after any stretch. The
    // offset is stored on the previous word, which is where TextBlock::render() reads it.
    // No dot where an inline image sits between the two words.
    if (lineHasGuideDot && i > 0 && guideDotBeforeLine(lineIndex(i)) && lineIndex(i - 1) + 1 == lineIndex(i)) {
      const int prevX = static_cast<int>(lineXPos[i - 1]);
      const int prevWidth = measureFocusWordWidth(renderer, lineWordFont(i - 1), lineWords[i - 1],
                                                  lineWordStyles[i - 1], outBoundaries[i - 1]);
      const int gapStart = prevX + prevWidth;
      const int gapWidth = static_cast<int>(lineXPos[i]) - gapStart;
      const int dotX = gapStart + (gapWidth - dotAdv) / 2;
      const int dotDelta = dotX - prevX;
      outGuideDotXOffset[i - 1] = static_cast<uint16_t>(dotDelta > 0 ? dotDelta : 0);
    }
  }

  std::unique_ptr<TextBlock> block(new (std::nothrow)
                                       TextBlock(lineWords, lineXPos, lineWordStyles, outBoundaries, outSuffixX,
                                                 outGuideDotXOffset, blockStyle, std::move(lineRubyTexts)));
  if (!block || !block->valid() || !attachWordFonts(*block)) {
    LOG_ERR("PTX", "Dropping line: TextBlock arena allocation failed");
    return;
  }
  processLine(processLineCtx, std::move(block), lineVisibleOffset);
}
