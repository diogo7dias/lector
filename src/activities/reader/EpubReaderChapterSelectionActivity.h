#pragma once
#include <Epub.h>

#include <memory>
#include <string>
#include <vector>

#include "activities/UiListActivity.h"
#include "util/TocTree.h"

class EpubReaderChapterSelectionActivity final : public UiListActivity {
 public:
  explicit EpubReaderChapterSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, Epub& epub,
                                              const int currentTocIndex)
      : UiListActivity("EpubReaderChapterSelection", renderer, mappedInput, /*wantsTouchLongPress=*/true),
        epub(epub),
        currentTocIndex(currentTocIndex) {}

  void onEnter() override;
  void onExit() override;

 protected:
  int listCount() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowAction(const freeink::ui::ActionEvent& event) override;
  bool handleCustomInput() override;
  bool handleButtons() override;
  void onBackButton() override;
  ListChrome chrome() const override;
  const char* headerTitle() const override;

 private:
  Epub& epub;
  int currentTocIndex = 0;
  TocTree tree;
  int lastTapX = -1;
  bool confirmSeen = false;
  bool confirmHoldConsumed = true;

  // Visible-row cache. TOC entries are SD-backed (BookMetadataCache LUT reads) and the
  // list redraws every visible row on each repaint, so a CJK table of contents used to
  // pay one fallback-glyph SD pass per row per repaint. Materializing just the drawn
  // page and batch-prewarming its glyphs turns that into one bounded pass per page;
  // repaints inside the page stay in RAM (upstream #3071). The list reads the same
  // window through ListProps::itemsWindowFirst, so nothing outside it is ever touched.
  static constexpr int TOC_WINDOW = 24;
  int windowTocIndices[TOC_WINDOW] = {};
  std::string windowLabels[TOC_WINDOW];
  char windowPercents[TOC_WINDOW][8] = {};
  std::vector<freeink::ui::ListItem> rows;
  int windowStart = -1;
  int windowCount = 0;
  void refreshTocWindow(int start, int count);
  int toggleZoneRightX(int tocIdx) const;
  void toggleVisibleRow(int visibleIndex);
};
