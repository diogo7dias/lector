#include <HalStorage.h>
#include <Memory.h>
#include <PngDecoder.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

std::string be32(const uint32_t v) {
  return {static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v)};
}

// The decoder checks no CRCs, so they stay zero.
std::string chunk(const char* type, const std::string& data, const uint32_t length) {
  return be32(length) + type + data + be32(0);
}
std::string chunk(const char* type, const std::string& data) { return chunk(type, data, data.size()); }

// zlib stream of stored (uncompressed) deflate blocks.
std::string zlibStored(const std::string& raw) {
  std::string z = "\x78\x01";
  size_t off = 0;
  do {
    const size_t n = std::min<size_t>(raw.size() - off, 65535);
    z += static_cast<char>(off + n == raw.size() ? 1 : 0);
    z += {static_cast<char>(n), static_cast<char>(n >> 8), static_cast<char>(~n), static_cast<char>(~n >> 8)};
    z += raw.substr(off, n);
    off += n;
  } while (off < raw.size());
  uint32_t a = 1, b = 0;
  for (const unsigned char c : raw) a = (a + c) % 65521, b = (b + a) % 65521;
  return z + be32(b << 16 | a);
}

std::string ihdr(const uint32_t w, const uint32_t h, const uint8_t depth, const uint8_t type,
                 const uint8_t interlace = 0) {
  return chunk("IHDR",
               be32(w) + be32(h) +
                   std::string{static_cast<char>(depth), static_cast<char>(type), 0, 0, static_cast<char>(interlace)});
}

constexpr char SIGNATURE[] = "\x89PNG\r\n\x1a\n";

// A whole PNG: `filtered` holds each row's filter byte and data.
std::string png(const std::string& header, const std::string& filtered, const std::string& before = "") {
  return std::string(SIGNATURE, 8) + header + before + chunk("IDAT", zlibStored(filtered)) + chunk("IEND", "");
}

std::unique_ptr<PngDecoder> openPng(const std::string& bytes, HalFile& file, const bool expectOpen = true) {
  Storage.reset();
  Storage.put("/t.png", bytes);
  EXPECT_TRUE(Storage.openFileForRead("T", std::string("/t.png"), file));
  auto d = makeUniqueNoThrow<PngDecoder>();
  EXPECT_EQ(d->open(file), expectOpen);
  return d;
}

int paeth(const int a, const int b, const int c) {
  const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
  return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

void defilterCase(uint8_t type, uint8_t depth, int BPP);

}  // namespace

// Every filter type, on rows wider than the in-place defilter's 64-byte chunk, at 1, 3 and 8
// bytes per pixel.
TEST(PngDecoder, DefiltersEveryFilterType) {
  struct Case {
    uint8_t type, depth;
    int bpp;
  };
  for (const Case k : {Case{PngDecoder::GRAY, 8, 1}, Case{PngDecoder::RGB, 8, 3}, Case{PngDecoder::RGBA, 16, 8}}) {
    SCOPED_TRACE(k.bpp);
    defilterCase(k.type, k.depth, k.bpp);
  }
}

namespace {
void defilterCase(const uint8_t type, const uint8_t depth, const int BPP) {
  const int W = 40, ROW = W * BPP, H = 10;
  std::vector<std::string> raw(H);
  std::string filtered;
  for (int y = 0; y < H; y++) {
    for (int i = 0; i < ROW; i++) raw[y] += static_cast<char>((y * 37 + i * 91 + (i * y) % 7) & 255);
    const int f = y % 5;
    filtered += static_cast<char>(f);
    for (int i = 0; i < ROW; i++) {
      const int a = i >= BPP ? static_cast<uint8_t>(raw[y][i - BPP]) : 0;
      const int b = y > 0 ? static_cast<uint8_t>(raw[y - 1][i]) : 0;
      const int c = y > 0 && i >= BPP ? static_cast<uint8_t>(raw[y - 1][i - BPP]) : 0;
      const int pred = f == 0 ? 0 : f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : paeth(a, b, c);
      filtered += static_cast<char>(static_cast<uint8_t>(raw[y][i]) - pred);
    }
  }
  HalFile file;
  // An ancillary chunk before IDAT is skipped.
  auto d = openPng(png(ihdr(W, H, depth, type), filtered, chunk("tEXt", std::string("Comment\0hi", 10))), file);
  ASSERT_TRUE(d->begin(ROW));
  for (int y = 0; y < H; y++) {
    const uint8_t* row = d->nextRow();
    ASSERT_NE(row, nullptr) << y;
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(row), ROW), raw[y]) << "row " << y;
  }
}
}  // namespace

