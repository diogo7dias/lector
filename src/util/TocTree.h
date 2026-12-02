#pragma once

#include <Memory.h>

#include <cstdint>
#include <cstring>
#include <memory>

// Compact collapsible hierarchy over an EPUB table of contents.
//
// Keeps only 1 byte per entry for depth levels plus a 1-bit collapsed bitmap
// (<= 1.2 KB at 1024 entries on C3, <= 4.5 KB at 4096 on PSRAM). Visible-row
// mapping scans that flat buffer on demand, so no full-TOC row vector is held
// in RAM and only the drawn page window reads titles from SD.
//
// Books with flat TOCs (no entry has a deeper immediate successor) or TOCs
// above MAX_TREE_ITEMS stay in zero-allocation flat mode.
class TocTree {
 public:
#if defined(BOARD_HAS_PSRAM)
  static constexpr int MAX_TREE_ITEMS = 4096;
#else
  static constexpr int MAX_TREE_ITEMS = 1024;
#endif

  void clear() {
    levels_.reset();
    collapsed_.reset();
    totalCount_ = 0;
    visibleCount_ = 0;
    hierarchical_ = false;
  }

  void initFlat(const int count) {
    clear();
    totalCount_ = count > 0 ? count : 0;
    visibleCount_ = totalCount_;
  }

  // Copies `tocLevels[0..count-1]` and folds every parent initially when the TOC
  // has any nesting. Falls back to flat mode when flat, oversized, or on OOM.
  bool init(const uint8_t* tocLevels, const int count) {
    initFlat(count);
    if (!tocLevels || count <= 1 || count > MAX_TREE_ITEMS) return true;

    bool hasNesting = false;
    for (int i = 0; i + 1 < count; ++i) {
      if (tocLevels[i + 1] > tocLevels[i]) {
        hasNesting = true;
        break;
      }
    }
    if (!hasNesting) return true;

    const size_t bitmapBytes = static_cast<size_t>((count + 7) / 8);
    auto lvl = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(count));
    auto bits = makeUniqueNoThrow<uint8_t[]>(bitmapBytes);
    if (!lvl || !bits) return false;

    std::memcpy(lvl.get(), tocLevels, static_cast<size_t>(count));
    std::memset(bits.get(), 0, bitmapBytes);

    levels_ = std::move(lvl);
    collapsed_ = std::move(bits);
    hierarchical_ = true;

