#include <HalFrontlight.h>
#include <HalStorage.h>
#include <Logging.h>

#include "CrossPointSettings.h"
#include "DictionaryWordSelectActivity.h"
#include "EpubReaderActivity.h"
#include "EpubReaderBookmarksActivity.h"
#include "EpubReaderChapterSelectionActivity.h"
#include "EpubReaderFootnotesActivity.h"
#include "KOReaderAutoSync.h"
#include "KOReaderSyncActivity.h"
#include "MappedInputManager.h"
#include "NearbyPositionSyncActivity.h"
#include "QueuedTurns.h"
#include "QuoteSelectActivity.h"
#include "QuotesViewerActivity.h"
#include "ReaderMargins.h"
#include "ReaderPresetStore.h"
#include "ReaderPresetsActivity.h"
#include "ReaderUtils.h"
#include "RecentBooksStore.h"
#include "StealLookActivity.h"
#include "activities/network/NearbyFileTransferActivity.h"
#include "activities/settings/StatusBarSettingsActivity.h"
#include "activities/settings/TextSettingsActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "frontlight/FrontlightClock.h"
#include "util/BookFiling.h"
#include "util/SortesSelection.h"
#include "util/StatusBarTapCycle.h"

namespace {
bool isInReadFolder(const std::string& path) { return bookfiling::isInFolder(path, bookfiling::READ_FOLDER); }
}  // namespace

bool EpubReaderActivity::handleStatusBarTap() {
  // Under the Touch Reader Controls master switch, like every touch on the open page. Calm
  // Mode hides the bar without touching the stored prefs, so the cycle is off under it.
  if (!mappedInput.hasTouch() || SETTINGS.touchReaderControls == 0 || SETTINGS.calmMode != 0) return false;
  int tx = 0;
  int ty = 0;
  if (!mappedInput.wasScreenTapped(tx, ty)) return false;

  int viewTop = 0;
  int viewRight = 0;
  int viewBottom = 0;
  int viewLeft = 0;
  renderer.getOrientedViewableTRBL(&viewTop, &viewRight, &viewBottom, &viewLeft);
  int sbTop = 0;
  int sbBottom = 0;
  statusBarBandHeights(sbTop, sbBottom);
  const bool barVisible = statusBarOf(prefs_).textOn();
  if (!status_bar_tap::hitTestBand(renderer.getScreenHeight(), viewTop, viewBottom, sbTop, sbBottom, barVisible, ty)) {
    return false;
  }

  const auto step = status_bar_tap::nextState({prefs_.statusBarEnabled, prefs_.sbPageFormat});
  prefs_.sbPageFormat = step.next.pageFormat;
  if (step.layoutChanged) {
    applyStatusBar(step.next.enabled, prefs_.sbOffBar);
  } else {
    prefsCustom_ = true;
    writeReaderOverride(prefs_);
  }
  requestUpdate();
  return true;
}

