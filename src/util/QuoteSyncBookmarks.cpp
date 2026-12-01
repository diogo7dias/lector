#include <ArduinoJson.h>
#include <Epub.h>
#include <Fnv1a.h>
#include <HalStorage.h>
#include <Logging.h>

#include <vector>

#include "BookmarkEntry.h"
#include "ChapterXPathResolver.h"
#include "KOReaderSyncClient.h"
#include "QuoteSync.h"
#include "QuoteSyncInternal.h"
#include "QuoteSyncMerge.h"
#include "QuoteText.h"
#include "XPathContentResolver.h"
#include "util/BookmarkFile.h"
#include "util/BookmarkUtil.h"

namespace {

constexpr char BOOKMARKS_EXCHANGE_PATH[] = "/plugin/bookmarks/exchange";
constexpr char BOOKMARKS_ACK_PATH[] = "/plugin/bookmarks/exchange-ack";

bool loadBookmarksStrict(const std::string& bookPath, std::vector<BookmarkEntry>& out) {
  out.clear();
  const std::string path = BookmarkUtil::getBookmarkPath(bookPath);
  const std::string tmpPath = path + ".tmp";
  const bool existsOnDisk = Storage.exists(path.c_str()) || Storage.exists(tmpPath.c_str());
  if (!BookmarkFile::load(bookPath, out)) return !existsOnDisk;
  return true;
}

uint32_t bookmarksStateHash(const std::string& documentHash, const std::string& baseUrl,
                            const std::vector<BookmarkEntry>& bookmarks) {
  uint32_t h = fnv1a::hash32(documentHash, fnv1a::hash32(baseUrl));
  for (const auto& b : bookmarks) {
    h = fnv1a::hash32(b.xpath, h);
    h = fnv1a::hash32(b.summary, h);
    const uint32_t ts = b.savedAt;
    h = fnv1a::hash32(reinterpret_cast<const uint8_t*>(&ts), sizeof(ts), h);
  }
  return h;
}

bool parseBookmarkExchangeResponse(const std::string& raw, std::vector<quote_sync_merge::RemoteBookmark>& adds,
                                   std::vector<quote_sync_merge::RemoteDelete>& deletes, bool& more) {
  adds.clear();
  deletes.clear();
  more = false;

  JsonDocument filter;
  JsonObject resF = filter["results"].add<JsonObject>();
  resF["more"] = true;
  JsonObject toApplyF = resF["toApply"].to<JsonObject>();
  JsonObject addF = toApplyF["add"].add<JsonObject>();
  addF["serverId"] = true;
  addF["pos"] = true;
  addF["title"] = true;
  JsonObject delF = toApplyF["delete"].add<JsonObject>();
  delF["serverId"] = true;
  delF["key"] = true;
  delF["datetime"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, raw, DeserializationOption::Filter(filter))) return false;
  JsonArrayConst results = doc["results"].as<JsonArrayConst>();
  if (results.isNull() || results.size() == 0) return true;
  JsonObjectConst r0 = results[0].as<JsonObjectConst>();
  more = r0["more"] | false;
  JsonObjectConst toApply = r0["toApply"].as<JsonObjectConst>();
  if (toApply.isNull()) return true;

  JsonArrayConst addArr = toApply["add"].as<JsonArrayConst>();
  adds.reserve(addArr.size());
  for (JsonObjectConst o : addArr) {
    quote_sync_merge::RemoteBookmark b;
    b.serverId = o["serverId"] | int64_t{0};
    b.pos = o["pos"] | "";
    b.title = o["title"] | "";
    if (b.serverId > 0) adds.push_back(std::move(b));
  }

  JsonArrayConst delArr = toApply["delete"].as<JsonArrayConst>();
  deletes.reserve(delArr.size());
  for (JsonObjectConst o : delArr) {
    quote_sync_merge::RemoteDelete d;
    d.serverId = o["serverId"] | int64_t{0};
    d.key = o["key"] | "";
    d.datetime = o["datetime"] | "";
    if (d.serverId > 0) deletes.push_back(std::move(d));
  }
  return true;
}

