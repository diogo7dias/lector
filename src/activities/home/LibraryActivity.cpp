#include "LibraryActivity.h"

#include <Arduino.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryIndexFile.h>
#include <Logging.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "activities/util/BookInfoHelper.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/BusyBanner.h"
#include "components/UiAppHelpers.h"
#include "fontIds.h"
#include "util/BookBadgeLabel.h"
#include "util/BookCacheUtils.h"
#include "util/BookFilingNames.h"
#include "util/BookProgressFile.h"
#include "util/BusyTick.h"
#include "util/LibraryViewLabels.h"
#include "util/TaskWatchdog.h"

namespace fui = freeink::ui;

namespace {
bool builtThisBoot = false;
uint32_t builtAtGeneration = 0;

void feedWatchdog(void*) {
  resetTaskWatchdogIfSubscribed();
  busy::tick();
}

bool readBookProgress(const char* path, uint8_t& percentOut, uint32_t& readOrderOut) {
  if (!path || FsHelpers::hasXtcExtension(std::string_view(path))) return false;
  book_progress::Marker marker;
  if (!book_progress::readForBook(path, marker)) return false;
  percentOut = marker.percent;
  readOrderOut = marker.readOrder;
  return true;
}
}  // namespace

library::LibrarySort LibraryActivity::activeSort() const {
  return SETTINGS.librarySort < static_cast<uint8_t>(library::LibrarySort::Count)
             ? static_cast<library::LibrarySort>(SETTINGS.librarySort)
             : library::LibrarySort::Title;
}

library::LibraryFilter LibraryActivity::activeFilter() const {
  return SETTINGS.libraryFilter < static_cast<uint8_t>(library::LibraryFilter::Count)
             ? static_cast<library::LibraryFilter>(SETTINGS.libraryFilter)
             : library::LibraryFilter::All;
}

void LibraryActivity::onEnter() {
  // One lock across the base lifecycle and the build: the base schedules a paint, and the
  // render task must not read the index while the walk replaces it.
  RenderLock lock(*this);
  UiListActivity::onEnter();
  app.on(ACTION_TAB, &LibraryActivity::tabActionTrampoline, this);
  if (restoreOrigin) {
    const auto savedTab = APP_STATE.libraryTab < static_cast<uint8_t>(LibraryTab::Count)
                              ? static_cast<LibraryTab>(APP_STATE.libraryTab)
                              : LibraryTab::Books;
    if (savedTab != LibraryTab::Books && !APP_STATE.libraryGroup.empty()) {
      activeTab = savedTab;
      activeGroup = APP_STATE.libraryGroup;
      groupReturnRow = APP_STATE.libraryGroupRow;
      groupsDirty = true;
    }
    restoreOrigin = false;
  }
  refreshIndex(false);
}

void LibraryActivity::onExit() {
  UiListActivity::onExit();
  rows.clear();
  viewOrder.clear();
  groups.clear();
  groupsDirty = false;
  activeGroup.clear();
  activeTab = LibraryTab::Books;
  viewActive = false;
}

void LibraryActivity::rebuildView() {
  viewOrder.clear();
  viewActive = false;
  if (bookCount == 0) {
    groups.clear();
    groupsDirty = false;
    recount();
    return;
  }
  if (inGroupDetail()) {
    // Stay bound to the active group even when the filtered result is empty, so
    // entryCount() never falls back to bookCount under the group's heading.
    viewActive = true;
    library::LibraryIndexFile index;
    if (index.open(library::libraryIndexPath())) {
      const auto kind = activeTab == LibraryTab::Authors ? library::GroupKind::Authors : library::GroupKind::Series;
      library::collectBooksInGroup(index, kind, activeGroup, viewOrder, activeFilter(), activeSort(), feedWatchdog,
                                   nullptr);
    }
    recount();
    return;
  }
  if (showingGroups()) {
    if (groupsDirty || groups.empty()) rebuildGroups();
    recount();
    return;
  }
  const auto sort = activeSort();
  const auto filter = activeFilter();
  if (sort != library::LibrarySort::Title || filter != library::LibraryFilter::All) {
    library::LibraryIndexFile index;
    if (index.open(library::libraryIndexPath()) &&
        library::buildLibraryView(index, sort, filter, viewOrder, feedWatchdog, nullptr)) {
      viewActive = true;
    }
  }
  recount();
}

