#include <Arduino.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryCollections.h>
#include <LibraryIndexFile.h>
#include <Logging.h>

#include <algorithm>
#include <cstdio>

#include "LibraryActivity.h"
#include "activities/RenderLock.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/BusyTick.h"
#include "util/LibraryCollectionsStore.h"
#include "util/TaskWatchdog.h"

namespace {

void collectionWatchdog(void*) {
  resetTaskWatchdogIfSubscribed();
  busy::tick();
}

}  // namespace

const char* LibraryActivity::activeGroupDisplayName() const {
  if (activeTab == LibraryTab::Shelves && library::isFavouritesGroupKey(activeGroup)) {
    return tr(STR_COLLECTION_FAVOURITES);
  }
  return activeGroup.c_str();
}

void LibraryActivity::rebuildCollections() {
  collectionSummaries.clear();
  collectionsDirty = false;
  if (activeTab != LibraryTab::Shelves || bookCount == 0) return;

  library::CollectionsData data;
  library_collections::load(data);
  data.buildSummaries(collectionSummaries);
}

void LibraryActivity::openCollection(const int summaryIndex) {
  if (summaryIndex < 0 || summaryIndex >= static_cast<int>(collectionSummaries.size())) return;
  {
    RenderLock lock(*this);
    groupReturnRow = headerRows() + summaryIndex;
    const auto& summary = collectionSummaries[static_cast<size_t>(summaryIndex)];
    activeGroup = summary.isFavourites ? std::string(library::FAVOURITES_GROUP_KEY) : summary.name;
    rebuildView();
    nav.reset();
  }
  requestUpdate();
}

void LibraryActivity::loadCollectionBooks() {
  viewOrder.clear();
  if (!inCollectionDetail()) return;

  library::CollectionsData data;
  if (!library_collections::load(data)) return;

  const bool isFav = library::isFavouritesGroupKey(activeGroup);
  const auto* paths = data.booksFor(isFav, activeGroup);
  if (!paths || paths->empty()) return;

  library::LibraryIndexFile index;
  if (!index.open(library::libraryIndexPath())) return;

  std::vector<uint8_t> matchedMask;
  if (!library::collectBooksInCollection(index, *paths, viewOrder, &matchedMask, activeFilter(), activeSort(),
                                         collectionWatchdog, nullptr)) {
    return;
  }

  const bool indexTruncated = (index.header().flags & library::CLIX_FLAG_TRUNCATED) != 0;
  index.close();

  // Drop stale paths whose books were deleted or renamed outside Lector.
  // matchedMask recorded every live indexed book before filtering, so a book
  // hidden by the Quick Panel filter is never dropped.
  bool anyStale = false;
  for (size_t i = 0; i < matchedMask.size(); ++i) {
    if (matchedMask[i] != 0) continue;
    if (!indexTruncated || !Storage.exists((*paths)[i].c_str())) {
      anyStale = true;
    } else {
      matchedMask[i] = 1;  // keep live book omitted only due to truncated index
    }
  }
  if (anyStale) {
    const size_t dropped = data.pruneUnkept(isFav, activeGroup, matchedMask);
    if (dropped > 0) {
      LOG_INF("LIB", "dropped %u stale entries from collection", static_cast<unsigned>(dropped));
      library_collections::save(data);
      collectionsDirty = true;
    }
  }
}

