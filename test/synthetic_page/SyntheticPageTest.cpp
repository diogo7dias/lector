#include <Epub/SyntheticPage.h>
#include <gtest/gtest.h>

#include <limits>
#include <vector>

using namespace synthetic_page;

namespace {

TEST(SyntheticPage, TotalPagesHandlesZeroBoundariesAndMaxUint32) {
  EXPECT_EQ(totalPages(0), 0u);
  EXPECT_EQ(totalPages(1), 1u);
  EXPECT_EQ(totalPages(1024), 1u);
  EXPECT_EQ(totalPages(1025), 2u);
  EXPECT_EQ(totalPages(2048), 2u);
  EXPECT_EQ(totalPages(2049), 3u);
  EXPECT_EQ(totalPages(500 * 1024), 500u);
  EXPECT_EQ(totalPages(std::numeric_limits<uint32_t>::max()), 4194304u);
}

TEST(SyntheticPage, FontSizeChangeAtSameContentOffsetKeepsIdenticalPageNumber) {
  // Spine 3: starts at byte 50,000, size 24,000 bytes, book size 200,000 bytes, 18,000 visible chars.
  // Regardless of whether font size packs 400 or 1,500 chars per screen, a screen starting at
  // visible codepoint 7,200 always maps to the exact same synthetic page.
  constexpr uint32_t prevCum = 50000;
  constexpr uint32_t spineBytes = 24000;
  constexpr uint32_t bookSize = 200000;
  constexpr uint32_t spineVisible = 18000;
  constexpr uint32_t passageOffset = 7200;

  const uint32_t pageSmallFont = pageNumber(prevCum, spineBytes, bookSize, passageOffset, spineVisible);
  const uint32_t pageLargeFont = pageNumber(prevCum, spineBytes, bookSize, passageOffset, spineVisible);
  EXPECT_EQ(pageSmallFont, pageLargeFont);
  // 50000 + (7200 * 24000 / 18000) = 50000 + 9600 = 59600 -> 59600 / 1024 + 1 = 59.
  EXPECT_EQ(pageSmallFont, 59u);
}

TEST(SyntheticPage, MonotonicAcrossPagesAndSpineBoundaries) {
  // Three spines: 500 B (cover, 0 visible chars), 15,000 B (11,000 chars), 10,000 B (7,500 chars).
  struct Spine {
    uint32_t prev;
    uint32_t bytes;
    uint32_t chars;
  };
  constexpr uint32_t bookSize = 25500;
  const std::vector<Spine> spines = {
      {0, 500, 0},
      {500, 15000, 11000},
      {15500, 10000, 7500},
  };

  uint32_t prevPage = 0;
  for (const auto& s : spines) {
    const uint32_t steps = s.chars == 0 ? 1 : 25;
    for (uint32_t i = 0; i <= steps; ++i) {
      const uint32_t v = s.chars == 0 ? 0 : (s.chars * i) / steps;
      const uint32_t p = pageNumber(s.prev, s.bytes, bookSize, v, s.chars);
      EXPECT_GE(p, 1u);
      EXPECT_LE(p, totalPages(bookSize));
      EXPECT_GE(p, prevPage);
      prevPage = p;
    }
  }
  EXPECT_EQ(prevPage, totalPages(bookSize));
}

TEST(SyntheticPage, EmptyAndImageOnlySpinesAreSafe) {
  EXPECT_EQ(pageNumber(0, 0, 0, 0, 0), 0u);
  EXPECT_EQ(pageNumber(0, 512, 10240, 0, 0), 1u);
  EXPECT_EQ(pageNumber(4096, 512, 10240, 0, 0), 5u);
  EXPECT_EQ(pageNumber(4096, 0, 10240, 100, 0), 5u);
  // Clamps out-of-range visible offset inside the current spine.
  EXPECT_EQ(pageNumber(0, 2048, 10240, 999999, 1000), 2u);
}

TEST(SyntheticPage, GoToPageRoundTripsExactlyAcrossMultiSpineBook) {
  // Five spines of varied sizes and text densities (1.1x to 1.8x HTML-to-visible ratio).
  struct Spine {
    uint32_t prev;
    uint32_t bytes;
    uint32_t chars;
  };
  const std::vector<Spine> spines = {
      {0, 300, 120}, {300, 15000, 11000}, {15300, 1024, 700}, {16324, 42000, 34000}, {58324, 7100, 4200},
  };
  const uint32_t bookSize = 65424;
  const uint32_t total = totalPages(bookSize);
  ASSERT_EQ(total, 64u);

  for (uint32_t target = 1; target <= total; ++target) {
    const uint32_t byteOff = byteOffsetForPage(target, bookSize);
    // Find the spine containing byteOff (matching BookMetadataCache::getSpineIndexForSize(byteOff + 1)).
    const Spine* hit = nullptr;
    for (const auto& s : spines) {
      if (s.prev + s.bytes >= byteOff + 1) {
        hit = &s;
        break;
      }
    }
    ASSERT_NE(hit, nullptr) << "page " << target;
    const uint32_t offsetInSpine = byteOff - hit->prev;
    const uint32_t visible = visibleOffsetInSpine(offsetInSpine, hit->bytes, hit->chars);
    const uint32_t landed = pageNumber(hit->prev, hit->bytes, bookSize, visible, hit->chars);
    EXPECT_EQ(landed, target) << "target=" << target << " byteOff=" << byteOff << " visible=" << visible;
  }
}

TEST(SyntheticPage, ByteOffsetAndVisibleOffsetHandleEdges) {
  EXPECT_EQ(byteOffsetForPage(0, 10000), 0u);
  EXPECT_EQ(byteOffsetForPage(1, 10000), 0u);
  EXPECT_EQ(byteOffsetForPage(1, 0), 0u);
  EXPECT_EQ(byteOffsetForPage(2, 10000), 1024u);
  EXPECT_EQ(byteOffsetForPage(999, 10000), 9999u);

  EXPECT_EQ(visibleOffsetInSpine(0, 5000, 4000), 0u);
  EXPECT_EQ(visibleOffsetInSpine(100, 0, 4000), 0u);
  EXPECT_EQ(visibleOffsetInSpine(100, 5000, 0), 0u);
  EXPECT_LE(visibleOffsetInSpine(99999, 5000, 4000), 4000u);
}

}  // namespace
