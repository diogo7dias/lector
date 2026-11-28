#include "EpubReaderMenuActivity.h"

#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <I18n.h>

#include <algorithm>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "ReaderUtils.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "frontlight/ApplyFrontlightSetting.h"
#include "util/HoldRepeat.h"

namespace fui = freeink::ui;

EpubReaderMenuActivity::EpubReaderMenuActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                               const Context& context)
    : UiListActivity("EpubReaderMenu", renderer, mappedInput),
      items(flatten(buildTabs(context))),
      title(context.title),
      author(context.author),
      chapterName(context.chapterName),
      pendingOrientation(context.currentOrientation),
      selectedParagraphNumbering(context.paragraphNumbering),
      selectedParagraphNumberSize(context.paragraphNumberSize),
      selectedParagraphNumberPlace(context.paragraphNumberPlace),
      selectedPaperbackBody(context.paperbackBody),
      selectedPaperbackStatus(context.paperbackStatus),
      selectedStatusBar(context.statusBar),
      selectedProgressBar(context.progressBar),
      openOn(context.openOn),
      currentPage(context.currentPage),
      totalPages(context.totalPages),
      bookProgressPercent(context.bookProgressPercent) {}

MenuResult EpubReaderMenuActivity::resultFor(const int action) const {
  MenuResult r;
  r.action = action;
  r.orientation = pendingOrientation;
  r.paragraphNumbering = selectedParagraphNumbering;
  r.paragraphNumberSize = selectedParagraphNumberSize;
  r.paragraphNumberPlace = selectedParagraphNumberPlace;
  r.paperbackBody = selectedPaperbackBody;
  r.paperbackStatus = selectedPaperbackStatus;
  r.statusBar = selectedStatusBar;
  r.progressBar = selectedProgressBar;
  r.holdFunction = firedHoldFunction;
  return r;
}

// Section label first, then that section's rows. A section that built no rows
// contributes nothing at all, heading included.
std::vector<EpubReaderMenuActivity::MenuItem> EpubReaderMenuActivity::flatten(const std::vector<TabPage>& pages) {
  std::vector<MenuItem> flat;
  size_t count = 0;
  for (const auto& page : pages) count += page.items.empty() ? 0 : page.items.size() + 1;
  flat.reserve(count + 1);  // one conditional Progress Bar row can arrive in place
  for (const auto& page : pages) {
    if (page.items.empty()) continue;
    flat.push_back(MenuItem::Header(page.labelId));
    flat.insert(flat.end(), page.items.begin(), page.items.end());
  }
  return flat;
}

