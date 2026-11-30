#include "PngDecoder.h"

#include <Logging.h>
#include <Memory.h>

#include <cstring>

namespace {

constexpr uint8_t PNG_SIGNATURE[8] = {137, 80, 78, 71, 13, 10, 26, 10};
// PNG caps a chunk length at 2^31 - 1; anything larger is corrupt.
constexpr uint32_t MAX_CHUNK_LENGTH = 0x7FFFFFFFu;

enum PngFilter : uint8_t { FILTER_NONE = 0, FILTER_SUB = 1, FILTER_UP = 2, FILTER_AVERAGE = 3, FILTER_PAETH = 4 };

uint8_t paethPredictor(const uint8_t a, const uint8_t b, const uint8_t c) {
  const int p = static_cast<int>(a) + b - c;
  const int pa = p > a ? p - a : a - p;
  const int pb = p > b ? p - b : b - p;
  const int pc = p > c ? p - c : c - p;
  if (pa <= pb && pa <= pc) return a;
  if (pb <= pc) return b;
  return c;
}

bool readBE32(HalFile& file, uint32_t& value) {
  uint8_t buf[4];
  if (file.read(buf, 4) != 4) return false;
  value = (static_cast<uint32_t>(buf[0]) << 24) | (static_cast<uint32_t>(buf[1]) << 16) |
          (static_cast<uint32_t>(buf[2]) << 8) | buf[3];
  return true;
}

// A chunk header: length (bounded) and type.
bool readChunkHeader(HalFile& file, uint32_t& length, uint8_t type[4]) {
  return readBE32(file, length) && length <= MAX_CHUNK_LENGTH && file.read(type, 4) == 4;
}

}  // namespace

bool PngDecoder::open(HalFile& pngFile) {
  file = &pngFile;
  uint8_t sig[8];
  if (pngFile.read(sig, 8) != 8 || memcmp(sig, PNG_SIGNATURE, 8) != 0) {
    LOG_ERR("PNG", "Invalid PNG signature");
    return false;
  }

  uint32_t ihdrLen;
  uint8_t ihdrType[4];
  uint8_t ihdrRest[5];
  if (!readChunkHeader(pngFile, ihdrLen, ihdrType) || ihdrLen != 13 || memcmp(ihdrType, "IHDR", 4) != 0 ||
      !readBE32(pngFile, width) || !readBE32(pngFile, height) || pngFile.read(ihdrRest, 5) != 5 ||
      !pngFile.seekCur(4)) {
    LOG_ERR("PNG", "Missing or short IHDR chunk");
    return false;
  }
  bitDepth = ihdrRest[0];
  colorType = ihdrRest[1];
  const uint8_t compression = ihdrRest[2];
  const uint8_t filter = ihdrRest[3];
  const uint8_t interlace = ihdrRest[4];
  LOG_DBG("PNG", "Image: %ux%u, depth=%u, color=%u, interlace=%u", width, height, bitDepth, colorType, interlace);

  if (compression != 0 || filter != 0 || interlace != 0) {
    LOG_ERR("PNG", "Unsupported compression/filter/interlace");
    return false;
  }

  // The row sizing and every scanline reader assume the PNG spec's depth for each colour type:
  // any other depth reads past the row or divides by zero.
  int channels;
  bool depthOk;
  switch (colorType) {
    case GRAY:
      channels = 1;
      depthOk = bitDepth == 1 || bitDepth == 2 || bitDepth == 4 || bitDepth == 8 || bitDepth == 16;
      break;
    case PALETTE:
      channels = 1;
      depthOk = bitDepth == 1 || bitDepth == 2 || bitDepth == 4 || bitDepth == 8;
      break;
    case RGB:
      channels = 3;
      depthOk = bitDepth == 8 || bitDepth == 16;
      break;
    case GRAY_ALPHA:
      channels = 2;
      depthOk = bitDepth == 8 || bitDepth == 16;
      break;
    case RGBA:
      channels = 4;
      depthOk = bitDepth == 8 || bitDepth == 16;
      break;
    default:
      depthOk = false;
      break;
  }
  if (!depthOk) {
    LOG_ERR("PNG", "Invalid bit depth %u for color type %u", bitDepth, colorType);
    return false;
  }
  if (width == 0 || height == 0 || width > 0x00FFFFFFu) {
    LOG_ERR("PNG", "Bad size %ux%u", width, height);
    return false;
  }

  const uint32_t bitsPerPixel = static_cast<uint32_t>(channels) * bitDepth;
  rawRowBytes = (width * bitsPerPixel + 7) / 8;  // width < 2^24, bitsPerPixel <= 64: no overflow
  bytesPerPixel = bitsPerPixel < 8 ? 1 : static_cast<uint8_t>(bitsPerPixel / 8);
  return true;
}

