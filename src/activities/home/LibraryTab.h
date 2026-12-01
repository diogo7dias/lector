#pragma once

#include <cstdint>

enum class LibraryTab : uint8_t { Books = 0, Authors = 1, Series = 2, Shelves = 3, Count = 4 };

// Grid is a books-only view: it has no Books | Authors | Series | Shelves switcher, so in
// Grid every tab becomes Books (all books). List keeps the tab it was given.
constexpr LibraryTab libraryTabFor(const bool gridView, const LibraryTab tab) {
  return gridView ? LibraryTab::Books : tab;
}
