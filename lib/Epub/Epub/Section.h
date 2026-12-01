#pragma once
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Epub.h"
#include "Epub/PageCallbacks.h"
#include "ReaderRenderSpec.h"

class Page;
class GfxRenderer;
class ChapterHtmlSlimParser;
class CssParser;

class Section {
 public:
  // Why the last build failed. Surfaced on screen next to the failure message so a
  // device without a serial monitor can still say which path broke. Numbered, not
  // translated: it is a diagnostic code, not prose.
  enum class BuildFailure : uint8_t {
    None = 0,
    HtmlStream = 1,  // could not spool the spine item out of the zip to SD
    OpenTmpBin = 2,  // could not open the layout .bin for writing
    OomContext = 3,  // BuildContext or CSS rules allocation failed
    OomParser = 4,   // ChapterHtmlSlimParser allocation failed
    BeginParse = 5,  // expat/parser start failed
    ParseStep = 6,   // parse error or SD read error mid-chapter
    PageWrite = 7,   // a page failed to serialize (arena OOM or short SD write)
    Commit = 8,      // LUT/commit rejected the finished build
  };

 private:
  Epub& epub;
  const int spineIndex;
  GfxRenderer& renderer;
  std::string filePath;
  HalFile file;
  bool openAnchorMap(HalFile& anchorFile, uint16_t& count) const;
  // Open filePath at the paragraph LUT's first entry; count is never 0 on success.
  bool openParagraphLut(HalFile& f, uint32_t& lutOffset, uint16_t& count) const;
  // Open filePath, check its version and read the page count.
  bool openVisibleLut(HalFile& f, uint16_t& count, bool& partial) const;

  void writeSectionFileHeader(const ReaderRenderSpec& spec);
  uint32_t onPageComplete(std::unique_ptr<Page> page);
  // Page-complete callback handed to the parser; `ctx` is the BuildContext.
  static void appendPageToLut(void* ctx, std::unique_ptr<Page> page, uint16_t paragraphIndex, uint16_t listItemIndex,
                              uint32_t visibleTextOffset);

  // Page-offset table entry, kept in RAM while an incremental build is running so
  // already-built pages can be located in the partially-written .bin.
  struct PageLutEntry {
    uint32_t fileOffset;
    uint16_t paragraphIndex;
    uint16_t listItemIndex;
    uint32_t visibleTextOffset;
  };
  // Held only while an incremental build is in progress (see startBuild). Carries the
  // live parser plus the strings it references (the parser stores them by reference)
  // and the in-RAM page-offset table. The table is a deque so it grows in small chunks: a vector
  // doubling past 1024 pages needs 24 KB contiguous, and a failed allocation aborts.
  struct BuildContext {
    // The section this build belongs to, so the page-complete trampoline can reach it
    // without a capturing lambda.
    Section* owner = nullptr;
    std::unique_ptr<ChapterHtmlSlimParser> parser;
    std::deque<PageLutEntry> lut;
    std::string parsePath;
    std::string contentBase;
    std::string imageBasePath;
    std::string htmlPath;
    std::string tmpHtmlPath;
    bool reusedHtml = false;
    CssParser* cssParser = nullptr;
    // HTML byte progress, for estimating the section's total page count while it's still building.
    uint32_t bytesConsumed = 0;
    uint32_t totalBytes = 0;
    // Exponentially-smoothed page-count estimate (0 = not yet seeded) and the bytesConsumed at its
    // last update. The raw byte-ratio estimate jitters as the build crosses dense/sparse regions;
    // the EMA is stepped once per build advance (not per redraw) to damp that wobble.
    float smoothedEstimate = 0;
    uint32_t smoothedAtConsumed = 0;
  };
  std::unique_ptr<BuildContext> build_;
  bool buildComplete_ = false;
  // Pages laid out by the active build (== build_->lut.size()). Distinct from pageCount,
  // which is the pages *available to read* and also counts a loaded partial file's pages.
  uint16_t builtPageCount_ = 0;
  // A partial section file (suspended build from a previous session) is loaded at filePath.
  // Its pages 0..partialPageCount_-1 are readable while a rebuild extends past them.
  bool partial_ = false;
  uint16_t partialPageCount_ = 0;
  // Parse watermark from the partial's trailer, for estimating the total page count.
  uint32_t partialBytesConsumed_ = 0;
  uint32_t partialTotalBytes_ = 0;
  // Visible Unicode codepoint count of this spine (exact when finalized; watermark when partial).
  uint32_t totalVisibleChars_ = 0;
  // Set when onPageComplete could not write a page. The page callback cannot abort the
  // parser, so it records the failure here and buildSomeMore bails on the next step
  // instead of grinding out the whole chapter and only rejecting it at commit time.
  bool pageWriteFailed_ = false;
  BuildFailure lastFailure_ = BuildFailure::None;
  uint32_t lastFailureFreeHeap_ = 0;
  uint32_t lastFailureMaxAlloc_ = 0;
  void noteBuildFailure(BuildFailure code);
  bool finalizeBuild();
  // Write the LUTs/anchor map (and, for a partial, the watermark trailer), patch the
  // header, stamp the version byte, and swap the tmp .bin over filePath.
  bool commitBuildFile(uint8_t version, uint32_t totalVisibleChars, uint32_t bytesConsumed, uint32_t totalBytes);
  // Builds write here and are swapped over filePath only on commit, so a prior
  // partial/finalized file stays readable while a rebuild is in progress.
  std::string binTmpPath() const { return filePath + ".part"; }
  // Trades the live layout for the one kept from other settings when that one matches.
  bool swapInPreviousLayout(const ReaderRenderSpec& spec, bool currentPartial) const;
  std::unique_ptr<Page> loadPageAt(int page) const;
  // Read a page already laid out by the in-progress build (page < build LUT size), from
  // the partially-written tmp .bin without disturbing the build's write cursor.
  std::unique_ptr<Page> loadPageDuringBuild(int page);

