// Pins every xpath the resolver produces over real chapters (the five chapters of
// test/epubs/test_reader_rendering_matrix.epub), so a refactor of the walk cannot move a
// KOReader sync or saved position without this test noticing. Regenerate the golden file
// only for an intended change: KOX_GOLDEN_WRITE=1 ./KOReaderXPathResolverTest.
#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ChapterXPathResolver.h"

namespace {
std::string readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string resolveAll() {
  std::vector<std::string> spine;
  for (int i = 1; i <= 5; i++) {
    spine.push_back(readFile(std::string(CHAPTER_DIR) + "/chapter" + std::to_string(i) + ".xhtml"));
  }
  Epub epub(spine);

  std::string out;
  for (int s = 0; s < epub.getSpineItemsCount(); s++) {
    // One past the last match, so the "not found" edge is pinned too.
    for (uint16_t p = 1;; p++) {
      const auto xpath = ChapterXPathResolver::findXPathForParagraph(epub, s, p);
      out += "p " + std::to_string(s) + " " + std::to_string(p) + " " + xpath + "\n";
      if (xpath.empty()) break;
    }
    for (uint32_t offset = 0;; offset += 7) {
      const auto xpath = ChapterXPathResolver::findXPathForVisibleTextOffset(epub, s, offset);
      out += "o " + std::to_string(s) + " " + std::to_string(offset) + " " + xpath + "\n";
      if (xpath.empty()) break;
    }
    for (int step = 0; step <= 20; step++) {
      out += "g " + std::to_string(s) + " " + std::to_string(step) + " " +
             ChapterXPathResolver::findXPathForProgress(epub, s, step / 20.0f) + "\n";
    }
  }
  return out;
}
}  // namespace

TEST(KOReaderXPathResolverGolden, RealChaptersResolveUnchanged) {
  const std::string golden = std::string(CHAPTER_DIR) + "/golden.txt";
  const std::string actual = resolveAll();
  if (std::getenv("KOX_GOLDEN_WRITE")) {
    std::ofstream(golden, std::ios::binary) << actual;
  }
  const std::string expected = readFile(golden);
  ASSERT_FALSE(expected.empty());
  EXPECT_EQ(actual, expected);
}