// Rebuild when the index is missing, was built before something changed on the card, or
// `force`. Takes the render lock itself when the caller does not hold it.
void LibraryActivity::refreshIndex(const bool force) {
  const uint32_t generation = Storage.bookGeneration();
  const bool useMetadata = SETTINGS.libraryUseMetadata != 0;
  library::LibraryIndexFile index;
  bool usable = !force && builtThisBoot && builtAtGeneration == generation && index.open(library::libraryIndexPath()) &&
                index.metadataEnabled() == useMetadata && (!useMetadata || index.hasSeriesMetadata());
  if (!usable) {
    index.close();
    BusyBanner banner(renderer, tr(STR_LIBRARY_REBUILDING));
    library::BuildStats stats;
    const uint32_t startMs = millis();
    LOG_INF("LIB", "rebuilding, free heap %u", static_cast<unsigned>(ESP.getFreeHeap()));
    if (library::buildLibraryIndex("/", library::libraryIndexPath(), stats, feedWatchdog, nullptr, useMetadata,
                                   readBookProgress)) {
      builtThisBoot = true;
      builtAtGeneration = generation;
    }
    LOG_INF("LIB", "rebuilt in %u ms, min free heap %u", static_cast<unsigned>(millis() - startMs),
            static_cast<unsigned>(ESP.getMinFreeHeap()));
    usable = index.open(library::libraryIndexPath());
  }
  bookCount = usable ? index.bookCount() : 0;
  failed = !usable;
  index.close();
  // A new index renumbers the books, so the hits of a search no longer name them.
  searchQuery.clear();
  hits.clear();
  totalHits = 0;
  groupsDirty = true;
  rebuildView();
  nav.reset();
  if (startRow > 0 && startRow < rowCount) {
    nav.selected = startRow;
    nav.followOnBuild = true;
  }
  startRow = 0;
  requestUpdate();
}

bool LibraryActivity::lightPanelAuxText(char* out, const size_t length) const {
  snprintf(out, length, "%s: %s", tr(STR_SORT), I18N.get(library_view::sortLabel(activeSort())));
  return true;
}

bool LibraryActivity::lightPanelStepAux(const int delta) {
  constexpr int count = static_cast<int>(library::LibrarySort::Count);
  const int next = (static_cast<int>(SETTINGS.librarySort) + delta % count + count) % count;
  if (next == SETTINGS.librarySort) return false;
  SETTINGS.librarySort = static_cast<uint8_t>(next);
  SETTINGS.saveToFile();
  {
    RenderLock lock(*this);
    rebuildView();
    nav.reset();
  }
  requestUpdate();
  return true;
}

bool LibraryActivity::lightPanelAux2Text(char* out, const size_t length) const {
  snprintf(out, length, "%s: %s", tr(STR_FILTER), I18N.get(library_view::filterLabel(activeFilter())));
  return true;
}

bool LibraryActivity::lightPanelStepAux2(const int delta) {
  constexpr int count = static_cast<int>(library::LibraryFilter::Count);
  const int next = (static_cast<int>(SETTINGS.libraryFilter) + delta % count + count) % count;
  if (next == SETTINGS.libraryFilter) return false;
  SETTINGS.libraryFilter = static_cast<uint8_t>(next);
  SETTINGS.saveToFile();
  if (searchActive()) {
    applySearch(searchQuery);
  } else {
    {
      RenderLock lock(*this);
      rebuildView();
      nav.reset();
    }
    requestUpdate();
  }
  return true;
}

void LibraryActivity::openSearch() {
  app.clearTapFlash();
  startActivityForResult(std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_SEARCH_ALL_BOOKS),
                                                                 searchQuery, 64, InputType::Text),
                         [this](const ActivityResult& result) {
                           const auto* typed = std::get_if<KeyboardResult>(&result.data);
                           if (result.isCancelled || !typed) {
                             requestUpdate();
                             return;
                           }
                           applySearch(typed->text);
                         });
}

