#include "Epub.h"

#include <FsHelpers.h>
#include <GifCommon.h>
#include <GifToBmpConverter.h>
#include <HalStorage.h>
#include <JpegToBmpConverter.h>
#include <Logging.h>
#include <Memory.h>
#include <PngToBmpConverter.h>
#include <ThumbResampler.h>
#include <Utf8.h>
#include <ZipFile.h>

#include <unordered_map>

#include "Epub/OpfText.h"
#include "Epub/SpineFileNameIndex.h"
#include "Epub/WholeFileWrite.h"
#include "Epub/parsers/ContainerParser.h"
#include "Epub/parsers/ContentOpfParser.h"
#include "Epub/parsers/TocNavParser.h"
#include "Epub/parsers/TocNcxParser.h"

bool Epub::findContentOpfFile(std::string* contentOpfFile) const {
  const auto containerPath = "META-INF/container.xml";
  size_t containerSize;

  // Get file size without loading it all into heap
  if (!getItemSize(containerPath, &containerSize)) {
    LOG_ERR("EBP", "Could not find or size META-INF/container.xml");
    return false;
  }

  ContainerParser containerParser(containerSize);

  if (!containerParser.setup()) {
    return false;
  }

  // Stream read (reusing your existing stream logic)
  if (!readItemContentsToStream(containerPath, containerParser, 512)) {
    LOG_ERR("EBP", "Could not read META-INF/container.xml");
    return false;
  }

  // Extract the result
  if (containerParser.fullPath.empty()) {
    LOG_ERR("EBP", "Could not find valid rootfile in container.xml");
    return false;
  }

  *contentOpfFile = std::move(containerParser.fullPath);
  return true;
}

bool Epub::parseContentOpf(BookMetadataCache::BookMetadata& bookMetadata, const bool writeSpineEntries) {
  std::string contentOpfFilePath;
  if (!findContentOpfFile(&contentOpfFilePath)) {
    LOG_ERR("EBP", "Could not find content.opf in zip");
    return false;
  }

  contentBasePath = contentOpfFilePath.substr(0, contentOpfFilePath.find_last_of('/') + 1);

  LOG_DBG("EBP", "Parsing content.opf: %s", contentOpfFilePath.c_str());

  size_t contentOpfSize;
  if (!getItemSize(contentOpfFilePath, &contentOpfSize)) {
    LOG_ERR("EBP", "Could not get size of content.opf");
    return false;
  }

  ContentOpfParser opfParser(getCachePath(), getBasePath(), contentOpfSize,
                             writeSpineEntries ? bookMetadataCache.get() : nullptr);
  if (!opfParser.setup()) {
    LOG_ERR("EBP", "Could not setup content.opf parser");
    return false;
  }

  if (!readItemContentsToStream(contentOpfFilePath, opfParser, 1024)) {
    LOG_ERR("EBP", "Could not read content.opf");
    return false;
  }

  // Grab data from opfParser into epub. Normalize titles to NFC so NFD (combining
  // mark) text renders correctly — the device fonts have no mark positioning.
  bookMetadata.title = utf8ComposeNfc(opfParser.title);
  bookMetadata.author = opfParser.author;
  bookMetadata.language = opfParser.language;
  bookMetadata.coverItemHref = opfParser.coverItemHref;
  bookMetadata.description = utf8ComposeNfc(OpfText::sanitizeDescription(opfParser.description));

  // Guide-based cover fallback: if no cover found via metadata/properties,
  // try extracting the image reference from the guide's cover page XHTML
  if (bookMetadata.coverItemHref.empty() && !opfParser.guideCoverPageHref.empty()) {
    LOG_DBG("EBP", "No cover from metadata, trying guide cover page: %s", opfParser.guideCoverPageHref.c_str());
    size_t coverPageSize;
    uint8_t* coverPageData = readItemContentsToBytes(opfParser.guideCoverPageHref, &coverPageSize, true);
    if (coverPageData) {
      const std::string coverPageHtml(reinterpret_cast<char*>(coverPageData), coverPageSize);
      free(coverPageData);

      bookMetadata.coverItemHref = OpfText::findGuideCoverImage(coverPageHtml, opfParser.guideCoverPageHref);
      if (!bookMetadata.coverItemHref.empty()) {
        LOG_DBG("EBP", "Found cover image from guide: %s", bookMetadata.coverItemHref.c_str());
      }
    }
  }

  bookMetadata.textReferenceHref = opfParser.textReferenceHref;

  if (!opfParser.tocNcxPath.empty()) {
    tocNcxItem = opfParser.tocNcxPath;
  }

  if (!opfParser.tocNavPath.empty()) {
    tocNavItem = opfParser.tocNavPath;
  }

  if (!opfParser.cssFiles.empty()) {
    cssFiles = opfParser.cssFiles;
  }

  LOG_DBG("EBP", "Successfully parsed content.opf");
  return true;
}

bool Epub::parseTocNcxFile() const {
  // the ncx file should have been specified in the content.opf file
  if (tocNcxItem.empty()) {
    LOG_DBG("EBP", "No ncx file specified");
    return false;
  }

  LOG_DBG("EBP", "Parsing toc ncx file: %s", tocNcxItem.c_str());

  size_t ncxSize;
  if (!getItemSize(tocNcxItem, &ncxSize)) {
    LOG_ERR("EBP", "Could not get size of toc ncx file");
    return false;
  }

  TocNcxParser ncxParser(contentBasePath, ncxSize, bookMetadataCache.get());

  if (!ncxParser.setup()) {
    LOG_ERR("EBP", "Could not setup toc ncx parser");
    return false;
  }

  // Stream the decompressed NCX straight into the parser instead of round-tripping
  // through a temp file on the SD card (decompress -> write -> reopen -> reread -> delete).
  if (!readItemContentsToStream(tocNcxItem, ncxParser, 1024)) {
    LOG_ERR("EBP", "Could not read toc ncx file");
    return false;
  }

  LOG_DBG("EBP", "Parsed TOC items");
  return true;
}

