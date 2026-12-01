#include <ArduinoJson.h>
#include <LibraryBuilder.h>
#include <LibraryCollections.h>
#include <LibraryFormat.h>
#include <LibraryIndexFile.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "stubs/Epub.h"
#include "stubs/HalStorage.h"

namespace {

namespace fs = std::filesystem;
using namespace library;

class LibraryCollectionsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rootDir = fs::temp_directory_path() / ("lector-libcol-" + std::to_string(::getpid()) + "-" +
                                           ::testing::UnitTest::GetInstance()->current_test_info()->name());
    fs::remove_all(rootDir);
    fs::create_directories(rootDir);
    fake::root = rootDir.string();
    fake::duplicates.clear();
    fake::failRenameCount = -1;
    fake::failWriteBytes = -1;
    fake_epub::metadata.clear();
    fake_epub::series.clear();
    fake_epub::parses = 0;
  }

  void TearDown() override { fs::remove_all(rootDir); }

  void addBook(const char* path, const char* title, const char* author) {
    fs::create_directories(fs::path(fake::real(path)).parent_path());
    std::ofstream(fake::real(path), std::ios::binary) << "book";
    fake_epub::metadata[path] = {title, author};
  }

  fs::path rootDir;
};

TEST_F(LibraryCollectionsTest, JsonRoundTripAndFavouritesInvariant) {
  CollectionsData data;
  std::string created;
  EXPECT_EQ(data.createCollection("  Sci-Fi  ", "Favourites", &created), CollectionOpResult::Ok);
  EXPECT_EQ(created, "Sci-Fi");
  EXPECT_EQ(data.createCollection("History", "Favourites"), CollectionOpResult::Ok);
  // Duplicate and reserved Favourites names are rejected case-insensitively.
  EXPECT_EQ(data.createCollection("sci-fi", "Favourites"), CollectionOpResult::DuplicateName);
  EXPECT_EQ(data.createCollection("favourites", "Favourites"), CollectionOpResult::DuplicateName);
  EXPECT_EQ(data.createCollection("Favorites", "Favourites"), CollectionOpResult::DuplicateName);
  EXPECT_EQ(data.createCollection("Favoritos", "Favoritos"), CollectionOpResult::DuplicateName);
  EXPECT_EQ(data.createCollection("   \t\n ", "Favourites"), CollectionOpResult::EmptyName);

  EXPECT_TRUE(data.addBook(true, {}, "/a.epub"));
  EXPECT_TRUE(data.addBook(true, {}, "/a.epub"));  // dedup
  EXPECT_TRUE(data.addBook(false, "Sci-Fi", "/b.epub"));
  EXPECT_TRUE(data.addBook(false, "Sci-Fi", "/c.epub"));
  EXPECT_FALSE(data.addBook(false, "Sci-Fi", "relative.epub"));  // must start with '/'

  JsonDocument doc;
  data.toJson(doc);
  std::string serialized;
  serializeJson(doc, serialized);

  JsonDocument parsed;
  ASSERT_FALSE(deserializeJson(parsed, serialized));
  CollectionsData loaded;
  loaded.fromJson(parsed.as<JsonVariantConst>());

  std::vector<CollectionSummary> summaries;
  loaded.buildSummaries(summaries);
  ASSERT_EQ(summaries.size(), 3u);
  EXPECT_TRUE(summaries[0].isFavourites);
  EXPECT_EQ(summaries[0].count, 1u);
  EXPECT_FALSE(summaries[1].isFavourites);
  EXPECT_EQ(summaries[1].name, "History");
  EXPECT_EQ(summaries[1].count, 0u);
  EXPECT_EQ(summaries[2].name, "Sci-Fi");
  EXPECT_EQ(summaries[2].count, 2u);
  EXPECT_TRUE(loaded.containsBook(true, {}, "/a.epub"));
  EXPECT_TRUE(loaded.containsBook(false, "sci-fi", "/b.epub"));
}

