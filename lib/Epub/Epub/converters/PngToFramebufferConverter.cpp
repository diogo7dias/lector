#include "PngToFramebufferConverter.h"

#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <PngDecoder.h>

#include <algorithm>
#include <cstdlib>
#include <memory>

#include "DirectPixelWriter.h"
#include "DitherUtils.h"
#include "PixelCache.h"

namespace {

// Decode state shared by decodeToFramebuffer and drawRow.
struct PngContext {
  const PngDecoder* png{nullptr};
  GfxRenderer* renderer{nullptr};
  const RenderConfig* config{nullptr};
  int screenWidth{0};
  int screenHeight{0};

  // Scaling state
  float scale{1.f};
  int srcWidth{0};
  int srcHeight{0};
  int cropLeft{0};
  int cropTop{0};
  int visibleWidth{0};
  int visibleHeight{0};
  int dstWidth{0};
  int dstHeight{0};
  int lastDstY{-1};  // Track last rendered destination Y to avoid duplicates
  PixelCache cache;
  bool caching{false};

  uint8_t* grayLineBuffer{nullptr};
  uint8_t* alphaLineBuffer{nullptr};
  uint32_t lastYieldMs{0};  // throttle state for yieldDuringDecode()
};

// Heap gate before a decode: about the decoder's size (PngDecoder, its rows and InflateStream's
// tinfl state and 32 KB window: 43-51 KB) plus 16 KB headroom. Unchanged from the PNGdec era,
// whose decoder was one 59 KB block, so the same images clear it.
constexpr size_t PNG_DECODER_APPROX_SIZE = 44 * 1024;
constexpr size_t MIN_FREE_HEAP_FOR_PNG = PNG_DECODER_APPROX_SIZE + 16 * 1024;
// PNGdec's row limit (its two-row buffer of PNG_MAX_BUFFERED_PIXELS = 16416 bytes held
// 2 * (row + 1) + 32), kept so the same images decode. At this width the decoder's working set
// (one row of 8,191 + tinfl 8,364 + window 32,768 + PngDecoder ~1.7 KB) stays well under
// PNGdec's 59,456-byte PNG object, and no single block passes 32 KB.
constexpr uint32_t MAX_ROW_BYTES = 8191;

uint8_t readPackedSample(const uint8_t* pixels, int x, int bitsPerSample) {
  if (bitsPerSample == 8) return pixels[x];

  const int bitOffset = x * bitsPerSample;
  const int shift = 8 - bitsPerSample - (bitOffset & 7);
  const uint8_t mask = (1U << bitsPerSample) - 1;
  return (pixels[bitOffset >> 3] >> shift) & mask;
}

uint8_t expandSampleToByte(uint8_t sample, int bitsPerSample) {
  if (bitsPerSample == 8) return sample;
  const uint8_t maxSample = (1U << bitsPerSample) - 1;
  return static_cast<uint8_t>((sample * 255U) / maxSample);
}

uint8_t alphaThreshold4x4(const int x, const int y) { return static_cast<uint8_t>(bayer4x4[y & 3][x & 3] * 16); }

// Convert an entire source row to grayscale and optionally retain alpha. Low-bit-depth grey and
// palette rows are packed most-significant sample first; a 16-bit sample keeps its high byte.
// Processing the whole line at once improves cache locality and reduces per-pixel overhead.
void convertLineToGray(const PngDecoder& png, const uint8_t* row, uint8_t* grayLine, uint8_t* alphaLine) {
  const auto store = [grayLine, alphaLine](const int x, const uint8_t gray, const uint8_t alpha) {
    grayLine[x] = alphaLine ? gray : static_cast<uint8_t>((gray * alpha + 255u * (255u - alpha)) / 255u);
    if (alphaLine) alphaLine[x] = alpha;
  };
  const auto toGray = [](const uint8_t r, const uint8_t g, const uint8_t b) {
    return static_cast<uint8_t>((r * 77 + g * 150 + b * 29) >> 8);
  };
  const int width = static_cast<int>(png.width);
  const int s = png.bitDepth == 16 ? 2 : 1;  // byte stride of one sample
  const int bits = png.bitDepth == 16 ? 8 : png.bitDepth;

  switch (png.colorType) {
    case PngDecoder::GRAY:
      if (png.bitDepth == 8 && !png.hasColorKey && !alphaLine) {
        memcpy(grayLine, row, width);
      } else {
        for (int x = 0; x < width; x++) {
          const uint8_t sample = s == 2 ? row[x * 2] : readPackedSample(row, x, bits);
          store(x, expandSampleToByte(sample, bits),
                png.hasColorKey && sample == static_cast<uint8_t>(png.colorKey) ? 0 : 255);
        }
      }
      break;

    case PngDecoder::RGB:
      for (int x = 0; x < width; x++) {
        const uint8_t* p = &row[x * 3 * s];
        const uint32_t color = (static_cast<uint32_t>(p[0]) << 16) | (static_cast<uint32_t>(p[s]) << 8) | p[2 * s];
        store(x, toGray(p[0], p[s], p[2 * s]), png.hasColorKey && color == png.colorKey ? 0 : 255);
      }
      break;

    case PngDecoder::PALETTE:
      for (int x = 0; x < width; x++) {
        const uint8_t idx = readPackedSample(row, x, bits);
        const uint8_t* p = &png.palette[idx * 3];
        store(x, toGray(p[0], p[1], p[2]), png.paletteAlpha[idx]);
      }
      break;

    case PngDecoder::GRAY_ALPHA:
      for (int x = 0; x < width; x++) store(x, row[x * 2 * s], row[x * 2 * s + s]);
      break;

    case PngDecoder::RGBA:
      for (int x = 0; x < width; x++) {
        const uint8_t* p = &row[x * 4 * s];
        store(x, toGray(p[0], p[s], p[2 * s]), p[3 * s]);
      }
      break;

    default:  // open() admits no other colour type
      break;
  }
}

void drawRow(PngContext* ctx, const int srcY, const uint8_t* row) {
  ImageToFramebufferDecoder::yieldDuringDecode(ctx->lastYieldMs);

  if (srcY < ctx->cropTop || srcY >= ctx->cropTop + ctx->visibleHeight) return;
  const int visibleSrcY = srcY - ctx->cropTop;

  // Map source rows with the exact output-height ratio. During downscaling,
  // multiple source rows can select the same output row; during upscaling, one
  // source row must be repeated across every output row in its range. Emitting
  // only the first row of an upscale leaves zero-filled (black) gaps in the
  // streamed pixel cache.
  int firstDstY = (visibleSrcY * ctx->dstHeight) / ctx->visibleHeight;
  int endDstY = firstDstY + 1;
  if (ctx->dstHeight > ctx->visibleHeight) {
    endDstY = ((visibleSrcY + 1) * ctx->dstHeight) / ctx->visibleHeight;
  }

  if (firstDstY <= ctx->lastDstY) firstDstY = ctx->lastDstY + 1;
  if (firstDstY >= endDstY || firstDstY >= ctx->dstHeight) return;
  if (endDstY > ctx->dstHeight) endDstY = ctx->dstHeight;

  convertLineToGray(*ctx->png, row, ctx->grayLineBuffer, ctx->alphaLineBuffer);

  // Render scaled rows using Bresenham-style integer stepping (no floating-point division)
  int dstWidth = ctx->dstWidth;
  int outXBase = ctx->config->x;
  int screenWidth = ctx->screenWidth;
  bool useDithering = ctx->config->useDithering;

  // Pre-compute orientation and render-mode state once per callback.
  DirectPixelWriter pw;
  pw.init(*ctx->renderer);

  for (int dstY = firstDstY; dstY < endDstY; dstY++) {
    ctx->lastDstY = dstY;
    int outY = ctx->config->y + dstY;
    if (outY < 0 || outY >= ctx->screenHeight) continue;

    pw.beginRow(outY);

    // The cache streams to disk one row at a time. Flushing rows below this one
    // (rows arrive top to bottom) repositions the single-row band.
    // A flush failure stops caching for the rest of the decode so we never write
    // past the band buffer; finalize() then drops the partial file.
    bool caching = ctx->caching;
    DirectCacheWriter cw;
    if (caching) {
      if (!ctx->cache.advanceTo(dstY)) {
        caching = false;
        ctx->caching = false;
      } else {
        cw.init(ctx->cache.buffer, ctx->cache.bytesPerRow, ctx->cache.bandRows, ctx->cache.originX);
        cw.beginRow(outY, ctx->config->y + ctx->cache.bandStart);
      }
    }

    int srcX = ctx->cropLeft;
    int error = 0;

    for (int dstX = 0; dstX < dstWidth; dstX++) {
      int outX = outXBase + dstX;
      if (outX >= 0 && outX < screenWidth) {
        const uint8_t alpha = ctx->alphaLineBuffer ? ctx->alphaLineBuffer[srcX] : 255;
        if (alpha >= 8 && alpha > alphaThreshold4x4(outX, outY)) {
          uint8_t gray = ctx->grayLineBuffer[srcX];

          const uint8_t ditheredGray = quantize4Level(gray, outX, outY, useDithering);
          pw.writePixel(outX, ditheredGray, ctx->alphaLineBuffer != nullptr);
          if (caching) cw.writePixel(outX, ditheredGray);
        }
      }

      // Bresenham-style stepping: advance srcX based on ratio visibleWidth/dstWidth
      error += ctx->visibleWidth;
      while (error >= dstWidth) {
        error -= dstWidth;
        srcX++;
      }
    }
  }
}

// Opens the file and reads the PNG header into png.
bool openPng(const std::string& imagePath, HalFile& file, PngDecoder& png) {
  return Storage.openFileForRead("PNG", imagePath, file) && png.open(file);
}

}  // namespace

