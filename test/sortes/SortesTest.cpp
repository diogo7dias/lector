#include <LibraryFormat.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <fstream>
#include <iterator>
#include <set>

#include "activities/reader/EpubReaderUtils.h"
#include "util/BookFilingNames.h"
#include "util/BookProgressFile.h"
#include "util/ProgressFile.h"
#include "util/Sortes.h"

std::string bookCacheDirForPath(const std::string& path) { return bookfiling::cacheDirFor(path); }

namespace {
uint32_t seed;
uint32_t randomWord() {
  seed = seed * 1664525u + 1013904223u;
  return seed;
}
std::string bytes(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), {}};
}
void put(const std::string& path, const std::string& value) {
  const auto dest = Storage.resolve(path);
  std::filesystem::create_directories(dest.parent_path());
  std::ofstream(dest, std::ios::binary) << value;
}
class SortesTest : public testing::Test {
 protected:
  void SetUp() override {
    char dir[] = "/tmp/lector-sortes-test-XXXXXX";
    ASSERT_NE(mkdtemp(dir), nullptr);
    Storage.root = dir;
    Storage.mutations = 0;
    seed = 42;
  }
  void TearDown() override { std::filesystem::remove_all(Storage.root); }
  void book(const std::string& path, int percent) {
    put(path, "book");
    if (percent >= 0) put(bookCacheDirForPath(path) + "/percent.bin", std::string(1, char(percent)));
  }
};
TEST_F(SortesTest, EmptyOrUnfinishedLibraryNeverProducesABook) {
  std::string selected = "stale";
  EXPECT_EQ(sortes::findBook(selected, randomWord), sortes::ScanResult::Empty);
  EXPECT_TRUE(selected.empty());
  book("/read/unfinished.epub", 99);  // folder membership cannot override progress
  book("/unknown.epub", -1);
  book("/broken.epub", 101);
  EXPECT_EQ(sortes::findBook(selected, randomWord), sortes::ScanResult::Empty);
  EXPECT_TRUE(selected.empty());
}
TEST_F(SortesTest, ScansEveryFolderAndNeverSelectsUnfinishedBooks) {
  const std::set<std::string> eligible = {"/a.epub", "/books/nested/b.epub", "/read/c.epub", "/z.epub",
                                          "/books/fonts/c2.epub"};
  for (const auto& path : eligible) book(path, 100);
  book("/read/unfinished.epub", 20);
  book("/.crosspoint/ignored.epub", 100);
  book("/System Volume Information/ignored.epub", 100);
  book("/books/XTCache/ignored.epub", 100);
  book("/fonts/ignored.epub", 100);
  book("/Sleep/ignored.epub", 100);
  book("/sleep pause/ignored.epub", 100);
  book("/books/fonts/c2.epub", 100);  // only root-level folders are skipped
  std::set<std::string> seen;
  for (int i = 0; i < 100; ++i) {
    seed = static_cast<uint32_t>(i);
    std::string selected;
    ASSERT_EQ(sortes::findBook(selected, randomWord), sortes::ScanResult::Found);
    EXPECT_TRUE(eligible.count(selected)) << selected;
    seen.insert(selected);
  }
  EXPECT_EQ(seen, eligible);
  EXPECT_EQ(Storage.mutations, 0);
}
TEST_F(SortesTest, SelectionIsNotLimitedToRecentBooksOrFirstN) {
  for (int i = 0; i < 300; ++i) book("/books/book" + std::to_string(i) + ".epub", 100);
  std::set<std::string> seen;
  for (int i = 0; i < 500; ++i) {
    seed = i;
    std::string selected;
    ASSERT_EQ(sortes::findBook(selected, randomWord), sortes::ScanResult::Found);
    seen.insert(selected);
  }
  EXPECT_GT(seen.size(), 200u);
}
TEST_F(SortesTest, ScanOverflowRefusesPartialSelection) {
  book("/a.epub", 100);
  std::string deep;
  for (int i = 0; i < 33; ++i) deep += "/d";
  book(deep + "/b.epub", 100);
  std::string selected;
  EXPECT_EQ(sortes::findBook(selected, randomWord), sortes::ScanResult::Failed);
  EXPECT_TRUE(selected.empty());
}
TEST_F(SortesTest, SavedProgressRemainsByteIdenticalAcrossSortesSaves) {
  const Epub epub("/.crosspoint/epub_test");
  for (const size_t size : {4u, 6u, 10u}) {
    const std::string saved("\x07\x00\x31\x00\x48\x00\xFF\x42\x80\x01", size);
    put(epub.getCachePath() + "/progress.bin", saved);
    put(epub.getCachePath() + "/percent.bin", std::string("\x64\x07\x00\x00\x00", 5));
    const auto beforeMarker = bytes(Storage.resolve(epub.getCachePath() + "/percent.bin"));
    for (int page = 0; page < 50; ++page) {
      ASSERT_TRUE(EpubReaderUtils::saveProgress(epub, 2, page, 80, page * 100, true));
    }
    // Explicit exit/footnote saves, including at end-of-book.
    ASSERT_TRUE(EpubReaderUtils::saveProgress(epub, 3, 0, 0, std::nullopt, true));
    ASSERT_TRUE(EpubReaderUtils::saveProgress(epub, 99, 0, 0, std::nullopt, true));
    EXPECT_EQ(bytes(Storage.resolve(epub.getCachePath() + "/progress.bin")), saved);
    EXPECT_EQ(bytes(Storage.resolve(epub.getCachePath() + "/percent.bin")), beforeMarker);
    EXPECT_EQ(Storage.mutations, 0);
    EXPECT_FALSE(std::filesystem::exists(Storage.resolve(epub.getCachePath() + "/progress.bin.tmp")));
  }
  ASSERT_TRUE(EpubReaderUtils::saveProgress(epub, 1, 2, 3));
  EXPECT_EQ(bytes(Storage.resolve(epub.getCachePath() + "/progress.bin")), std::string("\1\0\2\0\3\0", 6));
  EXPECT_GT(Storage.mutations, 0);  // the same writer still persists ordinary reading
}
TEST_F(SortesTest, ProgressReadRecoversTheTempACutSaveLeftBehind) {
  const std::string dir = "/.crosspoint/epub_cut";
  // Power cut between writeAtomic's remove and rename: only the finished temp is left.
  put(dir + "/progress.bin.tmp", std::string("\x05\x00\x09\x00", 4));
  HalFile f;
  ASSERT_TRUE(ProgressFile::openForRead("T", dir, f));
  uint8_t data[4] = {};
  EXPECT_EQ(f.read(data, 4), 4);
  EXPECT_EQ(data[0], 5);
  EXPECT_EQ(data[2], 9);
  EXPECT_FALSE(std::filesystem::exists(Storage.resolve(dir + "/progress.bin.tmp")));

  // With both present, progress.bin is the committed save and the temp is not touched.
  put(dir + "/progress.bin.tmp", std::string("\x01\x00\x01\x00", 4));
  HalFile g;
  ASSERT_TRUE(ProgressFile::openForRead("T", dir, g));
  EXPECT_EQ(g.read(data, 4), 4);
  EXPECT_EQ(data[0], 5);
  EXPECT_TRUE(std::filesystem::exists(Storage.resolve(dir + "/progress.bin.tmp")));
}