TEST_F(LibraryCollectionsTest, HandlesHostileAndMalformedJson) {
  const char* raw = R"({
    "v": 1,
    "favourites": ["/ok.epub", "bad/no-slash.epub", "/ctrl\u0007.epub", 42, "/ok.epub"],
    "collections": [
      "not-an-object",
      {"name": "   ", "books": ["/x.epub"]},
      {"name": "Favourites", "books": ["/sneaky.epub"]},
      {"name": "Shelf\nOne", "books": ["/b1.epub", "/b2.epub"]},
      {"name": "shelf one", "books": ["/b2.epub", "/b3.epub"]}
    ]
  })";
  JsonDocument doc;
  ASSERT_FALSE(deserializeJson(doc, raw));
  CollectionsData data;
  data.fromJson(doc.as<JsonVariantConst>());

  ASSERT_EQ(data.favourites.size(), 1u);
  EXPECT_EQ(data.favourites[0], "/ok.epub");
  ASSERT_EQ(data.collections.size(), 1u);
  EXPECT_EQ(data.collections[0].name, "Shelf One");
  ASSERT_EQ(data.collections[0].books.size(), 3u);
}

TEST_F(LibraryCollectionsTest, RenameDeleteToggleAndBookMoveHooks) {
  CollectionsData data;
  ASSERT_EQ(data.createCollection("To Read", "Favourites"), CollectionOpResult::Ok);
  ASSERT_EQ(data.createCollection("Classics", "Favourites"), CollectionOpResult::Ok);

  bool added = false;
  ASSERT_TRUE(data.toggleBook(false, "To Read", "/book1.epub", added));
  EXPECT_TRUE(added);
  ASSERT_TRUE(data.toggleBook(true, {}, "/book1.epub", added));
  EXPECT_TRUE(added);
  ASSERT_TRUE(data.addBook(false, "To Read", "/recents/book1.epub"));

  // Filing /book1.epub -> /recents/book1.epub updates Favourites and deduplicates To Read.
  EXPECT_TRUE(data.updateBookPath("/book1.epub", "/recents/book1.epub"));
  EXPECT_FALSE(data.updateBookPath("/missing.epub", "/recents/missing.epub"));
  EXPECT_TRUE(data.containsBook(true, {}, "/recents/book1.epub"));
  EXPECT_FALSE(data.containsBook(true, {}, "/book1.epub"));
  ASSERT_EQ(data.booksFor(false, "To Read")->size(), 1u);
  EXPECT_EQ((*data.booksFor(false, "To Read"))[0], "/recents/book1.epub");

  // Rename and reject collision.
  EXPECT_EQ(data.renameCollection("To Read", "Classics", "Favourites"), CollectionOpResult::DuplicateName);
  EXPECT_EQ(data.renameCollection("To Read", "Favourites", "Favourites"), CollectionOpResult::DuplicateName);
  std::string renamed;
  EXPECT_EQ(data.renameCollection("To Read", "Queue", "Favourites", &renamed), CollectionOpResult::Ok);
  EXPECT_EQ(renamed, "Queue");
  EXPECT_TRUE(data.containsBook(false, "Queue", "/recents/book1.epub"));

  // Toggle off and remove everywhere.
  ASSERT_TRUE(data.toggleBook(false, "Queue", "/recents/book1.epub", added));
  EXPECT_FALSE(added);
  EXPECT_TRUE(data.removeBookEverywhere("/recents/book1.epub"));
  EXPECT_TRUE(data.favourites.empty());

  EXPECT_TRUE(data.deleteCollection("Queue"));
  EXPECT_FALSE(data.deleteCollection("Queue"));
  EXPECT_EQ(data.collections.size(), 1u);
}

