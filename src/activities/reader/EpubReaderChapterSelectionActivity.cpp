#include "EpubReaderChapterSelectionActivity.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Memory.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "MappedInputManager.h"
#include "activities/RenderLock.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/ReadingPercent.h"

namespace fui = freeink::ui;

namespace {

constexpr unsigned long FOLD_HOLD_MS = 450;

}  // namespace

int EpubReaderChapterSelectionActivity::listCount() const { return tree.visibleCount(); }

const char* EpubReaderChapterSelectionActivity::headerTitle() const { return tr(STR_SELECT_CHAPTER); }

ListChrome EpubReaderChapterSelectionActivity::chrome() const {
  ListChrome c = UiListActivity::chrome();
  if (tree.isHierarchical()) {
    c.footnotes[0] = mappedInput.hasTouch() ? tr(STR_TOC_FOLD_TOUCH_HINT) : tr(STR_TOC_FOLD_HINT);
  }
  return c;
}

void EpubReaderChapterSelectionActivity::onEnter() {
  UiListActivity::onEnter();

  // The reader underneath still pins its page-render glyph arenas. clearCache() is
  // heap-adaptive: below the retention floor it frees them, which is what leaves this
  // list room to keep a whole page of fallback glyphs resident. The reader rebuilds its
  // own arenas on the next page render, at ordinary page-turn cost.
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->clearCache();
  }

  const int total = epub.getTocItemsCount();
  if (total > 1 && total <= TocTree::MAX_TREE_ITEMS) {
    auto levels = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(total));
    if (levels) {
      for (int i = 0; i < total; ++i) levels[i] = epub.getTocItem(i).level;
      tree.init(levels.get(), total);
    } else {
      tree.initFlat(total);
    }
  } else {
    tree.initFlat(total);
  }
  tree.expandAncestorsOf(currentTocIndex);
  const int initialVis = currentTocIndex < 0 ? 0 : std::max(0, tree.tocToVisible(currentTocIndex));
  moveSelectionTo(initialVis);
}

void EpubReaderChapterSelectionActivity::onExit() {
  UiListActivity::onExit();
  tree.clear();
  rows.clear();
  windowStart = -1;
  windowCount = 0;
}

int EpubReaderChapterSelectionActivity::toggleZoneRightX(const int tocIdx) const {
  const uint8_t level = tree.levelOf(tocIdx);
  const int spaces = std::min(level > 0 ? (level - 1) * 2 : 0, 24);
  char prefix[32];
  std::memset(prefix, ' ', static_cast<size_t>(spaces));
  std::memcpy(prefix + spaces, "[+] ", 5);
  const int prefixW = renderer.getTextAdvanceX(UI_10_FONT_ID, prefix, EpdFontFamily::REGULAR);
  const int zoneW = std::max(64, std::min(listBand.width / 3, 16 + prefixW + 24));
  return listBand.x + zoneW;
}

void EpubReaderChapterSelectionActivity::toggleVisibleRow(const int visibleIndex) {
  bool changed = false;
  {
    RenderLock lock(*this);
    const int tocIdx = tree.visibleToToc(visibleIndex);
    if (tree.toggle(tocIdx)) {
      windowStart = -1;
      windowCount = 0;
      changed = true;
    }
  }
  if (!changed) return;
  app.clearTapFlash();
  requestCleanPaint();
  moveSelectionTo(visibleIndex);
}

bool EpubReaderChapterSelectionActivity::handleCustomInput() {
  int tx = 0;
  int ty = 0;
  lastTapX = mappedInput.wasScreenTapped(tx, ty) ? tx : -1;
  return false;
}

bool EpubReaderChapterSelectionActivity::handleButtons() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    onBackButton();
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) confirmSeen = true;
  if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) confirmHoldConsumed = false;
  if (tree.isHierarchical() && !confirmHoldConsumed && confirmSeen &&
      mappedInput.isPressed(MappedInputManager::Button::Confirm) && mappedInput.getHeldTime() >= FOLD_HOLD_MS) {
    confirmHoldConsumed = true;
    confirmSeen = false;
    mappedInput.suppressHeldButtonRelease();
    const int selected = nav.selected;
    if (selected >= 0 && selected < listCount()) toggleVisibleRow(selected);
    return true;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    const bool paired = confirmSeen;
    confirmSeen = false;
    if (paired && !confirmHoldConsumed) {
      const int selected = nav.selected;
      if (selected >= 0 && selected < listCount()) activateIndex(selected);
    }
    return true;
  }
  return false;
}

