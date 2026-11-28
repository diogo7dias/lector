#pragma once

#include <Print.h>
#include <ZipFile.h>

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Epub/BookMetadataCache.h"
#include "Epub/css/CssParser.h"

class ZipFile;

class Epub {
  // the ncx file (EPUB 2)
  std::string tocNcxItem;
  // the nav file (EPUB 3)
  std::string tocNavItem;
  // where is the EPUBfile?
  std::string filepath;
  // the base path for items in the EPUB file
  std::string contentBasePath;
  // Uniq cache key based on filepath
  std::string cachePath;
  // Spine and TOC cache
  std::unique_ptr<BookMetadataCache> bookMetadataCache;
  std::unique_ptr<ZipFile::EntryIndex> zipEntryIndex;
  // CSS parser for styling
  std::unique_ptr<CssParser> cssParser;
  // CSS files
  std::vector<std::string> cssFiles;
  // Link taps: FNV-1a of each spine href and of its file name, built on the first tap so
  // later taps scan RAM instead of reading every spine entry off the card. Tied to the
  // cache instance it was built from; every hit is confirmed against the real href.
  struct SpineHrefHash {
    uint64_t href;
    uint64_t fileName;
  };
  mutable std::unique_ptr<SpineHrefHash[]> spineHrefHashes;
  mutable int spineHrefHashCount = 0;
  mutable const BookMetadataCache* spineHrefHashOwner = nullptr;

  bool findContentOpfFile(std::string* contentOpfFile) const;
  bool parseContentOpf(BookMetadataCache::BookMetadata& bookMetadata, bool writeSpineEntries = true);
  bool parseTocNcxFile() const;
  bool parseTocNavFile() const;
  std::string pageListPath() const;
  void discoverCssFilesFromZip();
  bool parseCssFiles() const;  // true when the CSS rules cache was (re)written

 public:
  explicit Epub(std::string filepath, const std::string& cacheDir) : filepath(std::move(filepath)) {
    // create a cache key based on the filepath
    cachePath = cacheDir + "/epub_" + std::to_string(std::hash<std::string>{}(this->filepath));
  }
  ~Epub() = default;
  std::string& getBasePath() { return contentBasePath; }
  bool load(bool buildIfMissing = true, bool skipLoadingCss = false);
  // Title and author without building the reader's caches: from book.bin when the book was
  // opened before, otherwise by parsing the package's <metadata> alone. Writes nothing.
  // Raw as the book states them (no filename fallback); false when the file is no EPUB.
  bool loadMetadata(std::string& title, std::string& author);
  bool loadMetadata(std::string& title, std::string& author, std::string& series, uint16_t& seriesIndexX10);
  // After load, for the book being read: finds every item without rescanning the card.
  void indexZipEntries();
  // For a book that skipped its stylesheet at load and now wants it: parses the CSS into
  // its cache when the cache is missing or stale, and drops the section caches laid out
  // without it. Only valid after a successful load().
  bool ensureCssCache();
  bool hasCssCache() const { return cssParser && cssParser->hasCache(); }
  bool clearCache() const;
  void setupCacheDir() const;
  void dropCacheIfSourceChanged() const;
  const std::string& getCachePath() const;
  const std::string& getPath() const;
  std::string getTitle() const;
  const std::string& getAuthor() const;
  const std::string& getLanguage() const;
  // The publisher synopsis cached from <dc:description>; empty when the book has none.
  const std::string& getDescription() const;
  std::string getCoverBmpPath(bool cropped = false) const;
  bool generateCoverBmp(bool cropped = false) const;
  std::string getThumbBmpPath() const;
  std::string getThumbFailPath() const;
  bool generateThumbBmp() const;
  uint8_t* readItemContentsToBytes(const std::string& itemHref, size_t* size = nullptr,
                                   bool trailingNullByte = false) const;
  bool readItemContentsToStream(const std::string& itemHref, Print& out, size_t chunkSize,
                                bool allowEarlyStop = false) const;
  // Extract an item to a file on SD. On failure the partial file is removed.
  bool extractItemToFile(const std::string& itemHref, const std::string& destPath) const;
  bool getItemSize(const std::string& itemHref, size_t* size) const;
  BookMetadataCache::SpineEntry getSpineItem(int spineIndex) const;
  BookMetadataCache::TocEntry getTocItem(int tocIndex) const;
  int getSpineItemsCount() const;
  int getTocItemsCount() const;
  int getTocIndexForSpineIndex(int spineIndex) const;
  size_t getCumulativeSpineItemSize(int spineIndex) const;
  // First spine index whose cumulative size reaches `bytes`, or -1 past the end.
  int getSpineIndexForSize(size_t bytes) const;
  int getSpineIndexForTextReference() const;

  size_t getBookSize() const;
  float calculateProgress(int currentSpineIndex, float currentSpineRead) const;
  CssParser* getCssParser() const { return cssParser.get(); }
  // fromSpineIndex: the chapter the link sits in, whose folder a relative href is resolved against.
  int resolveHrefToSpineIndex(const std::string& href, int fromSpineIndex = -1) const;
  // The printed edition's page numbers (EPUB 3 page-list), cached as pages.txt.
  bool hasPageList() const;
  // The href of the printed page labelled `label` ("147", "xii"), or "" if the book has none.
  std::string findPrintedPage(const std::string& label) const;
  // Every printed page in book order; `fn` returns false to stop.
  void forEachPrintedPage(bool (*fn)(void* ctx, std::string_view label, const char* href), void* ctx) const;
};