// One pass over the index, title and author of every matching book, keeping the best MAX_HITS.
// The records and the two strings borrowed are the window's own: the render task only
// reads them under the same lock, and rebuilds them on its next paint.
void LibraryActivity::applySearch(const std::string& query) {
  {
    RenderLock lock(*this);
    searchQuery = query;
    hits.clear();
    totalHits = 0;
    const auto filter = activeFilter();
    if (searchActive()) {
      BusyBanner banner(renderer, tr(STR_LIBRARY_SEARCHING));
      library::LibraryIndexFile index;
      if (index.open(library::libraryIndexPath())) {
        for (int first = 0; first < bookCount; first += WINDOW) {
          feedWatchdog(nullptr);
          const size_t wanted = static_cast<size_t>(std::min(WINDOW, bookCount - first));
          const size_t got = index.readRecords(static_cast<uint16_t>(first), wanted, records);
          for (size_t i = 0; i < got; i++) {
            if (!library::matchesFilter(records[i], filter)) continue;
            if (!index.readTitle(records[i], titles[0]) || !index.readAuthor(records[i], authors[0])) continue;
            librarysearch::Match byTitle;
            librarysearch::Match byAuthor;
            const bool title = librarysearch::scoreEntry(titles[0], searchQuery, byTitle);
            const bool author = librarysearch::scoreEntry(authors[0], searchQuery, byAuthor);
            if (!title && !author) continue;
            // The better of the two, the title on a tie.
            const bool authorWins = author && (!title || byAuthor.tier < byTitle.tier ||
                                               (byAuthor.tier == byTitle.tier && byAuthor.score < byTitle.score));
            hits.offer(first + static_cast<int>(i), authorWins ? byAuthor : byTitle);
            totalHits++;
          }
          if (got < wanted) break;
        }
      }
      LOG_INF("LIB", "search \"%s\": %d match, %u kept", searchQuery.c_str(), totalHits,
              static_cast<unsigned>(hits.size()));
    } else {
      rebuildView();
    }
    recount();
    // Land on the first result, which is the point of having searched.
    nav.reset(searchActive() && hits.size() > 0 ? headerRows() : 0);
  }
  requestUpdate();
}

int LibraryActivity::loadEntries(const int first, const int wanted) {
  library::LibraryIndexFile index;
  int got = 0;
  if (index.open(library::libraryIndexPath())) {
    if (searchActive() || viewActive) {
      while (got < wanted && index.readRecord(static_cast<uint16_t>(ordinalAt(first + got)), records[got])) got++;
    } else {
      got = static_cast<int>(index.readRecords(static_cast<uint16_t>(first), static_cast<size_t>(wanted), records));
    }
    for (int i = 0; i < got; i++) {
      if (!index.readTitle(records[i], titles[i]) || !index.readAuthor(records[i], authors[i])) {
        got = i;
        break;
      }
    }
  }
  for (int i = 0; i < got; i++) {
    LOG_DBG("LIB", "row %d: %s | %s", first + i, titles[i].c_str(), authors[i].c_str());
  }
  return got;
}