void LibraryActivity::buildCollectionListScreen(UiScreen& screen) {
  namespace fui = freeink::ui;
  fui::ListProps props{};
  props.count = static_cast<uint16_t>(rowCount);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  syncListViewport(screen, props, /*hasSubtitle=*/false);

  const int total = rowCount;
  const int start = std::max(0, std::min(static_cast<int>(props.topIndex), total));
  const int shown = std::max(0, std::min({nav.visibleRows + 1, WINDOW, total - start}));
  rows.assign(static_cast<size_t>(shown), fui::ListItem{});
  const int header = headerRows();

  for (int i = 0; i < shown; ++i) {
    const int row = start + i;
    rows[i].actionValue = static_cast<int16_t>(row);
    badges[i][0] = '\0';
    if (row < header) {
      rows[i].label = tr(STR_NEW_COLLECTION);
      continue;
    }
    const auto& summary = collectionSummaries[static_cast<size_t>(row - header)];
    rows[i].label = summary.isFavourites ? tr(STR_COLLECTION_FAVOURITES) : summary.name.c_str();
    snprintf(badges[i], sizeof(badges[i]), tr(STR_LIBRARY_COUNT), static_cast<int>(summary.count));
    rows[i].value = badges[i];
  }

  struct PrewarmCtx {
    const std::vector<library::CollectionSummary>* summaries;
    int first;
    int count;
  } ctx{&collectionSummaries, std::max(0, start - header),
        std::max(0, shown - std::max(0, std::min(header - start, shown)))};
  if (ctx.count > 0) {
    renderer.prewarmFallbackText(
        UI_10_FONT_ID,
        [](const void* c, const uint32_t i) -> const char* {
          const auto* p = static_cast<const PrewarmCtx*>(c);
          const int idx = p->first + static_cast<int>(i);
          if (idx < 0 || idx >= static_cast<int>(p->summaries->size())) return nullptr;
          const auto& s = (*p->summaries)[static_cast<size_t>(idx)];
          return s.isFavourites ? nullptr : s.name.c_str();
        },
        &ctx, static_cast<uint32_t>(ctx.count));
  }

  props.items = rows.data();
  props.itemsWindowFirst = static_cast<uint16_t>(start);
  props.itemsWindowCount = static_cast<uint16_t>(rows.size());
  screen.list(props);
}

void LibraryActivity::showCollectionError(const library::CollectionOpResult res) {
  const char* msg = nullptr;
  if (res == library::CollectionOpResult::DuplicateName) {
    msg = tr(STR_COLLECTION_EXISTS);
  } else if (res == library::CollectionOpResult::LimitReached) {
    msg = tr(STR_COLLECTION_FULL);
  }
  if (msg) {
    GUI.drawPopup(renderer, msg);
    delay(1200);
    requestUpdate(true);
  } else {
    requestUpdate();
  }
}

void LibraryActivity::openNewCollection(std::string bookPathToAdd) {
  app.clearTapFlash();
  startActivityForResult(
      std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_NEW_COLLECTION), "",
                                              library::MAX_COLLECTION_NAME, InputType::Text),
      [this, bookPathToAdd = std::move(bookPathToAdd)](const ActivityResult& result) {
        const auto* typed = std::get_if<KeyboardResult>(&result.data);
        if (result.isCancelled || !typed) {
          requestUpdate();
          return;
        }
        library::CollectionsData data;
        if (!library_collections::load(data)) {
          requestUpdate();
          return;
        }
        std::string createdName;
        const auto op = data.createCollection(typed->text, tr(STR_COLLECTION_FAVOURITES), &createdName);
        if (op != library::CollectionOpResult::Ok) {
          showCollectionError(op);
          return;
        }
        if (!bookPathToAdd.empty()) {
          data.addBook(/*isFavourites=*/false, createdName, bookPathToAdd);
        }
        library_collections::save(data);
        {
          RenderLock lock(*this);
          collectionsDirty = true;
          if (showingShelves()) {
            rebuildCollections();
            recount();
            for (size_t i = 0; i < collectionSummaries.size(); ++i) {
              if (!collectionSummaries[i].isFavourites && collectionSummaries[i].name == createdName) {
                nav.reset(headerRows() + static_cast<int>(i));
                nav.followOnBuild = true;
                break;
              }
            }
          }
        }
        requestUpdate();
      });
}

void LibraryActivity::toggleBookFavourite(const std::string& bookPath) {
  library::CollectionsData data;
  if (!library_collections::load(data)) {
    requestUpdate();
    return;
  }
  bool added = false;
  if (!data.toggleBook(/*isFavourites=*/true, {}, bookPath, added)) {
    showCollectionError(library::CollectionOpResult::LimitReached);
    return;
  }
  library_collections::save(data);
  {
    RenderLock lock(*this);
    collectionsDirty = true;
    if (inCollectionDetail() && library::isFavouritesGroupKey(activeGroup)) {
      rebuildView();
      if (nav.selected >= rowCount && rowCount > 0) nav.selected = rowCount - 1;
    }
    gridCleanPaint = true;
  }
  requestUpdate();
}

