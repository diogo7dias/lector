#include <gtest/gtest.h>

#include <cstdio>
#include <string>
#include <vector>

#include "util/QuoteSyncMerge.h"

namespace {

using namespace quote_sync_merge;

// Deterministic injective key function for host tests (exact BookOrbit key format is
// md5(datetime + "|" + pos); any collision-free digest exercises the identical merge rules).
std::string testHash(const std::string& s) {
  uint64_t h1 = 14695981039346656037ull;
  uint64_t h2 = 1099511628211ull;
  for (const unsigned char c : s) {
    h1 = (h1 ^ c) * 1099511628211ull;
    h2 = (h2 * 1315423911ull) ^ c;
  }
  char hex[33];
  snprintf(hex, sizeof(hex), "%016llx%016llx", static_cast<unsigned long long>(h1),
           static_cast<unsigned long long>(h2));
  return hex;
}

StoredQuote makeLocalQuote(const std::string& text, const uint16_t spine, const uint32_t savedAt,
                           const std::string& pos0, const std::string& note = {}, const uint32_t updatedAt = 0) {
  StoredQuote q;
  q.hasHeader = true;
  q.chapter = "Chapter 1";
  q.anchor = "@q1:" + std::to_string(spine) + ",3,0";
  q.text = text;
  q.note = note;
  q.meta.savedAt = savedAt;
  q.meta.updatedAt = updatedAt;
  q.meta.textOffset = 42;
  q.pos0 = pos0;
  return q;
}

BookmarkEntry makeLocalBookmark(const std::string& xpath, const uint16_t spine, const uint32_t offset,
                                const uint32_t savedAt, const std::string& summary = "Opening words") {
  BookmarkEntry b;
  b.xpath = xpath;
  b.percentage = 0.25f;
  b.summary = summary;
  b.computedSpineIndex = spine;
  b.computedChapterPageCount = 12;
  b.computedChapterProgress = 3;
  b.hasVisibleTextOffset = true;
  b.visibleTextOffset = offset;
  b.savedAt = savedAt;
  return b;
}

}  // namespace

TEST(QuoteSyncMerge, PullsRemoteHighlightIntoSidecarAndRoundTrips) {
  std::vector<StoredQuote> local;
  RemoteQuote r;
  r.serverId = 42;
  r.version = 1;
  r.datetime = 1795125907u;
  r.text = "Fear is the mind-killer.";
  r.note = "Litany";
  r.chapter = "Book One";
  r.pos0 = "/body/DocFragment[3]/body/p[4]/text()[1].0";
  r.resolvedSpine = 2;
  r.resolvedOffset = 512;
  r.hasResolvedOffset = true;

  std::vector<AckAppliedQuote> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeAnnotations(local, {r}, {}, {}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel, changed);

  ASSERT_TRUE(changed);
  ASSERT_EQ(1u, local.size());
  EXPECT_EQ("@q1:2,0,0", local[0].anchor);
  EXPECT_EQ("Book One", local[0].chapter);
  EXPECT_EQ("Fear is the mind-killer.", local[0].text);
  EXPECT_EQ("Litany", local[0].note);
  EXPECT_EQ(1795125907u, local[0].meta.savedAt);
  EXPECT_EQ(512u, local[0].meta.textOffset);
  ASSERT_EQ(1u, ackApp.size());
  EXPECT_TRUE(ackApp[0].applied);
  EXPECT_EQ(42, ackApp[0].serverId);

  // Sidecar round-trip preserves every field so View Quotes and underlines see it.
  const auto serialized = serializeQuotesSidecar(local);
  ASSERT_TRUE(serialized.has_value());
  const auto parsed = parseQuotesSidecar(*serialized);
  ASSERT_EQ(1u, parsed.size());
  EXPECT_EQ(local[0].chapter, parsed[0].chapter);
  EXPECT_EQ(local[0].anchor, parsed[0].anchor);
  EXPECT_EQ(local[0].text, parsed[0].text);
  EXPECT_EQ(local[0].note, parsed[0].note);
  EXPECT_EQ(local[0].meta.savedAt, parsed[0].meta.savedAt);
  EXPECT_EQ(local[0].meta.textOffset, parsed[0].meta.textOffset);
}

