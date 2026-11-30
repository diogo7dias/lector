#include "PngToBmpConverter.h"

#include <BmpWriter.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdio>
#include <cstring>

#include "BitmapHelpers.h"
#include "PngDecoder.h"

namespace {

void yieldDuringDecode(uint8_t& rowsSinceYield) {
  if (++rowsSinceYield < 8) return;
  rowsSinceYield = 0;
  vTaskDelay(1);
}

}  // namespace

// Same weights and white backdrop as PngToFramebufferConverter and Bitmap, so a
// cover and the same image inside a book come out the same grey. A transparent
// cover was drawn on black before.
static inline uint8_t rgbToGray(const uint8_t r, const uint8_t g, const uint8_t b) {
  return static_cast<uint8_t>((r * 77 + g * 150 + b * 29) >> 8);
}
static inline uint8_t overWhite(const uint8_t gray, const uint8_t alpha) {
  return static_cast<uint8_t>((gray * alpha + 255u * (255u - alpha)) / 255u);
}

// Batch-convert an entire scanline to grayscale.
// Branches once on colorType/bitDepth, then runs a tight loop for the whole row.
static void convertScanlineToGray(const PngDecoder& ctx, const uint8_t* src, uint8_t* grayRow) {
  const uint32_t w = ctx.width;

  switch (ctx.colorType) {
    case PngDecoder::GRAY:
      if (ctx.bitDepth == 8) {
        memcpy(grayRow, src, w);
      } else if (ctx.bitDepth == 16) {
        for (uint32_t x = 0; x < w; x++) grayRow[x] = src[x * 2];
      } else {
        const int ppb = 8 / ctx.bitDepth;
        const uint8_t mask = (1 << ctx.bitDepth) - 1;
        for (uint32_t x = 0; x < w; x++) {
          int shift = (ppb - 1 - (x % ppb)) * ctx.bitDepth;
          grayRow[x] = (src[x / ppb] >> shift & mask) * 255 / mask;
        }
      }
      break;

    case PngDecoder::RGB:
      if (ctx.bitDepth == 8) {
        // Fast path: most common EPUB cover format
        for (uint32_t x = 0; x < w; x++) {
          const uint8_t* p = src + x * 3;
          grayRow[x] = rgbToGray(p[0], p[1], p[2]);
        }
      } else {
        for (uint32_t x = 0; x < w; x++) {
          grayRow[x] = rgbToGray(src[x * 6], src[x * 6 + 2], src[x * 6 + 4]);
        }
      }
      break;

    case PngDecoder::PALETTE: {
      const int ppb = 8 / ctx.bitDepth;
      const uint8_t mask = (1 << ctx.bitDepth) - 1;
      const uint8_t* pal = ctx.palette;
      const int palSize = ctx.paletteSize;
      for (uint32_t x = 0; x < w; x++) {
        int shift = (ppb - 1 - (x % ppb)) * ctx.bitDepth;
        uint8_t idx = (src[x / ppb] >> shift) & mask;
        if (idx >= palSize) idx = 0;
        grayRow[x] = rgbToGray(pal[idx * 3], pal[idx * 3 + 1], pal[idx * 3 + 2]);
      }
      break;
    }

    case PngDecoder::GRAY_ALPHA:
      if (ctx.bitDepth == 8) {
        for (uint32_t x = 0; x < w; x++) grayRow[x] = overWhite(src[x * 2], src[x * 2 + 1]);
      } else {
        for (uint32_t x = 0; x < w; x++) grayRow[x] = overWhite(src[x * 4], src[x * 4 + 2]);
      }
      break;

    case PngDecoder::RGBA:
      if (ctx.bitDepth == 8) {
        for (uint32_t x = 0; x < w; x++) {
          const uint8_t* p = src + x * 4;
          grayRow[x] = overWhite(rgbToGray(p[0], p[1], p[2]), p[3]);
        }
      } else {
        for (uint32_t x = 0; x < w; x++) {
          grayRow[x] = overWhite(rgbToGray(src[x * 8], src[x * 8 + 2], src[x * 8 + 4]), src[x * 8 + 6]);
        }
      }
      break;

    default:
      memset(grayRow, 128, w);
      break;
  }
}

