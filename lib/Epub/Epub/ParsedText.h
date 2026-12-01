#pragma once

#include <EpdFontFamily.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "ReaderRenderSpec.h"
#include "blocks/BlockStyle.h"
#include "blocks/TextBlock.h"

class GfxRenderer;

// Where each laid-out line goes. Function pointer plus caller context rather than
// std::function: layout runs per paragraph on the render path, and a std::function would
// heap-allocate its closure there.
using LineSinkFn = void (*)(void* ctx, std::unique_ptr<TextBlock> line, uint32_t visibleOffset);

class ParsedText {
  // words/rubyTexts are std::deque, not std::vector: a paragraph can hold thousands
  // of tokens (CJK splits every character), and a vector grows by reallocating its
  // whole element array into one contiguous block (32 B/std::string -> 64-128 KB at
  // a few thousand tokens). On the ESP32-C3 that single large contiguous request
  // fails under a fragmented, BLE-resident heap and the throwing operator new
  // abort()s the firmware (fresh-open CJK crash). A deque grows in fixed ~512 B nodes
  // (largest contiguous alloc stays ~2 KB regardless of token count), so it never
  // triggers that. The per-token parallel arrays below stay vectors: 1 byte / 1 bit
  // each, they never approach the contiguous-block ceiling.
  std::deque<std::string> words;
  std::vector<EpdFontFamily::Style> wordStyles;
  // Boundary flags use all four combinations:
  //   continues=false, noSpace=false: ordinary breakable word gap
  //   continues=false, noSpace=true:  breakable zero-width, stretchable CJK gap
  //   continues=true,  noSpace=false: unbreakable attachment
  //   continues=true,  noSpace=true:  breakable zero-width, non-stretching attachment
  std::vector<bool> wordContinues;
  std::vector<bool> wordNoSpaceBefore;
  // Focus Reading emphasis: bytes [0, wordFocusBoundary) render bold, the rest at wordStyles.
  // 0 = none. An annotation rather than a token split, so the line breaker still
  // see whole words; TextBlock stores emphasis the same way, so extractLine passes it through.
  std::vector<uint8_t> wordFocusBoundary;
  // Words sized by an inline font-size span: a slot per word into sizeSlotScales (absolute
  // multiples of the reader's body size). Slot 0 follows the block's own size; the parser
  // resolves each slot's font before layout. SMALL_CAPS_SLOT_FLAG marks small caps.
  std::vector<uint8_t> wordSizeSlots;
  static constexpr uint8_t MAX_SIZE_SLOTS = TextBlock::MAX_WORD_FONTS + 1;
  float sizeSlotScales[MAX_SIZE_SLOTS] = {1.0f};
  bool sizeSlotMonospace[MAX_SIZE_SLOTS] = {};
  int32_t sizeSlotFontIds[MAX_SIZE_SLOTS] = {};
  uint8_t sizeSlotCount = 1;
  int wordFontId(size_t wordIndex, int blockFontId) const;
  // Zero-based visible Unicode-codepoint offsets in the spine body, stored as
  // uint16_t deltas from a shared base to keep this layout-only metadata small.
  // Pathological spans wider than uint16_t use sparse rebases; rendered
  // TextBlocks do not carry any of this metadata.
  struct VisibleOffsetRebase {
    size_t wordIndex;
    uint32_t base;
  };
  std::vector<uint16_t> wordVisibleOffsetDeltas;
  uint32_t visibleOffsetBase = 0;
  std::vector<VisibleOffsetRebase> visibleOffsetRebases;
  std::deque<std::string> rubyTexts;
  BlockStyle blockStyle;
  bool focusReadingEnabled;
  // Guide Dots (LTR paragraphs only): GUIDE_DOTS_OFF, GUIDE_DOTS_VISIBLE (widened gap
  // with a middle dot in it) or GUIDE_DOTS_HIDDEN (the same widened gap, no dot drawn).
  uint8_t guideDotsMode;
  uint8_t wordSpacing;
  // First-line paragraph indent, in spaces of the reading font (0 = none).
  uint8_t paragraphIndentSpaces;
  bool isNaturalAlign;
  bool hasRtlWord;
  // True when this block was opened by an h1-h6. The flag has to live on the block, not on
  // the parser: a block is laid out when the NEXT element opens, by which point any parser
  // state describing it has already moved on to the new element.
  bool isHeading;
  // Set once a soft-flush pass (includeLastLine=false) has emitted lines, so later passes
  // over the same paragraph do not indent a mid-paragraph line as a first line.
  bool paragraphContinues = false;
  // While a line is being handed to the line sink: how many lines of the paragraph follow
  // it, or -1 when the rest of the paragraph is not laid out yet.
  int linesAfterCurrent = -1;
  std::vector<std::string> reorderedWordsScratch;
  std::vector<EpdFontFamily::Style> reorderedStylesScratch;
  std::vector<uint16_t> reorderedWidthsScratch;
  std::vector<bool> reorderedContinuesScratch;
  std::vector<bool> reorderedNoSpaceBeforeScratch;
  std::vector<uint8_t> reorderedFocusBoundaryScratch;
  std::vector<uint16_t> visualOrderScratch;