void EpubReaderActivity::loop() {
  if (!epub) {
    // Should never happen
    finish();
    return;
  }

  if (mappedInput.isInputActive()) {
    lastInputMs = millis();
  }

  applyLinkLanding();
  rememberBookOnceRendered();
  // Auto Sync pulls once the first page is up, so the book never waits on the radio.
  if (bookRemembered && !autoPullChecked && !sortesMode) {
    autoPullChecked = true;
    if (ko_auto_sync::claimPull(epub->getPath()) && launchKOReaderSync(true)) return;
  }

  // The Quick Menu owns every button while it is up, and it MUST be offered them BEFORE
  // the latches below observe anything.
  //
  // The pop-up acts on button PRESS; the latches exist to pair a press with its release.
  // Observing first latched a press the pop-up then consumed, so on the next pass — with
  // the pop-up already closed — the trailing release reached handleBackNavigation with a
  // latched press behind it and read as a genuine Back on the page: closing the pop-up
  // sent the reader to the home screen. Confirm had the same hole, being gated by the
  // same latch, and would have reopened the reader menu.
  //
  // Handled here, a press the pop-up eats is never latched at all, and the stray-release
  // branch in handleBackNavigation swallows the trailing release exactly as it does for
  // any child screen that closes on press.
  if (quickMenu.handleInput(mappedInput, [this] { requestUpdate(); })) {
    // The pop-up painted a framed panel straight onto the page. The page repaint that
    // replaces it must be a cleanup refresh, or the frame ghosts through it.
    if (!quickMenu.isActive()) scheduleGhostCleanup();
    return;
  }

  // The toolbar owns every button and touch while it is up, offered them before the latches
  // for the same reason as the Quick Menu above: it acts on the press, and a press it ate
  // must never be latched as the reader's own.
  if (handleToolbarInput()) return;
  if (handleFootnotePopupInput()) return;

  // Must run before any early return below, so a genuine press is never missed. See
  // ReaderUtils::ButtonPressLatch: the reader acts on release, child screens close on
  // press, and an unpaired release used to throw the user out of the book.
  backLatch_.observe(mappedInput.wasPressed(MappedInputManager::Button::Back));
  confirmLatch_.observe(mappedInput.wasPressed(MappedInputManager::Button::Confirm));

  runIdleBackgroundWork();

  // End-of-Book screen reached (currentSpineIndex == spine count) means the book is
  // finished. Two independent finished-book features key off this same condition.
  const bool atEndOfBook = currentSpineIndex > 0 && currentSpineIndex >= epub->getSpineItemsCount();

  // Drop this book from the Recent Books list; if the reader then pages back into the book,
  // re-add it. So removal only sticks if the reader leaves while still on the End-of-Book
  // screen. Acts only on the transition (guarded by recentsEntryRemoved) — no per-frame writes.
  if (!sortesMode && SETTINGS.removeReadBooksFromRecents) {
    if (atEndOfBook && !recentsEntryRemoved) {
      // Only treat the book as "removed by us" if it was actually in the list, so the
      // re-add branch below doesn't insert a book the feature never removed.
      recentsEntryRemoved = RECENT_BOOKS.removeByPath(epub->getPath());
    } else if (!atEndOfBook && recentsEntryRemoved) {
      // Re-add (goes to front of the list via addBook — accepted ordering side effect).
      RECENT_BOOKS.addBook(epub->getPath(), epub->getTitle(), epub->getAuthor());
      recentsEntryRemoved = false;
    }
  }

  // Arm the move here so ANY exit path (Back, Home, file browser) relocates the book into
  // /Read/ in onExit(); paging back off the end screen disarms it (book not actually
  // finished). If removeReadBooksFromRecents also fired, RecentBooksStore::updatePath in the
  // move path becomes a safe no-op since the entry was already removed.
  if (atEndOfBook) {
    pendingReadFolderMove = !sortesMode && SETTINGS.moveFinishedToReadFolder && !isInReadFolder(epub->getPath());
  } else {
    pendingReadFolderMove = false;
  }

  if (showBookmarkMessage && (millis() - bookmarkMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showBookmarkMessage = false;
    // The banner sat over the page; clear its residue on the paint that removes it.
    scheduleGhostCleanup();
    requestUpdate();
  }

  if (showDictionaryMessage && (millis() - dictionaryMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showDictionaryMessage = false;
    scheduleGhostCleanup();
    requestUpdate();
  }

  if (showPageNotFoundMessage && (millis() - pageNotFoundMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showPageNotFoundMessage = false;
    scheduleGhostCleanup();
    requestUpdate();
  }

  // While the end screen suggestion menu is showing it owns Confirm/Back/navigation
  // input. Anything it doesn't handle (e.g. long-press Back to the file browser) falls
  // through to the regular handlers below; page turns are absorbed by the end-of-book
  // block. A Confirm release after a long-press function (bookmark/sync) fired is left
  // to the regular Confirm handler below, which consumes it via ignoreNextConfirmRelease.
  if (atEndOfBook && endOfBookOptions.menuActive() &&
      !(ignoreNextConfirmRelease && mappedInput.wasReleased(MappedInputManager::Button::Confirm))) {
    std::string openPath;
    switch (endOfBookOptions.handleMenuInput(mappedInput, &openPath)) {
      case EndOfBookOptions::Action::OpenBook:
        activityManager.goToReader(openPath);
        return;
      case EndOfBookOptions::Action::SyncProgress:
        launchKOReaderSync();
        return;
      case EndOfBookOptions::Action::ViewQuotes:
        openQuotesViewer();
        return;
      case EndOfBookOptions::Action::GoHome:
        onGoHome();
        return;
      case EndOfBookOptions::Action::LastPage:
        returnToLastPage();
        return;
      case EndOfBookOptions::Action::Redraw:
        requestUpdate();
        return;
      case EndOfBookOptions::Action::None:
        break;
    }
  }

  // Enter reader menu activity on Confirm, a bottom-edge swipe up, or a centre tap.
  //
  // With no function bound to a long press, Confirm carries exactly one action, so the
  // menu opens the instant the button goes down. With one bound the two cannot be told
  // apart until the button comes up, so the menu waits for the release, and a hold that
  // already fired its function sets ignoreNextConfirmRelease to keep that release from
  // also opening the menu.

  // Holding a word selects it: the finger may drag on to a phrase (QuoteSelectActivity),
  // and a lift without a drag looks the word up. The picker spends the contact on the lift.
  // Two fingers spread or pinched step the text size once per gesture, like the size row
  // in the light panel. The contact is suppressed so the lift neither taps nor swipes.
  int pinchX1 = 0;
  int pinchY1 = 0;
  int pinchX2 = 0;
  int pinchY2 = 0;
  if (SETTINGS.touchReaderControls != 0 && mappedInput.getTwoFingerTouch(pinchX1, pinchY1, pinchX2, pinchY2)) {
    if (edgeSlider.finish()) SETTINGS.saveToFile();
    if (!pinchGesture.isActive()) gpio.suppressTouchContact();
    const auto action = pinchGesture.update(pinchX1, pinchY1, pinchX2, pinchY2);
    if (action != ReaderPinchGesture::Action::None) {
      lightPanelStepAux(action == ReaderPinchGesture::Action::Increase ? 1 : -1);
    }
    return;
  }
  pinchGesture.reset();

  // Edge light sliders: vertical drag inside the outer 12% strips adjusts brightness
  // (left) or warmth (right) live with no Light Panel or flash; persisted once on lift.
  // Contact suppression happens on lift (not mid-drag), because InputManager::isTouchHeldAt()
  // returns false once a contact is suppressed.
  if (SETTINGS.touchReaderControls != 0 && mappedInput.hasTouch() && Frontlight.present()) {
    int edgeX = 0;
    int edgeY = 0;
    if (mappedInput.isScreenTouchHeld(edgeX, edgeY)) {
      const auto step = edgeSlider.update(edgeX, edgeY, renderer.getScreenWidth(), renderer.getScreenHeight(),
                                          Frontlight.hasColorTemperature(), Frontlight.isOn(), Frontlight.brightness(),
                                          SETTINGS.frontlightMaxBrightness, Frontlight.warmth());
      if (step.valueChanged) {
        // As the Light Panel does: a hand on the light ends a Candle Fade, and the level goes
        // to the profile in use (the night one in Night Mode), not always the day one.
        frontlight::cancelCandleFade();
        if (step.axis == ReaderEdgeSlider::Axis::Brightness) {
          SETTINGS.setActiveFrontlightBrightness(step.value);
          if (step.turnOn) {
            SETTINGS.frontlightOn = 1;
            Frontlight.setOn(true);
          }
          Frontlight.setBrightness(step.value);
          LOG_DBG("ERS", "Edge slider brightness=%u", step.value);
        } else if (step.axis == ReaderEdgeSlider::Axis::Warmth) {
          SETTINGS.setActiveFrontlightWarmth(step.value);
          Frontlight.setWarmth(step.value);
          LOG_DBG("ERS", "Edge slider warmth=%u", step.value);
        }
      }
      if (step.active) return;
    } else {
      const bool wasDragging = edgeSlider.isDragging();
      const bool shouldSave = edgeSlider.finish();
      if (wasDragging) {
        gpio.suppressTouchContact();
        if (shouldSave) {
          SETTINGS.saveToFile();
          LOG_INF("ERS", "Edge slider saved: on=%u brightness=%u warmth=%u", SETTINGS.frontlightOn,
                  SETTINGS.activeFrontlightBrightness(), SETTINGS.activeFrontlightWarmth());
        }
        return;
      }
    }
  } else if (edgeSlider.finish()) {
    SETTINGS.saveToFile();
  }

  const bool eobOwnsMenu = atEndOfBook && endOfBookOptions.menuActive();

  auto hitPageImage = [this](const int x, const int y) -> int {
    for (size_t i = 0; i < currentPageImages.size(); ++i) {
      const auto& r = currentPageImages[i].bounds;
      if (x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height) {
        return static_cast<int>(i);
      }
    }
    return -1;
  };

  int holdX = 0;
  int holdY = 0;
  if (!eobOwnsMenu && mappedInput.wasScreenLongPress(holdX, holdY, /*keepContact=*/true)) {
    const int imgIdx = hitPageImage(holdX, holdY);
    if (imgIdx >= 0) {
      gpio.suppressTouchContact();
      openImageInspector(imgIdx);
      return;
    }
    openQuoteGrab(holdX, holdY);
    return;
  }
  // Top-right corner tap toggles the page bookmark on touch boards before the general
  // page-turn zone claims the tap.
  if (SETTINGS.touchReaderControls != 0 && mappedInput.hasTouch() && !atEndOfBook && section &&
      mappedInput.wasSwipe() == MappedInputManager::SwipeDir::None) {
    int tapX = 0;
    int tapY = 0;
    if (mappedInput.wasScreenTapped(tapX, tapY) &&
        reader_touch::isBookmarkCornerTap(true, renderer.getScreenWidth(), renderer.getScreenHeight(), tapX, tapY)) {
      if (!blockSortesAction()) addBookmark();
      return;
    }
  }
  // Direct footnote tap on touch boards (X4 Pro): hit-test the current page's footnote
  // word boxes before page-turn / menu tap routing.
  if (SETTINGS.touchReaderControls != 0 && !atEndOfBook && mappedInput.hasTouch() &&
      !currentPageFootnoteBoxes.empty() && pageOnScreen.load(std::memory_order_acquire)) {
    int tapX = 0;
    int tapY = 0;
    if (mappedInput.wasScreenTapped(tapX, tapY)) {
      FootnoteEntry tappedEntry = {};
      bool hit = false;
      {
        RenderLock lock(*this);
        const int fnIdx = footnote_hit::hitTest(currentPageFootnoteBoxes.data(),
                                                static_cast<int>(currentPageFootnoteBoxes.size()), tapX, tapY);
        if (fnIdx >= 0 && fnIdx < static_cast<int>(currentPageFootnotes.size())) {
          tappedEntry = currentPageFootnotes[static_cast<size_t>(fnIdx)];
          hit = true;
        }
      }
      if (hit && openFootnotePopup(tappedEntry)) return;
    }
  }
  if (!atEndOfBook && handleStatusBarTap()) return;
  // Touch on the open page, read once per loop: a tap or swipe can turn the page or
  // open the menu. Read before the Confirm handling below so the menu opens from
  // either input on the same pass.
  const auto touch =
      ReaderUtils::detectTouchPageTurn(renderer, mappedInput, reader_touch::isRtlLanguage(epub->getLanguage().c_str()));
  if (!eobOwnsMenu && ReaderUtils::isTouchMenuGesture(renderer, mappedInput, touch.menu)) {
    openReaderMenu();
    return;
  }
  if (!touch.prev && !touch.next && !touch.menu && !currentPageImages.empty()) {
    int tapX = 0;
    int tapY = 0;
    if (mappedInput.wasScreenTapped(tapX, tapY)) {
      const int imgIdx = hitPageImage(tapX, tapY);
      if (imageDoubleTap.recordTap(millis(), tapX, tapY, imgIdx)) {
        openImageInspector(imgIdx);
        return;
      }
    }
  }

  const bool confirmHasHold = SETTINGS.longPressMenuFunction != CrossPointSettings::LP_MENU_DISABLED;
  const bool confirmEdge =
      !eobOwnsMenu &&
      (confirmHasHold ? confirmLatch_.release(mappedInput.wasReleased(MappedInputManager::Button::Confirm))
                      : mappedInput.wasPressed(MappedInputManager::Button::Confirm));
  if (confirmEdge) {
    if (ignoreNextConfirmRelease) {
      ignoreNextConfirmRelease = false;
    } else {
      openReaderMenu();
    }
  }

  // Long-press Confirm runs the user-selected function (SETTINGS.longPressMenuFunction).
  //
  // confirmLatch_.seen gates this for the same reason it gates the release above: the
  // hold must have STARTED here. Popups act on the press (OptionPopup, and so every
  // ConfirmationActivity), so confirming one hands this activity a button that is still
  // held, with a held-time already past the threshold. Without this check, confirming
  // "Delete wallpaper?" from the reader menu ran the bound long-press function the moment
  // the reader resumed -- which, on the default KOSync binding, silently started WiFi and
  // a sync the user never asked for. An inherited hold is now ignored until the button is
  // released and pressed again inside the reader.
  if (confirmLatch_.seen && mappedInput.isPressed(MappedInputManager::Button::Confirm)) {
    // KOSync asks for a longer hold (~1s) than the others (~0.4s): it starts WiFi, so an
    // accidental brush must not trigger it. A function that declines (KOSync without
    // credentials) leaves the release alone, so the normal reader menu still opens.
    const unsigned long holdThreshold = (SETTINGS.longPressMenuFunction == CrossPointSettings::LP_MENU_KOSYNC)
                                            ? ReaderUtils::GO_HOME_MS
                                            : ReaderUtils::BOOKMARK_HOLD_MS;
    if (SETTINGS.longPressMenuFunction != CrossPointSettings::LP_MENU_DISABLED &&
        mappedInput.getHeldTime() >= holdThreshold && activityManager.runBoundAction(SETTINGS.longPressMenuFunction)) {
      ignoreNextConfirmRelease = true;  // suppress the menu on the release that follows
      return;
    }
  }

  if (sortesMode && !mappedInput.wasBackGesture() &&
      backLatch_.release(mappedInput.wasReleased(MappedInputManager::Button::Back))) {
    onGoHome();
    return;
  }

  // Short press Back restores position when viewing a footnote (takes priority over navigation)
  if (footnoteDepth > 0 && mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() < ReaderUtils::GO_BACK_OR_HOME_MS) {
    restoreSavedPosition();
    return;
  }

  if (ReaderUtils::handleBackNavigation(mappedInput, activityManager, epub ? epub->getPath().c_str() : "",
                                        backLatch_)) {
    return;
  }

  // auto [prevTriggered, nextTriggered] = ReaderUtils::detectPageTurn(mappedInput);

  auto [prevTriggered, nextTriggered] = ReaderUtils::detectPageTurn(mappedInput);
  prevTriggered = prevTriggered || touch.prev;
  nextTriggered = nextTriggered || touch.next;
  if (!prevTriggered && !nextTriggered) {
    applyQueuedTurns();
    return;
  }

  // At end of the book with no suggestion menu, forward button goes home and back
  // button returns to last page
  if (currentSpineIndex > 0 && currentSpineIndex >= epub->getSpineItemsCount()) {
    if (endOfBookOptions.menuActive()) {
      // Selection movement was handled above; absorb leftover page-turn triggers so
      // e.g. "previous" at the top of the list doesn't jump back into the book
      return;
    }
    if (nextTriggered) {
      onGoHome();
    } else {
      returnToLastPage();
    }
    return;
  }

  // Screenshot is Power plus Down together; neither half should also turn a page.
  if (gpio.wasReleased(HalGPIO::BTN_POWER) && gpio.wasReleased(HalGPIO::BTN_DOWN)) {
    return;
  }

  // No current section, attempt to rerender the book
  if (!section) {
    requestUpdate();
    return;
  }

  queuedTurns = queueTurn(queuedTurns, !prevTriggered);
  applyQueuedTurns();
}
