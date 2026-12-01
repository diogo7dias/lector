#include "BookProgressFile.h"

#include <HalStorage.h>
#include <Logging.h>

#include <cstring>

#include "ProgressFile.h"
#include "RecentBooksStore.h"
#include "util/BookCacheUtils.h"

namespace book_progress {
namespace {
constexpr const char* FILE_NAME = "/percent.bin";
// percent (1B), readOrder (4B LE), paceDeciSec (2B LE). Byte-wise decode avoids unaligned
// multi-byte loads on ESP32-C3 (RISC-V). Older 1-byte and 5-byte records remain readable.
constexpr size_t RECORD_BYTES = 7;

void encode(const Marker& marker, uint8_t (&bytes)[RECORD_BYTES]) {
  bytes[0] = marker.percent;
  bytes[1] = static_cast<uint8_t>(marker.readOrder);
  bytes[2] = static_cast<uint8_t>(marker.readOrder >> 8);
  bytes[3] = static_cast<uint8_t>(marker.readOrder >> 16);
  bytes[4] = static_cast<uint8_t>(marker.readOrder >> 24);
  bytes[5] = static_cast<uint8_t>(marker.paceDeciSec);
  bytes[6] = static_cast<uint8_t>(marker.paceDeciSec >> 8);
}
}  // namespace

bool write(const std::string& cacheDir, const Marker& marker) {
  if (cacheDir.empty()) return true;  // a format with no cache has nothing to mark

  Marker effective = marker;
  const std::string path = cacheDir + FILE_NAME;
  // Read first: preserve an already-learned pace when a non-reader caller passes 0, and
  // skip an unchanged record so SD erase cycles are not spent on every reader exit.
  {
    HalFile current = Storage.open(path.c_str());
    uint8_t existing[RECORD_BYTES] = {};
    const int existingRead = current ? current.read(existing, RECORD_BYTES) : 0;
    if (effective.paceDeciSec == 0 && existingRead >= static_cast<int>(RECORD_BYTES)) {
      effective.paceDeciSec = static_cast<uint16_t>(existing[5]) | (static_cast<uint16_t>(existing[6]) << 8);
    }
    uint8_t bytes[RECORD_BYTES];
    encode(effective, bytes);
    if (existingRead == static_cast<int>(RECORD_BYTES) && std::memcmp(existing, bytes, RECORD_BYTES) == 0) {
      return true;
    }
  }

  uint8_t bytes[RECORD_BYTES];
  encode(effective, bytes);

  // Temp file and rename, like progress.bin: a cut write in place left a short file
  // that reads back as no badge and no read order.
  if (!ProgressFile::writeAtomic(cacheDir, bytes, RECORD_BYTES, FILE_NAME)) {
    LOG_ERR("BPRG", "Could not write progress marker: %s", path.c_str());
    return false;
  }
  return true;
}

bool remove(const std::string& cacheDir) {
  if (cacheDir.empty()) return true;
  const std::string path = cacheDir + FILE_NAME;
  if (!Storage.exists(path.c_str())) return true;
  if (!Storage.remove(path.c_str())) {
    LOG_ERR("BPRG", "Could not remove progress marker: %s", path.c_str());
    return false;
  }
  return true;
}

bool readForCacheDir(const std::string& cacheDir, Marker& markerOut) {
  if (cacheDir.empty()) return false;

  HalFile file = Storage.open((cacheDir + FILE_NAME).c_str());
  if (!file) return false;

  uint8_t bytes[RECORD_BYTES] = {};
  const int read = file.read(bytes, RECORD_BYTES);
  if (read < 1) return false;
  if (bytes[0] > 100) return false;

  markerOut.percent = bytes[0];
  // A record written before the counter or pace existed is shorter; leave missing fields 0.
  markerOut.readOrder = 0;
  markerOut.paceDeciSec = 0;
  if (read >= 5) {
    markerOut.readOrder = static_cast<uint32_t>(bytes[1]) | (static_cast<uint32_t>(bytes[2]) << 8) |
                          (static_cast<uint32_t>(bytes[3]) << 16) | (static_cast<uint32_t>(bytes[4]) << 24);
  }
  if (read >= 7) {
    markerOut.paceDeciSec = static_cast<uint16_t>(bytes[5]) | (static_cast<uint16_t>(bytes[6]) << 8);
  }
  return true;
}

bool readForBook(const std::string& bookPath, Marker& markerOut) {
  return readForCacheDir(bookCacheDirForPath(bookPath), markerOut);
}

void backfillFromRecents() {
  int seeded = 0;
  for (const auto& book : RECENT_BOOKS.getBooks()) {
    if (book.progressPercent < 0) continue;  // never read far enough to have a number
    if (RecentBooksStore::isMissing(book)) continue;

    const std::string cacheDir = bookCacheDirForPath(book.path);
    if (cacheDir.empty()) continue;
    // Only seed what has nothing: a book read since the upgrade already carries a marker
    // with a real read order, and this would flatten it.
    Marker existing;
    if (readForBook(book.path, existing)) continue;

    Marker marker;
    marker.percent = static_cast<uint8_t>(book.progressPercent > 100 ? 100 : book.progressPercent);
    if (write(cacheDir, marker)) seeded++;
  }
  LOG_INF("BPRG", "Seeded %d reading badges from the recents list", seeded);
}

}  // namespace book_progress