TEST_F(SortesTest, BookProgressPersistsPaceAndKeepsLegacyRecordsReadable) {
  const std::string dir = "/.crosspoint/epub_pace";
  // Legacy 1-byte and 5-byte records decode with paceDeciSec = 0.
  put(dir + "/percent.bin", std::string("\x2a", 1));
  book_progress::Marker loaded;
  ASSERT_TRUE(book_progress::readForCacheDir(dir, loaded));
  EXPECT_EQ(loaded.percent, 42u);
  EXPECT_EQ(loaded.readOrder, 0u);
  EXPECT_EQ(loaded.paceDeciSec, 0u);

  put(dir + "/percent.bin", std::string("\x2a\x09\x00\x00\x00", 5));
  ASSERT_TRUE(book_progress::readForCacheDir(dir, loaded));
  EXPECT_EQ(loaded.percent, 42u);
  EXPECT_EQ(loaded.readOrder, 9u);
  EXPECT_EQ(loaded.paceDeciSec, 0u);

  // Writing a pace persists it in the 7-byte marker and skips identical rewrites.
  book_progress::Marker saved{55, 12, 435};
  ASSERT_TRUE(book_progress::write(dir, saved));
  ASSERT_TRUE(book_progress::readForCacheDir(dir, loaded));
  EXPECT_EQ(loaded.percent, 55u);
  EXPECT_EQ(loaded.readOrder, 12u);
  EXPECT_EQ(loaded.paceDeciSec, 435u);

  const int mutationsBefore = Storage.mutations;
  ASSERT_TRUE(book_progress::write(dir, saved));
  EXPECT_EQ(Storage.mutations, mutationsBefore);

  // Non-reader writes (paceDeciSec = 0) preserve an existing learned pace.
  book_progress::Marker markRead{100, 13, 0};
  ASSERT_TRUE(book_progress::write(dir, markRead));
  ASSERT_TRUE(book_progress::readForCacheDir(dir, loaded));
  EXPECT_EQ(loaded.percent, 100u);
  EXPECT_EQ(loaded.readOrder, 13u);
  EXPECT_EQ(loaded.paceDeciSec, 435u);
}

