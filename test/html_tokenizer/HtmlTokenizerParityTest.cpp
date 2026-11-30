// Runs one real chapter (test_kerning_ligature.epub, chapter8.xhtml) through the
// three users of the HTML tokenizer: in-book search, the footnote extractor and
// htmlToPlainText. chapter.golden was written by the per-user tokenizers that the
// shared one replaced, so the text, search offsets and snippets must not move.
// On a mismatch the new output lands in chapter.actual in the build directory.

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>

#include "Epub/FootnoteExtractor.h"
#include "util/BookSearch.h"
#include "util/HtmlToPlainText.h"

namespace {

std::string readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// Odd chunk sizes split tags, entities and UTF-8 sequences across feeds.
template <typename Feed>
void feedInChunks(const std::string& data, const size_t chunk, Feed feed) {
  for (size_t i = 0; i < data.size(); i += chunk) feed(data.data() + i, std::min(chunk, data.size() - i));
}

std::string runAll(const std::string& chapter) {
  std::ostringstream out;
  out << "== htmlToPlainText\n" << htmlToPlainText(chapter) << "\n";

  for (const char* query : {"the", "Cyrillic", "\xE2\x80\x94", "\xD0\x90", "darling, I", "coffee"}) {
    book_search::HtmlStreamScanner scanner(query);
    scanner.beginChapter(3);
    feedInChunks(chapter, 7, [&](const char* d, size_t n) { scanner.feed(d, n); });
    scanner.finishChapter();
    out << "== search \"" << query << "\" end offset " << scanner.visibleTextOffset() << "\n";
    for (const auto& hit : scanner.takeHits()) {
      out << hit.spineIndex << " " << hit.offset << " |" << hit.snippet << "|\n";
    }
  }

  // An id on <body> makes the extractor capture the whole chapter.
  std::string withId = chapter;
  withId.replace(withId.find("<body>"), 6, "<body id=\"all\">");
  footnote_extract::FootnoteTextExtractor extractor("all", 1 << 20);
  feedInChunks(withId, 5, [&](const char* d, size_t n) { extractor.feed(d, n); });
  out << "== footnote found " << extractor.found() << " truncated " << extractor.truncated() << "\n"
      << extractor.text() << "\n";
  return out.str();
}

TEST(HtmlTokenizerParity, RealChapterMatchesGolden) {
  const std::string chapter = readFile(FIXTURE_DIR "/chapter.xhtml");
  ASSERT_GT(chapter.size(), 10000u);
  const std::string actual = runAll(chapter);
  const std::string golden = readFile(FIXTURE_DIR "/chapter.golden");
  if (actual != golden) std::ofstream("chapter.actual", std::ios::binary) << actual;
  EXPECT_EQ(actual, golden) << "diff " FIXTURE_DIR "/chapter.golden chapter.actual";
}

}  // namespace