void LibraryActivity::openBookCollectionsPopup(std::string bookPath) {
  library::CollectionsData data;
  if (!library_collections::load(data)) {
    requestUpdate();
    return;
  }

  std::vector<std::string> labels;
  std::vector<std::string> targets;  // empty string => built-in Favourites
  labels.reserve(2 + data.collections.size());
  targets.reserve(1 + data.collections.size());

  const bool isFav = data.containsBook(/*isFavourites=*/true, {}, bookPath);
  labels.push_back(std::string(isFav ? "[x] " : "[ ] ") + tr(STR_COLLECTION_FAVOURITES));
  targets.emplace_back();

  for (const auto& entry : data.collections) {
    const bool member = data.containsBook(/*isFavourites=*/false, entry.name, bookPath);
    labels.push_back(std::string(member ? "[x] " : "[ ] ") + entry.name);
    targets.push_back(entry.name);
  }
  labels.push_back(std::string("+ ") + tr(STR_NEW_COLLECTION));

  const int newIdx = static_cast<int>(targets.size());
  bookActionPopup.showWithDisabled(
      StrId::STR_COLLECTIONS, labels, {}, 0, /*leftAlign=*/true,
      [this, bookPath = std::move(bookPath), targets = std::move(targets), newIdx](const int choice) {
        if (choice == newIdx) {
          openNewCollection(bookPath);
          return;
        }
        if (choice < 0 || choice >= newIdx) return;
        const bool isFavourites = (choice == 0);
        const std::string& targetName = targets[static_cast<size_t>(choice)];

        library::CollectionsData cur;
        if (!library_collections::load(cur)) {
          requestUpdate();
          return;
        }
        bool added = false;
        if (!cur.toggleBook(isFavourites, targetName, bookPath, added)) {
          showCollectionError(library::CollectionOpResult::LimitReached);
          return;
        }
        library_collections::save(cur);
        {
          RenderLock lock(*this);
          collectionsDirty = true;
          if (inCollectionDetail()) {
            rebuildView();
            if (nav.selected >= rowCount && rowCount > 0) nav.selected = rowCount - 1;
          }
          gridCleanPaint = true;
        }
        requestUpdate();
      });
  requestUpdate();
}

void LibraryActivity::openCollectionActionsPopup(const int summaryIndex) {
  if (summaryIndex < 0 || summaryIndex >= static_cast<int>(collectionSummaries.size())) return;
  const auto& summary = collectionSummaries[static_cast<size_t>(summaryIndex)];
  if (summary.isFavourites) return;  // Built-in Favourites cannot be renamed or deleted.

  const std::string colName = summary.name;
  const char* labels[2] = {tr(STR_RENAME), tr(STR_DELETE)};
  app.clearTapFlash();
  bookActionPopup.show(colName.c_str(), labels, 2, 0, [this, colName](const int choice) {
    if (choice == 0) {
      startActivityForResult(std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_RENAME), colName,
                                                                     library::MAX_COLLECTION_NAME, InputType::Text),
                             [this, colName](const ActivityResult& result) {
                               const auto* typed = std::get_if<KeyboardResult>(&result.data);
                               if (result.isCancelled || !typed) {
                                 requestUpdate();
                                 return;
                               }
                               library::CollectionsData data;
                               if (!library_collections::load(data)) {
                                 requestUpdate();
                                 return;
                               }
                               std::string renamed;
                               const auto op =
                                   data.renameCollection(colName, typed->text, tr(STR_COLLECTION_FAVOURITES), &renamed);
                               if (op != library::CollectionOpResult::Ok) {
                                 showCollectionError(op);
                                 return;
                               }
                               library_collections::save(data);
                               {
                                 RenderLock lock(*this);
                                 rebuildCollections();
                                 recount();
                                 for (size_t i = 0; i < collectionSummaries.size(); ++i) {
                                   if (!collectionSummaries[i].isFavourites && collectionSummaries[i].name == renamed) {
                                     nav.reset(headerRows() + static_cast<int>(i));
                                     nav.followOnBuild = true;
                                     break;
                                   }
                                 }
                               }
                               requestUpdate();
                             });
    } else {
      startActivityForResult(
          std::make_unique<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE_COLLECTION), colName),
          [this, colName](const ActivityResult& res) {
            if (!res.isCancelled) {
              library::CollectionsData data;
              if (library_collections::load(data) && data.deleteCollection(colName)) {
                library_collections::save(data);
                RenderLock lock(*this);
                rebuildCollections();
                recount();
                if (nav.selected >= rowCount && rowCount > 0) nav.selected = rowCount - 1;
              }
            }
            requestUpdate();
          });
    }
  });
  requestUpdate();
}