 public:
  uint16_t pageCount = 0;
  int currentPage = 0;

  // Last build failure plus the heap at the moment it happened. Free heap tells an
  // allocation failure apart from an SD write failure without a serial monitor.
  BuildFailure lastFailure() const { return lastFailure_; }
  uint32_t lastFailureFreeHeap() const { return lastFailureFreeHeap_; }
  uint32_t lastFailureMaxAlloc() const { return lastFailureMaxAlloc_; }

  // Constructor and destructor are out-of-line: BuildContext holds a unique_ptr to the
  // forward-declared ChapterHtmlSlimParser, whose full definition is only visible in the .cpp.
  explicit Section(Epub& epub, int spineIndex, GfxRenderer& renderer);
  ~Section();
  bool loadSectionFile(const ReaderRenderSpec& spec);
  bool clearCache() const;
  bool createSectionFile(const ReaderRenderSpec& spec, PopupFn popupFn = nullptr, void* popupCtx = nullptr);

  // Incremental build: lay out the section a few pages at a time so a large chapter
  // can show its first page immediately and keep the UI responsive while the rest
  // builds. createSectionFile() above is the one-shot wrapper over these.
  //   if (!startBuild(...)) fail;
  //   each tick: buildSomeMore(N); render up to pageCount; when isBuildComplete() stop.
  bool startBuild(const ReaderRenderSpec& spec, PopupFn popupFn = nullptr, void* popupCtx = nullptr);
  // Lay out up to maxPages more pages (maxPages <= 0 = build to completion). Returns
  // false on error (the build is abandoned). Sets isBuildComplete() when finished.
  bool buildSomeMore(int maxPages);
  // Disarm the popup callback after the blocking phase so background ticks never invoke it.
  void clearPopupCallback();
  bool isBuilding() const { return static_cast<bool>(build_); }
  bool isBuildComplete() const { return buildComplete_; }
  // Best-known total page count: the exact pageCount once finalized, or a smoothed byte-based
  // estimate (pages so far scaled by totalBytes/bytesConsumed, damped by an EMA) while a giant spine
  // is still building, so "page X of Y" / progress don't read off the small build watermark.
  uint16_t estimatedTotalPages() const;
  // Exact total visible Unicode codepoints in this spine once finalized (0 before commit or on image-only spines).
  uint32_t totalVisibleChars() const { return totalVisibleChars_; }
  // Best-known total visible codepoints: exact once finalized, or scaled from HTML byte progress mid-build.
  uint32_t estimatedTotalVisibleChars() const;
  void abandonBuild();
  // Persist an in-progress build as a partial section file (version sentinel + LUTs +
  // watermark trailer) instead of discarding it, so the next open of this spine can show
  // its pages instantly and only rebuild in the background. Called by the destructor, so
  // any teardown path (exit, sleep, navigation) keeps the work already done. Keeps a
  // pre-existing partial when it covers more pages than this build reached.
  void suspendBuild();
  // True when a partial file was loaded: pageCount is a watermark, not the chapter total.
  bool isPartial() const { return partial_; }