bool Epub::parseTocNavFile() const {
  // the nav file should have been specified in the content.opf file (EPUB 3)
  if (tocNavItem.empty()) {
    LOG_DBG("EBP", "No nav file specified");
    return false;
  }

  LOG_DBG("EBP", "Parsing toc nav file: %s", tocNavItem.c_str());

  size_t navSize;
  if (!getItemSize(tocNavItem, &navSize)) {
    LOG_ERR("EBP", "Could not get size of toc nav file");
    return false;
  }

  // Note: We can't use `contentBasePath` here as the nav file may be in a different folder to the content.opf
  // and the HTMLX nav file will have hrefs relative to itself
  const std::string navContentBasePath = tocNavItem.substr(0, tocNavItem.find_last_of('/') + 1);
  // The printed edition's page numbers ride along in the same document; written to a
  // part file and renamed into place only when the parse finished and found some.
  const std::string pagesPath = pageListPath();
  const std::string pagesPart = FsHelpers::partialPathFor(pagesPath);
  HalFile pages;
  const bool pagesOpen = Storage.openFileForWrite("EBP", pagesPart, pages);
  TocNavParser navParser(navContentBasePath, navSize, bookMetadataCache.get(), pagesOpen ? &pages : nullptr);

  if (!navParser.setup()) {
    LOG_ERR("EBP", "Could not setup toc nav parser");
    return false;
  }

  // Stream the decompressed nav document straight into the parser instead of round-tripping
  // through a temp file on the SD card (decompress -> write -> reopen -> reread -> delete).
  const bool read = readItemContentsToStream(tocNavItem, navParser, 1024);
  if (pagesOpen) {
    pages.close();
    Storage.remove(pagesPath.c_str());  // FAT rename never overwrites
    if (read && navParser.pageListCount() > 0 && Storage.rename(pagesPart.c_str(), pagesPath.c_str())) {
      LOG_DBG("EBP", "Page list: %u printed pages", navParser.pageListCount());
    } else {
      Storage.remove(pagesPart.c_str());
    }
  }
  if (!read) {
    LOG_ERR("EBP", "Could not read toc nav file");
    return false;
  }

  LOG_DBG("EBP", "Parsed TOC nav items");
  return true;
}

void Epub::discoverCssFilesFromZip() {
  const std::string& opfDir = contentBasePath;
  ZipFile zf(filepath);

  if (!zf.enumerateFilePaths([&](std::string_view filePath) {
        if (!opfDir.empty() && filePath.find(opfDir) != 0) {
          return;
        }

        if (!FsHelpers::hasCssExtension(filePath)) {
          return;
        }

        if (std::find(cssFiles.begin(), cssFiles.end(), filePath) != cssFiles.end()) {
          return;
        }

        LOG_DBG("EBP", "Discovered CSS file via ZIP enumeration: %.*s", (int)filePath.size(), filePath.data());
        cssFiles.push_back(std::string{filePath});
      })) {
    LOG_ERR("EBP", "Failed to enumerate ZIP file paths for CSS discovery");
  }
}

