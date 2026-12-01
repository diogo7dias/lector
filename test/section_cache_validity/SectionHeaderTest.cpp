#include <Serialization.h>
#include <gtest/gtest.h>

#include "ReaderRenderSpec.h"
#include "SectionFormat.h"

#define LOG_DBG(...) ((void)0)
#define LOG_ERR(...) ((void)0)

// Only the services/state used by the production methods; no cache logic here.
struct Section {
  HalFile file;
  std::string filePath = "section.bin";
  uint16_t pageCount = 1;
  uint32_t totalVisibleChars_ = 0;
  bool partial_ = false;
  uint16_t partialPageCount_ = 0;
  uint32_t partialBytesConsumed_ = 0;
  uint32_t partialTotalBytes_ = 0;
  bool cleared = false;
  void writeSectionFileHeader(const ReaderRenderSpec& spec);
  bool loadSectionFile(const ReaderRenderSpec& spec);
  bool clearCache() { return cleared = true; }
  // The keep-one-previous-layout swap touches several files; covered by the sim, not here.
  bool swapInPreviousLayout(const ReaderRenderSpec&, bool) { return clearCache() && false; }
};
#include "SectionHeader.inc"

TEST(SectionCacheValidity, OldHeadersRejectedBeforeSpecReadAndNewHeadersRoundTrip) {
  const ReaderRenderSpec spec;
  for (uint8_t oldVersion : {61, 221, 81, 201, 88, 194, 91, 191, 96, 186, 97, 185, 98, 184}) {
    // v61 finalized and suspended headers were 47 bytes, including the retired toggle; v81
    // (and its partial 201) is the layout just before TrueType .notdef fallbacks; v88 (and
    // its partial 194) is the last layout before the lean typography header; v91 (and its
    // partial 191) still carried orphan, widow and heading lines to the next page; v96 (and
    // its partial 186) lacked FootnoteEntry word spans and aside skipping; v97 (and its
    // partial 185) predated Knuth-Plass justified line breaking; v98 (and its partial 184)
    // was 45 bytes without totalVisibleChars.
    Storage.bytes.assign(47, 0xFF);
    Storage.bytes[0] = oldVersion;
    Section section;
    EXPECT_FALSE(section.loadSectionFile(spec)) << int(oldVersion);
    EXPECT_EQ(1u, section.file.bytesRead);  // Must not interpret even the first spec field.
    EXPECT_TRUE(section.cleared);
    EXPECT_FALSE(section.file.opened);
  }

  EXPECT_EQ(99, SECTION_FILE_VERSION);
  EXPECT_EQ(183, SECTION_FILE_PARTIAL_VERSION);
  for (uint8_t version : {SECTION_FILE_VERSION, SECTION_FILE_PARTIAL_VERSION}) {
    Section writer;
    writer.writeSectionFileHeader(spec);
    ASSERT_EQ(49u, writer.file.size());  // v99 adds uint32_t totalVisibleChars
    writer.file.seek(0);
    serialization::writePod(writer.file, version);
    writer.file.seek(TOTAL_VISIBLE_CHARS_FIELD);
    serialization::writePod(writer.file, uint32_t{12345});
    if (version == SECTION_FILE_PARTIAL_VERSION) {
      writer.file.seek(HEADER_SIZE - 2 * sizeof(uint32_t));
      serialization::writePod(writer.file, HEADER_SIZE);                // list-item LUT
      serialization::writePod(writer.file, HEADER_SIZE + uint32_t{4});  // visible-offset LUT
      writer.file.seek(HEADER_SIZE);
      serialization::writePod(writer.file, uint32_t{0});    // list item
      serialization::writePod(writer.file, uint32_t{0});    // visible offset
      serialization::writePod(writer.file, uint32_t{42});   // consumed bytes
      serialization::writePod(writer.file, uint32_t{100});  // total bytes
    }
    Storage.bytes = writer.file.bytes;
    Section reader;
    ASSERT_TRUE(reader.loadSectionFile(spec)) << int(version);
    EXPECT_EQ(1, reader.pageCount);
    EXPECT_EQ(12345u, reader.totalVisibleChars_);
    EXPECT_FALSE(reader.cleared);
    EXPECT_EQ(version == SECTION_FILE_PARTIAL_VERSION, reader.partial_);
    if (reader.partial_) {
      EXPECT_EQ(42u, reader.partialBytesConsumed_);
      EXPECT_EQ(100u, reader.partialTotalBytes_);
    }
  }
}

// A finalized header cut short (a card that lost the tail of the file) is corrupt, not a
// 0-page chapter: every cut must be rejected and the file cleared.
TEST(SectionCacheValidity, TruncatedHeaderIsClearedNotServed) {
  ReaderRenderSpec spec;
  spec.fontId = 42;
  Section writer;
  writer.writeSectionFileHeader(spec);
  writer.file.bytes[0] = SECTION_FILE_VERSION;
  for (size_t cut = 1; cut < HEADER_SIZE; cut++) {
    Storage.bytes.assign(writer.file.bytes.begin(), writer.file.bytes.begin() + cut);
    Section reader;
    reader.pageCount = 7;
    EXPECT_FALSE(reader.loadSectionFile(spec)) << cut << " bytes";
    EXPECT_TRUE(reader.cleared) << cut << " bytes";
    EXPECT_FALSE(reader.file.opened) << cut << " bytes";
  }
}
