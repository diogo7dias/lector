#pragma once

#include <Epub/Page.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

class GfxRenderer;

// Byte span of one wrapped plain-text display line inside a source string.
struct PlainTextLineSpan {
  uint32_t start;
  uint16_t len;
};

// Screen box of one word on a reader page, shared by the word pickers
// (DictionaryWordSelectActivity, QuoteSelectActivity). `text` points into the
// Page's TextBlock arena (NUL-terminated), valid while the Page lives.
struct PageWord {
  int16_t x;
  int16_t y;
  int16_t width;
  int16_t height;
  uint16_t row;
  uint16_t index;  // into block; both live as long as the page
  const TextBlock* block;
  const char* text() const { return block->wordText(index); }
};

// Fills `words` with the page's words in reading order, numbering the rows that hold
// any, and returns the row count. selectableOnly drops tokens that are not words
// (dashes, bullets): the dictionary keeps those out, a quote keeps every token.
uint16_t extractPageWords(GfxRenderer& renderer, const Page& page, int marginLeft, int marginTop, int fontId,
                          bool selectableOnly, std::vector<PageWord>& words);

// Index of the word in `row` whose horizontal centre is closest to centerX; -1 when
// the row has no words.
int closestInRow(const std::vector<PageWord>& words, uint16_t row, int centerX);

// Index of the first word whose box (grown by `slop` px on each side) contains (x, y);
// -1 when the point lands on no word.
int findWordAt(const std::vector<PageWord>& words, int x, int y, int slop = 4);

// Builds a single-page Page of PageLine/TextBlock elements from wrapped plain-text spans
// [firstLine, lastLine) so DictionaryWordSelectActivity can select words over a plain-text
// definition with pixel-identical positions. Returns nullptr on OOM.
std::unique_ptr<Page> buildPlainTextPage(const GfxRenderer& renderer, int fontId, const char* text,
                                         const PlainTextLineSpan* lines, int firstLine, int lastLine, int slot,
                                         size_t maxLineBytes);

// Chapter-local ordinal of the paragraph `block` belongs to; 0 when this page cannot
// tell (it lies wholly inside one paragraph).
uint16_t paragraphOrdinalOf(const Page& page, const TextBlock* block);
