#include "QuoteSync.h"

#include <ArduinoJson.h>
#include <ClockZones.h>
#include <Epub.h>
#include <Fnv1a.h>
#include <HalClock.h>
#include <HalStorage.h>
#include <Logging.h>
#include <MD5Builder.h>
#include <Memory.h>

#include <cstring>
#include <vector>

#include "ChapterXPathResolver.h"
#include "CrossPointSettings.h"
#include "KOReaderCredentialStore.h"
#include "KOReaderSyncClient.h"
#include "QuoteSyncInternal.h"
#include "QuoteSyncMerge.h"
#include "QuoteText.h"
#include "XPathContentResolver.h"
#include "activities/reader/QuoteSidecar.h"

namespace quote_sync_detail {

std::string md5Hex(const std::string& input) {
  MD5Builder md5;
  md5.begin();
  md5.add(reinterpret_cast<const uint8_t*>(input.data()), input.size());
  md5.calculate();
  return md5.toString().c_str();
}

void addDevice(JsonDocument& doc) {
  doc["deviceId"] = "lector";
  doc["deviceModel"] = "Lector";
  doc["pluginVersion"] = "lector";
  // UTC throughout: BookOrbit keys items on their time, so a time that moved with
  // the zone setting would send every entry again as new.
  if (const uint32_t now = quote_sync::nowUtc()) doc["deviceTime"] = quote_text::koreaderDatetime(now);
}

std::unique_ptr<Epub> openBook(const std::string& bookPath) {
  auto epub = makeUniqueNoThrow<Epub>(bookPath, "/.crosspoint");
  if (!epub) {
    LOG_ERR("QSYNC", "OOM: Epub");
    return nullptr;
  }
  epub->setupCacheDir();
  if (!epub->load(false, true)) {
    LOG_ERR("QSYNC", "Cannot load %s", bookPath.c_str());
    return nullptr;
  }
  return epub;
}

bool readSentHash(const std::string& path, uint32_t& out) {
  if (!Storage.exists(path.c_str())) return false;
  HalFile in;
  return Storage.openFileForRead("QSYNC", path, in) && in.read(&out, sizeof(out)) == sizeof(out);
}

void writeSentHash(const std::string& path, const uint32_t hash) {
  HalFile out;
  if (Storage.openFileForWrite("QSYNC", path, out)) out.write(&hash, sizeof(hash));
}

}  // namespace quote_sync_detail

