#include "LibraryGroups.h"

#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>

namespace library {
namespace {

int compareFold(const std::string_view a, const std::string_view b) {
  const size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
    if (ca != cb) return static_cast<unsigned char>(ca) < static_cast<unsigned char>(cb) ? -1 : 1;
  }
  if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
  return 0;
}

bool equalFold(const std::string_view a, const std::string_view b) {
  return a.size() == b.size() && compareFold(a, b) == 0;
}

}  // namespace

bool buildGroups(LibraryIndexFile& index, const GroupKind kind, GroupList& out, const ViewProgressFn progress,
                 void* const progressCtx, const size_t maxGroups, const size_t arenaBytes) {
  out.clear();
  const uint16_t total = index.bookCount();
  if (total == 0) return true;
  if (maxGroups == 0 || arenaBytes == 0) {
    out.truncated_ = true;
    return true;
  }

  auto arena = makeUniqueNoThrow<char[]>(arenaBytes);
  auto slots = makeUniqueNoThrow<GroupSlot[]>(maxGroups);
  if (!arena || !slots) {
    LOG_ERR("LIBIDX", "OOM: group list (%u slots, %u B)", static_cast<unsigned>(maxGroups),
            static_cast<unsigned>(arenaBytes));
    return false;
  }

  size_t arenaUsed = 0;
  size_t count = 0;
  bool truncated = false;

  constexpr size_t BATCH = 4;  // 128 B on stack
  ClixRecord batch[BATCH];
  std::string text;
  text.reserve(CLIX_MAX_AUTHOR);

  for (uint16_t first = 0; first < total; first += BATCH) {
    if (progress && (first & 0x1F) == 0) progress(progressCtx);
    const size_t wanted = std::min<size_t>(BATCH, total - first);
    const size_t got = index.readRecords(first, wanted, batch);
    if (got < wanted) return false;
    for (size_t i = 0; i < got; ++i) {
      const bool ok = kind == GroupKind::Authors ? index.readAuthor(batch[i], text) : index.readSeries(batch[i], text);
      if (!ok || text.empty()) continue;

      const std::string_view key(text);
      size_t lo = 0;
      size_t hi = count;
      while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const std::string_view cur(arena.get() + slots[mid].nameOff, slots[mid].nameLen);
        if (compareFold(cur, key) < 0) {
          lo = mid + 1;
        } else {
          hi = mid;
        }
      }

      if (lo < count) {
        const std::string_view cur(arena.get() + slots[lo].nameOff, slots[lo].nameLen);
        if (compareFold(cur, key) == 0) {
          if (slots[lo].count < UINT16_MAX) ++slots[lo].count;
          continue;
        }
      }

      const size_t needed = key.size() + 1;
      if (count >= maxGroups || arenaUsed + needed > arenaBytes) {
        truncated = true;
        continue;
      }

      if (lo < count) {
        std::memmove(&slots[lo + 1], &slots[lo], (count - lo) * sizeof(GroupSlot));
      }
      std::memcpy(arena.get() + arenaUsed, key.data(), key.size());
      arena[arenaUsed + key.size()] = '\0';
      slots[lo] = GroupSlot{static_cast<uint32_t>(arenaUsed), static_cast<uint16_t>(key.size()), 1};
      arenaUsed += needed;
      ++count;
    }
  }

  out.arena_ = std::move(arena);
  out.arenaCap_ = arenaBytes;
  out.arenaUsed_ = arenaUsed;
  out.slots_ = std::move(slots);
  out.slotCap_ = maxGroups;
  out.count_ = count;
  out.truncated_ = truncated;
  return true;
}

