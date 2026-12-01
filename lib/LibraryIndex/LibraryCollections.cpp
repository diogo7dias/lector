#include "LibraryCollections.h"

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

bool isValidBookPath(const std::string_view path) {
  if (path.empty() || path[0] != '/' || path.size() > CLIX_MAX_PATH) return false;
  for (const char c : path) {
    const auto u = static_cast<unsigned char>(c);
    if (u < 0x20 || u == 0x7F) return false;
  }
  return true;
}

bool isReservedFavouritesName(const std::string_view cleaned, const std::string_view localizedLabel) {
  if (equalFold(cleaned, "Favourites") || equalFold(cleaned, "Favorites")) return true;
  if (!localizedLabel.empty() && equalFold(cleaned, localizedLabel)) return true;
  return false;
}

void addUniquePath(std::vector<std::string>& books, const std::string_view path) {
  if (books.size() >= MAX_BOOKS_PER_COLLECTION || !isValidBookPath(path)) return;
  for (const auto& existing : books) {
    if (existing == path) return;
  }
  books.emplace_back(path);
}

void readPathArray(JsonArrayConst arr, std::vector<std::string>& out) {
  out.clear();
  if (arr.isNull()) return;
  const size_t cap = std::min(arr.size(), MAX_BOOKS_PER_COLLECTION);
  out.reserve(cap);
  for (JsonVariantConst item : arr) {
    if (out.size() >= MAX_BOOKS_PER_COLLECTION) break;
    const char* raw = item.as<const char*>();
    if (!raw) continue;
    addUniquePath(out, raw);
  }
}

bool updatePathInList(std::vector<std::string>& books, const std::string_view oldPath, const std::string_view newPath) {
  bool changed = false;
  bool hasNew = false;
  for (const auto& b : books) {
    if (b == newPath) {
      hasNew = true;
      break;
    }
  }
  size_t writeIdx = 0;
  for (size_t i = 0; i < books.size(); ++i) {
    if (books[i] == oldPath) {
      changed = true;
      if (hasNew) continue;  // deduplicate if newPath is already in this collection
      books[writeIdx].assign(newPath);
      hasNew = true;
      ++writeIdx;
    } else {
      if (writeIdx != i) books[writeIdx] = std::move(books[i]);
      ++writeIdx;
    }
  }
  if (writeIdx != books.size()) books.resize(writeIdx);
  return changed;
}

bool removePathFromList(std::vector<std::string>& books, const std::string_view path) {
  const auto it = std::remove(books.begin(), books.end(), path);
  if (it == books.end()) return false;
  books.erase(it, books.end());
  return true;
}

void sortCollections(std::vector<CollectionEntry>& list) {
  std::sort(list.begin(), list.end(),
            [](const CollectionEntry& a, const CollectionEntry& b) { return compareFold(a.name, b.name) < 0; });
}

}  // namespace

void CollectionsData::clear() {
  favourites.clear();
  collections.clear();
}

void CollectionsData::fromJson(JsonVariantConst doc) {
  clear();
  if (doc.isNull() || !doc.is<JsonObjectConst>()) return;

  const uint8_t version = doc["v"] | static_cast<uint8_t>(COLLECTIONS_FORMAT_VERSION);
  if (version != COLLECTIONS_FORMAT_VERSION) {
    LOG_ERR("LIBCOL", "unsupported collections format version %u", static_cast<unsigned>(version));
    return;
  }

  readPathArray(doc["favourites"].as<JsonArrayConst>(), favourites);

  JsonArrayConst arr = doc["collections"].as<JsonArrayConst>();
  if (arr.isNull()) return;
  collections.reserve(std::min(arr.size(), MAX_USER_COLLECTIONS));
  for (JsonVariantConst entryVal : arr) {
    if (!entryVal.is<JsonObjectConst>()) continue;
    JsonObjectConst obj = entryVal.as<JsonObjectConst>();
    const char* rawName = obj["name"].as<const char*>();
    if (!rawName) continue;
    std::string name = cleanText(rawName, MAX_COLLECTION_NAME);
    if (name.empty() || isReservedFavouritesName(name, {})) continue;

    // Merge into existing if duplicate name appeared in a hand-edited file.
    CollectionEntry* target = nullptr;
    for (auto& existing : collections) {
      if (equalFold(existing.name, name)) {
        target = &existing;
        break;
      }
    }
    if (!target) {
      if (collections.size() >= MAX_USER_COLLECTIONS) continue;
      collections.emplace_back();
      target = &collections.back();
      target->name = std::move(name);
    }
    JsonArrayConst bookArr = obj["books"].as<JsonArrayConst>();
    if (!bookArr.isNull()) {
      const size_t wanted = std::min(target->books.size() + bookArr.size(), MAX_BOOKS_PER_COLLECTION);
      target->books.reserve(wanted);
      for (JsonVariantConst b : bookArr) {
        if (target->books.size() >= MAX_BOOKS_PER_COLLECTION) break;
        const char* p = b.as<const char*>();
        if (p) addUniquePath(target->books, p);
      }
    }
  }
  sortCollections(collections);
}