TEST(QuoteSyncMerge, NeverDeletesUnknownLocalOrLegacyUnanchoredHighlights) {
  StoredQuote localNew = makeLocalQuote("Local only quote", 1, 1795126000u, "/body/DocFragment[2]/body/p[1]/text().0");
  StoredQuote legacy;
  legacy.hasHeader = false;
  legacy.text = "Old unanchored quote";
  std::vector<StoredQuote> local = {localNew, legacy};

  RemoteDelete unrelatedDel;
  unrelatedDel.serverId = 99;
  unrelatedDel.key = testHash("2026-01-01 00:00:00|/body/DocFragment[9]/body/p[1]/text().0");

  RemoteQuote remoteAdd;
  remoteAdd.serverId = 7;
  remoteAdd.version = 1;
  remoteAdd.datetime = 1795127000u;
  remoteAdd.text = "Remote quote";
  remoteAdd.pos0 = "/body/DocFragment[2]/body/p[5]/text().0";
  remoteAdd.resolvedSpine = 1;

  std::vector<AckAppliedQuote> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeAnnotations(local, {remoteAdd}, {}, {unrelatedDel}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel,
                   changed);

  ASSERT_TRUE(changed);
  ASSERT_EQ(3u, local.size());
  EXPECT_EQ("Local only quote", local[0].text);
  EXPECT_EQ("Old unanchored quote", local[1].text);
  EXPECT_FALSE(local[1].hasHeader);
  EXPECT_EQ("Remote quote", local[2].text);
  ASSERT_EQ(1u, ackDel.size());
  EXPECT_TRUE(ackDel[0].applied);
}

TEST(QuoteSyncMerge, LastWriteWinsForConflictingEdits) {
  const std::string pos0 = "/body/DocFragment[2]/body/p[2]/text().0";
  const uint32_t created = 1795100000u;
  const uint32_t localUpdated = 1795100200u;
  std::vector<StoredQuote> local = {makeLocalQuote("Passage", 1, created, pos0, "local note", localUpdated)};
  const std::string key = local[0].key(&testHash);

  // Older remote edit loses: local note stays intact.
  RemoteQuote olderEdit;
  olderEdit.serverId = 10;
  olderEdit.version = 2;
  olderEdit.key = key;
  olderEdit.datetime = created;
  olderEdit.datetimeUpdated = localUpdated - 60;
  olderEdit.text = "Passage";
  olderEdit.note = "stale remote note";

  std::vector<AckAppliedQuote> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeAnnotations(local, {}, {olderEdit}, {}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel, changed);
  EXPECT_FALSE(changed);
  EXPECT_EQ("local note", local[0].note);
  EXPECT_EQ(localUpdated, local[0].meta.updatedAt);

  // Equal timestamp tie keeps non-empty local note.
  RemoteQuote tiedEdit = olderEdit;
  tiedEdit.datetimeUpdated = localUpdated;
  tiedEdit.note = "tied remote note";
  mergeAnnotations(local, {}, {tiedEdit}, {}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel, changed);
  EXPECT_FALSE(changed);
  EXPECT_EQ("local note", local[0].note);

  // Newer remote edit wins and updates note + updatedAt.
  RemoteQuote newerEdit = olderEdit;
  newerEdit.version = 3;
  newerEdit.datetimeUpdated = localUpdated + 60;
  newerEdit.note = "newer remote note";
  mergeAnnotations(local, {}, {newerEdit}, {}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel, changed);
  EXPECT_TRUE(changed);
  EXPECT_EQ("newer remote note", local[0].note);
  EXPECT_EQ(localUpdated + 60, local[0].meta.updatedAt);

  // Newer remote edit with empty note clears note.
  RemoteQuote clearNoteEdit = newerEdit;
  clearNoteEdit.version = 4;
  clearNoteEdit.datetimeUpdated = localUpdated + 120;
  clearNoteEdit.note = "";
  mergeAnnotations(local, {}, {clearNoteEdit}, {}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel,
                   changed);
  EXPECT_TRUE(changed);
  EXPECT_TRUE(local[0].note.empty());
  EXPECT_EQ(localUpdated + 120, local[0].meta.updatedAt);
}

TEST(QuoteSyncMerge, EqualTimestampAdoptsMissingRemoteNote) {
  const std::string pos0 = "/body/DocFragment[2]/body/p[2]/text().0";
  const uint32_t created = 1795100000u;
  std::vector<StoredQuote> local = {makeLocalQuote("Passage", 1, created, pos0, "")};

  RemoteQuote remote;
  remote.serverId = 11;
  remote.version = 1;
  remote.datetime = created;
  remote.text = "Passage";
  remote.note = "Added on web";
  remote.pos0 = pos0;
  remote.resolvedSpine = 1;

  std::vector<AckAppliedQuote> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeAnnotations(local, {remote}, {}, {}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel, changed);
  EXPECT_TRUE(changed);
  ASSERT_EQ(1u, local.size());
  EXPECT_EQ("Added on web", local[0].note);
}