  // Unified page read: from the active build if it has reached the page, otherwise from
  // the on-disk file (finalized section, or a partial the rebuild hasn't caught up to).
  std::unique_ptr<Page> loadPage(int page);

  std::string getTextFromSectionFile();

  // Resolve an anchor from the in-progress build first, then the on-disk anchor map
  // (covers finalized sections and partials from a previous session).
  std::optional<uint16_t> findAnchor(const std::string& anchor) const;

  // findAnchor for many anchors at once: one buffered pass over the anchor map instead of
  // a file open and an unbuffered scan per anchor. Fills only the queries still at
  // ANCHOR_UNRESOLVED; ones it cannot find stay there.
  static constexpr uint16_t ANCHOR_UNRESOLVED = 0xFFFF;
  struct AnchorQuery {
    uint64_t hash;
    uint16_t page;
  };
  void findAnchors(AnchorQuery* queries, size_t count) const;

  // True if this spine's unzipped HTML is already cached, so a build won't pay the (multi-second on a
  // giant spine) zip inflation. Lets the reader skip the indexing popup on a fast reopen/rebuild.
  bool hasHtmlCache() const;

  // Look up the page number for an anchor id from the section cache file.
  std::optional<uint16_t> getPageForAnchor(const std::string& anchor) const;

  // The TOC entry the reader is in at `page`: the last entry of this spine whose anchor
  // starts on or before it (sub-chapters inside one file), else the spine's own entry.
  int getTocIndexForPage(int page) const;

  // Look up an anchor among the pages built so far by the in-progress build, so an anchor jump
  // (TOC / chapter select, usually the chapter top = page 0) can resolve without laying out the
  // whole chapter. Returns nullopt if the anchor hasn't been reached yet (build more) or no build.
  std::optional<uint16_t> findAnchorDuringBuild(const std::string& anchor) const;

  // Get the page count from the section cache file without fully loading it.
  std::optional<uint16_t> getCachedPageCount() const;

  // Look up the page number for a synthetic paragraph index from XPath p[N].
  std::optional<uint16_t> getPageForParagraphIndex(uint16_t pIndex) const;

  // Look up the page number for a running list-item index from the li LUT.
  std::optional<uint16_t> getPageForListItemIndex(uint16_t liIndex) const;

  /**
   * How many pages after `page` are still inside the paragraph `page` starts in.
   * 0 means a new paragraph starts on the very next page, which is the usual
   * answer; a larger number means the paragraph runs on that many pages further.
   *
   * Read straight from the paragraph LUT, which stores one paragraph index per
   * page, so a run of equal entries is a paragraph spanning those pages. Returns
   * nullopt when the section has no paragraph LUT (an image-only chapter, or a
   * cache written before the LUT existed).
   */
  std::optional<uint16_t> pagesUntilNextParagraph(uint16_t page) const;

  // Look up the synthetic paragraph index for the given rendered page.
  std::optional<uint16_t> getParagraphIndexForPage(uint16_t page) const;

  // Exact zero-based visible Unicode-codepoint offset where a rendered page
  // starts. Available from both an active build and finalized/partial caches.
  std::optional<uint32_t> getVisibleTextOffsetForPage(uint16_t page) const;

  // Derive the local page containing an exact visible-text offset. When
  // preferFirstAtOffset is true, ties caused by zero-width content such as an
  // image-only page select the first page at that offset.
  std::optional<uint16_t> getPageForVisibleTextOffset(uint32_t offset, bool preferFirstAtOffset = false) const;

  // True once the active build has laid out a page starting at or past `offset`, i.e.
  // getPageForVisibleTextOffset() can resolve it from the build without laying out more.
  // Lets a caller build to a content target instead of a page number, which is what a
  // re-pagination needs: the old page index no longer names the same content.
  // False with no build running -- there is nothing left to wait for, so the on-disk
  // cache answers directly.
  bool buildReachedVisibleTextOffset(uint32_t offset) const {
    return build_ && !build_->lut.empty() && offset <= build_->lut.back().visibleTextOffset;
  }
};