std::vector<EpubReaderMenuActivity::TabPage> EpubReaderMenuActivity::buildTabs(const Context& context) {
  const bool hasFootnotes = context.hasFootnotes;
  const bool hasImages = context.hasImages;
  const bool hasBookmarks = context.hasBookmarks;
  const bool hasReaderOverride = context.hasReaderOverride;
  const uint8_t paragraphNumbering = context.paragraphNumbering;
  const uint8_t statusBar = context.statusBar;
  const bool hasSleepWallpaper = context.hasSleepWallpaper;
  const bool wallpaperFavorited = context.wallpaperFavorited;
  const bool wallpaperPausable = context.wallpaperPausable;
  const bool hasQuotes = context.hasQuotes;
  const bool hasReturn = context.hasReturn;
  const bool hasForward = context.hasForward;
  // Reserve every tab this menu can ever have, so no push_back below can reallocate.
  // That matters: page() hands back a reference INTO the vector, and a reallocation
  // would dangle it. Raise this with any new tab. (Each reference also dies at the end
  // of its own block, before the next page() call, so the two guards are independent.)
  std::vector<TabPage> pages;
  pages.reserve(5);
  // Each tab is appended and then filled in place, so its rows are pushed straight into
  // their final home rather than built in a temporary and copied.
  const auto page = [&pages](Tab tab, StrId label) -> std::vector<MenuItem>& {
    pages.push_back({tab, label, {}, 0});
    return pages.back().items;
  };

  // Appends a group of rows. Groups have no labels on screen; they only keep related
  // rows together in the code.
  const auto group = [](std::vector<MenuItem>& items, std::vector<MenuItem> members) {
    for (auto& member : members) items.push_back(member);
  };

  // Look comes first in the list. Keep the common per-book controls first and use the tab
  // label as the only heading: nested section headers spend a full screen row each.
  {
    auto& items = page(Tab::Look, StrId::STR_SEC_LOOK);
    items.push_back({MenuAction::READER_SETTINGS, StrId::STR_READER_SETTINGS});
    if (hasReaderOverride) {
      items.push_back({MenuAction::RESET_READER_SETTINGS, StrId::STR_RESET_READER_SETTINGS});
    }
    items.push_back({MenuAction::TOGGLE_STATUS_BAR, StrId::STR_STATUS_BAR});
    if (!statusBar) {
      items.push_back({MenuAction::TOGGLE_PROGRESS_BAR, StrId::STR_PROGRESS_BAR});
    }
    items.push_back({MenuAction::CUSTOMISE_STATUS_BAR, StrId::STR_CUSTOMISE_STATUS_BAR});
    items.push_back({MenuAction::STEAL_LOOK, StrId::STR_STEAL_LOOK});
    items.push_back({MenuAction::READING_THEMES, StrId::STR_READING_THEMES});
    items.push_back({MenuAction::TOGGLE_PAPERBACK_LOOK, StrId::STR_PAPERBACK_LOOK});
    items.push_back({MenuAction::TOGGLE_PAPERBACK_STATUS, StrId::STR_PAPERBACK_STATUS});
    items.push_back({MenuAction::TOGGLE_PARAGRAPH_NUMBERS, StrId::STR_PARAGRAPH_NUMBERS});
    if (paragraphNumbering != CrossPointSettings::PARA_NUM_OFF) {
      items.push_back({MenuAction::TOGGLE_PARAGRAPH_NUM_SIZE, StrId::STR_PARAGRAPH_NUMBER_SIZE});
      items.push_back({MenuAction::TOGGLE_PARAGRAPH_NUM_PLACE, StrId::STR_PARAGRAPH_NUMBER_PLACE});
    }
    items.push_back({MenuAction::ROTATE_SCREEN, StrId::STR_ORIENTATION});
    items.push_back({MenuAction::NIGHT_MODE, StrId::STR_NIGHT_MODE});
    if (Frontlight.present()) items.push_back({MenuAction::FRONTLIGHT, StrId::STR_FRONTLIGHT});
  }

  // --- Navigate: everything that moves the reading position ---------------------
  {
    auto& items = page(Tab::Navigate, StrId::STR_SEC_NAVIGATE);
    std::vector<MenuItem> position{{MenuAction::SELECT_CHAPTER, StrId::STR_SELECT_CHAPTER},
                                   {MenuAction::GO_TO_PERCENT, StrId::STR_GO_TO_PERCENT},
                                   {MenuAction::GO_TO_PAGE, StrId::STR_GO_TO_PAGE}};
    position.reserve(6);  // chapter, percentage, page, Return, Forward and paragraph
    if (hasReturn) position.push_back({MenuAction::RETURN, StrId::STR_RETURN});
    if (hasForward) position.push_back({MenuAction::FORWARD, StrId::STR_FORWARD});
    // Jump to a paragraph number — only meaningful when this book shows paragraph
    // numbers. Toggle numbering on, reopen the menu, and this row appears.
    if (paragraphNumbering != CrossPointSettings::PARA_NUM_OFF) {
      position.push_back({MenuAction::GO_TO_PARAGRAPH, StrId::STR_GO_TO_PARAGRAPH});
    }
    group(items, std::move(position));

    std::vector<MenuItem> marks;
    if (hasBookmarks) {
      marks.push_back({MenuAction::BOOKMARKS, StrId::STR_BOOKMARKS});
    }
    marks.push_back({MenuAction::TOGGLE_BOOKMARK, StrId::STR_TOGGLE_BOOKMARK});
    if (hasFootnotes) {
      marks.push_back({MenuAction::FOOTNOTES, StrId::STR_FOOTNOTES});
    }
    if (hasImages) {
      marks.push_back({MenuAction::INSPECT_IMAGE, StrId::STR_INSPECT_IMAGE});
    }
    group(items, std::move(marks));

    group(items, {{MenuAction::SEARCH_IN_BOOK, StrId::STR_SEARCH_IN_BOOK}});
  }

  // --- This Book: what the book says about itself, and what you take out of it ---
  {
    auto& items = page(Tab::ThisBook, StrId::STR_SEC_THIS_BOOK);
    group(items, {{MenuAction::DICTIONARY, StrId::STR_LOOKUP}});

    std::vector<MenuItem> quotes{{MenuAction::GRAB_QUOTE, StrId::STR_GRAB_QUOTE}};
    // Reading the quotes back only makes sense once this book has a sidecar to read;
    // the caller checks for the file so this stays free of storage access.
    if (hasQuotes) {
      quotes.push_back({MenuAction::VIEW_QUOTES, StrId::STR_VIEW_QUOTES});
    }
    group(items, std::move(quotes));

    // Undoing the open belongs with the book itself, not with the device tools, and both
    // rows sit last because they are the ones that leave the book. Deleting is the harder
    // version of removing: removing only unfiles the book, this erases the file. It asks
    // for confirmation before doing anything.
    group(items, {{MenuAction::REMOVE_FROM_RECENTS, StrId::STR_REMOVE_THIS_BOOK},
                  {MenuAction::DELETE_BOOK, StrId::STR_DELETE_BOOK}});
  }

  // --- Sleep Screen: triage for the wallpaper the lock screen just showed -------
  // The whole tab is absent when the last sleep screen was not a wallpaper, or the file
  // has since left the card. "Pause" is offered only for a wallpaper in a folder it can
  // move out of.
  if (hasSleepWallpaper) {
    auto& items = page(Tab::Sleep, StrId::STR_SEC_SLEEP_SCREEN);
    items.push_back({MenuAction::WALLPAPER_FAVORITE,
                     wallpaperFavorited ? StrId::STR_UNFAVORITE_WALLPAPER : StrId::STR_FAVORITE_WALLPAPER});
    if (wallpaperPausable) {
      items.push_back({MenuAction::WALLPAPER_PAUSE, StrId::STR_PAUSE_WALLPAPER});
      // Holding only means something for a rotating folder; a fixed /sleep.pxc
      // shows the same image every night whatever this says.
      items.push_back({MenuAction::WALLPAPER_HOLD, SETTINGS.wallpaperRotationPaused
                                                       ? StrId::STR_RESUME_WALLPAPER_ROTATION
                                                       : StrId::STR_HOLD_THIS_WALLPAPER});
    }
    // Last of the wallpaper rows, because it is the destructive one and this tab is the
    // one the menu opens on — a stray press should not land on it.
    items.push_back({MenuAction::WALLPAPER_DELETE, StrId::STR_DELETE_WALLPAPER});
  }

  // --- Device: everything that is not about this book ---------------------------
  {
    auto& items = page(Tab::Device, StrId::STR_SEC_DEVICE);
    group(items, {{MenuAction::NEARBY_SYNC, StrId::STR_NEARBY_SYNC},
                  {MenuAction::SCREENSHOT, StrId::STR_SCREENSHOT_BUTTON},
                  {MenuAction::DISPLAY_QR, StrId::STR_DISPLAY_QR},
                  {MenuAction::SYNC, StrId::STR_SYNC_PROGRESS},
                  {MenuAction::NEARBY_SEND_BOOK, StrId::STR_NEARBY_SEND_FILE}});
    group(items, {{MenuAction::DELETE_CACHE, StrId::STR_DELETE_CACHE}});
    group(items, {{MenuAction::GO_HOME, StrId::STR_GO_HOME_BUTTON}});
  }

  return pages;
}