bool sendBookmarkAck(const std::string& documentHash, const std::vector<quote_sync_merge::AckAppliedBookmark>& applied,
                     const std::vector<quote_sync_merge::AckDeleted>& deleted) {
  if (applied.empty() && deleted.empty()) return true;
  JsonDocument doc;
  quote_sync_detail::addDevice(doc);
  JsonObject book = doc["books"].to<JsonArray>().add<JsonObject>();
  book["hash"] = documentHash;
  JsonArray appArr = book["applied"].to<JsonArray>();
  for (const auto& a : applied) {
    JsonObject o = appArr.add<JsonObject>();
    o["serverId"] = a.serverId;
    o["status"] = a.applied ? "applied" : "failed";
    if (a.applied) {
      o["datetime"] = a.datetime;
      o["pos"] = a.pos;
    }
  }
  JsonArray delArr = book["deleted"].to<JsonArray>();
  for (const auto& d : deleted) {
    JsonObject o = delArr.add<JsonObject>();
    o["serverId"] = d.serverId;
    o["status"] = d.applied ? "applied" : "failed";
  }
  std::string body;
  serializeJson(doc, body);
  const auto err = KOReaderSyncClient::postJson(BOOKMARKS_ACK_PATH, body);
  LOG_INF("QSYNC", "Bookmark ack (%u/%u): result=%d http=%d", static_cast<unsigned>(applied.size()),
          static_cast<unsigned>(deleted.size()), err, KOReaderSyncClient::lastHttpCode);
  return err == KOReaderSyncClient::OK;
}

}  // namespace