TEST(SortesRandom, RejectsBiasedTailAndReturnsRealPageIndices) {
  static int calls;
  calls = 0;
  EXPECT_EQ(sortes::below(10, []() -> uint32_t { return calls++ == 0 ? 0 : 19; }), 9u);
  EXPECT_EQ(calls, 2);
  for (uint32_t count : {1u, 2u, 13u, 65535u}) {
    for (int i = 0; i < 1000; ++i) EXPECT_LT(sortes::below(count, randomWord), count);
  }
}
// The hardware activity cannot run on the host. Check that it actually passes the
// tested mode into the production writer and doesn't reach the exit/history sinks.
TEST(SortesWiring, EntryExitSleepAndMenuWritesAreGated) {
  // The class is split across EpubReaderActivity*.cpp; onExit stays in the first file.
  const std::filesystem::path dir = std::string(SORTES_REPO) + "/src/activities/reader";
  std::set<std::filesystem::path> parts;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    const auto name = entry.path().filename().string();
    if (name.rfind("EpubReaderActivity", 0) == 0 && entry.path().extension() == ".cpp") parts.insert(entry.path());
  }
  ASSERT_GT(parts.size(), 1u);
  std::string source = bytes(dir / "EpubReaderActivity.cpp");
  for (const auto& part : parts)
    if (part.filename() != "EpubReaderActivity.cpp") source += bytes(part);
  EXPECT_NE(source.find("pageCount, offset, sortesMode)"), std::string::npos);
  EXPECT_NE(source.find("if (!sortesMode && SETTINGS.removeReadBooksFromRecents)"), std::string::npos);
  const auto exit = source.substr(source.find("void EpubReaderActivity::onExit()"));
  const auto gate = exit.find("if (sortesMode)");
  ASSERT_NE(gate, std::string::npos);
  EXPECT_LT(gate, exit.find("book_progress::write"));
  EXPECT_LT(gate, exit.find("RECENT_BOOKS.setProgress"));
  EXPECT_LT(gate, exit.find("bookfiling::moveBookToFolder"));
  EXPECT_NE(exit.substr(gate, exit.find("APP_STATE.readerActivityLoadCount") - gate).find("return;"),
            std::string::npos);
  EXPECT_NE(exit.find("APP_STATE.lastSleepFromReader = false;"), std::string::npos);
  EXPECT_NE(source.find("if (blockSortesAction()) return true;"), std::string::npos);
  EXPECT_NE(source.find("MenuAction::DELETE_CACHE ||"), std::string::npos);
}