void EpubReaderMenuActivity::syncProgressBarRow() {
  const auto bar = std::find_if(items.begin(), items.end(),
                                [](const MenuItem& m) { return m.action == MenuAction::TOGGLE_STATUS_BAR; });
  if (bar == items.end()) return;
  const auto next = bar + 1;
  const bool present = next != items.end() && next->action == MenuAction::TOGGLE_PROGRESS_BAR;
  if (!selectedStatusBar && !present) {
    items.insert(next, MenuItem{MenuAction::TOGGLE_PROGRESS_BAR, StrId::STR_PROGRESS_BAR});
  } else if (selectedStatusBar && present) {
    items.erase(next);
  }
}

void EpubReaderMenuActivity::updateRows() {
  rows.resize(items.size());  // capacity for the conditional row was reserved on entry
  for (size_t i = 0; i < items.size(); ++i) {
    rows[i] = fui::ListItem{};
    rows[i].label = I18N.get(items[i].labelId);
    rows[i].value = rowValue(static_cast<int>(i));
    rows[i].isHeader = items[i].isHeader;
  }
}

void EpubReaderMenuActivity::focusRow(const int index) {
  {
    RenderLock lock(*this);
    const int previousHeader = sections.expandedHeader;
    const int selected = sections.focus(rows.data(), static_cast<int>(rows.size()), index);
    if (selected < 0) return;
    // Published touch indexes belong to the old layout until renderUi() rebuilds it.
    // Section layout shifts cover large bands of text; run a HALF cleanup to prevent ghosts.
    if (previousHeader != sections.expandedHeader) {
      closeRouting();
      requestCleanPaint();
    }
    nav.selected = selected;
    nav.drawnRows = 0;  // the old viewport may contain rows that just disappeared
    nav.follow(listCount());
  }
  requestUpdate();
}