bool PngDecoder::begin(const uint32_t maxRowBytes) {
  if (rawRowBytes > maxRowBytes) {
    LOG_ERR("PNG", "Row too large: %u bytes (max %u)", rawRowBytes, maxRowBytes);
    return false;
  }

  // One zeroed row: the first row filters against a zero row, and nextRow defilters in place.
  rows = makeUniqueNoThrow<uint8_t[]>(rawRowBytes);
  if (!rows) {
    LOG_ERR("PNG", "OOM: scanline buffer (%u bytes)", rawRowBytes);
    return false;
  }

  memset(paletteAlpha, 255, sizeof(paletteAlpha));
  bool foundIdat = false;
  while (!foundIdat) {
    uint32_t chunkLen;
    uint8_t chunkType[4];
    if (!readChunkHeader(*file, chunkLen, chunkType)) break;

    uint32_t consumed = 0;
    if (memcmp(chunkType, "IDAT", 4) == 0) {
      chunkBytesRemaining = chunkLen;
      foundIdat = true;
      break;
    } else if (memcmp(chunkType, "IEND", 4) == 0) {
      break;
    } else if (memcmp(chunkType, "PLTE", 4) == 0) {
      const uint32_t entries = chunkLen / 3 > 256 ? 256 : chunkLen / 3;
      if (file->read(palette, entries * 3) != static_cast<int>(entries * 3)) break;
      paletteSize = static_cast<int>(entries);
      memset(paletteAlpha, 255, sizeof(paletteAlpha));  // a later PLTE resets alpha, as PNGdec did
      consumed = entries * 3;
    } else if (memcmp(chunkType, "tRNS", 4) == 0) {
      uint8_t key[6];
      if (colorType == PALETTE) {
        consumed = chunkLen > 256 ? 256 : chunkLen;
        if (file->read(paletteAlpha, consumed) != static_cast<int>(consumed)) break;
      } else if ((colorType == GRAY && chunkLen == 2) || (colorType == RGB && chunkLen == 6)) {
        if (file->read(key, chunkLen) != static_cast<int>(chunkLen)) break;
        consumed = chunkLen;
        // The 8-bit sample of each 16-bit key value: the low byte at 8 bits and below, the high
        // byte at 16 (the scanline readers keep only the high byte of a 16-bit sample).
        const int o = bitDepth == 16 ? 0 : 1;
        colorKey = colorType == GRAY
                       ? key[o]
                       : (static_cast<uint32_t>(key[o]) << 16) | (static_cast<uint32_t>(key[2 + o]) << 8) | key[4 + o];
        hasColorKey = true;
      }
    }
    if (!file->seekCur(static_cast<int64_t>(chunkLen) - consumed + 4)) break;  // rest + CRC
  }

  if (!foundIdat) {
    LOG_ERR("PNG", "No IDAT chunk found");
    return false;
  }

  // Streaming mode: a 32 KB window for back-references across rows.
  if (!reader.init(true)) {
    LOG_ERR("PNG", "Failed to init inflate stream");
    return false;
  }
  reader.setFill(fillFromIdat, this);
  reader.setZlibWrapped();  // IDAT is zlib-wrapped (2-byte header + trailing adler32)
  return true;
}