namespace {

using namespace quote_sync_detail;

// BookOrbit serves KOSync under /api/v1/koreader and its plugin API beside it; any
// other KOSync server has no annotation or bookmark endpoints to talk to.
constexpr char BOOKORBIT_KOSYNC_SUFFIX[] = "/api/v1/koreader";
constexpr char LEGACY_ANNOTATIONS_PATH[] = "/plugin/annotations";
constexpr char ANNOTATIONS_EXCHANGE_PATH[] = "/plugin/annotations/exchange";
constexpr char ANNOTATIONS_ACK_PATH[] = "/plugin/annotations/exchange-ack";

bool endsWith(const std::string& s, const char* suffix) {
  const size_t n = strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// Reads "<book>_QUOTES.txt" (or crash-recovery ".bak"). Returns false ONLY when a
// file exists on disk but cannot be read or exceeds the cap, so the caller never
// mistakes an unreadable file for an empty sidecar.
bool readSidecarIfPresent(const std::string& path, std::string& buf) {
  buf.clear();
  const std::string sources[] = {path, path + ".bak"};
  bool anyExists = false;
  for (const auto& src : sources) {
    if (!Storage.exists(src.c_str())) continue;
    anyExists = true;
    HalFile file;
    if (!Storage.openFileForRead("QSYNC", src, file)) continue;
    const size_t size = file.size();
    if (size == 0) return true;
    if (size > quote_text::MAX_QUOTES_FILE_BYTES) {
      LOG_ERR("QSYNC", "Quotes file over cap (%u bytes)", static_cast<unsigned>(size));
      return false;
    }
    buf.assign(size, '\0');
    if (file.read(&buf[0], size) == static_cast<int>(size)) return true;
    buf.clear();
  }
  return !anyExists;
}

bool writeSidecarAtomic(const std::string& path, const std::vector<quote_sync_merge::StoredQuote>& quotes) {
  if (quotes.empty()) {
    Storage.remove(path.c_str());
    Storage.remove((path + ".bak").c_str());
    return true;
  }
  const auto serialized = quote_sync_merge::serializeQuotesSidecar(quotes);
  if (!serialized) {
    LOG_ERR("QSYNC", "Merged quotes exceed sidecar cap");
    return false;
  }
  const std::string tmpPath = path + ".tmp";
  Storage.remove(tmpPath.c_str());
  {
    HalFile out;
    if (!Storage.openFileForWrite("QSYNC", tmpPath, out)) return false;
    if (out.write(serialized->data(), serialized->size()) != serialized->size()) {
      out.close();
      Storage.remove(tmpPath.c_str());
      return false;
    }
    out.flush();
    if (!out.close()) {
      Storage.remove(tmpPath.c_str());
      return false;
    }
  }
  return quote_sidecar::promoteTmp(path, "QSYNC");
}

void resolveLocalQuotePositions(Epub& epub, std::vector<quote_sync_merge::StoredQuote>& quotes) {
  int lastSpine = -1;
  uint32_t lastOffset = 0;
  std::string lastPos0;
  for (auto& q : quotes) {
    if (!q.pos0.empty() || !q.hasHeader) continue;
    quote_text::QuoteAnchor anchor;
    if (!quote_text::parseAnchorToken(q.anchor, anchor)) continue;
    if (anchor.spine != lastSpine || q.meta.textOffset != lastOffset) {
      lastSpine = anchor.spine;
      lastOffset = q.meta.textOffset;
      lastPos0 = q.meta.textOffset != quote_text::QuoteMeta::NO_OFFSET
                     ? ChapterXPathResolver::findXPathForVisibleTextOffset(epub, anchor.spine, q.meta.textOffset)
                     : ChapterXPathResolver::findXPathForProgress(epub, anchor.spine, 0.0f);
    }
    q.pos0 = lastPos0;
  }
}

void addQuoteChangeObject(JsonArray& arr, const quote_sync_merge::StoredQuote& q) {
  JsonObject a = arr.add<JsonObject>();
  a["datetime"] = quote_text::koreaderDatetime(q.effectiveSavedAt());
  if (q.meta.updatedAt != 0 && q.meta.updatedAt != q.meta.savedAt) {
    a["datetimeUpdated"] = quote_text::koreaderDatetime(q.meta.updatedAt);
  }
  a["drawer"] = "lighten";
  a["text"] = q.text;
  if (!q.note.empty()) a["note"] = q.note;
  if (!q.chapter.empty()) {
    std::string chapter = q.chapter;
    quote_sync_merge::clipUtf8(chapter, quote_sync_merge::MAX_CHAPTER_BYTES);
    a["chapter"] = chapter;
  }
  a["posFormat"] = "xpointer";
  a["pos0"] = q.pos0;
}

bool pushLegacyAnnotations(const std::string& documentHash, const std::vector<quote_sync_merge::StoredQuote>& quotes) {
  JsonDocument doc;
  JsonArray annotations;
  const auto start = [&]() {
    doc.clear();
    addDevice(doc);
    JsonObject book = doc["books"].to<JsonArray>().add<JsonObject>();
    book["hash"] = documentHash;
    annotations = book["annotations"].to<JsonArray>();
  };
  const auto flush = [&]() -> bool {
    if (annotations.size() == 0) return true;
    std::string body;
    serializeJson(doc, body);
    const auto err = KOReaderSyncClient::postJson(LEGACY_ANNOTATIONS_PATH, body);
    LOG_INF("QSYNC", "Legacy sent %u highlights: result=%d http=%d", static_cast<unsigned>(annotations.size()), err,
            KOReaderSyncClient::lastHttpCode);
    return err == KOReaderSyncClient::OK;
  };
  start();
  bool ok = true;
  for (const auto& q : quotes) {
    if (q.pos0.empty()) continue;
    if (annotations.size() >= MAX_PER_REQUEST || measureJson(doc) > FLUSH_AT_BYTES) {
      ok = flush() && ok;
      start();
    }
    addQuoteChangeObject(annotations, q);
  }
  return flush() && ok;
}

bool parseAnnotationExchangeResponse(const std::string& raw, std::vector<quote_sync_merge::RemoteQuote>& adds,
                                     std::vector<quote_sync_merge::RemoteQuote>& edits,
                                     std::vector<quote_sync_merge::RemoteDelete>& deletes, bool& more) {
  adds.clear();
  edits.clear();
  deletes.clear();
  more = false;

  JsonDocument filter;
  JsonObject resF = filter["results"].add<JsonObject>();
  resF["more"] = true;
  JsonObject toApplyF = resF["toApply"].to<JsonObject>();
  JsonObject addF = toApplyF["add"].add<JsonObject>();
  addF["serverId"] = true;
  addF["version"] = true;
  addF["datetime"] = true;
  addF["datetimeUpdated"] = true;
  addF["text"] = true;
  addF["note"] = true;
  addF["chapter"] = true;
  addF["posFormat"] = true;
  addF["pos0"] = true;
  JsonObject editF = toApplyF["edit"].add<JsonObject>();
  editF["serverId"] = true;
  editF["version"] = true;
  editF["key"] = true;
  editF["datetime"] = true;
  editF["datetimeUpdated"] = true;
  editF["text"] = true;
  editF["note"] = true;
  editF["chapter"] = true;
  editF["pos0"] = true;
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
    quote_sync_merge::RemoteQuote q;
    q.serverId = o["serverId"] | int64_t{0};
    q.version = o["version"] | 1;
    q.datetime = quote_text::parseKoreaderDatetime(o["datetime"] | "");
    q.datetimeUpdated = quote_text::parseKoreaderDatetime(o["datetimeUpdated"] | "");
    q.text = o["text"] | "";
    q.note = o["note"] | "";
    q.chapter = o["chapter"] | "";
    const char* fmt = o["posFormat"] | "";
    if (strcmp(fmt, "xpointer") == 0) q.pos0 = o["pos0"] | "";
    if (q.serverId > 0) adds.push_back(std::move(q));
  }

  JsonArrayConst editArr = toApply["edit"].as<JsonArrayConst>();
  edits.reserve(editArr.size());
  for (JsonObjectConst o : editArr) {
    quote_sync_merge::RemoteQuote q;
    q.serverId = o["serverId"] | int64_t{0};
    q.version = o["version"] | 1;
    q.key = o["key"] | "";
    q.datetime = quote_text::parseKoreaderDatetime(o["datetime"] | "");
    q.datetimeUpdated = quote_text::parseKoreaderDatetime(o["datetimeUpdated"] | "");
    q.text = o["text"] | "";
    q.note = o["note"] | "";
    q.chapter = o["chapter"] | "";
    q.pos0 = o["pos0"] | "";
    if (q.serverId > 0) edits.push_back(std::move(q));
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

bool sendAnnotationAck(const std::string& documentHash, const std::vector<quote_sync_merge::AckAppliedQuote>& applied,
                       const std::vector<quote_sync_merge::AckDeleted>& deleted) {
  if (applied.empty() && deleted.empty()) return true;
  JsonDocument doc;
  addDevice(doc);
  JsonObject book = doc["books"].to<JsonArray>().add<JsonObject>();
  book["hash"] = documentHash;
  JsonArray appArr = book["applied"].to<JsonArray>();
  for (const auto& a : applied) {
    JsonObject o = appArr.add<JsonObject>();
    o["serverId"] = a.serverId;
    o["version"] = a.version;
    o["status"] = a.applied ? "applied" : "failed";
    if (a.applied) o["verified"] = true;
  }
  JsonArray delArr = book["deleted"].to<JsonArray>();
  for (const auto& d : deleted) {
    JsonObject o = delArr.add<JsonObject>();
    o["serverId"] = d.serverId;
    o["status"] = d.applied ? "applied" : "failed";
  }
  std::string body;
  serializeJson(doc, body);
  const auto err = KOReaderSyncClient::postJson(ANNOTATIONS_ACK_PATH, body);
  LOG_INF("QSYNC", "Annotation ack (%u/%u): result=%d http=%d", static_cast<unsigned>(applied.size()),
          static_cast<unsigned>(deleted.size()), err, KOReaderSyncClient::lastHttpCode);
  return err == KOReaderSyncClient::OK;
}

uint32_t quotesStateHash(const std::string& documentHash, const std::string& baseUrl,
                         const std::vector<quote_sync_merge::StoredQuote>& quotes) {
  uint32_t h = fnv1a::hash32(documentHash, fnv1a::hash32(baseUrl));
  for (const auto& q : quotes) h = fnv1a::hash32(quote_sync_merge::formatStoredQuote(q), h);
  return h;
}

bool syncAnnotations(const std::string& bookPath, const std::string& documentHash, const std::string& baseUrl,
                     const std::string& cachePath) {
  const std::string sidecarPath = quote_text::quotesFilePathFor(bookPath);
  std::string rawBuf;
  if (!readSidecarIfPresent(sidecarPath, rawBuf)) return false;

  std::vector<quote_sync_merge::StoredQuote> local =
      rawBuf.empty() ? std::vector<quote_sync_merge::StoredQuote>{} : quote_sync_merge::parseQuotesSidecar(rawBuf);
  rawBuf.clear();
  rawBuf.shrink_to_fit();

  const uint32_t initialHash = quotesStateHash(documentHash, baseUrl, local);
  const std::string sentPath = cachePath + "/quotes_sent.bin";
  uint32_t lastSent = 0;
  const bool localDirty = !(readSentHash(sentPath, lastSent) && lastSent == initialHash);

  if (localDirty && !local.empty()) {
    auto epub = openBook(bookPath);
    if (!epub) return false;
    resolveLocalQuotePositions(*epub, local);
  }  // epub released before TLS

  // At least one request (changes: []) runs even when clean so remote quotes pull down.
  std::vector<std::vector<size_t>> uploadChunks;
  if (localDirty) {
    std::vector<size_t> cur;
    size_t curBytes = 0;
    for (size_t i = 0; i < local.size(); ++i) {
      if (local[i].pos0.empty()) continue;
      const size_t est = local[i].text.size() + local[i].note.size() + local[i].pos0.size() + 180;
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
  bool fallbackLegacy = false;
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
        for (const size_t idx : uploadChunks[chunkIdx]) addQuoteChangeObject(changes, local[idx]);
      }
      serializeJson(req, body);
    }

    std::string response;
    const auto err = KOReaderSyncClient::postJson(ANNOTATIONS_EXCHANGE_PATH, body, &response, MAX_SYNC_RESPONSE_BYTES);
    body.clear();
    if (err == KOReaderSyncClient::NOT_FOUND && chunkIdx == 0) {
      fallbackLegacy = true;
      break;
    }
    if (err != KOReaderSyncClient::OK) {
      LOG_ERR("QSYNC", "Annotation exchange failed: result=%d http=%d", err, KOReaderSyncClient::lastHttpCode);
      return false;
    }
    if (chunkIdx < uploadChunks.size()) ++chunkIdx;

    std::vector<quote_sync_merge::RemoteQuote> adds;
    std::vector<quote_sync_merge::RemoteQuote> edits;
    std::vector<quote_sync_merge::RemoteDelete> deletes;
    if (!parseAnnotationExchangeResponse(response, adds, edits, deletes, more)) {
      LOG_ERR("QSYNC", "Annotation exchange JSON parse failed");
      return false;
    }
    response.clear();
    response.shrink_to_fit();

    if (adds.empty() && edits.empty() && deletes.empty()) {
      if (chunkIdx >= uploadChunks.size()) break;
      continue;
    }

    ++pullRound;
    {
      auto epub = openBook(bookPath);
      if (!epub) return false;
      resolveLocalQuotePositions(*epub, local);
      const auto resolveRemote = [&](std::vector<quote_sync_merge::RemoteQuote>& list) {
        for (auto& r : list) {
          if (r.pos0.empty()) continue;
          ResolvedXPath resolved;
          if (!XPathContentResolver::resolve(*epub, r.pos0, resolved)) continue;
          r.resolvedSpine = resolved.spineIndex;
          r.resolvedOffset = resolved.visibleTextOffset;
          r.hasResolvedOffset = resolved.hasVisibleTextOffset;
          if (r.chapter.empty()) {
            const int tocIdx = epub->getTocIndexForSpineIndex(resolved.spineIndex);
            if (tocIdx >= 0) r.chapter = epub->getTocItem(tocIdx).title;
          }
        }
      };
      resolveRemote(adds);
      resolveRemote(edits);
    }  // epub released before ack TLS

    std::vector<quote_sync_merge::AckAppliedQuote> ackApplied;
    std::vector<quote_sync_merge::AckDeleted> ackDeleted;
    bool changed = false;
    quote_sync_merge::mergeAnnotations(local, adds, edits, deletes, &md5Hex, quote_text::MAX_QUOTES_FILE_BYTES,
                                       ackApplied, ackDeleted, changed);
    if (changed && !writeSidecarAtomic(sidecarPath, local)) {
      LOG_ERR("QSYNC", "Failed to save merged quotes; skipping ack");
      return false;
    }
    if (!sendAnnotationAck(documentHash, ackApplied, ackDeleted)) return false;
  }

  if (fallbackLegacy) {
    if (!localDirty || local.empty()) return true;
    if (!pushLegacyAnnotations(documentHash, local)) return false;
  }

  writeSentHash(sentPath, quotesStateHash(documentHash, baseUrl, local));
  return true;
}

}  // namespace

namespace quote_sync {

uint32_t nowUtc() {
  uint16_t year = 0;
  uint8_t month = 0, day = 0, hour = 0, minute = 0;
  if (!halClock.getDateTime(year, month, day, hour, minute)) return 0;
  // The clock reads to the minute; the seconds keep two saves in one minute apart.
  // ponytail: seconds from uptime, not the clock; enough to tell two saves apart.
  return static_cast<uint32_t>(clock_zones::utcSeconds(year, month, day, hour, minute) + (millis() / 1000) % 60);
}

int64_t toLocal(const uint32_t utc) {
  return static_cast<int64_t>(utc) +
         static_cast<int64_t>(clock_zones::offsetMinutes(SETTINGS.clockTimezone, SETTINGS.clockDst, utc)) * 60;
}

bool sync(const std::string& bookPath, const std::string& documentHash) {
  const std::string baseUrl = KOREADER_STORE.getBaseUrl();
  if (!endsWith(baseUrl, BOOKORBIT_KOSYNC_SUFFIX)) return true;

  std::string cachePath;
  {
    auto epub = openBook(bookPath);
    if (!epub) return false;
    cachePath = epub->getCachePath();
  }  // epub released before any TLS

  const bool annOk = syncAnnotations(bookPath, documentHash, baseUrl, cachePath);
  const bool bmOk = syncBookmarks(bookPath, documentHash, baseUrl, cachePath);
  return annOk && bmOk;
}

}  // namespace quote_sync