bool PngToFramebufferConverter::getDimensionsStatic(const std::string& imagePath, ImageDimensions& out) {
  // The header alone: no inflate state, so no heap gate.
  HalFile file;
  const auto png = makeUniqueNoThrow<PngDecoder>();
  if (!png) {
    LOG_ERR("PNG", "OOM: PNG decoder for dimensions");
    return false;
  }
  if (!openPng(imagePath, file, *png)) return false;
  return validateAndStoreDimensions(png->width, png->height, out, "PNG");
}

bool PngToFramebufferConverter::decodeToFramebuffer(const std::string& imagePath, GfxRenderer& renderer,
                                                    const RenderConfig& config) {
  LOG_DBG("PNG", "Decoding PNG: %s", imagePath.c_str());

  size_t freeHeap = ESP.getFreeHeap();
  if (freeHeap < MIN_FREE_HEAP_FOR_PNG) {
    LOG_ERR("PNG", "Not enough heap for PNG decoder (%u free, need %u)", freeHeap, MIN_FREE_HEAP_FOR_PNG);
    return false;
  }

  HalFile file;
  const auto png = makeUniqueNoThrow<PngDecoder>();
  if (!png) {
    LOG_ERR("PNG", "OOM: PNG decoder");
    return false;
  }
  if (!openPng(imagePath, file, *png)) return false;

  PngContext ctx;
  ctx.png = png.get();
  ctx.renderer = &renderer;
  ctx.config = &config;
  ctx.screenWidth = renderer.getScreenWidth();
  ctx.screenHeight = renderer.getScreenHeight();

  ImageDimensions sourceDimensions;
  if (!validateAndStoreDimensions(png->width, png->height, sourceDimensions, "PNG")) return false;

  ctx.srcWidth = sourceDimensions.width;
  ctx.srcHeight = sourceDimensions.height;
  ctx.cropLeft = static_cast<int>(ctx.srcWidth * std::clamp(config.sourceCropX, 0.0f, 0.99f) / 2.0f);
  ctx.cropTop = static_cast<int>(ctx.srcHeight * std::clamp(config.sourceCropY, 0.0f, 0.99f) / 2.0f);
  ctx.visibleWidth = ctx.srcWidth - 2 * ctx.cropLeft;
  ctx.visibleHeight = ctx.srcHeight - 2 * ctx.cropTop;
  if (ctx.visibleWidth <= 0 || ctx.visibleHeight <= 0) {
    LOG_ERR("PNG", "PNG crop leaves no visible pixels");
    return false;
  }

  if (config.useExactDimensions && config.maxWidth > 0 && config.maxHeight > 0) {
    // Use exact dimensions as specified (avoids rounding mismatches with pre-calculated sizes)
    ctx.dstWidth = config.maxWidth;
    ctx.dstHeight = config.maxHeight;
    ctx.scale = (float)ctx.dstWidth / ctx.visibleWidth;
  } else {
    // Calculate scale factor to fit within maxWidth/maxHeight
    float scaleX = (float)config.maxWidth / ctx.visibleWidth;
    float scaleY = (float)config.maxHeight / ctx.visibleHeight;
    ctx.scale = (scaleX < scaleY) ? scaleX : scaleY;
    if (ctx.scale > 1.0f) ctx.scale = 1.0f;  // Don't upscale

    ctx.dstWidth = (int)(ctx.visibleWidth * ctx.scale);
    ctx.dstHeight = (int)(ctx.visibleHeight * ctx.scale);
  }
  ctx.lastDstY = -1;  // Reset row tracking

  LOG_DBG("PNG", "PNG %dx%d (visible %dx%d) -> %dx%d (scale %.2f), type: %d, bpp: %d", ctx.srcWidth, ctx.srcHeight,
          ctx.visibleWidth, ctx.visibleHeight, ctx.dstWidth, ctx.dstHeight, ctx.scale, png->colorType, png->bitDepth);

  // The converter expands each source row to 8-bit grayscale before dithering,
  // so this scratch buffer is sized by source pixels even when the decoder reads a
  // packed 1/2/4-bit row. The cap is the PNGdec-era one (half its 16,416-byte buffer).
  constexpr size_t MAX_GRAY_LINE_BUFFER_BYTES = 16416 / 2;
  const size_t grayBufSize = static_cast<size_t>(ctx.srcWidth);
  if (grayBufSize > MAX_GRAY_LINE_BUFFER_BYTES) {
    LOG_ERR("PNG", "Expanded gray row too wide: need %u bytes for width=%d, max=%u", static_cast<unsigned>(grayBufSize),
            ctx.srcWidth, static_cast<unsigned>(MAX_GRAY_LINE_BUFFER_BYTES));
    return false;
  }

  // Reserve the alpha line whenever the caller requests preservation; opaque
  // pixels simply store alpha 255.
  const bool retainAlpha = config.preserveAlpha;
  const size_t lineBufferBytes = grayBufSize * (retainAlpha ? 2u : 1u);
  auto lineBuffers = makeUniqueNoThrow<uint8_t[]>(lineBufferBytes);
  if (!lineBuffers) {
    LOG_ERR("PNG", "Failed to allocate PNG line buffers (%u bytes)", static_cast<unsigned>(lineBufferBytes));
    return false;
  }
  ctx.grayLineBuffer = lineBuffers.get();
  ctx.alphaLineBuffer = retainAlpha ? ctx.grayLineBuffer + grayBufSize : nullptr;

  // Stream the pixel cache to disk. Source rows arrive top to
  // bottom and we emit at most one (downscaled) output row per callback, so the
  // band only needs a single row. Streaming keeps the working set tiny, so
  // unlike the old full-image buffer it neither competes with the decoder
  // nor forces larger images to skip caching - which previously meant a full
  // re-decode on every one of an image page's ~14 render passes.
  ctx.caching = !config.preserveAlpha && !config.cachePath.empty();
  if (ctx.caching) {
    if (!ctx.cache.begin(config.cachePath, ctx.dstWidth, ctx.dstHeight, config.x, config.y, 1)) {
      LOG_ERR("PNG", "Failed to start cache stream, continuing without caching");
      ctx.caching = false;
    }
  }

  unsigned long decodeStart = millis();
  ctx.lastYieldMs = decodeStart;
  bool ok = png->begin(MAX_ROW_BYTES);
  for (uint32_t y = 0; ok && y < png->height; y++) {
    const uint8_t* row = png->nextRow();
    if (row) drawRow(&ctx, static_cast<int>(y), row);
    ok = row != nullptr;
  }
  unsigned long decodeTime = millis() - decodeStart;

  ctx.grayLineBuffer = nullptr;
  ctx.alphaLineBuffer = nullptr;

  if (!ok) {
    LOG_ERR("PNG", "Decode failed");
    if (ctx.caching) ctx.cache.abort();
    return false;
  }

  LOG_DBG("PNG", "PNG decoding complete - render time: %lu ms", decodeTime);

  // Finalize the streamed cache (caching may have been cleared on a flush error).
  if (ctx.caching) {
    ctx.cache.finalize();
  }

  return true;
}

bool PngToFramebufferConverter::supportsFormat(const std::string& extension) {
  return FsHelpers::hasPngExtension(extension);
}