TEST_F(SortesTest, UnreadRouletteNeverOffersLectorsQuoteFiles) {
  // No index on the card: the walk. Both files are text, never opened, so "unread".
  put("/My Clippings.txt", "clip");
  put("/books/Dune_QUOTES.txt", "quote");
  sortes::UnreadPick pick;
  EXPECT_EQ(sortes::findUnreadBook(pick, randomWord), sortes::ScanResult::Empty);
  put("/books/notes.txt", "book");
  for (int i = 0; i < 20; ++i) {
    ASSERT_EQ(sortes::findUnreadBook(pick, randomWord), sortes::ScanResult::Found);
    EXPECT_EQ(pick.path, "/books/notes.txt");
  }
}
TEST_F(SortesTest, DrawsFinishedUnreadAndByTitleFromClxV2Index) {
  put("/finished.epub", "book");
  put("/unread.epub", "book");
  put("/reading.epub", "book");

  struct Row {
    const char* title;
    const char* author;
    const char* path;
    uint8_t percent;
  };
  const Row rows[] = {
      {"Dune", "Frank Herbert", "/finished.epub", 100},
      {"Foundation", "Isaac Asimov", "/reading.epub", 45},
      {"Hyperion", "Dan Simmons", "/unread.epub", library::CLIX_PERCENT_UNREAD},
  };

  std::string names;
  std::vector<library::ClixRecord> recs;
  for (const auto& r : rows) {
    library::ClixRecord rec{};
    rec.pathHash = library::clixPathHash(r.path, std::strlen(r.path));
    rec.nameOff = static_cast<uint32_t>(names.size());
    rec.titleLen = static_cast<uint8_t>(std::strlen(r.title));
    rec.authorLen = static_cast<uint8_t>(std::strlen(r.author));
    rec.pathLen = static_cast<uint8_t>(std::strlen(r.path));
    rec.percent = r.percent;
    names += r.title;
    names += r.author;
    names += r.path;
    recs.push_back(rec);
  }

  library::ClixHeader head{};
  std::memcpy(head.magic, library::CLIX_MAGIC, 4);
  head.formatVersion = library::CLIX_FORMAT_VERSION;
  head.bookCount = static_cast<uint16_t>(recs.size());
  library::layoutSections(head, static_cast<uint32_t>(names.size()));

  std::string blob(head.selfSize, '\0');
  std::memcpy(blob.data(), &head, sizeof(head));
  std::memcpy(blob.data() + head.recordStart, recs.data(), recs.size() * sizeof(library::ClixRecord));
  std::memcpy(blob.data() + head.nameStart, names.data(), names.size());
  put("/.crosspoint/lector-library.idx", blob);

  // Classic draws ONLY finished from CLX v2 (even with no percent.bin files on disk).
  std::string selected;
  ASSERT_EQ(sortes::findBook(selected, randomWord), sortes::ScanResult::Found);
  EXPECT_EQ(selected, "/finished.epub");

  // Unread Roulette draws ONLY unread (percent == 255) and returns title/author.
  sortes::UnreadPick pick;
  ASSERT_EQ(sortes::findUnreadBook(pick, randomWord), sortes::ScanResult::Found);
  EXPECT_EQ(pick.path, "/unread.epub");
  EXPECT_EQ(pick.title, "Hyperion");
  EXPECT_EQ(pick.author, "Dan Simmons");

  // Flashback title lookup finds book case-insensitively.
  std::string jumped;
  ASSERT_TRUE(sortes::findBookByTitle("foundation", jumped));
  EXPECT_EQ(jumped, "/reading.epub");
  EXPECT_FALSE(sortes::findBookByTitle("Nonexistent", jumped));
}
}  // namespace