bool collectBooksInGroup(LibraryIndexFile& index, const GroupKind kind, const std::string_view groupName,
                         std::vector<uint16_t>& out, const LibraryFilter filter, const LibrarySort sort,
                         const ViewProgressFn progress, void* const progressCtx) {
  out.clear();
  const uint16_t total = index.bookCount();
  if (total == 0 || groupName.empty()) return true;

  constexpr size_t BATCH = 4;  // 128 B on stack
  ClixRecord batch[BATCH];
  std::string text;
  text.reserve(CLIX_MAX_AUTHOR);

  // Pass 1: count matches so we allocate once via nothrow and never abort on OOM.
  size_t matchCount = 0;
  for (uint16_t first = 0; first < total; first += BATCH) {
    if (progress && (first & 0x1F) == 0) progress(progressCtx);
    const size_t wanted = std::min<size_t>(BATCH, total - first);
    const size_t got = index.readRecords(first, wanted, batch);
    if (got < wanted) return false;
    for (size_t i = 0; i < got; ++i) {
      if (!matchesFilter(batch[i], filter)) continue;
      const bool ok = kind == GroupKind::Authors ? index.readAuthor(batch[i], text) : index.readSeries(batch[i], text);
      if (ok && !text.empty() && equalFold(text, groupName)) ++matchCount;
    }
  }
  if (matchCount == 0) return true;

  struct GroupBookRow {
    uint16_t ordinal;
    uint16_t indexX10;
    uint32_t sortValue;
  };
  auto rows = makeUniqueNoThrow<GroupBookRow[]>(matchCount);
  auto outProbe = makeUniqueNoThrow<uint16_t[]>(matchCount);
  if (!rows || !outProbe) {
    LOG_ERR("LIBIDX", "OOM: %u group rows", static_cast<unsigned>(matchCount));
    return false;
  }
  outProbe.reset();
  out.reserve(matchCount);

  size_t collected = 0;
  for (uint16_t first = 0; first < total && collected < matchCount; first += BATCH) {
    if (progress && (first & 0x1F) == 0) progress(progressCtx);
    const size_t wanted = std::min<size_t>(BATCH, total - first);
    const size_t got = index.readRecords(first, wanted, batch);
    if (got < wanted) return false;
    for (size_t i = 0; i < got && collected < matchCount; ++i) {
      if (!matchesFilter(batch[i], filter)) continue;
      const bool ok = kind == GroupKind::Authors ? index.readAuthor(batch[i], text) : index.readSeries(batch[i], text);
      if (!ok || text.empty() || !equalFold(text, groupName)) continue;
      const uint32_t sortVal = sort == LibrarySort::RecentlyAdded ? batch[i].modified
                               : sort == LibrarySort::LastRead    ? batch[i].readOrder
                                                                  : 0;
      rows[collected++] = GroupBookRow{static_cast<uint16_t>(first + i), batch[i].seriesIndexX10, sortVal};
    }
  }

  if (kind == GroupKind::Series) {
    std::sort(rows.get(), rows.get() + collected, [](const GroupBookRow& a, const GroupBookRow& b) {
      const uint32_t ka = a.indexX10 == 0 ? 0x10000U : a.indexX10;
      const uint32_t kb = b.indexX10 == 0 ? 0x10000U : b.indexX10;
      return ka != kb ? ka < kb : a.ordinal < b.ordinal;
    });
  } else if (sort == LibrarySort::RecentlyAdded || sort == LibrarySort::LastRead) {
    std::sort(rows.get(), rows.get() + collected, [](const GroupBookRow& a, const GroupBookRow& b) {
      return a.sortValue != b.sortValue ? a.sortValue > b.sortValue : a.ordinal < b.ordinal;
    });
  }

  for (size_t i = 0; i < collected; ++i) out.push_back(rows[i].ordinal);
  return true;
}

bool findNextInSeries(LibraryIndexFile& index, const std::string_view currentBookPath, std::string& nextPathOut) {
  nextPathOut.clear();
  const uint16_t total = index.bookCount();
  if (total == 0 || currentBookPath.empty()) return false;

  const uint64_t targetHash = clixPathHash(currentBookPath.data(), currentBookPath.size());
  constexpr size_t BATCH = 4;
  ClixRecord batch[BATCH];
  std::string path;
  std::string currentSeries;
  uint16_t currentIndexX10 = 0;
  bool foundCurrent = false;

  for (uint16_t first = 0; first < total && !foundCurrent; first += BATCH) {
    const size_t wanted = std::min<size_t>(BATCH, total - first);
    const size_t got = index.readRecords(first, wanted, batch);
    if (got < wanted) return false;
    for (size_t i = 0; i < got; ++i) {
      if (batch[i].pathHash != targetHash || batch[i].pathLen != currentBookPath.size()) continue;
      if (!index.readPath(batch[i], path) || path != currentBookPath) continue;
      if (batch[i].seriesLen == 0 || batch[i].seriesIndexX10 == 0) return false;
      if (!index.readSeries(batch[i], currentSeries) || currentSeries.empty()) return false;
      currentIndexX10 = batch[i].seriesIndexX10;
      foundCurrent = true;
      break;
    }
  }
  if (!foundCurrent) return false;

  // Prefer exact seriesIndex + 1 (seriesIndexX10 + 10); otherwise take the closest
  // book strictly after currentIndexX10 in the same series.
  const uint32_t idealNext = static_cast<uint32_t>(currentIndexX10) + 10U;
  uint32_t bestIdx = UINT32_MAX;
  ClixRecord bestRec{};
  bool hasBest = false;
  std::string series;

  for (uint16_t first = 0; first < total; first += BATCH) {
    const size_t wanted = std::min<size_t>(BATCH, total - first);
    const size_t got = index.readRecords(first, wanted, batch);
    if (got < wanted) break;
    for (size_t i = 0; i < got; ++i) {
      const ClixRecord& r = batch[i];
      if (r.seriesLen == 0 || r.seriesIndexX10 <= currentIndexX10) continue;
      if (r.pathHash == targetHash && r.pathLen == currentBookPath.size()) continue;
      if (!index.readSeries(r, series) || !equalFold(series, currentSeries)) continue;
      if (static_cast<uint32_t>(r.seriesIndexX10) == idealNext) {
        return index.readPath(r, nextPathOut) && nextPathOut != currentBookPath;
      }
      if (r.seriesIndexX10 < bestIdx) {
        bestIdx = r.seriesIndexX10;
        bestRec = r;
        hasBest = true;
      }
    }
  }
  return hasBest && index.readPath(bestRec, nextPathOut) && nextPathOut != currentBookPath;
}

}  // namespace library