TEST_F(LibraryCollectionsTest, CollectBooksRespectsSortFilterAndDropsOnlyStaleEntries) {
  addBook("/a.epub", "Alpha", "Zelda");
  addBook("/b.epub", "Beta", "Aaron");
  addBook("/c.epub", "Gamma", "Maya");

  BuildStats stats;
  ASSERT_TRUE(buildLibraryIndex("/", libraryIndexPath(), stats));
  ASSERT_TRUE(updateRecordProgress(libraryIndexPath(), "/a.epub", 100, 10));  // Read
  ASSERT_TRUE(updateRecordProgress(libraryIndexPath(), "/b.epub", 50, 30));   // Reading
  // /c.epub stays Unread (percent = 255, readOrder = 0).

  CollectionsData data;
  ASSERT_EQ(data.createCollection("Shelf", "Favourites"), CollectionOpResult::Ok);
  ASSERT_TRUE(data.addBook(false, "Shelf", "/a.epub"));
  ASSERT_TRUE(data.addBook(false, "Shelf", "/deleted.epub"));
  ASSERT_TRUE(data.addBook(false, "Shelf", "/b.epub"));
  ASSERT_TRUE(data.addBook(false, "Shelf", "/c.epub"));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(libraryIndexPath()));

  // Filter = Unread hides /a.epub and /b.epub, yet matchedMask must keep all 3 live books
  // and flag ONLY /deleted.epub as unmatched!
  std::vector<uint16_t> ordinals;
  std::vector<uint8_t> matchedMask;
  const auto* paths = data.booksFor(false, "Shelf");
  ASSERT_NE(paths, nullptr);
  ASSERT_TRUE(
      collectBooksInCollection(index, *paths, ordinals, &matchedMask, LibraryFilter::Unread, LibrarySort::Title));
  ASSERT_EQ(ordinals.size(), 1u);
  ClixRecord r{};
  std::string title;
  ASSERT_TRUE(index.readRecord(ordinals[0], r));
  ASSERT_TRUE(index.readTitle(r, title));
  EXPECT_EQ(title, "Gamma");

  ASSERT_EQ(matchedMask.size(), 4u);
  EXPECT_EQ(matchedMask[0], 1u);  // /a.epub (live, filtered out)
  EXPECT_EQ(matchedMask[1], 0u);  // /deleted.epub (stale!)
  EXPECT_EQ(matchedMask[2], 1u);  // /b.epub (live, filtered out)
  EXPECT_EQ(matchedMask[3], 1u);  // /c.epub (live, shown)

  EXPECT_EQ(data.pruneUnkept(false, "Shelf", matchedMask), 1u);
  EXPECT_FALSE(data.containsBook(false, "Shelf", "/deleted.epub"));
  EXPECT_TRUE(data.containsBook(false, "Shelf", "/a.epub"));
  EXPECT_TRUE(data.containsBook(false, "Shelf", "/b.epub"));
  EXPECT_TRUE(data.containsBook(false, "Shelf", "/c.epub"));

  // Sort = Author puts Aaron ("Beta"), Maya ("Gamma"), Zelda ("Alpha").
  ASSERT_TRUE(collectBooksInCollection(index, *data.booksFor(false, "Shelf"), ordinals, nullptr, LibraryFilter::All,
                                       LibrarySort::Author));
  ASSERT_EQ(ordinals.size(), 3u);
  std::vector<std::string> gotTitles;
  for (uint16_t ord : ordinals) {
    ASSERT_TRUE(index.readRecord(ord, r));
    ASSERT_TRUE(index.readTitle(r, title));
    gotTitles.push_back(title);
  }
  EXPECT_EQ(gotTitles, (std::vector<std::string>{"Beta", "Gamma", "Alpha"}));

  // Sort = LastRead puts /b.epub (readOrder 30), /a.epub (10), /c.epub (0).
  ASSERT_TRUE(collectBooksInCollection(index, *data.booksFor(false, "Shelf"), ordinals, nullptr, LibraryFilter::All,
                                       LibrarySort::LastRead));
  ASSERT_EQ(ordinals.size(), 3u);
  gotTitles.clear();
  for (uint16_t ord : ordinals) {
    ASSERT_TRUE(index.readRecord(ord, r));
    ASSERT_TRUE(index.readTitle(r, title));
    gotTitles.push_back(title);
  }
  EXPECT_EQ(gotTitles, (std::vector<std::string>{"Beta", "Alpha", "Gamma"}));
}

TEST_F(LibraryCollectionsTest, EnforcesCollectionLimit) {
  CollectionsData data;
  for (size_t i = 0; i < MAX_USER_COLLECTIONS; ++i) {
    EXPECT_EQ(data.createCollection("Col " + std::to_string(i), "Favourites"), CollectionOpResult::Ok);
  }
  EXPECT_EQ(data.createCollection("Overflow", "Favourites"), CollectionOpResult::LimitReached);
}

}  // namespace
