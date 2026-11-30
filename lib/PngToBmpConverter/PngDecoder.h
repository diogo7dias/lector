#pragma once

#include <HalStorage.h>
#include <InflateStream.h>

#include <cstdint>
#include <memory>

// Streams the defiltered scanlines of a non-interlaced PNG (every colour type, 1 to 16
// bits) for both PNG paths: book covers (PngToBmpConverter) and images on a page
// (PngToFramebufferConverter). Allocate it with makeUniqueNoThrow (value-initialised).
// Heap while decoding: this object (~1.7 KB), one row, and InflateStream's tinfl state
// (8.4 KB) plus 32 KB window, all in separate blocks of at most 32 KB.
class PngDecoder {
 public:
  enum ColorType : uint8_t { GRAY = 0, RGB = 2, PALETTE = 3, GRAY_ALPHA = 4, RGBA = 6 };

  // Signature and IHDR only: the header fields below. false on a file that is not a PNG this
  // decoder can stream (interlaced, bad depth for its colour type, zero size).
  bool open(HalFile& file);

  // Reads up to the first IDAT (PLTE and tRNS on the way), allocates the row and starts the
  // inflate. false when a row is wider than maxRowBytes, on OOM, or with no IDAT.
  bool begin(uint32_t maxRowBytes);

  // The next defiltered row (rawRowBytes bytes, valid until the next call), or nullptr on a
  // corrupt or truncated stream.
  const uint8_t* nextRow();

  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t bitDepth = 0;
  uint8_t colorType = 0;
  uint32_t rawRowBytes = 0;  // bytes per row without the filter byte

  uint8_t palette[256 * 3];   // PLTE, zero past paletteSize
  uint8_t paletteAlpha[256];  // tRNS for a palette image, 255 where it gives none
  int paletteSize = 0;
  // Colour-key tRNS for grey and RGB: the key's 8-bit samples (the high byte of a 16-bit one),
  // grey in the low byte, RGB packed r << 16 | g << 8 | b.
  bool hasColorKey = false;
  uint32_t colorKey = 0;

 private:
  static size_t fillFromIdat(void* self, const uint8_t** data);
  bool nextIdatChunk();

  InflateStream reader;
  HalFile* file = nullptr;
  std::unique_ptr<uint8_t[]> rows;  // one row, defiltered in place
  uint8_t bytesPerPixel = 0;        // filter distance: whole bytes per pixel, at least 1
  uint32_t chunkBytesRemaining = 0;
  bool idatFinished = false;
  uint8_t readBuf[512];  // IDAT bytes fed to the inflate
};