TEST(PngDecoder, SizesRowsForEveryColourTypeAndDepth) {
  struct Case {
    uint8_t type, depth;
    uint32_t width, rowBytes;
  };
  for (const Case c :
       {Case{PngDecoder::GRAY, 1, 10, 2}, Case{PngDecoder::GRAY, 2, 10, 3}, Case{PngDecoder::GRAY, 4, 3, 2},
        Case{PngDecoder::GRAY, 16, 3, 6}, Case{PngDecoder::PALETTE, 4, 5, 3}, Case{PngDecoder::RGB, 16, 2, 12},
        Case{PngDecoder::GRAY_ALPHA, 8, 3, 6}, Case{PngDecoder::RGBA, 16, 2, 16}}) {
    HalFile file;
    const auto d = openPng(png(ihdr(c.width, 1, c.depth, c.type), std::string(1 + c.rowBytes, '\0')), file);
    EXPECT_EQ(d->rawRowBytes, c.rowBytes) << int(c.type) << "/" << int(c.depth);
  }
}

TEST(PngDecoder, RejectsWhatItCannotStream) {
  const std::string row(4, '\0');
  for (const std::string& header :
       {ihdr(1, 1, 8, PngDecoder::RGB, /*interlace=*/1), ihdr(1, 1, 3, PngDecoder::GRAY),
        ihdr(1, 1, 4, PngDecoder::RGB), ihdr(1, 1, 16, PngDecoder::PALETTE), ihdr(1, 1, 8, 5),
        ihdr(0, 1, 8, PngDecoder::GRAY), chunk("IHDR", be32(1) + be32(1) + std::string{8, 0, 0, 0}) /* 12 bytes */}) {
    HalFile file;
    openPng(png(header, row), file, /*expectOpen=*/false);
  }
  HalFile file;
  openPng("\x89PNX\r\n\x1a\n" + ihdr(1, 1, 8, PngDecoder::GRAY), file, false);
}

TEST(PngDecoder, ReadsColourKeysAndPaletteAlpha) {
  HalFile file;
  auto d = openPng(png(ihdr(1, 1, 8, PngDecoder::GRAY), std::string(2, '\0'), chunk("tRNS", "\x12\x34")), file);
  ASSERT_TRUE(d->begin(1));
  EXPECT_TRUE(d->hasColorKey);
  EXPECT_EQ(d->colorKey, 0x34u);  // an 8-bit sample: the key's low byte

  d = openPng(png(ihdr(1, 1, 16, PngDecoder::GRAY), std::string(3, '\0'), chunk("tRNS", "\x12\x34")), file);
  ASSERT_TRUE(d->begin(2));
  EXPECT_EQ(d->colorKey, 0x12u);  // a 16-bit sample keeps its high byte

  d = openPng(png(ihdr(1, 1, 8, PngDecoder::RGB), std::string(4, '\0'), chunk("tRNS", "\x01\x02\x03\x04\x05\x06")),
              file);
  ASSERT_TRUE(d->begin(3));
  EXPECT_EQ(d->colorKey, 0x020406u);

  // Two of three entries get alpha; the third stays opaque. A tRNS before PLTE is dropped.
  const std::string plte = chunk("PLTE", "\x10\x20\x30\x40\x50\x60\x70\x80\x90");
  d = openPng(png(ihdr(1, 1, 8, PngDecoder::PALETTE), std::string(2, '\0'),
                  chunk("tRNS", "\x01") + plte + chunk("tRNS", std::string("\x00\x80", 2))),
              file);
  ASSERT_TRUE(d->begin(1));
  EXPECT_EQ(d->paletteSize, 3);
  EXPECT_EQ(d->palette[8], 0x90);
  EXPECT_EQ(d->paletteAlpha[0], 0x00);
  EXPECT_EQ(d->paletteAlpha[1], 0x80);
  EXPECT_EQ(d->paletteAlpha[2], 0xFF);
  EXPECT_FALSE(d->hasColorKey);
}

TEST(PngDecoder, HostileFilesEndTheDecode) {
  HalFile file;
  // A chunk length past 2^31 - 1 before IDAT.
  auto d = openPng(png(ihdr(1, 1, 8, PngDecoder::GRAY), std::string(2, '\0'), chunk("tEXt", "x", 0xFFFFFFF0u)), file);
  EXPECT_FALSE(d->begin(1));

  // A row wider than the caller allows.
  d = openPng(png(ihdr(100, 1, 8, PngDecoder::RGBA), std::string(401, '\0')), file);
  EXPECT_FALSE(d->begin(399));

  // IDAT cut short: the rows it holds decode, then nextRow fails instead of reading on.
  std::string filtered(3 * 5, '\0');
  std::string whole = png(ihdr(4, 3, 8, PngDecoder::GRAY), filtered);
  whole.resize(whole.find("IDAT") + 4 + 2 + 5 + 7);  // zlib header, block header, row 0, part of row 1
  d = openPng(whole, file);
  ASSERT_TRUE(d->begin(4));
  EXPECT_NE(d->nextRow(), nullptr);
  EXPECT_EQ(d->nextRow(), nullptr);

  // An unknown filter type.
  d = openPng(png(ihdr(1, 1, 8, PngDecoder::GRAY), std::string("\x07\x00", 2)), file);
  ASSERT_TRUE(d->begin(1));
  EXPECT_EQ(d->nextRow(), nullptr);
}