    for (int i = 0; i + 1 < count; ++i) {
      if (levels_[i + 1] > levels_[i]) setCollapsed(i, true);
    }
    recomputeVisibleCount();
    return true;
  }

  bool isHierarchical() const { return hierarchical_; }
  int totalCount() const { return totalCount_; }
  int visibleCount() const { return hierarchical_ ? visibleCount_ : totalCount_; }

  uint8_t levelOf(const int tocIdx) const {
    return (hierarchical_ && tocIdx >= 0 && tocIdx < totalCount_) ? levels_[tocIdx] : 1;
  }

  bool hasChildren(const int tocIdx) const {
    return hierarchical_ && tocIdx >= 0 && tocIdx + 1 < totalCount_ && levels_[tocIdx + 1] > levels_[tocIdx];
  }

  bool isCollapsed(const int tocIdx) const {
    if (!hierarchical_ || tocIdx < 0 || tocIdx >= totalCount_) return false;
    return ((collapsed_[tocIdx >> 3] >> (tocIdx & 7)) & 1u) != 0;
  }

  // Opens every collapsed ancestor of `tocIdx` so the current chapter is visible.
  void expandAncestorsOf(const int tocIdx) {
    if (!hierarchical_ || tocIdx < 0 || tocIdx >= totalCount_) return;
    uint8_t minLevel = levels_[tocIdx];
    for (int i = tocIdx - 1; i >= 0; --i) {
      if (levels_[i] < minLevel) {
        setCollapsed(i, false);
        minLevel = levels_[i];
        if (minLevel == 0) break;
      }
    }
    recomputeVisibleCount();
  }

  bool toggle(const int tocIdx) {
    if (!hasChildren(tocIdx)) return false;
    setCollapsed(tocIdx, !isCollapsed(tocIdx));
    recomputeVisibleCount();
    return true;
  }

  // Maps a visible list row back to its absolute TOC index (-1 if out of range).
  int visibleToToc(const int visibleIdx) const {
    if (visibleIdx < 0 || visibleIdx >= visibleCount()) return -1;
    if (!hierarchical_) return visibleIdx;

    int seen = 0;
    int collapsedLevel = -1;
    for (int i = 0; i < totalCount_; ++i) {
      const int lvl = levels_[i];
      if (collapsedLevel >= 0) {
        if (lvl > collapsedLevel) continue;
        collapsedLevel = -1;
      }
      if (seen == visibleIdx) return i;
      ++seen;
      if (isCollapsed(i) && hasChildren(i)) collapsedLevel = lvl;
    }
    return -1;
  }

  // Maps an absolute TOC index to its visible row, or to its nearest visible
  // ancestor when hidden inside a collapsed subtree (-1 if out of range).
  int tocToVisible(const int tocIdx) const {
    if (tocIdx < 0 || tocIdx >= totalCount_) return -1;
    if (!hierarchical_) return tocIdx;

    int seen = 0;
    int lastVisible = 0;
    int collapsedLevel = -1;
    for (int i = 0; i < totalCount_; ++i) {
      const int lvl = levels_[i];
      if (collapsedLevel >= 0) {
        if (lvl > collapsedLevel) {
          if (i == tocIdx) return lastVisible;
          continue;
        }
        collapsedLevel = -1;
      }
      if (i == tocIdx) return seen;
      lastVisible = seen;
      ++seen;
      if (isCollapsed(i) && hasChildren(i)) collapsedLevel = lvl;
    }
    return lastVisible;
  }

  // Fills `outTocIndices[0..n-1]` with the TOC indexes for visible rows
  // `[startVisible, startVisible + maxCount)` in one pass. Returns `n`.
  int fillVisibleWindow(const int startVisible, const int maxCount, int* outTocIndices) const {
    if (startVisible < 0 || maxCount <= 0 || !outTocIndices) return 0;
    if (!hierarchical_) {
      int n = 0;
      for (int i = startVisible; i < totalCount_ && n < maxCount; ++i) outTocIndices[n++] = i;
      return n;
    }

    int seen = 0;
    int written = 0;
    int collapsedLevel = -1;
    for (int i = 0; i < totalCount_ && written < maxCount; ++i) {
      const int lvl = levels_[i];
      if (collapsedLevel >= 0) {
        if (lvl > collapsedLevel) continue;
        collapsedLevel = -1;
      }
      if (seen >= startVisible) outTocIndices[written++] = i;
      ++seen;
      if (isCollapsed(i) && hasChildren(i)) collapsedLevel = lvl;
    }
    return written;
  }

 private:
  void setCollapsed(const int tocIdx, const bool collapsed) {
    const uint8_t mask = static_cast<uint8_t>(1u << (tocIdx & 7));
    if (collapsed) {
      collapsed_[tocIdx >> 3] |= mask;
    } else {
      collapsed_[tocIdx >> 3] &= static_cast<uint8_t>(~mask);
    }
  }

  void recomputeVisibleCount() {
    int count = 0;
    int collapsedLevel = -1;
    for (int i = 0; i < totalCount_; ++i) {
      const int lvl = levels_[i];
      if (collapsedLevel >= 0) {
        if (lvl > collapsedLevel) continue;
        collapsedLevel = -1;
      }
      ++count;
      if (isCollapsed(i) && hasChildren(i)) collapsedLevel = lvl;
    }
    visibleCount_ = count;
  }

  std::unique_ptr<uint8_t[]> levels_;
  std::unique_ptr<uint8_t[]> collapsed_;
  int totalCount_ = 0;
  int visibleCount_ = 0;
  bool hierarchical_ = false;
};