bool Epub::parseCssFiles() const {
  // Maximum CSS file size we'll attempt to parse (uncompressed)
  // Larger files risk memory exhaustion on ESP32
  constexpr size_t MAX_CSS_FILE_SIZE = 128 * 1024;  // 128KB
  // Minimum heap required before attempting CSS parsing
  constexpr size_t MIN_HEAP_FOR_CSS_PARSING = 64 * 1024;  // 64KB

  if (cssFiles.empty()) {
    LOG_DBG("EBP", "No CSS files to parse, but CssParser created for inline styles");
  }

  LOG_DBG("EBP", "CSS files to parse: %zu", cssFiles.size());

  // Some converters emit one byte-identical stylesheet per chapter (100+ .css
  // entries), and each parse costs a zip locate plus an SD extract round-trip.
  // Map every CSS path to its central-directory (CRC32, compressed size) in a
  // single scan and parse only the first of each identical pair. Rules merge
  // into one global set, so dropping exact duplicates cannot lose styles. A
  // path that never matches a directory entry keeps key 0 and always parses.
  std::vector<uint64_t> dedupKeys(cssFiles.size(), 0);
  if (cssFiles.size() > 1) {
    std::unordered_map<std::string, size_t> pathToIndex;
    pathToIndex.reserve(cssFiles.size());
    for (size_t i = 0; i < cssFiles.size(); i++) {
      pathToIndex.emplace(FsHelpers::normalisePath(cssFiles[i]), i);
    }
    ZipFile(filepath).enumerateFileEntries([&](std::string_view entryPath, uint32_t crc32, uint32_t compressedSize) {
      if (!FsHelpers::hasCssExtension(entryPath)) {
        return;
      }
      const auto it = pathToIndex.find(std::string{entryPath});
      if (it != pathToIndex.end()) {
        dedupKeys[it->second] = (static_cast<uint64_t>(crc32) << 32) | compressedSize;
      }
    });
  }
  std::vector<uint64_t> seenKeys;
  seenKeys.reserve(cssFiles.size());
  size_t skippedDuplicates = 0;

  // No cache yet - parse CSS files
  for (size_t cssIndex = 0; cssIndex < cssFiles.size(); cssIndex++) {
    const auto& cssPath = cssFiles[cssIndex];
    const uint64_t dedupKey = dedupKeys[cssIndex];
    if (dedupKey != 0) {
      if (std::find(seenKeys.begin(), seenKeys.end(), dedupKey) != seenKeys.end()) {
        skippedDuplicates++;
        continue;
      }
      seenKeys.push_back(dedupKey);
    }
    LOG_DBG("EBP", "Parsing CSS file: %s", cssPath.c_str());

    // Check heap before parsing - CSS parsing allocates heavily
    const uint32_t freeHeap = ESP.getFreeHeap();
    if (freeHeap < MIN_HEAP_FOR_CSS_PARSING) {
      LOG_ERR("EBP", "Insufficient heap for CSS parsing (%u bytes free, need %zu), skipping: %s", freeHeap,
              MIN_HEAP_FOR_CSS_PARSING, cssPath.c_str());
      cssParser->markPartial();
      continue;
    }

    // Check CSS file size before decompressing - skip files that are too large
    size_t cssFileSize = 0;
    if (getItemSize(cssPath, &cssFileSize)) {
      if (cssFileSize > MAX_CSS_FILE_SIZE) {
        LOG_ERR("EBP", "CSS file too large (%zu bytes > %zu max), skipping: %s", cssFileSize, MAX_CSS_FILE_SIZE,
                cssPath.c_str());
        continue;
      }
    }

    // Extract CSS file to temp location
    const auto tmpCssPath = getCachePath() + "/.tmp.css";
    HalFile tempCssFile;
    if (!Storage.openFileForWrite("EBP", tmpCssPath, tempCssFile)) {
      LOG_ERR("EBP", "Could not create temp CSS file");
      continue;
    }
    if (!readItemContentsToStream(cssPath, tempCssFile, 1024)) {
      LOG_ERR("EBP", "Could not read CSS file: %s", cssPath.c_str());
      // Explicitly close() file before calling Storage.remove()
      tempCssFile.close();
      Storage.remove(tmpCssPath.c_str());
      continue;
    }
    // Explicitly close() file before reopening for reading
    tempCssFile.close();

    if (!Storage.openFileForRead("EBP", tmpCssPath, tempCssFile)) {
      LOG_ERR("EBP", "Could not open temp CSS file for reading");
      Storage.remove(tmpCssPath.c_str());
      continue;
    }
    cssParser->loadFromStream(tempCssFile);
    // Explicitly close() file before calling Storage.remove()
    tempCssFile.close();
    Storage.remove(tmpCssPath.c_str());
  }

  // Save to cache for next time. The only cache still on disk here is a partial
  // one (stale/corrupt ones were deleted), so a retry that is itself partial keeps
  // it rather than churning the file and every section built from it.
  bool saved = false;
  if (cssParser->isPartial() && cssParser->hasCache()) {
    LOG_DBG("EBP", "CSS retry still partial, keeping previous cache");
  } else {
    saved = cssParser->saveToCache();
    if (!saved) LOG_ERR("EBP", "Failed to save CSS rules to cache");
  }

  LOG_DBG("EBP", "Loaded %zu CSS style rules from %zu files (%zu identical duplicates skipped%s)",
          cssParser->ruleCount(), cssFiles.size(), skippedDuplicates, cssParser->isPartial() ? ", partial" : "");
  cssParser->clear();
  return saved;
}

// load in the meta data for the epub file
bool Epub::ensureCssCache() {
  // Rebuild CSS cache when missing, stale/corrupt, or built under low heap (partial).
  // A load that fails for lack of heap keeps the cache: re-parsing on the same low
  // heap would only replace good rules with fewer.
  if (cssParser->hasCache()) {
    // Header only: the rules are needed solely while building a section, and
    // Section::createSectionFile loads them itself.
    switch (cssParser->loadFromCache(/*headerOnly=*/true)) {
      case CssParser::CacheLoad::Ok:
        if (!cssParser->isPartial()) return true;
        LOG_DBG("EBP", "CSS rules cache is partial, retrying CSS parse");
        cssParser->clear();
        break;
      case CssParser::CacheLoad::NoMemory:
        LOG_ERR("EBP", "Low heap loading CSS rules cache, keeping it for a later retry");
        return true;
      case CssParser::CacheLoad::Invalid:
        LOG_DBG("EBP", "CSS rules cache stale or corrupt, attempting to parse CSS files");
        cssParser->deleteCache();
        break;
    }
  }

  BookMetadataCache::BookMetadata cachedMetadata = bookMetadataCache->coreMetadata;
  if (!parseContentOpf(cachedMetadata, /*writeSpineEntries=*/false)) {
    LOG_ERR("EBP", "Could not parse content.opf from cached bookMetadata for CSS files");
    // continue anyway - book will work without CSS and we'll still load any inline style CSS.
    // Marked partial so the stylesheet list is retried on a later load.
    cssParser->markPartial();
  } else {
    discoverCssFilesFromZip();
  }
  bookMetadataCache.reset();
  const bool cssCacheWritten = parseCssFiles();
  bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (!bookMetadataCache) {
    LOG_ERR("EBP", "OOM: BookMetadataCache");
    return false;
  }
  if (!bookMetadataCache->load()) {
    LOG_ERR("EBP", "Failed to reload cache after CSS rebuild");
    return false;
  }
  // Invalidate section caches so they are rebuilt with the new CSS
  if (cssCacheWritten) Storage.removeDir((cachePath + "/sections").c_str());
  return true;
}

