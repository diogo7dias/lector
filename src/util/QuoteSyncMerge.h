#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../BookmarkEntry.h"
#include "QuoteText.h"

// Pure, Arduino-free merge and serialization logic for BookOrbit two-way
// annotation (quote) and bookmark sync so every conflict and safety rule can be
// host-tested under ASan/UBSan.
namespace quote_sync_merge {

inline constexpr size_t MAX_CHAPTER_BYTES = 500;
inline constexpr size_t MAX_BOOKMARK_SUMMARY_BYTES = 72;
inline constexpr size_t MAX_BOOKMARKS = 128;

using Md5Fn = std::string (*)(const std::string&);

// Cut at `max` bytes without splitting a UTF-8 codepoint.
inline void clipUtf8(std::string& s, const size_t max) {
  if (s.size() <= max) return;
  size_t cut = max;
  while (cut > 0 && (static_cast<uint8_t>(s[cut]) & 0xC0) == 0x80) --cut;
  s.erase(cut);
}

inline std::string trimQuoteText(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  size_t lead = 0;
  while (lead < s.size() && (s[lead] == '\n' || s[lead] == '\r')) ++lead;
  if (lead > 0) s.erase(0, lead);
  return s;
}

inline std::string sanitizeBookmarkTitle(const std::string& raw) {
  std::string out;
  out.reserve(raw.size() < MAX_BOOKMARK_SUMMARY_BYTES ? raw.size() : MAX_BOOKMARK_SUMMARY_BYTES);
  bool prevSpace = true;
  for (const char c : raw) {
    if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
      if (!prevSpace) {
        out.push_back(' ');
        prevSpace = true;
      }
    } else {
      out.push_back(c);
      prevSpace = false;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  clipUtf8(out, MAX_BOOKMARK_SUMMARY_BYTES);
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

inline std::string buildKey(const std::string& datetime, const std::string& pos, const Md5Fn md5) {
  if (!md5 || datetime.empty() || pos.empty()) return {};
  return md5(datetime + "|" + pos);
}

// One local quote from "<book>_QUOTES.txt", preserving legacy unanchored records.
struct StoredQuote {
  bool hasHeader = true;
  std::string chapter;
  std::string anchor;
  std::string text;
  std::string note;
  quote_text::QuoteMeta meta;
  // Resolved xpointer when available (not persisted in the sidecar; computed
  // from spine + textOffset during sync for BookOrbit identity matching).
  std::string pos0;

  uint32_t effectiveSavedAt() const { return meta.savedAt ? meta.savedAt : quote_text::fallbackSavedAt(text); }
  uint32_t effectiveUpdatedAt() const { return meta.updatedAt ? meta.updatedAt : effectiveSavedAt(); }

  std::string key(const Md5Fn md5) const {
    return buildKey(quote_text::koreaderDatetime(effectiveSavedAt()), pos0, md5);
  }
};

struct RemoteQuote {
  int64_t serverId = 0;
  int version = 1;
  uint32_t datetime = 0;
  uint32_t datetimeUpdated = 0;
  std::string text;
  std::string note;
  std::string chapter;
  std::string pos0;
  std::string key;
  int resolvedSpine = -1;
  uint32_t resolvedOffset = 0;
  bool hasResolvedOffset = false;
};

struct RemoteDelete {
  int64_t serverId = 0;
  std::string key;
  std::string datetime;
};

struct AckAppliedQuote {
  int64_t serverId = 0;
  int version = 1;
  bool applied = false;
};

struct AckDeleted {
  int64_t serverId = 0;
  bool applied = false;
};

struct RemoteBookmark {
  int64_t serverId = 0;
  std::string pos;
  std::string title;
  int resolvedSpine = -1;
  uint32_t resolvedOffset = 0;
  bool hasResolvedOffset = false;
  float resolvedPercentage = 0.0f;
};

struct AckAppliedBookmark {
  int64_t serverId = 0;
  bool applied = false;
  std::string datetime;
  std::string pos;
};

inline std::vector<StoredQuote> parseQuotesSidecar(const std::string& buf) {
  std::vector<StoredQuote> out;
  size_t pos = 0;
  quote_text::QuoteRecord rec;
  while (quote_text::nextQuoteRecord(buf, pos, rec)) {
    StoredQuote q;
    q.hasHeader = rec.hasHeader;
    if (rec.hasHeader) {
      quote_text::splitChapterAnchor(buf.substr(rec.headerStart, rec.headerLen), q.chapter, q.anchor, &q.meta);
    }
    q.text = trimQuoteText(buf.substr(rec.textStart, rec.textEnd - rec.textStart));
    if (rec.hasNote && rec.noteEnd > rec.noteStart) {
      q.note = quote_text::sanitizeNote(buf.substr(rec.noteStart, rec.noteEnd - rec.noteStart));
    }
    if (!q.text.empty()) out.push_back(std::move(q));
  }
  return out;
}

inline std::string formatStoredQuote(const StoredQuote& q) {
  if (!q.hasHeader) {
    std::string entry = q.text;
    if (!q.note.empty()) {
      entry.append("\n> ");
      entry.append(quote_text::sanitizeNote(q.note));
    }
    entry.append("\n---\n\n");
    return entry;
  }
  return quote_text::formatQuoteEntry(q.chapter, q.anchor, q.text, q.meta, q.note);
}

// Serializes the quote list; returns nullopt if it exceeds `maxBytes` (never truncates).
inline std::optional<std::string> serializeQuotesSidecar(const std::vector<StoredQuote>& quotes,
                                                         const size_t maxBytes = quote_text::MAX_QUOTES_FILE_BYTES) {
  std::string out;
  for (const auto& q : quotes) {
    const std::string entry = formatStoredQuote(q);
    if (out.size() + entry.size() > maxBytes) return std::nullopt;
    out.append(entry);
  }
  return out;
}

inline size_t serializedQuotesSize(const std::vector<StoredQuote>& quotes) {
  size_t total = 0;
  for (const auto& q : quotes) total += formatStoredQuote(q).size();
  return total;
}

inline int findMatchingQuote(const std::vector<StoredQuote>& local, const RemoteQuote& remote,
                             const std::string& trimmedText, const Md5Fn md5) {
  std::string remoteKey = remote.key;
  if (remoteKey.empty() && remote.datetime != 0 && !remote.pos0.empty()) {
    remoteKey = buildKey(quote_text::koreaderDatetime(remote.datetime), remote.pos0, md5);
  }
  if (!remoteKey.empty()) {
    for (size_t i = 0; i < local.size(); ++i) {
      const std::string lk = local[i].key(md5);
      if (!lk.empty() && lk == remoteKey) return static_cast<int>(i);
    }
  }
  if (remote.resolvedSpine >= 0 && !trimmedText.empty()) {
    for (size_t i = 0; i < local.size(); ++i) {
      quote_text::QuoteAnchor a;
      if (quote_text::parseAnchorToken(local[i].anchor, a) && static_cast<int>(a.spine) == remote.resolvedSpine &&
          local[i].text == trimmedText) {
        return static_cast<int>(i);
      }
    }
  }
  if (remote.datetime != 0 && !trimmedText.empty()) {
    for (size_t i = 0; i < local.size(); ++i) {
      if (local[i].effectiveSavedAt() == remote.datetime && local[i].text == trimmedText) return static_cast<int>(i);
    }
  }
  return -1;
}

// Conflict rule: last write wins per highlight ID (effectiveUpdatedAt).
// Ties keep local state, except an empty local note adopts a non-empty remote note.
// Local highlights unknown to the server are NEVER deleted.
inline void mergeAnnotations(std::vector<StoredQuote>& local, const std::vector<RemoteQuote>& adds,
                             const std::vector<RemoteQuote>& edits, const std::vector<RemoteDelete>& deletes,
                             const Md5Fn md5, const size_t maxFileBytes, std::vector<AckAppliedQuote>& outApplied,
                             std::vector<AckDeleted>& outDeleted, bool& outChanged) {
  outApplied.clear();
  outDeleted.clear();
  outChanged = false;
  outApplied.reserve(adds.size() + edits.size());
  outDeleted.reserve(deletes.size());

  size_t currentBytes = serializedQuotesSize(local);

  const auto applyLwwUpdate = [&](StoredQuote& dst, const RemoteQuote& r, const std::string& trimmedText,
                                  const bool allowClearNote) -> bool {
    const uint32_t remoteTs = r.datetimeUpdated ? r.datetimeUpdated : r.datetime;
    const uint32_t localTs = dst.effectiveUpdatedAt();
    const std::string cleanNote = r.note.empty() ? std::string() : quote_text::sanitizeNote(r.note);
    std::string cleanChapter = r.chapter;
    clipUtf8(cleanChapter, MAX_CHAPTER_BYTES);

    StoredQuote candidate = dst;
    bool modified = false;
    if (remoteTs > localTs) {
      if (!trimmedText.empty() && trimmedText != candidate.text) {
        candidate.text = trimmedText;
        modified = true;
      }
      if (allowClearNote || !cleanNote.empty()) {
        if (cleanNote != candidate.note) {
          candidate.note = cleanNote;
          modified = true;
        }
      }
      if (!cleanChapter.empty() && cleanChapter != candidate.chapter) {
        candidate.chapter = cleanChapter;
        modified = true;
      }
      if (remoteTs != candidate.meta.updatedAt) {
        candidate.meta.updatedAt = remoteTs;
        modified = true;
      }
    } else if (remoteTs == localTs && candidate.note.empty() && !cleanNote.empty()) {
      candidate.note = cleanNote;
      modified = true;
    }

    if (!modified) return true;
    const size_t oldSize = formatStoredQuote(dst).size();
    const size_t newSize = formatStoredQuote(candidate).size();
    if (currentBytes - oldSize + newSize > maxFileBytes) return false;
    currentBytes = currentBytes - oldSize + newSize;
    dst = std::move(candidate);
    outChanged = true;
    return true;
  };

  for (const auto& r : adds) {
    const std::string trimmedText = trimQuoteText(r.text);
    if (trimmedText.empty() || trimmedText.size() > quote_text::MAX_QUOTE_LENGTH || r.resolvedSpine < 0 ||
        r.resolvedSpine > 65535) {
      outApplied.push_back({r.serverId, r.version, false});
      continue;
    }

    const int match = findMatchingQuote(local, r, trimmedText, md5);
    if (match >= 0) {
      const bool ok = applyLwwUpdate(local[static_cast<size_t>(match)], r, trimmedText, false);
      outApplied.push_back({r.serverId, r.version, ok});
      continue;
    }

    StoredQuote added;
    added.hasHeader = true;
    added.chapter = r.chapter;
    clipUtf8(added.chapter, MAX_CHAPTER_BYTES);
    quote_text::QuoteAnchor anchor;
    anchor.spine = static_cast<uint16_t>(r.resolvedSpine);
    anchor.paragraph = 0;  // 0 = underline matches anywhere in the chapter
    anchor.wordHint = 0;
    anchor.valid = true;
    added.anchor = quote_text::formatAnchorToken(anchor);
    added.text = trimmedText;
    added.note = r.note.empty() ? std::string() : quote_text::sanitizeNote(r.note);
    added.meta.savedAt = r.datetime ? r.datetime : quote_text::fallbackSavedAt(trimmedText);
    added.meta.updatedAt = r.datetimeUpdated;
    added.meta.textOffset = r.hasResolvedOffset ? r.resolvedOffset : quote_text::QuoteMeta::NO_OFFSET;
    added.pos0 = r.pos0;

    const size_t entrySize = formatStoredQuote(added).size();
    if (currentBytes + entrySize > maxFileBytes) {
      outApplied.push_back({r.serverId, r.version, false});
      continue;
    }
    currentBytes += entrySize;
    local.push_back(std::move(added));
    outChanged = true;
    outApplied.push_back({r.serverId, r.version, true});
  }

  for (const auto& r : edits) {
    const std::string trimmedText = trimQuoteText(r.text);
    const int match = findMatchingQuote(local, r, trimmedText, md5);
    if (match < 0) {
      // Not present locally (e.g. already removed here); do not resurrect or loop.
      outApplied.push_back({r.serverId, r.version, true});
      continue;
    }
    const bool ok = applyLwwUpdate(local[static_cast<size_t>(match)], r, trimmedText, true);
    outApplied.push_back({r.serverId, r.version, ok});
  }

  for (const auto& d : deletes) {
    if (!d.key.empty()) {
      for (size_t i = 0; i < local.size(); ++i) {
        const std::string lk = local[i].key(md5);
        if (!lk.empty() && lk == d.key) {
          currentBytes -= formatStoredQuote(local[i]).size();
          local.erase(local.begin() + static_cast<std::ptrdiff_t>(i));
          outChanged = true;
          break;
        }
      }
    }
    outDeleted.push_back({d.serverId, true});
  }
}

inline uint32_t effectiveBookmarkSavedAt(const BookmarkEntry& b) {
  return b.savedAt ? b.savedAt : quote_text::fallbackSavedAt(b.xpath);
}

inline std::string bookmarkKey(const BookmarkEntry& b, const Md5Fn md5) {
  return buildKey(quote_text::koreaderDatetime(effectiveBookmarkSavedAt(b)), b.xpath, md5);
}

// Merges BookOrbit bookmark additions and tombstones into local bookmarks.
// Local bookmarks unknown to the server are NEVER deleted.
inline void mergeBookmarks(std::vector<BookmarkEntry>& local, const std::vector<RemoteBookmark>& adds,
                           const std::vector<RemoteDelete>& deletes, const Md5Fn md5, const uint32_t nowUtcSec,
                           const size_t maxBookmarks, std::vector<AckAppliedBookmark>& outApplied,
                           std::vector<AckDeleted>& outDeleted, bool& outChanged) {
  outApplied.clear();
  outDeleted.clear();
  outChanged = false;
  outApplied.reserve(adds.size());
  outDeleted.reserve(deletes.size());

  for (const auto& r : adds) {
    if (r.pos.empty() || r.resolvedSpine < 0 || r.resolvedSpine > 65535) {
      outApplied.push_back({r.serverId, false, {}, {}});
      continue;
    }

    int match = -1;
    for (size_t i = 0; i < local.size(); ++i) {
      if (local[i].xpath == r.pos) {
        match = static_cast<int>(i);
        break;
      }
      if (r.hasResolvedOffset && local[i].hasVisibleTextOffset &&
          local[i].computedSpineIndex == static_cast<uint16_t>(r.resolvedSpine) &&
          local[i].visibleTextOffset == r.resolvedOffset) {
        match = static_cast<int>(i);
        break;
      }
    }

    const std::string cleanTitle = sanitizeBookmarkTitle(r.title);
    if (match >= 0) {
      BookmarkEntry& existing = local[static_cast<size_t>(match)];
      if (existing.summary.empty() && !cleanTitle.empty()) {
        existing.summary = cleanTitle;
        outChanged = true;
      }
      const uint32_t ts = effectiveBookmarkSavedAt(existing);
      outApplied.push_back({r.serverId, true, quote_text::koreaderDatetime(ts), existing.xpath});
      continue;
    }

    if (local.size() >= maxBookmarks) {
      outApplied.push_back({r.serverId, false, {}, {}});
      continue;
    }

    BookmarkEntry entry;
    entry.xpath = r.pos;
    entry.percentage = std::isfinite(r.resolvedPercentage) ? std::clamp(r.resolvedPercentage, 0.0f, 1.0f) : 0.0f;
    entry.summary = cleanTitle;
    entry.computedSpineIndex = static_cast<uint16_t>(r.resolvedSpine);
    entry.computedChapterPageCount = 0;
    entry.computedChapterProgress = 0;
    entry.hasVisibleTextOffset = r.hasResolvedOffset;
    entry.visibleTextOffset = r.resolvedOffset;
    entry.savedAt = nowUtcSec ? nowUtcSec : quote_text::fallbackSavedAt(r.pos);

    const std::string dt = quote_text::koreaderDatetime(entry.savedAt);
    const std::string pos = entry.xpath;
    local.insert(local.begin(), std::move(entry));
    outChanged = true;
    outApplied.push_back({r.serverId, true, dt, pos});
  }

  for (const auto& d : deletes) {
    if (!d.key.empty()) {
      for (size_t i = 0; i < local.size(); ++i) {
        const std::string lk = bookmarkKey(local[i], md5);
        if (!lk.empty() && lk == d.key) {
          local.erase(local.begin() + static_cast<std::ptrdiff_t>(i));
          outChanged = true;
          break;
        }
      }
    }
    outDeleted.push_back({d.serverId, true});
  }
}

}  // namespace quote_sync_merge
