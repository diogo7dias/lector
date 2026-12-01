#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "PageWords.h"

void PageLine::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  block->render(renderer, fontId, xPos + xOffset, yPos + yOffset);
}
bool PageLine::serialize(HalFile&) { return false; }

namespace {

// Stub font id 10: every glyph advances 10 px, line height is 30 px.
constexpr int TEST_FONT_ID = 10;

}  // namespace

TEST(PageWords, BuildPlainTextPageMatchesRenderedWordPositions) {
  GfxRenderer renderer;
  const char* def = "alpha beta\ngamma — delta";
  const PlainTextLineSpan spans[] = {
      {0, 10},   // "alpha beta"
      {10, 0},   // blank line
      {11, 15},  // "gamma — delta" (em-dash is 3 UTF-8 bytes)
  };

  auto page = buildPlainTextPage(renderer, TEST_FONT_ID, def, spans, 0, 3, /*slot=*/0, 191);
  ASSERT_NE(page, nullptr);
  ASSERT_EQ(page->elements.size(), 2u);

  std::vector<PageWord> words;
  const uint16_t rows = extractPageWords(renderer, *page, /*marginLeft=*/20, /*marginTop=*/50, TEST_FONT_ID,
                                         /*selectableOnly=*/true, words);
  EXPECT_EQ(rows, 2u);
  // Standalone em-dash is filtered out by selectableOnly=true.
  ASSERT_EQ(words.size(), 4u);
  EXPECT_STREQ(words[0].text(), "alpha");
  EXPECT_STREQ(words[1].text(), "beta");
  EXPECT_STREQ(words[2].text(), "gamma");
  EXPECT_STREQ(words[3].text(), "delta");

  // Row 0: "alpha" at x = 20 + 0 = 20, width = 50; "beta" at x = 20 + 60 = 80, width = 40.
  EXPECT_EQ(words[0].x, 20);
  EXPECT_EQ(words[0].y, 50);
  EXPECT_EQ(words[0].width, 50);
  EXPECT_EQ(words[0].height, 30);

  EXPECT_EQ(words[1].x, 80);
  EXPECT_EQ(words[1].y, 50);
  EXPECT_EQ(words[1].width, 40);

  // Row 2 (after 1 blank line): y = 50 + 2 * 30 = 110.
  EXPECT_EQ(words[2].x, 20);
  EXPECT_EQ(words[2].y, 110);
  EXPECT_EQ(words[3].y, 110);
}

TEST(PageWords, FindWordAtHitsWithSlopAndMissesEmptySpace) {
  GfxRenderer renderer;
  const char* def = "hello world";
  const PlainTextLineSpan spans[] = {{0, 11}};
  auto page = buildPlainTextPage(renderer, TEST_FONT_ID, def, spans, 0, 1, /*slot=*/1, 191);
  ASSERT_NE(page, nullptr);

  std::vector<PageWord> words;
  extractPageWords(renderer, *page, /*marginLeft=*/20, /*marginTop=*/40, TEST_FONT_ID, true, words);
  ASSERT_EQ(words.size(), 2u);
  // slot=1 shifts line down by one lineHeight (30 px): y = 40 + 30 = 70.
  EXPECT_EQ(words[0].y, 70);

  // Direct hit on "hello" (x in [20, 70), y in [70, 100)).
  EXPECT_EQ(findWordAt(words, 45, 85), 0);
  // Edge hit within default slop (4 px): x = 16 hits word 0, x = 15 misses.
  EXPECT_EQ(findWordAt(words, 16, 85), 0);
  EXPECT_EQ(findWordAt(words, 15, 85), -1);
  // Direct hit on "world" (x in [80, 130)).
  EXPECT_EQ(findWordAt(words, 100, 85), 1);
  // Below line misses.
  EXPECT_EQ(findWordAt(words, 45, 110), -1);
}