void Epub::dropCacheIfSourceChanged() const {
  // The cache is keyed on the path alone. A book replaced outside the firmware (USB
  // Drive, a card reader) keeps that path, and the cache would serve the old book's
  // spine and layout over the new file. Writes made on the device already call
  // clearBookCache(); this catches the rest by the file size, stamped in the cache.
  HalFile source;
  if (!Storage.openFileForRead("EBP", filepath, source)) return;
  const uint32_t size = static_cast<uint32_t>(source.size());
  source.close();

  const std::string stampPath = cachePath + "/source.bin";
  HalFile stamp;
  if (Storage.openFileForRead("EBP", stampPath, stamp)) {
    uint32_t stamped = 0;
    const bool read = stamp.read(&stamped, sizeof(stamped)) == static_cast<int>(sizeof(stamped));
    stamp.close();
    if (read && stamped == size) return;
    LOG_INF("EBP", "Book file changed (%u -> %u bytes), clearing its cache", static_cast<unsigned>(stamped),
            static_cast<unsigned>(size));
    clearCache();
  }
  // No stamp: a new book, or a cache from before stamps, which is trusted as it was.
  setupCacheDir();
  if (Storage.openFileForWrite("EBP", stampPath, stamp)) stamp.write(&size, sizeof(size));
}

bool Epub::loadMetadata(std::string& title, std::string& author) {
  std::string unusedSeries;
  uint16_t unusedIndex = 0;
  return loadMetadata(title, author, unusedSeries, unusedIndex);
}

bool Epub::loadMetadata(std::string& title, std::string& author, std::string& series, uint16_t& seriesIndexX10) {
  title.clear();
  author.clear();
  series.clear();
  seriesIndexX10 = 0;

  std::string opfPath;
  size_t opfSize = 0;
  if (findContentOpfFile(&opfPath) && getItemSize(opfPath, &opfSize)) {
    const std::string noBase;
    ContentOpfParser parser(cachePath, noBase, opfSize, nullptr);
    parser.metadataOnly = true;
    if (parser.setup() && readItemContentsToStream(opfPath, parser, 1024, /*allowEarlyStop=*/true)) {
      title = utf8ComposeNfc(parser.title);
      author = parser.author;
      series = utf8ComposeNfc(parser.series);
      seriesIndexX10 = parser.seriesIndexX10;
      return true;
    }
  }

  auto cache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (!cache) {
    LOG_ERR("EBP", "OOM: BookMetadataCache");
    return false;
  }
  if (cache->load()) {
    title = cache->coreMetadata.title;
    author = cache->coreMetadata.author;
    return true;
  }
  return false;
}

bool Epub::load(const bool buildIfMissing, const bool skipLoadingCss) {
  LOG_DBG("EBP", "Loading ePub: %s", filepath.c_str());
  dropCacheIfSourceChanged();

  bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (!bookMetadataCache) {
    LOG_ERR("EBP", "OOM: BookMetadataCache");
    return false;
  }
  // Always create CssParser - needed for inline style parsing even without CSS files
  cssParser = makeUniqueNoThrow<CssParser>(cachePath);
  if (!cssParser) {
    LOG_ERR("EBP", "OOM: CssParser");
    return false;
  }

  // Try to load existing cache first
  if (bookMetadataCache->load()) {
    if (!skipLoadingCss && !ensureCssCache()) return false;
    // Release the resolved CSS rule map: it is only needed transiently while building
    // section caches, and createSectionFile reloads it from cache on demand. Holding it
    // resident pins tens of KB for the whole reading session (more on warm resume into
    // an already-cached chapter, where createSectionFile never runs to clear it).
    cssParser->clear();
    LOG_DBG("EBP", "Loaded ePub: %s", filepath.c_str());
    return true;
  }

  // If we didn't load from cache above and we aren't allowed to build, fail now
  if (!buildIfMissing) {
    return false;
  }

  // Cache doesn't exist or is invalid, build it
  LOG_DBG("EBP", "Cache not found, building spine/TOC cache");
  setupCacheDir();

  const uint32_t indexingStart = millis();

  // Begin building cache - stream entries to disk immediately
  if (!bookMetadataCache->beginWrite()) {
    LOG_ERR("EBP", "Could not begin writing cache");
    return false;
  }

  // OPF Pass
  const uint32_t opfStart = millis();
  BookMetadataCache::BookMetadata bookMetadata;
  if (!bookMetadataCache->beginContentOpfPass()) {
    LOG_ERR("EBP", "Could not begin writing content.opf pass");
    return false;
  }
  if (!parseContentOpf(bookMetadata)) {
    LOG_ERR("EBP", "Could not parse content.opf");
    return false;
  }
  discoverCssFilesFromZip();
  if (!bookMetadataCache->endContentOpfPass()) {
    LOG_ERR("EBP", "Could not end writing content.opf pass");
    return false;
  }
  LOG_DBG("EBP", "OPF pass completed in %lu ms", millis() - opfStart);

  // TOC Pass - try EPUB 3 nav first, fall back to NCX
  const uint32_t tocStart = millis();
  if (!bookMetadataCache->beginTocPass()) {
    LOG_ERR("EBP", "Could not begin writing toc pass");
    return false;
  }

  bool tocParsed = false;

  // Try EPUB 3 nav document first (preferred)
  if (!tocNavItem.empty()) {
    LOG_DBG("EBP", "Attempting to parse EPUB 3 nav document");
    tocParsed = parseTocNavFile();
  }

  // Converted books (e.g. Amazon exports) often pair a coarse EPUB 3 nav
  // (parts and front matter only) with an NCX carrying the full chapter list.
  // A parsed nav covering less than half the spine is treated as sparse and
  // the NCX gets a chance to do better; the richer result wins. The pass is
  // restarted before each re-parse so the loser's entries are discarded
  // rather than appended to.
  const int navCount = bookMetadataCache->getTocCount();
  const int spineItemCount = bookMetadataCache->getSpineCount();
  const bool navSparse = tocParsed && navCount * 2 < spineItemCount;

  if ((!tocParsed || navSparse) && !tocNcxItem.empty()) {
    if (navSparse) {
      LOG_DBG("EBP", "Nav TOC sparse (%d entries for %d spine items), trying NCX", navCount, spineItemCount);
    } else {
      LOG_DBG("EBP", "Falling back to NCX TOC");
    }
    bookMetadataCache->endTocPass();
    if (!bookMetadataCache->beginTocPass()) {
      LOG_ERR("EBP", "Could not restart toc pass");
      return false;
    }
    const bool ncxParsed = parseTocNcxFile();
    if (ncxParsed && (!tocParsed || bookMetadataCache->getTocCount() > navCount)) {
      LOG_DBG("EBP", "NCX TOC adopted (%d entries)", bookMetadataCache->getTocCount());
      tocParsed = true;
    } else if (tocParsed) {
      // NCX failed or was no richer - re-run nav to restore its entries
      LOG_DBG("EBP", "Keeping nav TOC (%d entries)", navCount);
      bookMetadataCache->endTocPass();
      if (!bookMetadataCache->beginTocPass()) {
        LOG_ERR("EBP", "Could not restart toc pass");
        return false;
      }
      tocParsed = parseTocNavFile();
    } else {
      tocParsed = ncxParsed;
    }
  }

  if (!tocParsed) {
    LOG_ERR("EBP", "Warning: Could not parse any TOC format");
    // Continue anyway - book will work without TOC
  }

  if (!bookMetadataCache->endTocPass()) {
    LOG_ERR("EBP", "Could not end writing toc pass");
    return false;
  }
  LOG_DBG("EBP", "TOC pass completed in %lu ms", millis() - tocStart);

  if (!bookMetadataCache->endWrite()) {
    LOG_ERR("EBP", "Could not end writing cache");
    return false;
  }

  // Build final book.bin
  const uint32_t buildStart = millis();
  if (!bookMetadataCache->buildBookBin(filepath, bookMetadata)) {
    LOG_ERR("EBP", "Could not update mappings and sizes");
    return false;
  }
  LOG_DBG("EBP", "buildBookBin completed in %lu ms", millis() - buildStart);
  LOG_DBG("EBP", "Total indexing completed in %lu ms", millis() - indexingStart);

  if (!bookMetadataCache->cleanupTmpFiles()) {
    LOG_DBG("EBP", "Could not cleanup tmp files - ignoring");
  }

  if (!skipLoadingCss) {
    // Parse CSS before reloading book.bin to leave more heap for CSS rule-table growth.
    bookMetadataCache.reset();
    if (!cssParser->hasCache()) parseCssFiles();
    Storage.removeDir((cachePath + "/sections").c_str());
  }

  // Reload the cache from disk so it's in the correct state
  bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (!bookMetadataCache) {
    LOG_ERR("EBP", "OOM: BookMetadataCache");
    return false;
  }
  if (!bookMetadataCache->load()) {
    LOG_ERR("EBP", "Failed to reload cache after writing");
    return false;
  }

  LOG_DBG("EBP", "Loaded ePub: %s", filepath.c_str());
  return true;
}

