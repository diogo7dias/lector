#include <LibraryBuilder.h>
#include <LibraryFormat.h>
#include <LibraryGroups.h>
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

class LibrarySeriesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rootDir = fs::temp_directory_path() / ("lector-libseries-" + std::to_string(::getpid()) + "-" +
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

  void addBook(const char* path, const char* title, const char* author, const char* series = "",
               const uint16_t seriesIdxX10 = 0) {
    fs::create_directories(fs::path(fake::real(path)).parent_path());
    std::ofstream(fake::real(path), std::ios::binary) << "book";
    fake_epub::metadata[path] = {title, author};
    if (series && series[0]) fake_epub::series[path] = {series, seriesIdxX10};
  }

  fs::path rootDir;
};

TEST_F(LibrarySeriesTest, StoresSeriesInClxV2AndReusesOnRebuild) {
  addBook("/a.epub", "Dune Messiah", "Frank Herbert", "Dune", 20);
  addBook("/b.epub", "Dune", "Frank Herbert", "Dune", 10);
  addBook("/c.epub", "The Left Hand of Darkness", "Ursula K. Le Guin");

  BuildStats stats;
  ASSERT_TRUE(buildLibraryIndex("/", libraryIndexPath(), stats));
  EXPECT_EQ(stats.books, 3);
  EXPECT_EQ(stats.parsed, 3u);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(libraryIndexPath()));
  EXPECT_TRUE(index.hasSeriesMetadata());

  ClixRecord r{};
  std::string title, series;
  ASSERT_TRUE(index.readRecord(0, r));  // "Dune"
  ASSERT_TRUE(index.readTitle(r, title));
  ASSERT_TRUE(index.readSeries(r, series));
  EXPECT_EQ(title, "Dune");
  EXPECT_EQ(series, "Dune");
  EXPECT_EQ(r.seriesIndexX10, 10);

  // Second build with unchanged files reuses series without re-parsing EPUBs.
  fake_epub::parses = 0;
  ASSERT_TRUE(buildLibraryIndex("/", libraryIndexPath(), stats));
  EXPECT_EQ(stats.reused, 3u);
  EXPECT_EQ(fake_epub::parses, 0u);
}

TEST_F(LibrarySeriesTest, BuildsAuthorAndSeriesGroupsAndSortsSeriesByIndex) {
  addBook("/d3.epub", "Children of Dune", "Frank Herbert", "Dune", 30);
  addBook("/d1.epub", "Dune", "Frank Herbert", "Dune", 10);
  addBook("/d2.epub", "Dune Messiah", "Frank Herbert", "Dune", 20);
  addBook("/d15.epub", "Dune Novella", "Frank Herbert", "Dune", 15);
  addBook("/f1.epub", "Foundation", "Isaac Asimov", "Foundation", 10);

  BuildStats stats;
  ASSERT_TRUE(buildLibraryIndex("/", libraryIndexPath(), stats));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(libraryIndexPath()));

  GroupList authors;
  ASSERT_TRUE(buildGroups(index, GroupKind::Authors, authors));
  EXPECT_FALSE(authors.truncated());
  ASSERT_EQ(authors.size(), 2u);
  EXPECT_STREQ(authors.nameAt(0), "Frank Herbert");
  EXPECT_EQ(authors.countAt(0), 4u);
  EXPECT_STREQ(authors.nameAt(1), "Isaac Asimov");
  EXPECT_EQ(authors.countAt(1), 1u);

  GroupList seriesList;
  ASSERT_TRUE(buildGroups(index, GroupKind::Series, seriesList));
  EXPECT_FALSE(seriesList.truncated());
  ASSERT_EQ(seriesList.size(), 2u);
  EXPECT_STREQ(seriesList.nameAt(0), "Dune");
  EXPECT_EQ(seriesList.countAt(0), 4u);

  std::vector<uint16_t> duneBooks;
  ASSERT_TRUE(collectBooksInGroup(index, GroupKind::Series, "Dune", duneBooks));
  ASSERT_EQ(duneBooks.size(), 4u);

  std::vector<std::string> titles;
  for (const uint16_t ord : duneBooks) {
    ClixRecord rec{};
    std::string t;
    ASSERT_TRUE(index.readRecord(ord, rec));
    ASSERT_TRUE(index.readTitle(rec, t));
    titles.push_back(t);
  }
  EXPECT_EQ(titles, (std::vector<std::string>{"Dune", "Dune Novella", "Dune Messiah", "Children of Dune"}));
}

