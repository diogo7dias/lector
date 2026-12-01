#pragma once

// User collections (shelves) and built-in Favourites for the Library.
//
// Pure data model, JSON codec (JsonVariantConst / JsonDocument without pulling
// serializeJson/deserializeJson into this TU), and CLX v2 index matching.
// Free of Arduino/PersistableStore so it is host-tested in test/library_index.

#include <ArduinoJson.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "LibraryIndexFile.h"

namespace library {

inline constexpr uint8_t COLLECTIONS_FORMAT_VERSION = 1;
inline constexpr size_t MAX_USER_COLLECTIONS = 32;
inline constexpr size_t MAX_COLLECTION_NAME = 48;
inline constexpr size_t MAX_BOOKS_PER_COLLECTION = 256;

#if defined(BOARD_HAS_PSRAM) || !defined(ARDUINO)
inline constexpr size_t MAX_COLLECTIONS_FILE_BYTES = 64 * 1024;
#else
inline constexpr size_t MAX_COLLECTIONS_FILE_BYTES = 32 * 1024;
#endif

// Internal activeGroup key for built-in Favourites. Leading control byte cannot
// appear in any user collection name (cleanText strips <= ' '), so it never
// collides with a user shelf and survives state.json round-trips cleanly.
inline constexpr const char* FAVOURITES_GROUP_KEY = "\tfavourites";

inline bool isFavouritesGroupKey(const std::string_view key) { return key == FAVOURITES_GROUP_KEY; }

struct CollectionSummary {
  std::string name;  // empty when isFavourites is true (UI uses tr(STR_COLLECTION_FAVOURITES))
  uint16_t count = 0;
  bool isFavourites = false;
};

struct CollectionEntry {
  std::string name;
  std::vector<std::string> books;
};

enum class CollectionOpResult : uint8_t {
  Ok = 0,
  EmptyName,
  DuplicateName,
  LimitReached,
  NotFound,
};

struct CollectionsData {
  std::vector<std::string> favourites;
  std::vector<CollectionEntry> collections;

  void clear();
  bool empty() const { return favourites.empty() && collections.empty(); }

  void fromJson(JsonVariantConst doc);
  void toJson(JsonDocument& doc) const;

  // Fills `out` with Favourites at index 0 followed by user collections.
  void buildSummaries(std::vector<CollectionSummary>& out) const;

  const std::vector<std::string>* booksFor(bool isFavourites, std::string_view collectionName) const;
  std::vector<std::string>* booksFor(bool isFavourites, std::string_view collectionName);

  bool containsBook(bool isFavourites, std::string_view collectionName, std::string_view bookPath) const;
  bool addBook(bool isFavourites, std::string_view collectionName, std::string_view bookPath);
  bool removeBook(bool isFavourites, std::string_view collectionName, std::string_view bookPath);
  // Toggles `bookPath` membership; returns false if collection not found or full on add.
  bool toggleBook(bool isFavourites, std::string_view collectionName, std::string_view bookPath, bool& addedOut);

  CollectionOpResult createCollection(std::string_view rawName, std::string_view reservedFavouritesLabel,
                                      std::string* createdNameOut = nullptr);
  CollectionOpResult renameCollection(std::string_view oldName, std::string_view rawNewName,
                                      std::string_view reservedFavouritesLabel, std::string* renamedNameOut = nullptr);
  bool deleteCollection(std::string_view name);

  // Updates `oldPath` to `newPath` across favourites and all user collections.
  // Returns true if any entry changed.
  bool updateBookPath(std::string_view oldPath, std::string_view newPath);

  // Removes `bookPath` from favourites and all user collections.
  // Returns true if any entry was removed.
  bool removeBookEverywhere(std::string_view bookPath);

  // Removes entries at indices where `keepMask[i] == 0`. Returns number dropped.
  size_t pruneUnkept(bool isFavourites, std::string_view collectionName, const std::vector<uint8_t>& keepMask);
};

// Matches `paths` against an open CLX v2 index in a single sequential pass,
// filtering by `filter` and sorting by `sort`. If `matchedMask` is non-null,
// it is sized to `paths.size()` and set to 1 for every path found in the index
// BEFORE applying `filter`, so filtered-out live books are never treated as stale.
bool collectBooksInCollection(LibraryIndexFile& index, const std::vector<std::string>& paths,
                              std::vector<uint16_t>& out, std::vector<uint8_t>* matchedMask = nullptr,
                              LibraryFilter filter = LibraryFilter::All, LibrarySort sort = LibrarySort::Title,
                              ViewProgressFn progress = nullptr, void* progressCtx = nullptr);

}  // namespace library