bool Epub::clearCache() const {
  if (!Storage.exists(cachePath.c_str())) {
    LOG_DBG("EPB", "Cache does not exist, no action needed");
    return true;
  }

  if (!Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("EPB", "Failed to clear cache");
    return false;
  }

  LOG_DBG("EPB", "Cache cleared successfully");
  return true;
}

void Epub::setupCacheDir() const {
  if (Storage.exists(cachePath.c_str())) {
    return;
  }

  Storage.mkdir(cachePath.c_str());
}

const std::string& Epub::getCachePath() const { return cachePath; }

const std::string& Epub::getPath() const { return filepath; }

// Falls back to the file name, as Txt and Xtc do: an EPUB without dc:title showed
// blank in Recents and the status bar.
std::string Epub::getTitle() const {
  if (bookMetadataCache && bookMetadataCache->isLoaded() && !bookMetadataCache->coreMetadata.title.empty()) {
    return bookMetadataCache->coreMetadata.title;
  }
  const size_t slash = filepath.find_last_of('/');
  std::string name = slash == std::string::npos ? filepath : filepath.substr(slash + 1);
  const size_t dot = name.find_last_of('.');
  if (dot != std::string::npos && dot > 0) name.resize(dot);
  return name;
}

const std::string& Epub::getAuthor() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return blank;
  }

  return bookMetadataCache->coreMetadata.author;
}

const std::string& Epub::getLanguage() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return blank;
  return bookMetadataCache->coreMetadata.language;
}

const std::string& Epub::getDescription() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return blank;
  return bookMetadataCache->coreMetadata.description;
}

std::string Epub::getCoverBmpPath(bool cropped) const {
  const auto coverFileName = std::string("cover") + (cropped ? "_crop" : "");
  return cachePath + "/" + coverFileName + ".bmp";
}