void EpubReaderMenuActivity::onEnter() {
  // Storage is allocated before the base starts rendering. Navigation and drawing
  // borrow it, including the one row Status Bar can insert during this visit.
  rows.reserve(items.size() + 1);
  updateRows();
  sections.expandedHeader = -1;
  UiListActivity::onEnter();
  {
    RenderLock lock(*this);
    // Open on Sleep Screen. That tab is not there tonight when there is no wallpaper to
    // act on, so fall back to Navigate, and failing that to the first heading.
    const auto headerFor = [this](const StrId label) {
      for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        if (items[i].isHeader && items[i].labelId == label) return i;
      }
      return -1;
    };
    int first = headerFor(StrId::STR_SEC_SLEEP_SCREEN);
    if (first < 0) first = headerFor(StrId::STR_SEC_NAVIGATE);
    if (first < 0) {
      first = 0;
      while (first < static_cast<int>(items.size()) && !items[first].isHeader) ++first;
    }
    if (first < static_cast<int>(items.size())) {
      sections.expandedHeader = first;
      landingHeader = first;
      nav.reset(sections.visibleIndex(rows.data(), items.size(), first));
    } else {
      nav.reset(0);
    }
    // Back from a row's screen: that row, inside its open tab. A row gone since (the last
    // bookmark deleted) leaves the usual landing.
    for (int i = 0; openOn != MenuAction::SECTION_HEADER && i < static_cast<int>(items.size()); ++i) {
      if (items[i].isHeader || items[i].action != openOn) continue;
      sections.expandedHeader = sections.headerFor(rows.data(), i);
      nav.reset(sections.visibleIndex(rows.data(), static_cast<int>(items.size()), i));
      break;
    }
  }
  requestUpdate();
}

void EpubReaderMenuActivity::onExit() {
  UiListActivity::onExit();
  rows.clear();
}

void EpubReaderMenuActivity::closeCancelled(const bool cancelled) {
  ActivityResult result;
  result.isCancelled = cancelled;
  result.data = resultFor(-1);
  setResult(std::move(result));
  finish();
}

