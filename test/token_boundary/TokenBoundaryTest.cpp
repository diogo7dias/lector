#include <gtest/gtest.h>

#include <iomanip>

#include "lib/Epub/Epub/JustifySpacing.h"
#include "lib/Epub/Epub/TokenBoundary.h"

TEST(TokenBoundary, OrdinaryWordGapIsBreakableAndJustifiable) {
  EXPECT_TRUE(TokenBoundary::allowsBreak(/*continues=*/false, /*noSpaceBefore=*/false));
  EXPECT_TRUE(TokenBoundary::isJustifiableGap(/*continues=*/false, /*isStretchableSpace=*/false));
}

TEST(TokenBoundary, CjkZeroWidthGapIsBreakableAndJustifiable) {
  EXPECT_TRUE(TokenBoundary::allowsBreak(/*continues=*/false, /*noSpaceBefore=*/true));
  EXPECT_TRUE(TokenBoundary::isJustifiableGap(/*continues=*/false, /*isStretchableSpace=*/false));
}

TEST(TokenBoundary, AttachedTextIsNeitherBreakableNorJustifiable) {
  EXPECT_FALSE(TokenBoundary::allowsBreak(/*continues=*/true, /*noSpaceBefore=*/false));
  EXPECT_FALSE(TokenBoundary::isJustifiableGap(/*continues=*/true, /*isStretchableSpace=*/false));
}

TEST(TokenBoundary, ExplicitHyphenBoundaryIsBreakableButNotJustifiable) {
  EXPECT_TRUE(TokenBoundary::allowsBreak(/*continues=*/true, /*noSpaceBefore=*/true));
  EXPECT_FALSE(TokenBoundary::isJustifiableGap(/*continues=*/true, /*isStretchableSpace=*/false));
}

TEST(TokenBoundary, LiteralAttachedSpaceRemainsJustifiable) {
  EXPECT_TRUE(TokenBoundary::isJustifiableGap(/*continues=*/true, /*isStretchableSpace=*/true));
}

TEST(TokenBoundary, VisibleExplicitHyphensAllowBreaks) {
  constexpr uint32_t breakableCodepoints[] = {
      '-',    0x058A, 0x2010, 0x2012, 0x2013, 0x2014, 0x2015, 0x2043, 0x207B, 0x208B,
      0x2212, 0x2E17, 0x2E3A, 0x2E3B, 0xFE58, 0xFE63, 0xFF0D, 0x005F, 0x2026,
  };
  for (const uint32_t cp : breakableCodepoints) {
    EXPECT_TRUE(TokenBoundary::allowsBreakAfterExplicitHyphen(cp)) << "codepoint U+" << std::hex << cp;
  }
}

TEST(TokenBoundary, ConditionalAndNonBreakingHyphensKeepTheirSemantics) {
  EXPECT_FALSE(TokenBoundary::allowsBreakAfterExplicitHyphen(0x00AD));  // soft hyphen
  EXPECT_FALSE(TokenBoundary::allowsBreakAfterExplicitHyphen(0x2011));  // non-breaking hyphen
  EXPECT_FALSE(TokenBoundary::allowsBreakAfterExplicitHyphen('.'));
}

TEST(JustifySpacing, DistributesEverySparePixel) {
  for (int spareSpace = -2; spareSpace <= 800; ++spareSpace) {
    for (size_t gapCount = 0; gapCount <= 100; ++gapCount) {
      JustifySpacing spacing(spareSpace, gapCount);
      const bool active = gapCount >= JustifySpacing::MIN_JUSTIFY_GAPS && spareSpace > 0;
      int sum = 0;
      for (size_t gap = 0; gap < gapCount; ++gap) {
        const int extra = spacing.nextExtra();
        const int expected = active ? spareSpace / static_cast<int>(gapCount) +
                                          (gap < static_cast<size_t>(spareSpace) % gapCount ? 1 : 0)
                                    : 0;
        ASSERT_EQ(extra, expected) << "spare=" << spareSpace << " gaps=" << gapCount << " gap=" << gap;
        sum += extra;
      }
      ASSERT_EQ(sum, active ? spareSpace : 0) << "spare=" << spareSpace << " gaps=" << gapCount;
      ASSERT_EQ(sum, spacing.totalExtra);
    }
  }
}

TEST(JustifySpacing, ShrinkDistributesNegativePixelsWithinCap) {
  for (int spareSpace = -12; spareSpace <= 0; ++spareSpace) {
    for (size_t gapCount = 0; gapCount <= 8; ++gapCount) {
      constexpr int maxShrink = 6;
      JustifySpacing spacing(spareSpace, gapCount, maxShrink);
      const int expectedTotal =
          gapCount >= JustifySpacing::MIN_JUSTIFY_GAPS && spareSpace < 0 ? std::max(spareSpace, -maxShrink) : 0;
      ASSERT_EQ(spacing.totalExtra, expectedTotal);
      int sum = 0;
      for (size_t gap = 0; gap < gapCount; ++gap) {
        const int delta = spacing.nextExtra();
        EXPECT_LE(delta, 0);
        sum += delta;
      }
      ASSERT_EQ(sum, expectedTotal);
    }
  }
}

TEST(JustifySpacing, MaxShrinkRejectsCjkAndNarrowSpaces) {
  EXPECT_EQ(0, JustifySpacing::maxShrinkForLine(false, 5, 5, 35, 7));
  EXPECT_EQ(0, JustifySpacing::maxShrinkForLine(true, 5, 4, 28, 7));  // mixed/CJK zero-width gap
  EXPECT_EQ(0, JustifySpacing::maxShrinkForLine(true, 5, 0, 0, 7));   // pure CJK
  EXPECT_EQ(0, JustifySpacing::maxShrinkForLine(true, 5, 5, 15, 3));  // narrow < 4 px space
  EXPECT_EQ(8, JustifySpacing::maxShrinkForLine(true, 5, 5, 35, 7));  // min(35/4=8, 5*2=10)
  EXPECT_EQ(5, JustifySpacing::maxShrinkForLine(true, 5, 5, 30, 6));  // min(30/4=7, 5*1=5)
}