bool Epub::generateCoverBmp(bool cropped) const {
  // Already generated, return true
  if (Storage.exists(getCoverBmpPath(cropped).c_str())) {
    return true;
  }

  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "Cannot generate cover BMP, cache not loaded");
    return false;
  }

  const auto coverImageHref = bookMetadataCache->coreMetadata.coverItemHref;
  if (coverImageHref.empty()) {
    LOG_ERR("EBP", "No known cover image");
    return false;
  }

  const bool jpg = FsHelpers::hasJpgExtension(coverImageHref);
  const bool gif = FsHelpers::hasGifExtension(coverImageHref);
  const bool png = !jpg && !gif;
  if (png && !FsHelpers::hasPngExtension(coverImageHref)) {
    LOG_ERR("EBP", "Cover image is not a supported format, skipping");
    return false;
  }
  const char* const format = jpg ? "JPG" : gif ? "GIF" : "PNG";

  LOG_DBG("EBP", "Generating BMP from %s cover image (%s mode)", format, cropped ? "cropped" : "fit");
  const auto coverTempPath = getCachePath() + (jpg ? "/.cover.jpg" : gif ? "/.cover.gif" : "/.cover.png");

  HalFile coverImage;
  if (!Storage.openFileForWrite("EBP", coverTempPath, coverImage)) {
    return false;
  }
  if (gif) {
    // A GIF runs through a decoder with no size cap of its own: bound what a zip entry may unpack to.
    GifLimitedWriter limited(coverImage, GifCommon::MAX_FILE_BYTES);
    readItemContentsToStream(coverImageHref, limited, 1024);
  } else {
    readItemContentsToStream(coverImageHref, coverImage, 1024);
  }
  // Explicitly close() file before reopening for reading
  coverImage.close();

  if (!Storage.openFileForRead("EBP", coverTempPath, coverImage)) {
    Storage.remove(coverTempPath.c_str());
    return false;
  }

  // Written under .part and renamed when whole: a reset mid-decode must not leave a
  // truncated cover.bmp that the exists() check above would trust forever.
  const std::string bmpPath = getCoverBmpPath(cropped);
  const std::string partPath = FsHelpers::partialPathFor(bmpPath);
  HalFile coverBmp;
  bool success = Storage.openFileForWrite("EBP", partPath, coverBmp);
  if (success) {
    success = jpg   ? JpegToBmpConverter::jpegFileToBmpStream(coverImage, coverBmp, cropped)
              : gif ? GifToBmpConverter::gifFileToBmpStream(coverImage, coverBmp, cropped)
                    : PngToBmpConverter::pngFileToBmpStream(coverImage, coverBmp, cropped);
  }
  // Explicitly close() files before calling Storage.remove()/rename()
  coverImage.close();
  coverBmp.close();
  Storage.remove(coverTempPath.c_str());
  success = success && Storage.rename(partPath.c_str(), bmpPath.c_str());

  if (!success) {
    LOG_ERR("EBP", "Failed to generate BMP from %s cover image", format);
    Storage.remove(partPath.c_str());
  } else if (!Storage.exists(getThumbBmpPath().c_str())) {
    Storage.remove(getThumbFailPath().c_str());
    generateThumbBmp();
  }
  LOG_DBG("EBP", "Generated BMP from %s cover image, success: %s", format, success ? "yes" : "no");
  return success;
}

std::string Epub::getThumbBmpPath() const { return cachePath + "/thumb.bmp"; }
std::string Epub::getThumbFailPath() const { return cachePath + "/thumb.fail"; }

bool Epub::generateThumbBmp() const {
  const std::string thumbPath = getThumbBmpPath();
  if (Storage.exists(thumbPath.c_str())) return true;
  const std::string failPath = getThumbFailPath();
  if (Storage.exists(failPath.c_str())) return false;
  setupCacheDir();

  auto recordFail = [&failPath]() {
    HalFile marker;
    Storage.openFileForWrite("EBP", failPath, marker);
  };

  // Fast path: downsample an existing cover.bmp / cover_crop.bmp without re-opening the EPUB zip.
  for (const bool cropped : {false, true}) {
    const std::string coverPath = getCoverBmpPath(cropped);
    if (!Storage.exists(coverPath.c_str())) continue;
    HalFile src;
    if (!Storage.openFileForRead("EBP", coverPath, src)) continue;
    const std::string partPath = FsHelpers::partialPathFor(thumbPath);
    HalFile dst;
    bool ok = Storage.openFileForWrite("EBP", partPath, dst);
    if (ok) {
      ok = thumb_resampler::downsample2BitBmp(src, dst, thumb_resampler::THUMB_WIDTH, thumb_resampler::THUMB_HEIGHT);
    }
    src.close();
    dst.close();
    if (ok && Storage.rename(partPath.c_str(), thumbPath.c_str())) {
      LOG_DBG("EBP", "Downsampled %s to thumb.bmp", coverPath.c_str());
      return true;
    }
    Storage.remove(partPath.c_str());
  }

  // Fallback: decode cover image directly from the EPUB to 132x196 2-bit BMP.
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return false;
  const auto coverImageHref = bookMetadataCache->coreMetadata.coverItemHref;
  if (coverImageHref.empty()) {
    recordFail();
    return false;
  }

  const bool jpg = FsHelpers::hasJpgExtension(coverImageHref);
  const bool gif = FsHelpers::hasGifExtension(coverImageHref);
  const bool png = !jpg && !gif;
  if (png && !FsHelpers::hasPngExtension(coverImageHref)) {
    recordFail();
    return false;
  }

  const auto coverTempPath = getCachePath() + (jpg ? "/.thumb.jpg" : gif ? "/.thumb.gif" : "/.thumb.png");
  HalFile coverImage;
  if (!Storage.openFileForWrite("EBP", coverTempPath, coverImage)) return false;
  if (gif) {
    GifLimitedWriter limited(coverImage, GifCommon::MAX_FILE_BYTES);
    readItemContentsToStream(coverImageHref, limited, 1024);
  } else {
    readItemContentsToStream(coverImageHref, coverImage, 1024);
  }
  coverImage.close();

  if (!Storage.openFileForRead("EBP", coverTempPath, coverImage)) {
    Storage.remove(coverTempPath.c_str());
    recordFail();
    return false;
  }

  const std::string partPath = FsHelpers::partialPathFor(thumbPath);
  HalFile thumbBmp;
  bool success = Storage.openFileForWrite("EBP", partPath, thumbBmp);
  if (success) {
    constexpr int kW = thumb_resampler::THUMB_WIDTH;
    constexpr int kH = thumb_resampler::THUMB_HEIGHT;
    success = jpg   ? JpegToBmpConverter::jpegFileToBmpStreamSized(coverImage, thumbBmp, kW, kH, /*crop=*/false)
              : gif ? GifToBmpConverter::gifFileToBmpStreamSized(coverImage, thumbBmp, kW, kH, /*crop=*/false)
                    : PngToBmpConverter::pngFileToBmpStreamSized(coverImage, thumbBmp, kW, kH, /*crop=*/false);
  }
  coverImage.close();
  thumbBmp.close();
  Storage.remove(coverTempPath.c_str());
  success = success && Storage.rename(partPath.c_str(), thumbPath.c_str());
  if (!success) {
    Storage.remove(partPath.c_str());
    recordFail();
  }
  return success;
}