bool EpubReaderMenuActivity::handleCustomInput() {
  // The pop-up also swallows the release of the press that closed it.
  if (optionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return true;

  // Menu Hold: holding Confirm anywhere in the menu runs the bound function instead of
  // activating the highlighted row. Every one of those functions needs the reader's page,
  // which this activity does not have, so the hold only reports itself and closes; the
  // reader runs the function when it takes the result back.
  //
  // No row was chosen, and the reader runs the hold before any row action, applying the
  // live toggles either way. Not reported as cancelled: that would read as Back, and bring
  // back whatever this menu was opened from (MenuReturn).
  //
  // Closing on the press (not the release) is what keeps the tap path untouched: the row
  // still activates on release, and the release that follows this hold lands in the
  // reader, whose ButtonPressLatch drops it because that press was never seen there.
  if (SETTINGS.menuHoldFunction != CrossPointSettings::LP_MENU_DISABLED) {
    // Timed from a press this activity actually SAW, never from a button that merely
    // happens to be down. Returning from a sub-screen (chapter list, confirmation) can
    // hand the menu a Confirm that is still held with the threshold already passed;
    // measuring that would fire the bound function the instant the menu came back.
    if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      confirmHoldStart = millis();
    }
    if (confirmHoldStart != 0 && mappedInput.isPressed(MappedInputManager::Button::Confirm)) {
      if (millis() - confirmHoldStart >= ReaderUtils::BOOKMARK_HOLD_MS) {
        firedHoldFunction = SETTINGS.menuHoldFunction;
        closeCancelled(false);
        return true;
      }
    } else if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) {
      confirmHoldStart = 0;
    }
  }
  return false;
}

bool EpubReaderMenuActivity::handleButtons() {
  // Back first collapses to the open header; a second Back leaves the menu. The landing tab
  // is open without the reader asking, so Back from it leaves at once: one Back from the
  // menu as it opened still returns to the page.
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    int header = -1;
    if (sections.expandedHeader != landingHeader) {
      RenderLock lock(*this);
      header = sections.collapse(rows.data(), static_cast<int>(rows.size()));
      if (header >= 0) {
        closeRouting();
        requestCleanPaint();
        nav.selected = header;
        nav.drawnRows = 0;
        nav.follow(listCount());
      }
    }
    if (header >= 0)
      requestUpdate();
    else
      closeCancelled();
    return true;
  }

  // With a function bound to the menu hold, Confirm carries two actions and cannot be
  // resolved until the button comes up. With nothing bound there is nothing to tell
  // apart, so the row activates the instant Confirm goes down.
  const bool confirmHasHold = SETTINGS.menuHoldFunction != CrossPointSettings::LP_MENU_DISABLED;
  if (confirmHasHold ? mappedInput.wasReleased(MappedInputManager::Button::Confirm)
                     : mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    activateIndex(nav.selected);
    return true;
  }
  return false;
}

void EpubReaderMenuActivity::navigateButtons() {
  buttonNavigator.onNextStep([this] { focusRow(ButtonNavigator::nextIndex(nav.selected, listCount())); });
  buttonNavigator.onPreviousStep([this] { focusRow(ButtonNavigator::previousIndex(nav.selected, listCount())); });
  // A hold ramps through rows and stops at the ends, like every other list.
  buttonNavigator.onNextContinuous([this] {
    focusRow(ButtonNavigator::heldIndex(nav.selected, listCount(), holdRepeatStep(buttonNavigator.repeats())));
  });
  buttonNavigator.onPreviousContinuous([this] {
    focusRow(ButtonNavigator::heldIndex(nav.selected, listCount(), -holdRepeatStep(buttonNavigator.repeats())));
  });
}

bool EpubReaderMenuActivity::needsConfirmTap(const freeink::ui::ActionEvent& event) const {
  if (event.action != ACTION_ROW) return false;
  const int index = sections.itemIndex(rows.data(), static_cast<int>(rows.size()), event.value);
  return index >= 0 && items[index].action == MenuAction::DELETE_CACHE;
}

