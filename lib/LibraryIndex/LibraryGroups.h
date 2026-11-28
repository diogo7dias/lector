#pragma once

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "LibraryIndexFile.h"

namespace library {

enum class GroupKind : uint8_t { Authors = 0, Series = 1 };

// Hard memory cap for the Authors / Series group lists so a card near CLIX_MAX_RECORDS
// with mostly distinct authors cannot exhaust DRAM or abort under -fno-exceptions.
#if defined(BOARD_HAS_PSRAM) || !defined(ARDUINO)
inline constexpr size_t MAX_GROUPS = 512;
inline constexpr size_t GROUP_ARENA_BYTES = 24 * 1024;
#else
inline constexpr size_t MAX_GROUPS = 256;
inline constexpr size_t GROUP_ARENA_BYTES = 12 * 1024;
#endif

struct GroupSlot {
  uint32_t nameOff = 0;
  uint16_t nameLen = 0;
  uint16_t count = 0;
};

// Arena-backed list of unique authors or series. One nothrow char[] arena plus one
// fixed slot array; zero per-group heap allocations.
class GroupList {
 public:
  void clear() {
    arena_.reset();
    slots_.reset();
    arenaCap_ = 0;
    arenaUsed_ = 0;
    slotCap_ = 0;
    count_ = 0;
    truncated_ = false;
  }

  bool empty() const { return count_ == 0; }
  size_t size() const { return count_; }
  bool truncated() const { return truncated_; }

  const char* nameAt(const size_t i) const {
    return (i < count_ && arena_ && slots_) ? (arena_.get() + slots_[i].nameOff) : "";
  }
  uint16_t countAt(const size_t i) const { return (i < count_ && slots_) ? slots_[i].count : 0; }

 private:
  friend bool buildGroups(LibraryIndexFile& index, GroupKind kind, GroupList& out, ViewProgressFn progress,
                          void* progressCtx, size_t maxGroups, size_t arenaBytes);

  std::unique_ptr<char[]> arena_;
  size_t arenaCap_ = 0;
  size_t arenaUsed_ = 0;
  std::unique_ptr<GroupSlot[]> slots_;
  size_t slotCap_ = 0;
  size_t count_ = 0;
  bool truncated_ = false;
};

// Formats a tenths-encoded series index ("#1", "#1.5"); empty string when 0.
inline void formatSeriesBadge(const uint16_t seriesIndexX10, char* out, const size_t size) {
  if (!out || size == 0) return;
  if (seriesIndexX10 == 0) {
    out[0] = '\0';
    return;
  }
  if (seriesIndexX10 % 10 == 0) {
    snprintf(out, size, "#%u", static_cast<unsigned>(seriesIndexX10 / 10));
  } else {
    snprintf(out, size, "#%u.%u", static_cast<unsigned>(seriesIndexX10 / 10),
             static_cast<unsigned>(seriesIndexX10 % 10));
  }
}

// Single sequential pass over the CLX v2 index collecting unique non-empty authors
// or series (case-insensitively grouped, alphabetically sorted) into one bounded arena.
// Sets out.truncated() when distinct groups exceed maxGroups or arenaBytes.
bool buildGroups(LibraryIndexFile& index, GroupKind kind, GroupList& out, ViewProgressFn progress = nullptr,
                 void* progressCtx = nullptr, size_t maxGroups = MAX_GROUPS, size_t arenaBytes = GROUP_ARENA_BYTES);

// Collects book ordinals belonging to `groupName` (case-insensitive) and matching `filter`.
// For Series, sorts by seriesIndexX10 ascending (0/unset at end, title tie-break).
// For Authors, respects `sort` (Title/Author keep title order; RecentlyAdded/LastRead sort desc).
bool collectBooksInGroup(LibraryIndexFile& index, GroupKind kind, std::string_view groupName,
                         std::vector<uint16_t>& out, LibraryFilter filter = LibraryFilter::All,
                         LibrarySort sort = LibrarySort::Title, ViewProgressFn progress = nullptr,
                         void* progressCtx = nullptr);

// Finds the next book in the same series as `currentBookPath` (preferring exact
// seriesIndex + 1, i.e. seriesIndexX10 + 10, else the next higher seriesIndexX10).
// Returns true and sets `nextPathOut` when found.
bool findNextInSeries(LibraryIndexFile& index, std::string_view currentBookPath, std::string& nextPathOut);

}  // namespace library