uint8_t* Epub::readItemContentsToBytes(const std::string& itemHref, size_t* size, const bool trailingNullByte) const {
  if (itemHref.empty()) {
    LOG_DBG("EBP", "Failed to read item, empty href");
    return nullptr;
  }

  const std::string path = FsHelpers::normalisePath(itemHref);

  const auto content = ZipFile(filepath, zipEntryIndex.get()).readFileToMemory(path.c_str(), size, trailingNullByte);
  if (!content) {
    LOG_DBG("EBP", "Failed to read item %s", path.c_str());
    return nullptr;
  }

  return content;
}

void Epub::indexZipEntries() {
#if defined(BOARD_HAS_PSRAM)
  auto index = makeUniqueNoThrow<ZipFile::EntryIndex>();
  if (index && ZipFile(filepath).buildEntryIndex(*index)) zipEntryIndex = std::move(index);
#endif
}

bool Epub::readItemContentsToStream(const std::string& itemHref, Print& out, const size_t chunkSize,
                                    const bool allowEarlyStop) const {
  if (itemHref.empty()) {
    LOG_DBG("EBP", "Failed to read item, empty href");
    return false;
  }

  const std::string path = FsHelpers::normalisePath(itemHref);
  return ZipFile(filepath, zipEntryIndex.get()).readFileToStream(path.c_str(), out, chunkSize, allowEarlyStop);
}

bool Epub::extractItemToFile(const std::string& itemHref, const std::string& destPath) const {
  // ImageBlock extracts only when the file does not exist, so it must never see a cut one.
  // Large images dominate lazy extraction. Match the section streamer size to
  // halve SD read/write calls while adding only 8 KB of transient ZIP buffers.
  return writeWholeFile("EBP", destPath, [&](HalFile& out) { return readItemContentsToStream(itemHref, out, 8192); });
}

bool Epub::getItemSize(const std::string& itemHref, size_t* size) const {
  const std::string path = FsHelpers::normalisePath(itemHref);
  return ZipFile(filepath, zipEntryIndex.get()).getInflatedFileSize(path.c_str(), size);
}

int Epub::getSpineItemsCount() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }
  return bookMetadataCache->getSpineCount();
}

size_t Epub::getCumulativeSpineItemSize(const int spineIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }
  return bookMetadataCache->getCumulativeSize(spineIndex);
}

BookMetadataCache::SpineEntry Epub::getSpineItem(const int spineIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getSpineItem called but cache not loaded");
    return {};
  }

  if (spineIndex < 0 || spineIndex >= bookMetadataCache->getSpineCount()) {
    LOG_ERR("EBP", "getSpineItem index:%d is out of range", spineIndex);
    return bookMetadataCache->getSpineEntry(0);
  }

  return bookMetadataCache->getSpineEntry(spineIndex);
}

BookMetadataCache::TocEntry Epub::getTocItem(const int tocIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_DBG("EBP", "getTocItem called but cache not loaded");
    return {};
  }

  if (tocIndex < 0 || tocIndex >= bookMetadataCache->getTocCount()) {
    LOG_DBG("EBP", "getTocItem index:%d is out of range", tocIndex);
    return {};
  }

  return bookMetadataCache->getTocEntry(tocIndex);
}

int Epub::getTocItemsCount() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }

  return bookMetadataCache->getTocCount();
}

int Epub::getTocIndexForSpineIndex(const int spineIndex) const { return getSpineItem(spineIndex).tocIndex; }

int Epub::getSpineIndexForSize(const size_t bytes) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded() || static_cast<uint64_t>(bytes) > UINT32_MAX) return -1;
  return bookMetadataCache->getSpineIndexForSize(static_cast<uint32_t>(bytes));
}

size_t Epub::getBookSize() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded() || bookMetadataCache->getSpineCount() == 0) {
    return 0;
  }
  return getCumulativeSpineItemSize(getSpineItemsCount() - 1);
}

int Epub::getSpineIndexForTextReference() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getSpineIndexForTextReference called but cache not loaded");
    return 0;
  }
  LOG_DBG("EBP", "Core Metadata: cover(%d)=%s, textReference(%d)=%s",
          bookMetadataCache->coreMetadata.coverItemHref.size(), bookMetadataCache->coreMetadata.coverItemHref.c_str(),
          bookMetadataCache->coreMetadata.textReferenceHref.size(),
          bookMetadataCache->coreMetadata.textReferenceHref.c_str());

  if (bookMetadataCache->coreMetadata.textReferenceHref.empty()) {
    // there was no textReference in epub, so we return 0 (the first chapter)
    return 0;
  }

  // loop through spine items to get the correct index matching the text href
  for (size_t i = 0; i < getSpineItemsCount(); i++) {
    if (getSpineItem(i).href == bookMetadataCache->coreMetadata.textReferenceHref) {
      LOG_DBG("EBP", "Text reference %s found at index %d", bookMetadataCache->coreMetadata.textReferenceHref.c_str(),
              i);
      return i;
    }
  }
  // This should not happen, as we checked for empty textReferenceHref earlier
  LOG_DBG("EBP", "Section not found for text reference");
  return 0;
}