 public:
  // An inline image on the line extractLine just emitted: its token id, x within the line
  // (same origin as the TextBlock's word x) and height.
  struct InlineImagePlacement {
    uint16_t id;
    int16_t x;
    uint16_t height;
  };

 private:
  std::vector<InlineImagePlacement> lineImages;

  int spaceAdvance(const GfxRenderer& renderer, int fontId, uint32_t leftCp, uint32_t rightCp,
                   EpdFontFamily::Style style) const;
  int guideDotNaturalGap(const GfxRenderer& renderer, int fontId, const std::string& leftWord,
                         const std::string& rightWord, EpdFontFamily::Style leftStyle) const;
  uint32_t visibleOffsetBaseAt(size_t wordIndex) const;
  uint32_t visibleOffsetAt(size_t wordIndex) const;
  void pushVisibleOffset(uint32_t offset);
  void insertVisibleOffset(size_t wordIndex, uint32_t offset);
  void eraseVisibleOffsetPrefix(size_t count);
  // Space a ruby annotation needs beyond its base word, on each side of the line. Layout
  // reserves it so the centered annotation cannot spill past the margin; the renderer then
  // just centers, with no left-to-right collision pass and no word shifting.
  int calculateRubyExtraStartOffset(size_t wordIdx, size_t maxWordIdx, const GfxRenderer& renderer, int fontId) const;
  int calculateRubyExtraEndOffset(size_t lineStartIdx, size_t lineBreakIdx, const GfxRenderer& renderer,
                                  int fontId) const;
  int resolveFirstLineIndent(bool isFirstLine, const GfxRenderer& renderer, int fontId) const;
  std::vector<size_t> computeLineBreaks(const GfxRenderer& renderer, int fontId, int pageWidth,
                                        std::vector<uint16_t>& wordWidths, std::vector<bool>& continuesVec,
                                        std::vector<bool>& noSpaceBeforeVec);
  void extractLine(size_t breakIndex, int pageWidth, const std::vector<uint16_t>& wordWidths,
                   const std::vector<bool>& continuesVec, const std::vector<bool>& noSpaceBeforeVec,
                   const std::vector<size_t>& lineBreakIndices, LineSinkFn processLine, void* processLineCtx,
                   const GfxRenderer& renderer, int fontId);
  void positionReorderedLine(size_t lastBreakAt, int effectivePageWidth, int firstLineIndent, int extraStartOffset,
                             int extraEndOffset, bool isLastLine, CssTextAlign effectiveAlignment,
                             const std::vector<uint16_t>& wordWidths, const std::vector<bool>& continuesVec,
                             const std::vector<bool>& noSpaceBeforeVec, const GfxRenderer& renderer, int fontId,
                             std::vector<std::string>& lineWords, std::vector<EpdFontFamily::Style>& lineWordStyles,
                             std::vector<int16_t>& lineXPos);
  std::vector<uint16_t> calculateWordWidths(const GfxRenderer& renderer, int fontId);
  bool splitOverwideHangulRuns(int pageWidth, const std::vector<uint16_t>& wordWidths, const GfxRenderer& renderer,
                               int fontId);
  bool splitHangulToken(size_t index);

 public:
  explicit ParsedText(const bool focusReadingEnabled = false, const uint8_t guideDotsMode = GUIDE_DOTS_OFF,
                      const BlockStyle& blockStyle = BlockStyle(), const uint8_t paragraphIndentSpaces = 2,
                      const uint8_t wordSpacing = 100)
      : blockStyle(blockStyle),
        focusReadingEnabled(focusReadingEnabled),
        guideDotsMode(guideDotsMode),
        wordSpacing(std::clamp<uint8_t>(wordSpacing, READER_WORD_SPACING_MIN, READER_WORD_SPACING_MAX)),
        paragraphIndentSpaces(paragraphIndentSpaces),
        isNaturalAlign(false),
        hasRtlWord(false),
        isHeading(false) {}
  ~ParsedText() = default;