// Skips non-IDAT chunks to the next IDAT; false at IEND or the end of the file.
bool PngDecoder::nextIdatChunk() {
  while (true) {
    uint32_t chunkLen;
    uint8_t chunkType[4];
    if (!readChunkHeader(*file, chunkLen, chunkType)) return false;
    if (memcmp(chunkType, "IDAT", 4) == 0) {
      chunkBytesRemaining = chunkLen;
      return true;
    }
    if (memcmp(chunkType, "IEND", 4) == 0 || !file->seekCur(static_cast<int64_t>(chunkLen) + 4)) return false;
  }
}

size_t PngDecoder::fillFromIdat(void* self, const uint8_t** data) {
  auto& d = *static_cast<PngDecoder*>(self);
  if (d.idatFinished) return 0;

  // At the end of a chunk: skip its CRC and move to the next IDAT.
  while (d.chunkBytesRemaining == 0) {
    if (!d.file->seekCur(4) || !d.nextIdatChunk()) {
      d.idatFinished = true;
      return 0;
    }
  }

  const size_t toRead = d.chunkBytesRemaining < sizeof(d.readBuf) ? d.chunkBytesRemaining : sizeof(d.readBuf);
  const int bytesRead = d.file->read(d.readBuf, toRead);
  if (bytesRead <= 0) {
    d.idatFinished = true;
    return 0;
  }
  d.chunkBytesRemaining -= bytesRead;
  *data = d.readBuf;
  return static_cast<size_t>(bytesRead);
}

const uint8_t* PngDecoder::nextRow() {
  // One row buffer, defiltered in place: until byte i is written, row[i] still holds the
  // previous row's byte there (b). Paeth also needs the previous row's byte bpp back (c), which
  // is already overwritten, so a bpp-sized ring keeps the last bpp old bytes.
  uint8_t filterType;
  if (!reader.read(&filterType, 1)) return nullptr;
  if (filterType > FILTER_PAETH) {
    LOG_ERR("PNG", "Unknown filter type: %d", filterType);
    return nullptr;
  }
  uint8_t* const row = rows.get();
  const uint32_t n = rawRowBytes;
  const uint32_t bpp = bytesPerPixel;
  if (filterType == FILTER_NONE || filterType == FILTER_SUB) {
    if (!reader.read(row, n)) return nullptr;
    if (filterType == FILTER_SUB) {
      for (uint32_t i = bpp; i < n; i++) row[i] += row[i - bpp];
    }
    return row;
  }

  uint8_t raw[128];
  uint8_t ring[8] = {};  // Paeth's c: the previous row's bytes [i - bpp, i), zero left of the row
  uint32_t k = 0;
  for (uint32_t off = 0; off < n; off += sizeof(raw)) {
    const uint32_t len = n - off < sizeof(raw) ? n - off : sizeof(raw);
    if (!reader.read(raw, len)) return nullptr;
    uint8_t* const out = row + off;
    // One loop per filter: -Os does not hoist the filter test out of a shared loop.
    if (filterType == FILTER_UP) {
      for (uint32_t j = 0; j < len; j++) out[j] += raw[j];
    } else if (filterType == FILTER_AVERAGE) {
      for (uint32_t j = 0; j < len; j++) {
        const uint8_t a = off + j >= bpp ? row[off + j - bpp] : 0;
        out[j] = raw[j] + (a + out[j]) / 2;
      }
    } else {
      for (uint32_t j = 0; j < len; j++) {
        const uint8_t a = off + j >= bpp ? row[off + j - bpp] : 0;
        const uint8_t b = out[j];
        out[j] = raw[j] + paethPredictor(a, b, ring[k]);
        ring[k] = b;
        if (++k == bpp) k = 0;
      }
    }
  }
  return row;
}