void CollectionsData::toJson(JsonDocument& doc) const {
  doc.clear();
  doc["v"] = COLLECTIONS_FORMAT_VERSION;
  JsonArray favArr = doc["favourites"].to<JsonArray>();
  for (const auto& p : favourites) {
    favArr.add(p.c_str());
  }
  JsonArray colArr = doc["collections"].to<JsonArray>();
  for (const auto& entry : collections) {
    JsonObject obj = colArr.add<JsonObject>();
    obj["name"] = entry.name.c_str();
    JsonArray booksArr = obj["books"].to<JsonArray>();
    for (const auto& p : entry.books) {
      booksArr.add(p.c_str());
    }
  }
}

void CollectionsData::buildSummaries(std::vector<CollectionSummary>& out) const {
  out.clear();
  out.reserve(1 + collections.size());
  out.push_back(CollectionSummary{{}, static_cast<uint16_t>(favourites.size()), true});
  for (const auto& entry : collections) {
    out.push_back(CollectionSummary{entry.name, static_cast<uint16_t>(entry.books.size()), false});
  }
}

const std::vector<std::string>* CollectionsData::booksFor(const bool isFavourites,
                                                          const std::string_view collectionName) const {
  if (isFavourites) return &favourites;
  for (const auto& entry : collections) {
    if (equalFold(entry.name, collectionName)) return &entry.books;
  }
  return nullptr;
}

std::vector<std::string>* CollectionsData::booksFor(const bool isFavourites, const std::string_view collectionName) {
  if (isFavourites) return &favourites;
  for (auto& entry : collections) {
    if (equalFold(entry.name, collectionName)) return &entry.books;
  }
  return nullptr;
}

bool CollectionsData::containsBook(const bool isFavourites, const std::string_view collectionName,
                                   const std::string_view bookPath) const {
  const auto* list = booksFor(isFavourites, collectionName);
  if (!list) return false;
  for (const auto& p : *list) {
    if (p == bookPath) return true;
  }
  return false;
}

bool CollectionsData::addBook(const bool isFavourites, const std::string_view collectionName,
                              const std::string_view bookPath) {
  if (!isValidBookPath(bookPath)) return false;
  auto* list = booksFor(isFavourites, collectionName);
  if (!list) return false;
  for (const auto& p : *list) {
    if (p == bookPath) return true;
  }
  if (list->size() >= MAX_BOOKS_PER_COLLECTION) return false;
  list->emplace_back(bookPath);
  return true;
}

bool CollectionsData::removeBook(const bool isFavourites, const std::string_view collectionName,
                                 const std::string_view bookPath) {
  auto* list = booksFor(isFavourites, collectionName);
  if (!list) return false;
  return removePathFromList(*list, bookPath);
}

bool CollectionsData::toggleBook(const bool isFavourites, const std::string_view collectionName,
                                 const std::string_view bookPath, bool& addedOut) {
  addedOut = false;
  if (!isValidBookPath(bookPath)) return false;
  auto* list = booksFor(isFavourites, collectionName);
  if (!list) return false;
  if (removePathFromList(*list, bookPath)) {
    addedOut = false;
    return true;
  }
  if (list->size() >= MAX_BOOKS_PER_COLLECTION) return false;
  list->emplace_back(bookPath);
  addedOut = true;
  return true;
}