void EpubReaderChapterSelectionActivity::onRowAction(const fui::ActionEvent& event) {
  nav.selected = event.value;
  const int tocIdx = tree.visibleToToc(event.value);
  if (event.longPress) {
    if (tree.hasChildren(tocIdx)) toggleVisibleRow(event.value);
    return;
  }
  if (mappedInput.hasTouch() && tree.hasChildren(tocIdx) && lastTapX >= 0 && lastTapX < toggleZoneRightX(tocIdx)) {
    toggleVisibleRow(event.value);
    return;
  }
  activateIndex(event.value);
}

void EpubReaderChapterSelectionActivity::refreshTocWindow(const int start, const int count) {
  if (start == windowStart && count == windowCount) return;

  windowStart = start;
  windowCount = tree.fillVisibleWindow(start, count, windowTocIndices);
  const bool hierarchical = tree.isHierarchical();
  for (int i = 0; i < windowCount; i++) {
    const int idx = windowTocIndices[i];
    const auto item = epub.getTocItem(idx);
    // level 0 exists in malformed TOCs; (level - 1) * 2 would be negative and the indent
    // string would be asked for a nonsense length.
    const std::string indent(item.level > 0 ? (item.level - 1) * 2 : 0, ' ');
    const char* foldPrefix = (hierarchical && tree.hasChildren(idx)) ? (tree.isCollapsed(idx) ? "[+] " : "[-] ") : "";
    const char* curMarker = idx == currentTocIndex ? "> " : "";
    windowLabels[i] = indent + foldPrefix + curMarker + item.title;
    if (item.spineIndex >= 0) {
      const int pct = reading_percent::toPercent(epub.calculateProgress(item.spineIndex, 0.0f));
      std::snprintf(windowPercents[i], sizeof(windowPercents[i]), "%d%%", pct);
    } else {
      windowPercents[i][0] = '\0';
    }
  }

  // One SD pass for the whole visible page. The getter form is deliberate: building a
  // concatenated string here would allocate on a heap this screen is already tight on.
  struct PrewarmCtx {
    const std::string* labels;
    int count;
  } ctx{windowLabels, windowCount};
  renderer.prewarmFallbackText(
      UI_10_FONT_ID,
      [](const void* c, const uint32_t i) -> const char* {
        const auto* p = static_cast<const PrewarmCtx*>(c);
        return i < static_cast<uint32_t>(p->count) ? p->labels[i].c_str() : nullptr;
      },
      &ctx, static_cast<uint32_t>(windowCount));
}

void EpubReaderChapterSelectionActivity::buildScreen(UiScreen& screen) {
  const int total = listCount();
  if (total <= 0) return;

  fui::ListProps props{};
  props.count = static_cast<uint16_t>(total);
  props.action = ACTION_ROW;
  if (tree.isHierarchical()) {
    props.inputMask = fui::InputDefault | fui::InputPrev | fui::InputNext | fui::InputLongPress;
  }
  // Viewport first: the window has to cover the rows the sync just decided on.
  syncListViewport(screen, props);

  const int start = std::max(0, std::min(static_cast<int>(props.topIndex), total));
  // One row past the measured page: list() lays out a partial row at the bottom band
  // when one fits, and it reads its label like any other.
  const int count = std::max(0, std::min({nav.visibleRows + 1, TOC_WINDOW, total - start}));
  refreshTocWindow(start, count);

  rows.assign(static_cast<size_t>(windowCount), fui::ListItem{});
  for (int i = 0; i < windowCount; ++i) {
    rows[i].label = windowLabels[i].c_str();
    if (windowPercents[i][0] != '\0') rows[i].value = windowPercents[i];
    rows[i].actionValue = static_cast<int16_t>(start + i);
  }
  props.items = rows.data();
  props.itemsWindowFirst = static_cast<uint16_t>(start);
  props.itemsWindowCount = static_cast<uint16_t>(windowCount);
  screen.list(props);
}

void EpubReaderChapterSelectionActivity::activateIndex(const int index) {
  const int tocIdx = tree.visibleToToc(index);
  if (tocIdx < 0) return;
  const auto tocItem = epub.getTocItem(tocIdx);
  if (tocItem.spineIndex == -1) {
    if (tree.hasChildren(tocIdx)) {
      toggleVisibleRow(index);
      return;
    }
    app.clearTapFlash();
    onBackButton();
    return;
  }
  app.clearTapFlash();
  setResult(ChapterResult{tocItem.spineIndex, tocItem.anchor});
  finish();
}

void EpubReaderChapterSelectionActivity::onBackButton() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}
