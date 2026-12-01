#include "DictionaryWordSelectActivity.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <Memory.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "CrossPointSettings.h"
#include "DictionaryDefinitionActivity.h"
#include "components/ListChrome.h"
#include "components/UITheme.h"
#include "util/DictionaryFailure.h"

namespace {

constexpr unsigned long POPUP_DURATION_MS = 1500;
// Holding Left/Right walks through words: first repeat after START, then one per INTERVAL.
constexpr unsigned long WORD_REPEAT_START_MS = 500;
constexpr unsigned long WORD_REPEAT_INTERVAL_MS = 500;

}  // namespace

void DictionaryWordSelectActivity::onEnter() {
  Activity::onEnter();
  // No null check: a failed allocation just disables the differential
  // fast path (drawHighlightWithSnapshot skips the read), keeping the
  // full-repaint path as the fallback.
  if (!defCtx.autoLookup) {
    snapshot = makeUniqueNoThrow<uint8_t[]>(SNAPSHOT_CAPACITY);
  }
  if (page) {
    rowCount = extractPageWords(renderer, *page, marginLeft, marginTop, fontId, /*selectableOnly=*/true, words);
  }
  if (!words.empty()) {
    if (defCtx.initialWord >= 0 && defCtx.initialWord < static_cast<int>(words.size())) {
      selected = defCtx.initialWord;
    } else {
      // Start on the middle row's word nearest mid-screen instead of top-left:
      // any word on the page is then at most half a page of moves away.
      const int initial = closestInRow(words, rowCount / 2, renderer.getScreenWidth() / 2);
      if (initial >= 0) selected = initial;
    }
    if (defCtx.autoLookup) {
      pendingAutoLookup = true;
      return;
    }
  }
  requestUpdate();
}

int DictionaryWordSelectActivity::wordAt(const int x, const int y) const { return findWordAt(words, x, y); }

void DictionaryWordSelectActivity::moveVertical(const int direction) {
  const PageWord& current = words[selected];
  const int targetRow = static_cast<int>(current.row) + direction;
  if (targetRow < 0 || targetRow >= static_cast<int>(rowCount)) return;

  const int best = closestInRow(words, static_cast<uint16_t>(targetRow), current.x + current.width / 2);
  if (best >= 0 && best != selected) {
    selected = best;
    requestUpdate();
  }
}

void DictionaryWordSelectActivity::performLookup() {
  popup = Popup::Busy;
  std::string definition;
  std::string headword;
  dict_failure::Message message;
  const auto showBusy = [](void* ctx, const StrId id) {
    auto* self = static_cast<DictionaryWordSelectActivity*>(ctx);
    self->popupMsg = id;
    self->requestUpdateAndWait();  // paint the page + busy popup before blocking on SD
  };
  const bool found =
      dict_failure::lookUpWithFallbacks(dict, SETTINGS.dictionaryName, SETTINGS.dictionaryFallback != 0,
                                        words[selected].text(), definition, headword, message, showBusy, this);

  if (found) {
    popup = Popup::None;
    // Release the 4 KB snapshot while stacked under a child definition so
    // nested lookups do not pin unused buffers on the C3 heap.
    snapshot.reset();
    snapshotIdx = -1;
    startActivityForResult(
        std::make_unique<DictionaryDefinitionActivity>(
            renderer, mappedInput, std::move(headword), std::move(definition), dict.definitionsAreHtml(),
            /*readingSurface=*/true, /*coverPath=*/std::string{},
            DictionaryDefinitionActivity::VocabContext{words[selected].text(), bookTitle, true}, defCtx.lookupDepth),
        [this](const ActivityResult&) {
          if (defCtx.autoLookup) {
            finish();
            return;
          }
          requestUpdate();
        });
    return;
  }
  popup = message.isError ? Popup::Error : Popup::NotFound;
  popupMsg = message.id;
  popupTime = millis();
  requestUpdate();
}

void DictionaryWordSelectActivity::loop() {
  if (pendingAutoLookup) {
    pendingAutoLookup = false;
    performLookup();
    return;
  }

  if (popup == Popup::NotFound || popup == Popup::Error) {
    if (millis() - popupTime >= POPUP_DURATION_MS || mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      if (defCtx.autoLookup) {
        finish();
        return;
      }
      popup = Popup::None;
      requestUpdate();
    }
    return;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm) && !words.empty()) {
    performLookup();
    return;
  }

  if (words.empty()) return;

  // Touch: a touch-down moves the highlight to the touched word (differential
  // repaint), a tap on a word selects and looks it up in one go.
  int tx = 0;
  int ty = 0;
  if (mappedInput.wasScreenTouchDown(tx, ty)) {
    const int hit = wordAt(tx, ty);
    if (hit >= 0 && hit != selected) {
      selected = hit;
      requestUpdate();
    }
    return;
  }
  if (mappedInput.wasScreenTapped(tx, ty)) {
    const int hit = wordAt(tx, ty);
    if (hit >= 0) {
      selected = hit;
      performLookup();
    }
    return;
  }

  const bool hasNextWord = selected + 1 < static_cast<int>(words.size());
  const unsigned long now = millis();
  const bool repeat =
      mappedInput.getHeldTime() >= WORD_REPEAT_START_MS && now - lastHorizontalMoveTime >= WORD_REPEAT_INTERVAL_MS;
  const bool moveLeft = mappedInput.wasPressed(MappedInputManager::Button::ScreenLeft) ||
                        (repeat && mappedInput.isPressed(MappedInputManager::Button::ScreenLeft));
  const bool moveRight = mappedInput.wasPressed(MappedInputManager::Button::ScreenRight) ||
                         (repeat && mappedInput.isPressed(MappedInputManager::Button::ScreenRight));
  if (moveLeft && selected > 0) {
    selected--;
    lastHorizontalMoveTime = now;
    requestUpdate();
  } else if (moveRight && hasNextWord) {
    selected++;
    lastHorizontalMoveTime = now;
    requestUpdate();
  } else if (mappedInput.wasPressed(MappedInputManager::Button::ScreenUp)) {
    moveVertical(-1);
  } else if (mappedInput.wasPressed(MappedInputManager::Button::ScreenDown)) {
    moveVertical(1);
  }
}