CollectionOpResult CollectionsData::createCollection(const std::string_view rawName,
                                                     const std::string_view reservedFavouritesLabel,
                                                     std::string* createdNameOut) {
  std::string cleaned = cleanText(rawName, MAX_COLLECTION_NAME);
  if (cleaned.empty()) return CollectionOpResult::EmptyName;
  if (isReservedFavouritesName(cleaned, reservedFavouritesLabel)) return CollectionOpResult::DuplicateName;
  for (const auto& entry : collections) {
    if (equalFold(entry.name, cleaned)) return CollectionOpResult::DuplicateName;
  }
  if (collections.size() >= MAX_USER_COLLECTIONS) return CollectionOpResult::LimitReached;

  if (createdNameOut) *createdNameOut = cleaned;
  collections.push_back(CollectionEntry{std::move(cleaned), {}});
  sortCollections(collections);
  return CollectionOpResult::Ok;
}

CollectionOpResult CollectionsData::renameCollection(const std::string_view oldName, const std::string_view rawNewName,
                                                     const std::string_view reservedFavouritesLabel,
                                                     std::string* renamedNameOut) {
  std::string cleaned = cleanText(rawNewName, MAX_COLLECTION_NAME);
  if (cleaned.empty()) return CollectionOpResult::EmptyName;
  if (isReservedFavouritesName(cleaned, reservedFavouritesLabel)) return CollectionOpResult::DuplicateName;

  CollectionEntry* target = nullptr;
  for (auto& entry : collections) {
    if (equalFold(entry.name, oldName)) {
      target = &entry;
    } else if (equalFold(entry.name, cleaned)) {
      return CollectionOpResult::DuplicateName;
    }
  }
  if (!target) return CollectionOpResult::NotFound;

  if (renamedNameOut) *renamedNameOut = cleaned;
  target->name = std::move(cleaned);
  sortCollections(collections);
  return CollectionOpResult::Ok;
}

bool CollectionsData::deleteCollection(const std::string_view name) {
  for (auto it = collections.begin(); it != collections.end(); ++it) {
    if (equalFold(it->name, name)) {
      collections.erase(it);
      return true;
    }
  }
  return false;
}

bool CollectionsData::updateBookPath(const std::string_view oldPath, const std::string_view newPath) {
  if (oldPath == newPath || !isValidBookPath(newPath)) return false;
  bool changed = updatePathInList(favourites, oldPath, newPath);
  for (auto& entry : collections) {
    if (updatePathInList(entry.books, oldPath, newPath)) changed = true;
  }
  return changed;
}

bool CollectionsData::removeBookEverywhere(const std::string_view bookPath) {
  bool changed = removePathFromList(favourites, bookPath);
  for (auto& entry : collections) {
    if (removePathFromList(entry.books, bookPath)) changed = true;
  }
  return changed;
}

size_t CollectionsData::pruneUnkept(const bool isFavourites, const std::string_view collectionName,
                                    const std::vector<uint8_t>& keepMask) {
  auto* list = booksFor(isFavourites, collectionName);
  if (!list || keepMask.size() != list->size()) return 0;
  size_t writeIdx = 0;
  for (size_t i = 0; i < list->size(); ++i) {
    if (keepMask[i] != 0) {
      if (writeIdx != i) (*list)[writeIdx] = std::move((*list)[i]);
      ++writeIdx;
    }
  }
  const size_t dropped = list->size() - writeIdx;
  if (dropped > 0) list->resize(writeIdx);
  return dropped;
}