  void addWord(std::string word, EpdFontFamily::Style fontStyle, bool attachToPrevious = false,
               uint32_t visibleTextOffset = 0, uint8_t sizeSlot = 0, bool noSpaceBefore = false);
  // A small image laid out like a word: width x height, wrapping like one. The parser keeps
  // the ImageBlock under `id` and places it from currentLineImages() as each line lands.
  void addInlineImage(uint16_t id, uint16_t width, uint16_t height, bool attachToPrevious, uint32_t visibleTextOffset);
  // Images on the line most recently handed to the line sink (valid during that call).
  const std::vector<InlineImagePlacement>& currentLineImages() const { return lineImages; }
  void setRubyForWordAt(size_t index, const std::string& ruby);
  void setRubyGroupAt(size_t startIndex, size_t count, const std::string& ruby);
  // The word's renderer style: stored flags removed, small caps restored from its size slot.
  EpdFontFamily::Style getWordStyleAt(size_t index) const {
    if (index >= wordStyles.size()) return EpdFontFamily::REGULAR;
    const bool smallCaps = index < wordSizeSlots.size() && (wordSizeSlots[index] & TextBlock::SMALL_CAPS_SLOT_FLAG);
    return static_cast<EpdFontFamily::Style>(wordStyles[index] | (smallCaps ? EpdFontFamily::SMALL_CAPS : 0));
  }
  std::string getRubyTextAt(size_t index) const { return index < rubyTexts.size() ? rubyTexts[index] : std::string(); }
  // A drop cap takes the first line's indent; a fresh paragraph gets it back.
  void suppressFirstLineIndent() { paragraphContinues = true; }
  void resetFirstLineIndent() { paragraphContinues = false; }
  void setBlockStyle(const BlockStyle& blockStyle) { this->blockStyle = blockStyle; }
  BlockStyle& getBlockStyle() { return blockStyle; }
  size_t size() const { return words.size(); }
  bool isEmpty() const { return words.empty(); }
  // True when the block holds at least one letter or digit. Used to decide whether the
  // block is a numbered paragraph: a separator made only of punctuation, a bullet, or a
  // dinkus is not one, and must not consume a paragraph number.
  bool hasLetters() const;
  // A heading is a chapter title, not paragraph 1, so it must not consume a paragraph number.
  void setHeading(const bool heading) { isHeading = heading; }
  bool getIsHeading() const { return isHeading; }
  int linesAfterCurrentLine() const { return linesAfterCurrent; }
  // Slot for words at an absolute size (or monospace); reuses a matching slot, or the nearest once all are taken.
  uint8_t sizeSlotFor(float scale, bool monospace = false);
  uint8_t sizeSlotsInUse() const { return sizeSlotCount; }
  float sizeSlotScale(uint8_t slot) const { return sizeSlotScales[slot]; }
  bool sizeSlotIsMonospace(uint8_t slot) const { return sizeSlotMonospace[slot]; }
  void setSizeSlotFontId(uint8_t slot, int32_t fontId) { sizeSlotFontIds[slot] = fontId; }
  // maxLines stops after that many lines (drop-cap lines are laid out narrower first).
  void layoutAndExtractLines(const GfxRenderer& renderer, int fontId, uint16_t viewportWidth, LineSinkFn processLine,
                             void* processLineCtx, bool includeLastLine = true, size_t maxLines = SIZE_MAX);
  // Same, with any callable taking (std::unique_ptr<TextBlock>, uint32_t visibleOffset).
  template <typename Sink,
            typename = std::enable_if_t<std::is_invocable_v<Sink&, std::unique_ptr<TextBlock>, uint32_t>>>
  void layoutAndExtractLines(const GfxRenderer& renderer, const int fontId, const uint16_t viewportWidth, Sink&& sink,
                             const bool includeLastLine = true, const size_t maxLines = SIZE_MAX) {
    using SinkType = std::remove_reference_t<Sink>;
    layoutAndExtractLines(
        renderer, fontId, viewportWidth,
        [](void* ctx, std::unique_ptr<TextBlock> line, const uint32_t offset) {
          (*static_cast<SinkType*>(ctx))(std::move(line), offset);
        },
        const_cast<void*>(static_cast<const void*>(&sink)), includeLastLine, maxLines);
  }
};
