#pragma once

#include <Epub/Page.h>

#include <cstdint>
#include <vector>

class GfxRenderer;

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

// Chapter-local ordinal of the paragraph `block` belongs to; 0 when this page cannot
// tell (it lies wholly inside one paragraph).
uint16_t paragraphOrdinalOf(const Page& page, const TextBlock* block);