void LibraryActivity::buildScreen(UiScreen& screen) {
  if (bookCount == 0) {
    screen.centeredText(failed ? tr(STR_LIBRARY_REBUILD_FAILED) : tr(STR_LIBRARY_EMPTY));
    return;
  }
  if (!inGroupDetail()) {
    drawLibraryTabBar(screen, activeTab, ACTION_TAB);
  }
  if (showingGroups()) {
    buildGroupListScreen(screen);
    return;
  }
  if (rowCount == 0) {
    screen.centeredText(tr(STR_LIBRARY_EMPTY));
    return;
  }

  fui::ListProps props{};
  props.count = static_cast<uint16_t>(rowCount);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  // Viewport first: the window has to cover the rows the sync just decided on.
  syncListViewport(screen, props, /*hasSubtitle=*/true);

  const int header = headerRows();
  const int start = std::max(0, std::min(static_cast<int>(props.topIndex), rowCount));
  const int wanted = std::max(0, std::min({nav.visibleRows + 1, WINDOW, rowCount - start}));
  // The window can open on the search rows; the books follow them in the slots.
  const int headerInWindow = std::max(0, std::min(header - start, wanted));
  const int firstEntry = std::max(0, start - header);
  const int entriesWanted = wanted - headerInWindow;
  const int got = loadEntries(firstEntry, entriesWanted);
  if (got < entriesWanted) {
    // The index changed or failed under us: list what could be read rather than rows
    // the list would then ask for and find missing.
    LOG_ERR("LIB", "read %d of %d rows at %d", got, entriesWanted, firstEntry);
    rowCount = header + firstEntry + got;
  }
  // loadEntries fills from slot 0; move the books behind the search rows.
  for (int i = got - 1; i >= 0 && headerInWindow > 0; i--) {
    titles[i + headerInWindow] = std::move(titles[i]);
    authors[i + headerInWindow] = std::move(authors[i]);
    records[i + headerInWindow] = records[i];
  }
  const int shown = headerInWindow + got;
  rows.assign(static_cast<size_t>(shown), fui::ListItem{});

  const bool portrait = renderer.getOrientation() == GfxRenderer::Orientation::Portrait;
  for (int i = 0; i < shown; ++i) {
    const int row = start + i;
    rows[i].actionValue = static_cast<int16_t>(row);
    badges[i][0] = '\0';
    if (row < header) {
      if (row == 0) {
        if (searchActive()) {
          searchLabel = std::string(tr(STR_EDIT_SEARCH)) + " " + searchQuery;
          snprintf(hitsLine, sizeof(hitsLine), tr(STR_LIBRARY_HITS), totalHits);
          rows[i].label = searchLabel.c_str();
          rows[i].subtitle = hitsLine;
        } else {
          rows[i].label = tr(STR_SEARCH_ALL_BOOKS);
        }
      } else {
        rows[i].label = tr(STR_CLEAR_SEARCH);
      }
      continue;
    }
    rows[i].label = titles[i].c_str();
    if (inGroupDetail() && activeTab == LibraryTab::Series && records[i].seriesIndexX10 > 0) {
      char num[16];
      library::formatSeriesBadge(records[i].seriesIndexX10, num, sizeof(num));
      authors[i] = authors[i].empty() ? std::string(num) : std::string(num) + " · " + authors[i];
    }
    if (!authors[i].empty()) rows[i].subtitle = authors[i].c_str();
    const int pct = library::isRecordUnread(records[i]) ? -1 : static_cast<int>(records[i].percent);
    const std::string chip = book_badge::chipLabel(pct, tr(STR_READ_BADGE));
    if (!chip.empty()) {
      snprintf(badges[i], sizeof(badges[i]), "%s", chip.c_str());
      rows[i].value = badges[i];
    }
    // Icons only in portrait, as in the other lists: the assets cannot be rotated.
    if (portrait) rows[i].icon = listIconFor(UIIcon::Book, 32);
  }

  // One SD pass for the page's fallback glyphs (CJK titles), as the chapter list does.
  struct PrewarmCtx {
    const std::string* titles;
    const std::string* authors;
    size_t rows;
  } ctx{titles + headerInWindow, authors + headerInWindow, static_cast<size_t>(got)};
  renderer.prewarmFallbackText(
      UI_10_FONT_ID,
      [](const void* c, const uint32_t i) -> const char* {
        const auto* p = static_cast<const PrewarmCtx*>(c);
        if (i >= p->rows * 2) return nullptr;
        return (i % 2 == 0 ? p->titles[i / 2] : p->authors[i / 2]).c_str();
      },
      &ctx, static_cast<uint32_t>(got * 2));

  props.count = static_cast<uint16_t>(rowCount);  // loadEntries may have shortened it
  props.items = rows.data();
  props.itemsWindowFirst = static_cast<uint16_t>(start);
  props.itemsWindowCount = static_cast<uint16_t>(rows.size());
  screen.list(props);
}

