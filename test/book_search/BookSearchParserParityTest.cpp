#include <Epub.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "Epub/Page.h"
#include "Epub/css/CssParser.h"
#include "Epub/parsers/ChapterHtmlSlimParser.h"
#include "util/BookSearch.h"

namespace {

struct CapturedPage {
  uint32_t visibleTextOffset = 0;
  std::string firstWord;
};

void collectPage(void* ctx, std::unique_ptr<Page> page, uint16_t, uint16_t, const uint32_t visibleTextOffset) {
  auto& out = *static_cast<std::vector<CapturedPage>*>(ctx);
  if (!page) return;
  CapturedPage cp;
  cp.visibleTextOffset = visibleTextOffset;
  for (const auto& el : page->elements) {
    if (el->getTag() == TAG_PageLine) {
      const auto& block = static_cast<PageLine&>(*el).getBlock();
      if (block && block->wordCount() > 0) {
        cp.firstWord = block->wordText(0);
        break;
      }
    }
  }
  out.push_back(std::move(cp));
}

// Runs both ChapterHtmlSlimParser and book_search::HtmlStreamScanner over the same
// XHTML fixture (with head/style/script/rp, entities, and a forced page break) and
// verifies that the scanner's hit offset matches the parser's Page::visibleTextOffset.
TEST(BookSearchParserParityTest, HtmlStreamScannerOffsetMatchesChapterHtmlSlimParser) {
  const std::string xhtml =
      "<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.0 Transitional//EN\" "
      "\"http://www.w3.org/TR/xhtml1/DTD/xhtml1-transitional.dtd\">"
      "<html>"
      "<head><title>Ignored Title</title><style>.x{color:black}</style></head>"
      "<body>"
      "<!-- comment with SENTINEL must be ignored -->"
      "<script>var ignored = 'SENTINEL';</script>"
      "<p>First paragraph with <em>caf&#xE9;&mdash;it&#39;s</em> and "
      "<ruby>\xE6\xBC\xA2<rp>(ignored)</rp><rt>kan</rt></ruby> text.</p>"
      "<p>Second filler paragraph to push onto page two cleanly across the viewport.</p>"
      "<p>Third filler paragraph to guarantee a page break before target appears.</p>"
      "<p>SENTINEL starts its own paragraph cleanly.</p>"
      "</body></html>";

  const std::string path = "/book/OEBPS/text/parity.xhtml";
  Storage.reset();
  Storage.put(path, xhtml);
  CssParser css("/book/css");
  ReaderRenderSpec spec;
  spec.fontId = 3;
  spec.embeddedStyle = false;
  spec.extraParagraphSpacing = false;
  spec.paragraphIndentSpaces = 0;
  spec.viewportWidth = 400;
  spec.viewportHeight = 20;  // 1 line per page so SENTINEL starts its own page

  std::vector<CapturedPage> pages;
  Epub epub;
  GfxRenderer renderer;
  ChapterHtmlSlimParser parser(&epub, path, renderer, spec, &collectPage, &pages, "/book/OEBPS/text/", "/book/img_", {},
                               nullptr, nullptr, &css);
  ASSERT_TRUE(parser.beginParse());
  ChapterHtmlSlimParser::ParseStatus status;
  while ((status = parser.parseStep()) == ChapterHtmlSlimParser::ParseStatus::More) {
  }
  ASSERT_EQ(status, ChapterHtmlSlimParser::ParseStatus::Done);
  parser.finishParse();

  uint32_t parserSentinelOffset = UINT32_MAX;
  for (const auto& p : pages) {
    if (p.firstWord == "SENTINEL") {
      parserSentinelOffset = p.visibleTextOffset;
      break;
    }
  }
  ASSERT_NE(parserSentinelOffset, UINT32_MAX) << "Expected a laid-out page beginning with SENTINEL";

  book_search::HtmlStreamScanner scanner("sentinel", 16);
  scanner.beginChapter(0);
  scanner.feed(xhtml.data(), xhtml.size());
  scanner.finishChapter();

  ASSERT_EQ(scanner.hits().size(), 1u);
  EXPECT_EQ(scanner.hits()[0].offset, parserSentinelOffset);
}

}  // namespace
