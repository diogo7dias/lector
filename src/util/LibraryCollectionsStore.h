#pragma once

#include <LibraryCollections.h>

#include <string>

namespace library_collections {

// Path beside LibraryIndex (/.crosspoint/lector-library.idx).
const char* filePath();

// Loads collections on demand. Returns true with empty `out` when the file
// does not exist yet; returns false on I/O, size-cap or JSON parse error.
bool load(library::CollectionsData& out);

// Atomic stage-and-swap save via PersistableStoreBase::writeDocToFile.
bool save(const library::CollectionsData& data);

// Maintenance hooks called when a book is filed/moved or deleted inside Lector.
// No-op with zero heap allocations when lector-collections.json does not exist.
void onBookMoved(const std::string& oldPath, const std::string& newPath);
void onBookDeleted(const std::string& path);

}  // namespace library_collections