void LibraryActivity::activateIndex(const int index) {
  if (index < 0 || index >= rowCount) return;
  if (showingGroups()) {
    openGroup(index);
    return;
  }
  if (index < headerRows()) {
    if (index == 0) {
      openSearch();
    } else {
      applySearch(std::string());
    }
    return;
  }
  const int bookOrdinal = ordinalAt(index - headerRows());
  std::string path;
  {
    // The render task reads the index too; keep it off the card while this handle seeks.
    RenderLock lock(*this);
    library::LibraryIndexFile file;
    library::ClixRecord record;
    if (file.open(library::libraryIndexPath()) && file.readRecord(static_cast<uint16_t>(bookOrdinal), record)) {
      file.readPath(record, path);
    }
    file.close();
    // A row can only name a missing file if something changed the card behind the
    // generation count (the card edited on a computer). Rebuild rather than open nothing.
    if (path.empty() || !Storage.exists(path.c_str())) {
      LOG_INF("LIB", "row %d names a missing book, rebuilding", index);
      refreshIndex(/*force=*/true);
      return;
    }
  }
  LOG_INF("LIB", "open %s", path.c_str());
  // Remember tab, group and row so Back from the book returns to the same screen and selection.
  if (inGroupDetail()) {
    APP_STATE.libraryTab = static_cast<uint8_t>(activeTab);
    APP_STATE.libraryGroup = activeGroup;
    APP_STATE.libraryGroupRow = static_cast<uint16_t>(std::max(0, groupReturnRow));
    APP_STATE.libraryRow = static_cast<uint16_t>(index);
  } else {
    APP_STATE.libraryTab = static_cast<uint8_t>(LibraryTab::Books);
    APP_STATE.libraryGroup.clear();
    APP_STATE.libraryGroupRow = 0;
    APP_STATE.libraryRow = static_cast<uint16_t>(searchActive() ? bookOrdinal + 1 : index);
  }
  app.clearTapFlash();
  activityManager.goToReader(path);
}

// Back leaves a group, tab or search before it leaves the Library.
void LibraryActivity::onBackButton() {
  if (inGroupDetail()) {
    {
      RenderLock lock(*this);
      activeGroup.clear();
      viewOrder.clear();
      viewActive = false;
      if (groupsDirty || groups.empty()) rebuildGroups();
      recount();
      nav.reset(std::min(groupReturnRow, std::max(0, rowCount - 1)));
      nav.followOnBuild = true;
    }
    requestUpdate();
    return;
  }
  if (activeTab != LibraryTab::Books) {
    switchTab(LibraryTab::Books);
    return;
  }
  if (searchActive()) {
    applySearch(std::string());
    return;
  }
  finish();
}

ListChrome LibraryActivity::chrome() const {
  ListChrome chrome;
  chrome.title = tr(STR_LIBRARY);
  if (inGroupDetail()) {
    if (activeFilter() != library::LibraryFilter::All) {
      snprintf(subHeaderText, sizeof(subHeaderText), "%s · %s", activeGroup.c_str(),
               I18N.get(library_view::filterLabel(activeFilter())));
      chrome.subHeader = subHeaderText;
    } else {
      chrome.subHeader = activeGroup.c_str();
    }
  } else if (showingGroups() && groups.truncated()) {
    snprintf(subHeaderText, sizeof(subHeaderText), tr(STR_LIBRARY_GROUPS_MORE), static_cast<int>(groups.size()));
    chrome.subHeader = subHeaderText;
  } else if (activeTab == LibraryTab::Books &&
             library_view::formatSubHeader(activeSort(), activeFilter(), subHeaderText, sizeof(subHeaderText))) {
    chrome.subHeader = subHeaderText;
  }
  if (bookCount == 0) {
    chrome.confirmHint = "";
    return chrome;
  }
  // Which book is selected; on the search rows, how many there are.
  const int entry = nav.selected - headerRows();
  const int entries = entryCount();
  if (entry >= 0 && entry < entries) {
    snprintf(counter, sizeof(counter), tr(STR_LIBRARY_POSITION), entry + 1, entries);
  } else {
    snprintf(counter, sizeof(counter), tr(STR_LIBRARY_COUNT), entries);
  }
  chrome.headerRight = counter;
  return chrome;
}

bool LibraryActivity::drawOverlay() { return bookActionPopup.processRender(renderer, mappedInput); }
