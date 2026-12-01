#include "util/LibraryCollectionsStore.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <PersistableStore.h>

namespace library_collections {
namespace {

constexpr char COLLECTIONS_PATH[] = "/.crosspoint/lector-collections.json";
constexpr char COLLECTIONS_TMP_PATH[] = "/.crosspoint/lector-collections.json.tmp";

bool hasStoreFile() { return Storage.exists(COLLECTIONS_PATH) || Storage.exists(COLLECTIONS_TMP_PATH); }

bool fileWithinSizeCap(const char* path) {
  HalFile f;
  if (!Storage.openFileForRead("LIBCOL", path, f)) return false;
  const uint64_t size = f.fileSize64();
  if (size > library::MAX_COLLECTIONS_FILE_BYTES) {
    LOG_ERR("LIBCOL", "refusing oversized %s (%u B > %u B)", path, static_cast<unsigned>(size),
            static_cast<unsigned>(library::MAX_COLLECTIONS_FILE_BYTES));
    return false;
  }
  return true;
}

}  // namespace

const char* filePath() { return COLLECTIONS_PATH; }

bool load(library::CollectionsData& out) {
  out.clear();
  const char* checkPath = Storage.exists(COLLECTIONS_PATH)       ? COLLECTIONS_PATH
                          : Storage.exists(COLLECTIONS_TMP_PATH) ? COLLECTIONS_TMP_PATH
                                                                 : nullptr;
  if (!checkPath) return true;  // First use: no file yet, built-in Favourites still exists.
  if (!fileWithinSizeCap(checkPath)) return false;

  JsonDocument doc;
  if (!PersistableStoreBase::readDocFromFile(COLLECTIONS_PATH, doc)) {
    return false;
  }
  out.fromJson(doc.as<JsonVariantConst>());
  return true;
}

bool save(const library::CollectionsData& data) {
  JsonDocument doc;
  data.toJson(doc);
  return PersistableStoreBase::writeDocToFile(COLLECTIONS_PATH, doc);
}

void onBookMoved(const std::string& oldPath, const std::string& newPath) {
  if (oldPath == newPath || !hasStoreFile()) return;
  library::CollectionsData data;
  if (!load(data)) return;
  if (data.updateBookPath(oldPath, newPath)) {
    save(data);
  }
}

void onBookDeleted(const std::string& path) {
  if (path.empty() || !hasStoreFile()) return;
  library::CollectionsData data;
  if (!load(data)) return;
  if (data.removeBookEverywhere(path)) {
    save(data);
  }
}

}  // namespace library_collections
