#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "LayoutCapture.h"

// Stub metrics: every regular char is 10 px, space is 7 px, first-line indent is 21 px.
TEST(KnuthPlass, BalancesLinesByPerGapRatioInsteadOfRawSparePixels) {
  // Width 200, indent 21. Naive remainingSpace^2 packs L0 to 171 ("a b c d e f ggggg", rem 29)
  // and strands L1 as "hhhhhhhhhhh iiii" (157/200, 1 gap stretched to 50 px).
  // Knuth-Plass balances per-gap stretch across L0 and L1 ("f ggggg hhhhhhhhhhh", 184/200, 2 gaps)
  // so no line suffers the single-gap 50 px river.
  const std::string text = "a b c d e f ggggg hhhhhhhhhhh iiii jjjjjj";
  layout(text, 100, 200, CssTextAlign::Justify);
  ASSERT_EQ(3u, lines.size());
  EXPECT_EQ((std::vector<std::string>{"a", "b", "c", "d", "e"}), lines[0].words);
  EXPECT_EQ((std::vector<std::string>{"f", "ggggg", "hhhhhhhhhhh"}), lines[1].words);
  EXPECT_EQ((std::vector<std::string>{"iiii", "jjjjjj"}), lines[2].words);
  EXPECT_EQ(200, rightEdge(lines[0]));
  EXPECT_EQ(200, rightEdge(lines[1]));

  int maxGap = 0;
  for (size_t li = 0; li + 1 < lines.size(); ++li) {
    for (size_t w = 1; w < lines[li].words.size(); ++w) {
      const int prevEnd = lines[li].x[w - 1] + static_cast<int>(lines[li].words[w - 1].size()) * 10;
      maxGap = std::max(maxGap, lines[li].x[w] - prevEnd);
    }
  }
  EXPECT_LE(maxGap, 33);

  // Left alignment keeps the ragged remainingSpace^2 break ("ggggg" stays on line 0).
  layout(text, 100, 200, CssTextAlign::Left);
  ASSERT_EQ(3u, lines.size());
  EXPECT_EQ("ggggg", lines[0].words.back());
}

TEST(KnuthPlass, ControlledShrinkFitsSlightlyOverfullJustifiedLine) {
  layout("ccc ddd eee fff ggg h iii jjj kkk", 100, 212, CssTextAlign::Justify);
  ASSERT_EQ(2u, lines.size());
  ASSERT_EQ(6u, lines[0].words.size());
  EXPECT_EQ("h", lines[0].words.back());
  EXPECT_EQ(212, rightEdge(lines[0]));
  for (size_t i = 1; i < lines[0].words.size(); ++i) {
    const int gap = lines[0].x[i] - (lines[0].x[i - 1] + static_cast<int>(lines[0].words[i - 1].size()) * 10);
    EXPECT_GE(gap, 6) << "gap " << i;
    EXPECT_LE(gap, 7) << "gap " << i;
  }

  // Same input left-aligned must NOT shrink: "h" wraps to line 1.
  layout("ccc ddd eee fff ggg h iii jjj kkk", 100, 212, CssTextAlign::Left);
  ASSERT_EQ(2u, lines.size());
  EXPECT_EQ(5u, lines[0].words.size());
  EXPECT_EQ("ggg", lines[0].words.back());
}

TEST(KnuthPlass, LastLineNeverShrinksEvenWhenJustified) {
  layout("ccc ddd eee fff ggg h", 100, 212, CssTextAlign::Justify);
  ASSERT_EQ(2u, lines.size());
  EXPECT_EQ(212, rightEdge(lines[0]));
  EXPECT_LE(rightEdge(lines[1]), 212);
}

TEST(KnuthPlass, OversizedParagraphFallsBackToGreedyCleanly) {
  std::string huge;
  huge.reserve(1100 * 6);
  for (int i = 0; i < 1100; ++i) {
    if (i > 0) huge += ' ';
    huge += "word";
  }
  layout(huge, 100, 260, CssTextAlign::Justify);
  ASSERT_GT(lines.size(), 100u);
  size_t totalWords = 0;
  for (size_t i = 0; i < lines.size(); ++i) {
    totalWords += lines[i].words.size();
    if (i + 1 < lines.size()) {
      EXPECT_EQ(260, rightEdge(lines[i])) << "line=" << i;
    }
  }
  EXPECT_EQ(1100u, totalWords);
}