TEST_F(LibrarySeriesTest, BuildGroupsCapsSlotCountAndArenaWithoutAbort) {
  addBook("/b1.epub", "Book 1", "Author Alpha");
  addBook("/b2.epub", "Book 2", "Author Beta");
  addBook("/b3.epub", "Book 3", "Author Gamma");
  addBook("/b4.epub", "Book 4", "Author Delta");
  addBook("/b5.epub", "Book 5", "Author Alpha");  // duplicate of already-kept group

  BuildStats stats;
  ASSERT_TRUE(buildLibraryIndex("/", libraryIndexPath(), stats));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(libraryIndexPath()));

  // Cap at 2 slots: keeps first 2 encountered distinct authors, still counts the 2nd book of Author Alpha.
  GroupList cappedByCount;
  ASSERT_TRUE(buildGroups(index, GroupKind::Authors, cappedByCount, nullptr, nullptr, /*maxGroups=*/2,
                          /*arenaBytes=*/4096));
  EXPECT_TRUE(cappedByCount.truncated());
  ASSERT_EQ(cappedByCount.size(), 2u);
  EXPECT_STREQ(cappedByCount.nameAt(0), "Author Alpha");
  EXPECT_EQ(cappedByCount.countAt(0), 2u);
  EXPECT_STREQ(cappedByCount.nameAt(1), "Author Beta");
  EXPECT_EQ(cappedByCount.countAt(1), 1u);

  // Cap by arena size (26 bytes fits "Author Alpha\0" = 13 B + "Author Beta\0" = 12 B = 25 B, not Gamma).
  GroupList cappedByArena;
  ASSERT_TRUE(buildGroups(index, GroupKind::Authors, cappedByArena, nullptr, nullptr, /*maxGroups=*/16,
                          /*arenaBytes=*/26));
  EXPECT_TRUE(cappedByArena.truncated());
  ASSERT_EQ(cappedByArena.size(), 2u);
  EXPECT_STREQ(cappedByArena.nameAt(0), "Author Alpha");
  EXPECT_EQ(cappedByArena.countAt(0), 2u);
  EXPECT_STREQ(cappedByArena.nameAt(1), "Author Beta");
  EXPECT_EQ(cappedByArena.countAt(1), 1u);
}

TEST_F(LibrarySeriesTest, CollectBooksInGroupRespectsFilterAndAuthorSort) {
  addBook("/a1.epub", "Alpha", "Frank Herbert", "Dune", 10);
  addBook("/a2.epub", "Beta", "Frank Herbert", "Dune", 20);
  addBook("/a3.epub", "Gamma", "Frank Herbert", "Dune", 30);

  BuildStats stats;
  ASSERT_TRUE(buildLibraryIndex("/", libraryIndexPath(), stats));
  ASSERT_TRUE(updateRecordProgress(libraryIndexPath(), "/a1.epub", 100, 10));
  ASSERT_TRUE(updateRecordProgress(libraryIndexPath(), "/a3.epub", 50, 30));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(libraryIndexPath()));

  // Filter Read inside author group returns only /a1.epub.
  std::vector<uint16_t> readOnly;
  ASSERT_TRUE(collectBooksInGroup(index, GroupKind::Authors, "Frank Herbert", readOnly, LibraryFilter::Read));
  ASSERT_EQ(readOnly.size(), 1u);
  ClixRecord r{};
  std::string t;
  ASSERT_TRUE(index.readRecord(readOnly[0], r));
  ASSERT_TRUE(index.readTitle(r, t));
  EXPECT_EQ(t, "Alpha");

  // Sort LastRead inside author group orders Gamma (readOrder 30) -> Alpha (10) -> Beta (0).
  std::vector<uint16_t> byLastRead;
  ASSERT_TRUE(collectBooksInGroup(index, GroupKind::Authors, "Frank Herbert", byLastRead, LibraryFilter::All,
                                  LibrarySort::LastRead));
  ASSERT_EQ(byLastRead.size(), 3u);
  std::vector<std::string> titles;
  for (const uint16_t ord : byLastRead) {
    ASSERT_TRUE(index.readRecord(ord, r));
    ASSERT_TRUE(index.readTitle(r, t));
    titles.push_back(t);
  }
  EXPECT_EQ(titles, (std::vector<std::string>{"Gamma", "Alpha", "Beta"}));

  // Filter Unread inside Series group returns only Beta (#2).
  std::vector<uint16_t> unreadSeries;
  ASSERT_TRUE(collectBooksInGroup(index, GroupKind::Series, "Dune", unreadSeries, LibraryFilter::Unread));
  ASSERT_EQ(unreadSeries.size(), 1u);
  ASSERT_TRUE(index.readRecord(unreadSeries[0], r));
  ASSERT_TRUE(index.readTitle(r, t));
  EXPECT_EQ(t, "Beta");
}

TEST_F(LibrarySeriesTest, FindNextInSeriesPrefersSeriesIndexPlusOne) {
  addBook("/d1.epub", "Dune", "Frank Herbert", "Dune", 10);
  addBook("/d15.epub", "Dune Novella", "Frank Herbert", "Dune", 15);
  addBook("/d2.epub", "Dune Messiah", "Frank Herbert", "Dune", 20);
  addBook("/d3.epub", "Children of Dune", "Frank Herbert", "Dune", 30);

  BuildStats stats;
  ASSERT_TRUE(buildLibraryIndex("/", libraryIndexPath(), stats));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(libraryIndexPath()));

  std::string nextPath;
  // From #1 (10), exact #2 (20 = 10 + 10) wins over #1.5 (15).
  ASSERT_TRUE(findNextInSeries(index, "/d1.epub", nextPath));
  EXPECT_EQ(nextPath, "/d2.epub");

  // From #2 (20), finds #3 (30).
  ASSERT_TRUE(findNextInSeries(index, "/d2.epub", nextPath));
  EXPECT_EQ(nextPath, "/d3.epub");

  // From last book #3 (30), returns false.
  EXPECT_FALSE(findNextInSeries(index, "/d3.epub", nextPath));

  char badge[16];
  formatSeriesBadge(10, badge, sizeof(badge));
  EXPECT_STREQ(badge, "#1");
  formatSeriesBadge(15, badge, sizeof(badge));
  EXPECT_STREQ(badge, "#1.5");
  formatSeriesBadge(0, badge, sizeof(badge));
  EXPECT_STREQ(badge, "");
}

}  // namespace