bool collectBooksInCollection(LibraryIndexFile& index, const std::vector<std::string>& paths,
                              std::vector<uint16_t>& out, std::vector<uint8_t>* const matchedMask,
                              const LibraryFilter filter, const LibrarySort sort, const ViewProgressFn progress,
                              void* const progressCtx) {
  out.clear();
  if (matchedMask) matchedMask->assign(paths.size(), 0);
  if (!index.isOpen()) return false;
  const uint16_t total = index.bookCount();
  if (total == 0 || paths.empty()) return true;

  const size_t nPaths = std::min(paths.size(), MAX_BOOKS_PER_COLLECTION);
  struct PathKey {
    uint64_t hash;
    uint16_t pathLen;
    uint16_t pathIdx;
  };
  auto keys = makeUniqueNoThrow<PathKey[]>(nPaths);
  if (!keys) {
    LOG_ERR("LIBCOL", "OOM: %u path keys", static_cast<unsigned>(nPaths));
    return false;
  }
  for (size_t i = 0; i < nPaths; ++i) {
    keys[i] = PathKey{clixPathHash(paths[i].data(), paths[i].size()), static_cast<uint16_t>(paths[i].size()),
                      static_cast<uint16_t>(i)};
  }
  std::sort(keys.get(), keys.get() + nPaths, [](const PathKey& a, const PathKey& b) {
    return a.hash != b.hash ? a.hash < b.hash : a.pathLen < b.pathLen;
  });

  constexpr size_t AUTHOR_PREFIX = 16;
  struct SortRow {
    uint16_t ordinal;
    uint32_t numVal;
    char authorPrefix[AUTHOR_PREFIX];
  };
  auto rows = makeUniqueNoThrow<SortRow[]>(nPaths);
  if (!rows) {
    LOG_ERR("LIBCOL", "OOM: %u collection rows", static_cast<unsigned>(nPaths));
    return false;
  }

  constexpr size_t BATCH = 4;  // 128 B on stack (under C3 256 B limit)
  ClixRecord batch[BATCH];
  std::string pathBuf;
  pathBuf.reserve(CLIX_MAX_PATH);
  std::string authorBuf;
  if (sort == LibrarySort::Author) authorBuf.reserve(CLIX_MAX_AUTHOR);

  size_t collected = 0;
  for (uint16_t first = 0; first < total; first += BATCH) {
    if (progress && (first & 0x1F) == 0) progress(progressCtx);
    const size_t wanted = std::min<size_t>(BATCH, total - first);
    const size_t got = index.readRecords(first, wanted, batch);
    if (got < wanted) return false;
    for (size_t i = 0; i < got; ++i) {
      const ClixRecord& r = batch[i];
      const PathKey needle{r.pathHash, r.pathLen, 0};
      const PathKey* it =
          std::lower_bound(keys.get(), keys.get() + nPaths, needle, [](const PathKey& a, const PathKey& b) {
            return a.hash != b.hash ? a.hash < b.hash : a.pathLen < b.pathLen;
          });
      if (it == keys.get() + nPaths || it->hash != r.pathHash || it->pathLen != r.pathLen) continue;
      if (!index.readPath(r, pathBuf)) continue;

      // Scan any hash+len collision bucket to verify exact path equality.
      int foundIdx = -1;
      for (; it != keys.get() + nPaths && it->hash == r.pathHash && it->pathLen == r.pathLen; ++it) {
        if (paths[it->pathIdx] == pathBuf) {
          foundIdx = static_cast<int>(it->pathIdx);
          break;
        }
      }
      if (foundIdx < 0) continue;

      // Record liveness BEFORE applying filter so filtered-out live books are never pruned.
      if (matchedMask) (*matchedMask)[static_cast<size_t>(foundIdx)] = 1;
      if (!matchesFilter(r, filter)) continue;
      if (collected >= nPaths) continue;

      SortRow& row = rows[collected++];
      row.ordinal = static_cast<uint16_t>(first + i);
      row.numVal = sort == LibrarySort::RecentlyAdded ? r.modified : sort == LibrarySort::LastRead ? r.readOrder : 0;
      if (sort == LibrarySort::Author) {
        std::memset(row.authorPrefix, 0, AUTHOR_PREFIX);
        if (r.authorLen > 0 && index.readAuthor(r, authorBuf) && !authorBuf.empty()) {
          const std::string fold = sortFold(authorBuf);
          std::memcpy(row.authorPrefix, fold.data(), std::min(fold.size(), AUTHOR_PREFIX));
        } else {
          row.authorPrefix[0] = '\x7F';
        }
      }
    }
  }

  if (collected == 0) return true;

  if (sort == LibrarySort::RecentlyAdded || sort == LibrarySort::LastRead) {
    std::sort(rows.get(), rows.get() + collected, [](const SortRow& a, const SortRow& b) {
      return a.numVal != b.numVal ? a.numVal > b.numVal : a.ordinal < b.ordinal;
    });
  } else if (sort == LibrarySort::Author) {
    std::sort(rows.get(), rows.get() + collected, [](const SortRow& a, const SortRow& b) {
      const int c = std::memcmp(a.authorPrefix, b.authorPrefix, AUTHOR_PREFIX);
      return c != 0 ? c < 0 : a.ordinal < b.ordinal;
    });
  }

  // Probe nothrow allocation before reserving `out` (under -fno-exceptions).
  {
    auto probe = makeUniqueNoThrow<uint16_t[]>(collected);
    if (!probe) {
      LOG_ERR("LIBCOL", "OOM: %u collection ordinals", static_cast<unsigned>(collected));
      return false;
    }
  }
  out.reserve(collected);
  for (size_t i = 0; i < collected; ++i) out.push_back(rows[i].ordinal);
  return true;
}

}  // namespace library