TEST(QuoteSyncMerge, RedeliveredHighlightAfterLostAckIsIdempotent) {
  std::vector<StoredQuote> local;
  RemoteQuote r;
  r.serverId = 55;
  r.version = 1;
  r.datetime = 1795125907u;
  r.text = "Exact passage";
  r.pos0 = "/body/DocFragment[1]/body/p[1]/text().0";
  r.resolvedSpine = 0;

  std::vector<AckAppliedQuote> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeAnnotations(local, {r}, {}, {}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel, changed);
  EXPECT_TRUE(changed);
  ASSERT_EQ(1u, local.size());

  // Retry after failed ack: identical highlight arrives again -> no duplicate, still acked.
  mergeAnnotations(local, {r}, {}, {}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel, changed);
  EXPECT_FALSE(changed);
  ASSERT_EQ(1u, local.size());
  ASSERT_EQ(1u, ackApp.size());
  EXPECT_TRUE(ackApp[0].applied);
}

TEST(QuoteSyncMerge, ExplicitTombstoneDeletesOnlyExactSyncedHighlight) {
  const std::string posA = "/body/DocFragment[1]/body/p[1]/text().0";
  const std::string posB = "/body/DocFragment[1]/body/p[2]/text().0";
  std::vector<StoredQuote> local = {
      makeLocalQuote("Quote A", 0, 1795100001u, posA),
      makeLocalQuote("Quote B", 0, 1795100002u, posB),
  };

  RemoteDelete delA;
  delA.serverId = 1;
  delA.key = local[0].key(&testHash);

  std::vector<AckAppliedQuote> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeAnnotations(local, {}, {}, {delA}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel, changed);
  EXPECT_TRUE(changed);
  ASSERT_EQ(1u, local.size());
  EXPECT_EQ("Quote B", local[0].text);
}

TEST(QuoteSyncMerge, EnforcesSidecarByteCapWithoutDataLoss) {
  std::vector<StoredQuote> local = {makeLocalQuote("Keep me", 0, 1795100001u, "/body/DocFragment[1]/body/p[1]")};
  const size_t tightCap = serializedQuotesSize(local) + 10;

  RemoteQuote tooBig;
  tooBig.serverId = 88;
  tooBig.version = 1;
  tooBig.datetime = 1795100002u;
  tooBig.text = "This quote will not fit under the tight cap.";
  tooBig.pos0 = "/body/DocFragment[1]/body/p[2]";
  tooBig.resolvedSpine = 0;

  std::vector<AckAppliedQuote> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeAnnotations(local, {tooBig}, {}, {}, &testHash, tightCap, ackApp, ackDel, changed);

  EXPECT_FALSE(changed);
  ASSERT_EQ(1u, local.size());
  EXPECT_EQ("Keep me", local[0].text);
  ASSERT_EQ(1u, ackApp.size());
  EXPECT_FALSE(ackApp[0].applied);
}

TEST(QuoteSyncMerge, RejectsUnresolvableRemoteAnnotation) {
  std::vector<StoredQuote> local;
  RemoteQuote bad;
  bad.serverId = 33;
  bad.version = 1;
  bad.text = "PDF highlight";
  bad.resolvedSpine = -1;  // non-xpointer or out-of-range spine

  std::vector<AckAppliedQuote> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeAnnotations(local, {bad}, {}, {}, &testHash, quote_text::MAX_QUOTES_FILE_BYTES, ackApp, ackDel, changed);
  EXPECT_FALSE(changed);
  EXPECT_TRUE(local.empty());
  ASSERT_EQ(1u, ackApp.size());
  EXPECT_FALSE(ackApp[0].applied);
}

