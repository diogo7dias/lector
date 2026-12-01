#pragma once

#include <cstddef>

// Consume extras only at eligible gaps, in the same order as word positioning.
class JustifySpacing {
 public:
  static constexpr size_t MIN_JUSTIFY_GAPS = 1;

  // Conservative TeX-style inter-word shrink (at most 25% of natural spaces, stricter than
  // TeX's 33%). Disabled when any justifiable gap is zero-width (CJK) or space < 4 px.
  static constexpr int maxShrinkForLine(const bool allowShrink, const size_t gapCount, const size_t spaceGapCount,
                                        const int totalSpaceWidth, const int baseSpaceWidth) {
    if (!allowShrink || spaceGapCount == 0 || spaceGapCount != gapCount || baseSpaceWidth < 4 || totalSpaceWidth <= 0) {
      return 0;
    }
    const int byTotal = totalSpaceWidth / 4;
    const int byCount = static_cast<int>(spaceGapCount) * ((baseSpaceWidth + 1) / 4);
    return byTotal < byCount ? byTotal : byCount;
  }

  JustifySpacing(const int spareSpace, const size_t gapCount, const int maxShrink = 0)
      : totalExtra(resolveTotal(spareSpace, gapCount, maxShrink)),
        perGap(totalExtra ? totalExtra / static_cast<int>(gapCount) : 0),
        remainder(totalExtra ? (totalExtra > 0 ? totalExtra % static_cast<int>(gapCount)
                                               : -(totalExtra % static_cast<int>(gapCount)))
                             : 0),
        step(totalExtra < 0 ? -1 : 1) {}

  int nextExtra() {
    if (remainder > 0) {
      --remainder;
      return perGap + step;
    }
    return perGap;
  }

  const int totalExtra;

 private:
  static constexpr int resolveTotal(const int spareSpace, const size_t gapCount, const int maxShrink) {
    if (gapCount < MIN_JUSTIFY_GAPS) return 0;
    if (spareSpace > 0) return spareSpace;
    if (spareSpace < 0 && maxShrink > 0) {
      return spareSpace < -maxShrink ? -maxShrink : spareSpace;
    }
    return 0;
  }

  // Sparse lines legitimately need large gaps: never cap the per-gap stretch.
  const int perGap;
  int remainder;
  const int step;
};