namespace quote_sync_detail {

bool syncBookmarks(const std::string& bookPath, const std::string& documentHash, const std::string& baseUrl,
                   const std::string& cachePath) {
  std::vector<BookmarkEntry> local;
  if (!loadBookmarksStrict(bookPath, local)) {
    LOG_ERR("QSYNC", "Bookmark file unreadable; skipping bookmark sync");
    return false;
  }

  const uint32_t initialHash = bookmarksStateHash(documentHash, baseUrl, local);
  const std::string sentPath = cachePath + "/bookmarks_sent.bin";
  uint32_t lastSent = 0;
  const bool localDirty = !(readSentHash(sentPath, lastSent) && lastSent == initialHash);

  std::vector<std::string> chapterTitles;
  if (localDirty && !local.empty()) {
    auto epub = openBook(bookPath);
    if (!epub) return false;
    chapterTitles.resize(local.size());
    for (size_t i = 0; i < local.size(); ++i) {
      if (local[i].xpath.empty()) {
        local[i].xpath = local[i].hasVisibleTextOffset
                             ? ChapterXPathResolver::findXPathForVisibleTextOffset(*epub, local[i].computedSpineIndex,
                                                                                   local[i].visibleTextOffset)
                             : ChapterXPathResolver::findXPathForProgress(*epub, local[i].computedSpineIndex, 0.0f);
      }
      const int tocIdx = epub->getTocIndexForSpineIndex(local[i].computedSpineIndex);
      if (tocIdx >= 0) {
        chapterTitles[i] = epub->getTocItem(tocIdx).title;
        quote_sync_merge::clipUtf8(chapterTitles[i], quote_sync_merge::MAX_CHAPTER_BYTES);
      }
    }
  }  // epub released before TLS

  std::vector<std::vector<size_t>> uploadChunks;
  if (localDirty) {
    std::vector<size_t> cur;
    size_t curBytes = 0;
    for (size_t i = 0; i < local.size(); ++i) {
      if (local[i].xpath.empty()) continue;
      const size_t est = local[i].xpath.size() + local[i].summary.size() + 160;
      if (!cur.empty() && (cur.size() >= MAX_PER_REQUEST || curBytes + est > FLUSH_AT_BYTES)) {
        uploadChunks.push_back(std::move(cur));
        cur.clear();
        curBytes = 0;
      }
      cur.push_back(i);
      curBytes += est;
    }
    if (!cur.empty()) uploadChunks.push_back(std::move(cur));
  }
  if (uploadChunks.empty()) uploadChunks.emplace_back();

  bool more = false;
  int pullRound = 0;
  for (size_t chunkIdx = 0; chunkIdx < uploadChunks.size() || (more && pullRound < MAX_PULL_ROUNDS);) {
    std::string body;
    {
      JsonDocument req;
      addDevice(req);
      JsonObject book = req["books"].to<JsonArray>().add<JsonObject>();
      book["hash"] = documentHash;
      book["keys"].to<JsonArray>();
      book["keysComplete"] = false;
      JsonArray changes = book["changes"].to<JsonArray>();
      if (chunkIdx < uploadChunks.size()) {
        for (const size_t idx : uploadChunks[chunkIdx]) {
          const BookmarkEntry& b = local[idx];
          JsonObject o = changes.add<JsonObject>();
          o["datetime"] = quote_text::koreaderDatetime(quote_sync_merge::effectiveBookmarkSavedAt(b));
          o["pos"] = b.xpath;
          if (b.computedChapterPageCount > 0) o["pageno"] = static_cast<int>(b.computedChapterProgress) + 1;
          if (idx < chapterTitles.size() && !chapterTitles[idx].empty()) o["chapter"] = chapterTitles[idx];
          if (!b.summary.empty()) o["note"] = b.summary;
        }
      }
      serializeJson(req, body);
    }

    std::string response;
    const auto err = KOReaderSyncClient::postJson(BOOKMARKS_EXCHANGE_PATH, body, &response, MAX_SYNC_RESPONSE_BYTES);
    body.clear();
    if (err == KOReaderSyncClient::NOT_FOUND) {
      LOG_DBG("QSYNC", "Server does not support bookmark exchange");
      return true;
    }
    if (err != KOReaderSyncClient::OK) {
      LOG_ERR("QSYNC", "Bookmark exchange failed: result=%d http=%d", err, KOReaderSyncClient::lastHttpCode);
      return false;
    }
    if (chunkIdx < uploadChunks.size()) ++chunkIdx;

    std::vector<quote_sync_merge::RemoteBookmark> adds;
    std::vector<quote_sync_merge::RemoteDelete> deletes;
    if (!parseBookmarkExchangeResponse(response, adds, deletes, more)) {
      LOG_ERR("QSYNC", "Bookmark exchange JSON parse failed");
      return false;
    }
    response.clear();
    response.shrink_to_fit();

    if (adds.empty() && deletes.empty()) {
      if (chunkIdx >= uploadChunks.size()) break;
      continue;
    }

    ++pullRound;
    if (!adds.empty()) {
      auto epub = openBook(bookPath);
      if (!epub) return false;
      for (auto& r : adds) {
        if (r.pos.empty()) continue;
        ResolvedXPath resolved;
        if (!XPathContentResolver::resolve(*epub, r.pos, resolved)) continue;
        r.resolvedSpine = resolved.spineIndex;
        r.resolvedOffset = resolved.visibleTextOffset;
        r.hasResolvedOffset = resolved.hasVisibleTextOffset;
        r.resolvedPercentage = epub->calculateProgress(resolved.spineIndex, resolved.intraSpineProgress);
        if (r.title.empty()) {
          const int tocIdx = epub->getTocIndexForSpineIndex(resolved.spineIndex);
          if (tocIdx >= 0) r.title = epub->getTocItem(tocIdx).title;
        }
      }
    }  // epub released before ack TLS

    std::vector<quote_sync_merge::AckAppliedBookmark> ackApplied;
    std::vector<quote_sync_merge::AckDeleted> ackDeleted;
    bool changed = false;
    quote_sync_merge::mergeBookmarks(local, adds, deletes, &md5Hex, quote_sync::nowUtc(),
                                     quote_sync_merge::MAX_BOOKMARKS, ackApplied, ackDeleted, changed);
    if (changed && !BookmarkFile::save(bookPath, local)) {
      LOG_ERR("QSYNC", "Failed to save merged bookmarks; skipping ack");
      return false;
    }
    if (!sendBookmarkAck(documentHash, ackApplied, ackDeleted)) return false;
  }

  writeSentHash(sentPath, bookmarksStateHash(documentHash, baseUrl, local));
  return true;
}

}  // namespace quote_sync_detail