void EpubReaderMenuActivity::activateIndex(const int visibleIndex) {
  const int index = sections.itemIndex(rows.data(), static_cast<int>(rows.size()), visibleIndex);
  if (index < 0) return;
  app.clearTapFlash();
  if (items[index].isHeader) {
    focusRow(visibleIndex);
    return;
  }
  {
    RenderLock lock(*this);
    nav.selected = visibleIndex;
  }
  const auto selectedAction = items[index].action;
  if (selectedAction == MenuAction::ROTATE_SCREEN) {
    optionPopup.show(StrId::STR_ORIENTATION, orientationLabels.data(), static_cast<int>(orientationLabels.size()),
                     pendingOrientation, [this](int idx) {
                       pendingOrientation = idx;
                       requestUpdate();
                     });
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::TOGGLE_PARAGRAPH_NUMBERS) {
    // Cycle Off / Per Chapter in place; applied by the reader on exit.
    selectedParagraphNumbering = (selectedParagraphNumbering + 1) % CrossPointSettings::PARAGRAPH_NUMBERING_COUNT;
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::TOGGLE_PARAGRAPH_NUM_SIZE) {
    // Cycle Small / Medium / Large in place; applied by the reader on exit, like the row above.
    selectedParagraphNumberSize = (selectedParagraphNumberSize + 1) % CrossPointSettings::PARAGRAPH_NUMBER_SIZE_COUNT;
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::TOGGLE_PARAGRAPH_NUM_PLACE) {
    selectedParagraphNumberPlace =
        (selectedParagraphNumberPlace + 1) % CrossPointSettings::PARAGRAPH_NUMBER_PLACE_COUNT;
    requestUpdate();
    return;
  }

  // Paperback Look toggles: flip in place (like the rows above) and keep the menu
  // open so the ON/OFF label updates like a checkbox; the reader applies them on exit.
  if (selectedAction == MenuAction::TOGGLE_PAPERBACK_LOOK) {
    selectedPaperbackBody = (selectedPaperbackBody + 1) % 3;  // Off / On / Bolder
    requestUpdate();
    return;
  }
  if (selectedAction == MenuAction::TOGGLE_PAPERBACK_STATUS) {
    selectedPaperbackStatus = selectedPaperbackStatus ? 0 : 1;
    requestUpdate();
    return;
  }
  if (selectedAction == MenuAction::TOGGLE_STATUS_BAR) {
    {
      RenderLock lock(*this);
      selectedStatusBar = selectedStatusBar ? 0 : 1;
      // This insertion is after the focused row and its header: both stay valid.
      syncProgressBarRow();
      updateRows();
      closeRouting();
    }
    requestUpdate();
    return;
  }
  if (selectedAction == MenuAction::TOGGLE_PROGRESS_BAR) {
    // Cycle Off / Slim / Medium / Fat in place; the reader applies it on exit.
    selectedProgressBar = (selectedProgressBar + 1) % CrossPointSettings::STATUS_BAR_OFF_BAR_COUNT;
    requestUpdate();
    return;
  }

  // Night mode and the frontlight flip in place, like the toggles above: the page they
  // change is under the menu, and the value in the row says what happened.
  if (selectedAction == MenuAction::NIGHT_MODE) {
    SETTINGS.screenInverted = SETTINGS.screenInverted ? 0 : 1;
    applyFrontlightSetting(&CrossPointSettings::screenInverted);
    SETTINGS.saveToFile();
    requestUpdate();
    return;
  }
  if (selectedAction == MenuAction::FRONTLIGHT) {
    SETTINGS.frontlightOn = Frontlight.isOn() ? 0 : 1;
    applyFrontlightSetting(&CrossPointSettings::frontlightOn);
    SETTINGS.saveToFile();
    requestUpdate();
    return;
  }

  // Favouriting is handed to the reader like every other action, and the reader queues
  // the card work rather than waiting for it. Nothing happens here, deliberately: an
  // in-place label flip costs a menu redraw, and leaving the menu already costs a page
  // repaint, so doing both pays two panel refreshes for one press. Falling straight
  // through pays one. The row label is right the next time the menu opens because the
  // reader moves APP_STATE to the new name before it returns.

  setResult(resultFor(static_cast<int>(selectedAction)));
  finish();
}

