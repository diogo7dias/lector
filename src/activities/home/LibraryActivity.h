#pragma once

#include <LibraryCollections.h>
#include <LibraryFormat.h>
#include <LibraryGroups.h>

#include <string>
#include <vector>

#include "activities/UiListActivity.h"
#include "activities/home/LibraryCoverGrid.h"
#include "activities/home/LibrarySearch.h"
#include "activities/home/LibraryTabBar.h"
#include "components/OptionPopup.h"
#include "util/HoldButtonPolicy.h"

// Home > Library: every book on the card, by title with its author under it. Picking
// one opens it. The list is the on-card index (lib/LibraryIndex), so the screen holds
// only the rows on show: a window of titles and authors, never the library.
//
// The index is rebuilt (with a busy strip) on the first visit after boot, and on any
// later one after a book was added, moved, renamed or deleted: opening a book files it
// into /recents and finishing one into /read, and either changes the path the index
// holds. HalStorage counts those changes, so a row never names a file that is gone.
//
// The first row searches every book on the card: type, OK, and the list becomes the
// best matches by title or author. Not live: one scan of the index per OK.
class LibraryActivity final : public UiListActivity {
  // Rows materialized per build: the visible page plus one clipped row, bounded so a
  // dense theme cannot size it. Strings only; the records behind them are re-read.
  static constexpr int WINDOW = 24;
  // Search results kept; a broad query on a big card matches far more than anyone
  // scrolls through, and the fixed array keeps the scan from allocating per hit.
  static constexpr size_t MAX_HITS = 64;

  uint16_t bookCount = 0;
  // Rows the list may show; loadWindow shortens it when the index reads short.
  int rowCount = 0;
  bool failed = false;
  // The row to open on: a book's Back returns to the row (and tab/group) that opened it.
  uint16_t startRow = 0;
  bool restoreOrigin = false;

  static constexpr freeink::ui::ActionId ACTION_TAB = ACTION_USER;

  // Ordered ordinals into the CLX v2 index when sort != Title, filter != All, or inside a group.
  std::vector<uint16_t> viewOrder;
  bool viewActive = false;

  LibraryTab activeTab = LibraryTab::Books;
  library::GroupList groups;
  bool groupsDirty = false;
  std::vector<library::CollectionSummary> collectionSummaries;
  bool collectionsDirty = false;
  std::string activeGroup;
  int groupReturnRow = 0;

  std::string searchQuery;
  librarysearch::TopMatches<MAX_HITS> hits;
  // Every match, kept or not, for the "N found" line.
  int totalHits = 0;
  mutable char hitsLine[24] = "";
  std::string searchLabel;

  std::string titles[WINDOW];
  std::string authors[WINDOW];
  char badges[WINDOW][16] = {};
  library::ClixRecord records[WINDOW];
  std::vector<freeink::ui::ListItem> rows;
  mutable char counter[24] = "";
  mutable char subHeaderText[80] = "";

  // Cover Grid mode state (active when SETTINGS.libraryViewMode != 0).
  int gridSelected = 0;
  int gridVisibleCount = 0;
  bool gridCleanPaint = true;
  library_grid::PageLayout gridLayout{};
  library_grid::Box gridHeaderRect{};
  library_grid::GridBook pageBooks[library_grid::kMaxPageTiles];
  library_grid::CoverGridRenderer gridRenderer;

  OptionPopup bookActionPopup;
  hold_button::Tracker confirmHold;

  bool isGridMode() const;
  // Grid is books-only (libraryTabFor): it has no tab switcher and always shows all books.
  bool gridShown() const { return isGridMode() && bookCount > 0 && activeTab == LibraryTab::Books; }
  library::LibrarySort activeSort() const;
  library::LibraryFilter activeFilter() const;
  bool showingShelves() const { return activeTab == LibraryTab::Shelves && activeGroup.empty(); }
  bool inCollectionDetail() const { return activeTab == LibraryTab::Shelves && !activeGroup.empty(); }
  bool showingGroups() const { return activeTab != LibraryTab::Books && activeGroup.empty(); }
  bool inGroupDetail() const { return activeTab != LibraryTab::Books && !activeGroup.empty(); }
  bool searchActive() const { return activeTab == LibraryTab::Books && !searchQuery.empty(); }
  int headerRows() const {
    if (bookCount == 0) return 0;
    if (showingShelves()) return 1;
    if (activeTab != LibraryTab::Books) return 0;
    return searchActive() ? 2 : 1;
  }
  int entryCount() const {
    if (showingShelves()) return static_cast<int>(collectionSummaries.size());
    if (showingGroups()) return static_cast<int>(groups.size());
    if (searchActive()) return static_cast<int>(hits.size());
    return viewActive ? static_cast<int>(viewOrder.size()) : bookCount;
  }
  // Index ordinal of the book on entry row `entry`.
  int ordinalAt(int entry) const {
    if (searchActive()) return hits.indexAt(static_cast<size_t>(entry));
    return viewActive ? viewOrder[static_cast<size_t>(entry)] : entry;
  }
  void recount() { rowCount = headerRows() + entryCount(); }

  static void tabActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  void switchTab(LibraryTab tab);
  void rebuildGroups();
  void openGroup(int groupIndex);
  void buildGroupListScreen(UiScreen& screen);
  const char* activeGroupDisplayName() const;
  void rebuildCollections();
  void openCollection(int summaryIndex);
  void loadCollectionBooks();
  void buildCollectionListScreen(UiScreen& screen);
  void openNewCollection(std::string bookPathToAdd = {});
  void openBookCollectionsPopup(std::string bookPath);
  void toggleBookFavourite(const std::string& bookPath);
  void openCollectionActionsPopup(int summaryIndex);
  void showCollectionError(library::CollectionOpResult res);
  void refreshIndex(bool force);
  void rebuildView();
  // Reads `wanted` entries from entry row `first` into titles/authors/records.
  int loadEntries(int first, int wanted);
  void openEntry(int entryIndex);
  void openSearch();
  void applySearch(const std::string& query);
  void renderGrid();
  bool handleGridInput();
  void confirmDelete(const std::string& fullPath);

 public:
  explicit LibraryActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, uint16_t firstRow = 0,
                           bool restoreFromReader = false)
      : UiListActivity(activity_name::kLibrary, renderer, mappedInput, /*wantsTouchLongPress=*/true),
        startRow(firstRow),
        restoreOrigin(restoreFromReader) {}
  void onEnter() override;
  void onExit() override;
  void render(RenderLock&& lock) override;
  void onRevealed() override {
    UiListActivity::onRevealed();
    gridCleanPaint = true;
  }
  bool runBoundAction(uint8_t function) override;
  bool lightPanelAuxText(char* out, size_t length) const override;
  bool lightPanelStepAux(int delta) override;
  bool lightPanelAux2Text(char* out, size_t length) const override;
  bool lightPanelStepAux2(int delta) override;
  bool lightPanelAux3Text(char* out, size_t length) const override;
  bool lightPanelStepAux3(int delta) override;

 protected:
  int listCount() const override { return rowCount; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowLongPress(int index) override;
  bool handleCustomInput() override;
  bool handleButtons() override;
  void onBackButton() override;
  ListChrome chrome() const override;
  bool drawOverlay() override;
};
