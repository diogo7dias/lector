#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "TocTree.h"

TEST(TocTree, FlatTocStaysUnfoldedWithZeroHierarchy) {
  const uint8_t levels[] = {1, 1, 1, 1};
  TocTree tree;
  ASSERT_TRUE(tree.init(levels, 4));
  EXPECT_FALSE(tree.isHierarchical());
  EXPECT_EQ(tree.visibleCount(), 4);
  for (int i = 0; i < 4; ++i) {
    EXPECT_FALSE(tree.hasChildren(i));
    EXPECT_EQ(tree.visibleToToc(i), i);
    EXPECT_EQ(tree.tocToVisible(i), i);
  }
  EXPECT_FALSE(tree.toggle(0));
}

TEST(TocTree, NestedTocStartsFoldedAndExpandsCurrentAncestorChain) {
  // 0: Part 1 (L1) -> children 1..3
  //   1: Ch 1 (L2) -> child 2
  //     2: Sec 1.1 (L3)
  //   3: Ch 2 (L2)
  // 4: Part 2 (L1) -> child 5
  //   5: Ch 3 (L2)
  // 6: Epilogue (L1)
  const uint8_t levels[] = {1, 2, 3, 2, 1, 2, 1};
  TocTree tree;
  ASSERT_TRUE(tree.init(levels, 7));
  EXPECT_TRUE(tree.isHierarchical());

  // Initially only top-level rows (0, 4, 6) are visible.
  EXPECT_EQ(tree.visibleCount(), 3);
  EXPECT_EQ(tree.visibleToToc(0), 0);
  EXPECT_EQ(tree.visibleToToc(1), 4);
  EXPECT_EQ(tree.visibleToToc(2), 6);
  EXPECT_EQ(tree.visibleToToc(3), -1);

  // Hidden descendant maps to its nearest visible ancestor.
  EXPECT_EQ(tree.tocToVisible(2), 0);
  EXPECT_EQ(tree.tocToVisible(5), 1);

  // Expanding ancestors of Sec 1.1 (index 2) opens Part 1 (0) and Ch 1 (1), leaving Part 2 folded.
  tree.expandAncestorsOf(2);
  EXPECT_FALSE(tree.isCollapsed(0));
  EXPECT_FALSE(tree.isCollapsed(1));
  EXPECT_TRUE(tree.isCollapsed(4));
  EXPECT_EQ(tree.visibleCount(), 6);
  EXPECT_EQ(tree.tocToVisible(2), 2);
  EXPECT_EQ(tree.visibleToToc(3), 3);  // Ch 2
  EXPECT_EQ(tree.visibleToToc(4), 4);  // Part 2
  EXPECT_EQ(tree.visibleToToc(5), 6);  // Epilogue
}

TEST(TocTree, ToggleAndWindowSlicingStayBounded) {
  const uint8_t levels[] = {1, 2, 2, 1, 2, 1};
  TocTree tree;
  ASSERT_TRUE(tree.init(levels, 6));
  EXPECT_EQ(tree.visibleCount(), 3);

  // Expand Part 1 (toc 0).
  EXPECT_TRUE(tree.toggle(0));
  EXPECT_EQ(tree.visibleCount(), 5);

  int window[3] = {};
  const int n = tree.fillVisibleWindow(1, 3, window);
  ASSERT_EQ(n, 3);
  EXPECT_EQ(window[0], 1);  // Ch 1
  EXPECT_EQ(window[1], 2);  // Ch 2
  EXPECT_EQ(window[2], 3);  // Part 2

  // Collapse Part 1 again.
  EXPECT_TRUE(tree.toggle(0));
  EXPECT_EQ(tree.visibleCount(), 3);
  EXPECT_EQ(tree.visibleToToc(1), 3);
}

TEST(TocTree, MalformedLevelZeroAndOversizedTocFallbackCleanly) {
  const uint8_t levels[] = {0, 1, 2, 0};
  TocTree tree;
  ASSERT_TRUE(tree.init(levels, 4));
  EXPECT_TRUE(tree.isHierarchical());
  EXPECT_EQ(tree.visibleCount(), 2);  // 0 and 3
  tree.expandAncestorsOf(2);
  EXPECT_EQ(tree.visibleCount(), 4);

  // Exceeding MAX_TREE_ITEMS falls back to flat mode without failing.
  std::vector<uint8_t> huge(static_cast<size_t>(TocTree::MAX_TREE_ITEMS + 10), 1);
  huge[1] = 2;
  ASSERT_TRUE(tree.init(huge.data(), static_cast<int>(huge.size())));
  EXPECT_FALSE(tree.isHierarchical());
  EXPECT_EQ(tree.visibleCount(), static_cast<int>(huge.size()));
}