const char* EpubReaderMenuActivity::rowValue(const int index) const {
  switch (items[index].action) {
    case MenuAction::ROTATE_SCREEN:
      return I18N.get(orientationLabels[pendingOrientation]);
    case MenuAction::TOGGLE_PARAGRAPH_NUMBERS:
      return I18N.get(paragraphNumLabels[selectedParagraphNumbering % paragraphNumLabels.size()]);
    case MenuAction::TOGGLE_PARAGRAPH_NUM_SIZE:
      return I18N.get(paragraphNumSizeLabels[selectedParagraphNumberSize % paragraphNumSizeLabels.size()]);
    case MenuAction::TOGGLE_PARAGRAPH_NUM_PLACE:
      return I18N.get(paragraphNumPlaceLabels[selectedParagraphNumberPlace % paragraphNumPlaceLabels.size()]);
    case MenuAction::TOGGLE_PAPERBACK_LOOK:
      return I18N.get(selectedPaperbackBody > 1   ? StrId::STR_BOLDER
                      : selectedPaperbackBody > 0 ? StrId::STR_STATE_ON
                                                  : StrId::STR_STATE_OFF);
    case MenuAction::TOGGLE_PAPERBACK_STATUS:
      return I18N.get(selectedPaperbackStatus ? StrId::STR_STATE_ON : StrId::STR_STATE_OFF);
    case MenuAction::NIGHT_MODE:
      return I18N.get(SETTINGS.screenInverted ? StrId::STR_STATE_ON : StrId::STR_STATE_OFF);
    case MenuAction::FRONTLIGHT:
      return I18N.get(Frontlight.isOn() ? StrId::STR_STATE_ON : StrId::STR_STATE_OFF);
    case MenuAction::TOGGLE_STATUS_BAR:
      return I18N.get(selectedStatusBar ? StrId::STR_STATE_ON : StrId::STR_STATE_OFF);
    case MenuAction::TOGGLE_PROGRESS_BAR:
      return I18N.get(progressBarLabels[selectedProgressBar % progressBarLabels.size()]);
    default:
      return nullptr;
  }
}

ListChrome EpubReaderMenuActivity::chrome() const {
  // The book block: title, "by author", chapter, progress. Each is one logical line
  // that the chrome painter wraps over as many screen lines as it needs, in the one UI
  // face, never cut. No title band above it: the block starts flush at the top of the
  // menu, in the padding every screen keeps clear of the panel edge.
  headerBlock.clear();
  headerBlock.push_back(title);
  if (!author.empty()) headerBlock.push_back(std::string(tr(STR_BY_PREFIX)) + author);
  if (!chapterName.empty()) headerBlock.push_back(chapterName);
  // Progress summary: "Pages: <page>/<pages>  |  Book: <pct>%". Both halves
  // carry a label so neither reads as a bare number.
  std::string progressLine;
  if (totalPages > 0) {
    progressLine =
        std::string(tr(STR_PAGES_PREFIX)) + std::to_string(currentPage) + "/" + std::to_string(totalPages) + "  |  ";
  }
  progressLine += std::string(tr(STR_BOOK_PREFIX)) + std::to_string(bookProgressPercent) + "%";
  headerBlock.push_back(progressLine);

  ListChrome chrome;
  chrome.title = nullptr;
  for (size_t i = 0; i < headerBlock.size() && i < ListChrome::MAX_HEADER_LINES; ++i) {
    chrome.headerLines[i] = headerBlock[i].c_str();
  }
  return chrome;
}

void EpubReaderMenuActivity::buildScreen(UiScreen& screen) {
  // Navigation reads the header flags too; only values change during drawing.
  for (size_t i = 0; i < rows.size(); ++i) rows[i].value = rowValue(static_cast<int>(i));

  fui::ListProps props{};
  props.items = rows.data();
  props.count = static_cast<uint16_t>(rows.size());
  props.sections = &sections;
  props.action = ACTION_ROW;
  syncListViewport(screen, props);
  screen.list(props);
}

bool EpubReaderMenuActivity::drawOverlay() {
  // Drawn over the finished list, so the popup reads as sitting on it.
  return optionPopup.processRender(renderer, mappedInput);
}