// Saves the pixels under words[selected]'s highlight box, then draws the
// highlight over them. Returns false when the pixels could not be saved
// (no buffer / oversize box) — the highlight is drawn regardless, but the
// next cursor move must do a full repaint.
bool DictionaryWordSelectActivity::drawHighlightWithSnapshot() {
  const PageWord& word = words[selected];
  int hx = word.x - 2;
  int hy = word.y - 2;
  int hw = word.width + 4;
  int hh = word.height + 4;
  // Clamp to the panel so save, draw and restore all use the same box.
  if (hx < 0) {
    hw += hx;
    hx = 0;
  }
  if (hy < 0) {
    hh += hy;
    hy = 0;
  }

  bool saved = false;
  if (snapshot && hw > 0 && hh > 0) {
    saved = renderer.readFramebufferRegion(hx, hy, hw, hh, snapshot.get(), SNAPSHOT_CAPACITY) > 0;
  }
  snapshotX = static_cast<int16_t>(hx);
  snapshotY = static_cast<int16_t>(hy);
  snapshotW = static_cast<int16_t>(hw);
  snapshotH = static_cast<int16_t>(hh);
  snapshotIdx = saved ? selected : -1;

  renderer.fillRect(hx, hy, hw, hh, true);
  word.block->drawWord(renderer, fontId, word.index, word.x, word.y, false);
  return saved;
}

// Front-button bar (Back/Confirm/Left/Right). Drawn last on every repaint
// path, including the differential highlight-only path, so it always ends
// up as the top layer even when a highlighted word's box falls under a
// hint's screen area. No side-button hints: the full-bleed reader page has no
// spare gutter for them, so a hint box there would hide text.
void DictionaryWordSelectActivity::drawHints() const {
  // No selectable word on this page: Confirm and navigation are all no-ops
  // (guarded by words.empty() in loop()/performLookup), so only Back does
  // anything and only Back is hinted.
  if (words.empty()) {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    return;
  }
  const auto labels = mappedInput.mapDirectionalLabels(tr(STR_BACK), tr(STR_LOOKUP), tr(STR_DIR_LEFT),
                                                       tr(STR_DIR_RIGHT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void DictionaryWordSelectActivity::render(RenderLock&&) {
  // Differential fast path: only the highlight moved and the framebuffer
  // still holds a clean page (no popup or sub-activity since the last full
  // repaint). Restore the pixels under the old highlight, draw the new one,
  // and push — skipping the two-pass page render entirely.
  if (popup == Popup::None && snapshotIdx >= 0 && !words.empty() && selected != snapshotIdx) {
    renderer.writeFramebufferRegion(snapshotX, snapshotY, snapshotW, snapshotH, snapshot.get());
    // The full path's PrewarmScope cleared the glyph cache on exit; batch-load
    // just the highlighted word's glyphs before drawing them white-on-black.
    const PageWord& word = words[selected];
    renderer.getFontCacheManager()->prewarmCache(
        word.block->wordRenderFont(renderer, fontId, word.index), word.text(),
        static_cast<uint8_t>(1u << (static_cast<uint8_t>(word.block->wordStyle(word.index)) & 0x03)));
    if (drawHighlightWithSnapshot()) {
      drawHints();
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      return;
    }
    // Snapshot failed (oversize box) — fall through to a full repaint.
  }

  renderer.clearScreen();

  if (!defCtx.autoLookup && !snapshot) {
    snapshot = makeUniqueNoThrow<uint8_t[]>(SNAPSHOT_CAPACITY);
  }
  if (!defCtx.headerTitle.empty()) {
    ListChrome chrome;
    chrome.title = defCtx.headerTitle.c_str();
    if (!defCtx.headerRight.empty()) chrome.headerRight = defCtx.headerRight.c_str();
    drawListChromeTop(renderer, chrome);
  }

  // Same prewarm-scan-then-render pass the reader uses, so SD-card fonts hit
  // the in-RAM glyph cache during the real draw.
  if (page) {
    auto* fcm = renderer.getFontCacheManager();
    auto scope = fcm->createPrewarmScope();
    page->render(renderer, fontId, marginLeft, marginTop);
    scope.endScanAndPrewarm();
    page->render(renderer, fontId, marginLeft, marginTop);
  }

  if (!words.empty()) {
    drawHighlightWithSnapshot();
  }

  drawHints();

  if (popup != Popup::None) {
    // The popup overdraws the page, so the snapshot no longer matches the
    // framebuffer — force the next render onto the full-repaint path.
    snapshotIdx = -1;
    cleanAfterPopup = true;
    // drawPopup overlays the framebuffer and refreshes the display itself.
    // I18N.get directly: tr() only accepts literal key names.
    GUI.drawPopup(renderer, I18N.get(popupMsg));
    return;
  }
  renderer.displayBuffer(cleanAfterPopup ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  cleanAfterPopup = false;
}