TEST(QuoteSyncMerge, MergesRemoteBookmarksAndDeduplicatesByXPathOrOffset) {
  std::vector<BookmarkEntry> local = {
      makeLocalBookmark("/body/DocFragment[2]/body/p[4]/text()[1].0", 1, 200, 1795100000u, ""),
  };

  RemoteBookmark sameByOffset;
  sameByOffset.serverId = 101;
  sameByOffset.pos = "/body/DocFragment[2]/body/p[4]/text().0";  // alternate form of same offset
  sameByOffset.title = "Chapter Two";
  sameByOffset.resolvedSpine = 1;
  sameByOffset.resolvedOffset = 200;
  sameByOffset.hasResolvedOffset = true;
  sameByOffset.resolvedPercentage = 0.25f;

  RemoteBookmark brandNew;
  brandNew.serverId = 102;
  brandNew.pos = "/body/DocFragment[5]/body/p[1]/text()[1].0";
  brandNew.title = "  Chapter Five\n  Opening  ";
  brandNew.resolvedSpine = 4;
  brandNew.resolvedOffset = 15;
  brandNew.hasResolvedOffset = true;
  brandNew.resolvedPercentage = 0.62f;

  std::vector<AckAppliedBookmark> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeBookmarks(local, {sameByOffset, brandNew}, {}, &testHash, 1795200000u, MAX_BOOKMARKS, ackApp, ackDel, changed);

  ASSERT_TRUE(changed);
  ASSERT_EQ(2u, local.size());
  // New bookmark inserted at front; existing bookmark keeps local layout hints and adopts title.
  EXPECT_EQ(brandNew.pos, local[0].xpath);
  EXPECT_EQ("Chapter Five Opening", local[0].summary);
  EXPECT_EQ(4u, local[0].computedSpineIndex);
  EXPECT_TRUE(local[0].hasVisibleTextOffset);
  EXPECT_EQ(15u, local[0].visibleTextOffset);
  EXPECT_EQ(1795200000u, local[0].savedAt);

  EXPECT_EQ("/body/DocFragment[2]/body/p[4]/text()[1].0", local[1].xpath);
  EXPECT_EQ("Chapter Two", local[1].summary);
  EXPECT_EQ(12u, local[1].computedChapterPageCount);  // preserved local hint

  ASSERT_EQ(2u, ackApp.size());
  EXPECT_TRUE(ackApp[0].applied);
  EXPECT_EQ(local[1].xpath, ackApp[0].pos);
  EXPECT_TRUE(ackApp[1].applied);
  EXPECT_EQ(brandNew.pos, ackApp[1].pos);
  EXPECT_EQ(quote_text::koreaderDatetime(1795200000u), ackApp[1].datetime);

  // Re-running with the same remote adds is idempotent (lost-ack retry).
  mergeBookmarks(local, {sameByOffset, brandNew}, {}, &testHash, 1795200050u, MAX_BOOKMARKS, ackApp, ackDel, changed);
  EXPECT_FALSE(changed);
  ASSERT_EQ(2u, local.size());
}

TEST(QuoteSyncMerge, BookmarkDeleteOnlyRemovesExactSyncedKeyAndKeepsUnknownLocal) {
  BookmarkEntry synced = makeLocalBookmark("/body/DocFragment[1]/body/p[1]/text().0", 0, 0, 1795100000u, "Synced");
  BookmarkEntry localOnly = makeLocalBookmark("/body/DocFragment[3]/body/p[2]/text().0", 2, 80, 1795100500u, "Local");
  std::vector<BookmarkEntry> local = {synced, localOnly};

  RemoteDelete delSynced;
  delSynced.serverId = 200;
  delSynced.key = bookmarkKey(synced, &testHash);

  RemoteDelete delUnknown;
  delUnknown.serverId = 201;
  delUnknown.key = testHash("2026-01-01 00:00:00|/body/DocFragment[9]/body/p[1]/text().0");

  std::vector<AckAppliedBookmark> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeBookmarks(local, {}, {delSynced, delUnknown}, &testHash, 1795200000u, MAX_BOOKMARKS, ackApp, ackDel, changed);

  EXPECT_TRUE(changed);
  ASSERT_EQ(1u, local.size());
  EXPECT_EQ("Local", local[0].summary);
  ASSERT_EQ(2u, ackDel.size());
  EXPECT_TRUE(ackDel[0].applied);
  EXPECT_TRUE(ackDel[1].applied);
}

TEST(QuoteSyncMerge, BookmarkCapAndUtf8TitleClipping) {
  std::vector<BookmarkEntry> local = {makeLocalBookmark("/body/DocFragment[1]/body/p[1]", 0, 0, 1795100000u)};
  RemoteBookmark extra;
  extra.serverId = 300;
  extra.pos = "/body/DocFragment[2]/body/p[1]";
  extra.resolvedSpine = 1;

  std::vector<AckAppliedBookmark> ackApp;
  std::vector<AckDeleted> ackDel;
  bool changed = false;
  mergeBookmarks(local, {extra}, {}, &testHash, 1795200000u, 1, ackApp, ackDel, changed);
  EXPECT_FALSE(changed);
  ASSERT_EQ(1u, local.size());
  ASSERT_EQ(1u, ackApp.size());
  EXPECT_FALSE(ackApp[0].applied);

  // 3-byte UTF-8 characters repeated past 72 bytes never split mid-codepoint.
  std::string utf8;
  for (int i = 0; i < 30; ++i) utf8 += "\xED\x95\x9C";  // "한" (3 bytes each = 90 bytes)
  const std::string clipped = sanitizeBookmarkTitle(utf8);
  EXPECT_LE(clipped.size(), MAX_BOOKMARK_SUMMARY_BYTES);
  EXPECT_EQ(0u, clipped.size() % 3u);
}