bool PngToBmpConverter::pngFileToBmpStreamInternal(HalFile& pngFile, Print& bmpOut, int targetWidth, int targetHeight,
                                                   bool crop) {
  LOG_DBG("PNG", "Converting PNG to 2-bit BMP (target: %dx%d)", targetWidth, targetHeight);

  // ~1.7 KB, so on the heap rather than the calling task's stack.
  const auto decoder = makeUniqueNoThrow<PngDecoder>();
  if (!decoder) {
    LOG_ERR("PNG", "OOM: decoder");
    return false;
  }
  PngDecoder& ctx = *decoder;
  if (!ctx.open(pngFile)) return false;

  // Safety limits
  constexpr uint32_t MAX_IMAGE_WIDTH = 2048;
  constexpr uint32_t MAX_IMAGE_HEIGHT = 3072;
  const uint32_t width = ctx.width;
  const uint32_t height = ctx.height;
  if (width > MAX_IMAGE_WIDTH || height > MAX_IMAGE_HEIGHT) {
    LOG_ERR("PNG", "Image too large (%ux%u)", width, height);
    return false;
  }
  if (!ctx.begin(16384)) return false;

  // Fold palette alpha into the palette (over white), so the scanline loop stays alpha-free.
  // ponytail: colour-key tRNS for grey/RGB covers is still ignored.
  for (int i = 0; i < ctx.paletteSize; i++) {
    for (int c = 0; c < 3; c++) ctx.palette[i * 3 + c] = overWhite(ctx.palette[i * 3 + c], ctx.paletteAlpha[i]);
  }

  // Calculate output dimensions (same logic as JpegToBmpConverter)
  int outWidth = width;
  int outHeight = height;
  uint32_t scaleX_fp = 65536;
  uint32_t scaleY_fp = 65536;
  bool needsScaling = false;

  if (targetWidth > 0 && targetHeight > 0 &&
      (static_cast<int>(width) != targetWidth || static_cast<int>(height) != targetHeight)) {
    scaleToFit(static_cast<int>(width), static_cast<int>(height), targetWidth, targetHeight, crop, outWidth, outHeight);

    scaleX_fp = (width << 16) / outWidth;
    scaleY_fp = (height << 16) / outHeight;
    needsScaling = true;

    LOG_DBG("PNG", "Scaling %ux%u -> %dx%d (target %dx%d)", width, height, outWidth, outHeight, targetWidth,
            targetHeight);
  }

  bmp_writer::writeHeader2bit(bmpOut, outWidth, outHeight);
  const int bytesPerRow = (outWidth * 2 + 31) / 32 * 4;

  // BMP output row, then the grayscale scanline: batch-converting each scanline avoids
  // per-pixel getPixelGray() switch overhead in the hot loops.
  const size_t rowScratchBytes = static_cast<size_t>(bytesPerRow) + width;
  auto rowScratch = makeUniqueNoThrow<uint8_t[]>(rowScratchBytes);
  if (!rowScratch) {
    LOG_ERR("PNG", "OOM: row scratch (%u bytes)", static_cast<unsigned>(rowScratchBytes));
    return false;
  }
  uint8_t* rowBuffer = rowScratch.get();
  uint8_t* grayRow = rowBuffer + bytesPerRow;

  auto atkinsonDitherer = makeUniqueNoThrow<AtkinsonDitherer>(outWidth);
  if (!atkinsonDitherer || !atkinsonDitherer->valid()) {
    LOG_ERR("PNG", "OOM: AtkinsonDitherer (%u bytes)", static_cast<unsigned>(sizeof(AtkinsonDitherer)));
    return false;
  }

  // Scaling accumulators
  std::unique_ptr<uint32_t[]> rowAccum;
  std::unique_ptr<uint16_t[]> rowCount;
  int currentOutY = 0;
  uint32_t nextOutY_srcStart = 0;

  if (needsScaling) {
    const unsigned accumBytes = static_cast<unsigned>(outWidth) * sizeof(uint32_t);
    const unsigned countBytes = static_cast<unsigned>(outWidth) * sizeof(uint16_t);
    rowAccum = makeUniqueNoThrow<uint32_t[]>(outWidth);
    if (!rowAccum) {
      LOG_ERR("PNG", "OOM: rowAccum (%u bytes)", accumBytes);
      return false;
    }
    rowCount = makeUniqueNoThrow<uint16_t[]>(outWidth);
    if (!rowCount) {
      LOG_ERR("PNG", "OOM: rowCount (%u bytes)", countBytes);
      return false;
    }
    nextOutY_srcStart = scaleY_fp;
  }

  bool success = true;
  uint8_t rowsSinceYield = 0;

  for (uint32_t y = 0; y < height; y++) {
    const uint8_t* row = ctx.nextRow();
    if (!row) {
      LOG_ERR("PNG", "Failed to decode scanline %u", y);
      success = false;
      break;
    }

    // Batch-convert entire scanline to grayscale (one branch, tight loop)
    convertScanlineToGray(ctx, row, grayRow);

    if (!needsScaling) {
      // Direct output (no scaling)
      packBmpRow(rowBuffer, bytesPerRow, outWidth, *atkinsonDitherer, [grayRow](const int x) { return grayRow[x]; });
      bmpOut.write(rowBuffer, bytesPerRow);
      yieldDuringDecode(rowsSinceYield);
    } else {
      // Area-averaging scaling (same as JpegToBmpConverter)
      accumulateAreaRow(grayRow, static_cast<int>(width), outWidth, scaleX_fp, rowAccum.get(), rowCount.get());

      // Check if we've crossed into the next output row(s)
      const uint32_t srcY_fp = static_cast<uint32_t>(y + 1) << 16;

      // Output all rows whose boundaries we've crossed (handles both up and downscaling)
      // For upscaling, one source row may produce multiple output rows
      while (srcY_fp >= nextOutY_srcStart && currentOutY < outHeight) {
        packBmpRow(rowBuffer, bytesPerRow, outWidth, *atkinsonDitherer, [&rowAccum, &rowCount](const int x) {
          return static_cast<uint8_t>((rowCount[x] > 0) ? (rowAccum[x] / rowCount[x]) : 0);
        });
        bmpOut.write(rowBuffer, bytesPerRow);
        currentOutY++;
        yieldDuringDecode(rowsSinceYield);

        nextOutY_srcStart = static_cast<uint32_t>(currentOutY + 1) * scaleY_fp;

        // For upscaling: don't reset accumulators if next output row uses same source data
        // Only reset when we'll move to a new source row
        if (srcY_fp >= nextOutY_srcStart) {
          // More output rows to emit from same source - keep accumulator data
          continue;
        }
        // Moving to next source row - reset accumulators
        memset(rowAccum.get(), 0, outWidth * sizeof(uint32_t));
        memset(rowCount.get(), 0, outWidth * sizeof(uint16_t));
      }
    }
  }

  if (success) {
    LOG_DBG("PNG", "Successfully converted PNG to BMP");
  }
  return success;
}

bool PngToBmpConverter::pngFileToBmpStream(HalFile& pngFile, Print& bmpOut, bool crop) {
  // Use runtime display dimensions (swapped for portrait cover sizing)
  const int targetWidth = display.getDisplayHeight();
  const int targetHeight = display.getDisplayWidth();
  return pngFileToBmpStreamInternal(pngFile, bmpOut, targetWidth, targetHeight, crop);
}

bool PngToBmpConverter::pngFileToBmpStreamSized(HalFile& pngFile, Print& bmpOut, const int targetWidth,
                                                const int targetHeight, const bool crop) {
  return pngFileToBmpStreamInternal(pngFile, bmpOut, targetWidth, targetHeight, crop);
}