// Calculate progress in book (returns 0.0-1.0)
float Epub::calculateProgress(const int currentSpineIndex, const float currentSpineRead) const {
  const size_t bookSize = getBookSize();
  if (bookSize == 0) {
    return 0.0f;
  }
  const size_t prevChapterSize = (currentSpineIndex >= 1) ? getCumulativeSpineItemSize(currentSpineIndex - 1) : 0;
  const size_t curChapterSize = getCumulativeSpineItemSize(currentSpineIndex) - prevChapterSize;
  const float sectionProgSize = currentSpineRead * static_cast<float>(curChapterSize);
  const float totalProgress = static_cast<float>(prevChapterSize) + sectionProgSize;
  return totalProgress / static_cast<float>(bookSize);
}

int Epub::resolveHrefToSpineIndex(const std::string& href, const int fromSpineIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return -1;

  // Split before decoding so escaped '#' characters in filenames stay part of the path.
  const size_t hashPos = href.find('#');
  const std::string rawTarget = hashPos != std::string::npos ? href.substr(0, hashPos) : href;
  const std::string decoded = FsHelpers::decodeUriEscapes(rawTarget);
  const std::string target = FsHelpers::normalisePath(decoded);

  // Same-file reference (anchor-only)
  if (target.empty()) return -1;

  // A link in a chapter is relative to that chapter's folder, which is how the spine
  // names it too ("../Notes/n.xhtml" from "OEBPS/Text/c.xhtml" is "OEBPS/Notes/n.xhtml").
  std::string relative;
  if (fromSpineIndex >= 0 && fromSpineIndex < getSpineItemsCount()) {
    const std::string& from = getSpineItem(fromSpineIndex).href;
    const size_t slash = from.find_last_of('/');
    if (slash != std::string::npos) relative = FsHelpers::normalisePath(from.substr(0, slash + 1) + decoded);
  }

  const std::string_view targetFilename = SpineFileNameIndex::fileNameOf(target);
  int nameMatch = -1;
  int nameMatches = 0;

  const int count = getSpineItemsCount();
  if (spineHrefHashOwner != bookMetadataCache.get() || spineHrefHashCount != count) {
    spineHrefHashes = makeUniqueNoThrow<SpineHrefHash[]>(count);
    spineHrefHashCount = spineHrefHashes ? count : 0;
    spineHrefHashOwner = spineHrefHashes ? bookMetadataCache.get() : nullptr;
    for (int i = 0; i < spineHrefHashCount; i++) {
      const std::string spineHref = getSpineItem(i).href;
      spineHrefHashes[i] = {SpineFileNameIndex::hashOf(spineHref),
                            SpineFileNameIndex::hashOf(SpineFileNameIndex::fileNameOf(spineHref))};
    }
  }
  if (spineHrefHashes) {
    const uint64_t targetHash = SpineFileNameIndex::hashOf(target);
    const uint64_t relativeHash = relative.empty() ? 0 : SpineFileNameIndex::hashOf(relative);
    const uint64_t nameHash = SpineFileNameIndex::hashOf(targetFilename);
    for (int i = 0; i < count; i++) {
      const SpineHrefHash& h = spineHrefHashes[i];
      if (h.href == targetHash || (!relative.empty() && h.href == relativeHash)) {
        const std::string spineHref = getSpineItem(i).href;
        if (spineHref == target || (!relative.empty() && spineHref == relative)) return i;
      }
      if (h.fileName == nameHash) {
        nameMatch = i;
        nameMatches++;
      }
    }
    if (nameMatches == 1 && SpineFileNameIndex::fileNameOf(getSpineItem(nameMatch).href) == targetFilename) {
      return nameMatch;
    }
    return -1;
  }

  // No room for the table: the original one-pass scan off the card.
  for (int i = 0; i < count; i++) {
    const auto& spineHref = getSpineItem(i).href;
    if (spineHref == target || (!relative.empty() && spineHref == relative)) return i;
    if (SpineFileNameIndex::fileNameOf(spineHref) == targetFilename) {
      nameMatch = i;
      nameMatches++;
    }
  }
  // The file name decides only when exactly one spine item carries it: two folders
  // holding the same name make any guess a wrong chapter.
  return nameMatches == 1 ? nameMatch : -1;
}

std::string Epub::pageListPath() const { return cachePath + "/pages.txt"; }

bool Epub::hasPageList() const { return Storage.exists(pageListPath().c_str()); }

void Epub::forEachPrintedPage(bool (*fn)(void* ctx, std::string_view label, const char* href), void* ctx) const {
  HalFile file;
  if (!Storage.openFileForRead("EBP", pageListPath(), file)) return;
  // One "label\thref\n" line at a time; a line longer than the buffer is skipped whole.
  char line[512];
  size_t len = 0;
  bool overflow = false;
  uint8_t chunk[256];
  int got;
  while ((got = file.read(chunk, sizeof(chunk))) > 0) {
    for (int i = 0; i < got; i++) {
      const char c = static_cast<char>(chunk[i]);
      if (c != '\n') {
        if (len < sizeof(line) - 1)
          line[len++] = c;
        else
          overflow = true;
        continue;
      }
      line[len] = '\0';
      const char* tab = overflow ? nullptr : strchr(line, '\t');
      if (tab && !fn(ctx, std::string_view(line, tab - line), tab + 1)) return;
      len = 0;
      overflow = false;
    }
  }
}

std::string Epub::findPrintedPage(const std::string& label) const {
  struct Find {
    const std::string& label;
    std::string href;
  } find{label, ""};
  if (label.empty()) return "";
  forEachPrintedPage(
      [](void* ctx, const std::string_view l, const char* href) {
        auto& f = *static_cast<Find*>(ctx);
        // Roman numerals in the front matter come in either case.
        if (l.size() != f.label.size() || strncasecmp(l.data(), f.label.c_str(), l.size()) != 0) return true;
        f.href = href;
        return false;
      },
      &find);
  return find.href;
}
