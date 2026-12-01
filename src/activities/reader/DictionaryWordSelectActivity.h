#pragma once

#include <Epub/Page.h>
#include <I18n.h>

#include <memory>
#include <vector>

#include "PageWords.h"
#include "activities/Activity.h"
#include "util/Dictionary.h"

// Optional context when stacked over DictionaryDefinitionActivity: keeps the
// definition's header chrome steady, tracks recursive lookup depth, and lets a
// direct tap on a definition word look up that word immediately and return
// straight to the parent definition on Back.
struct DictionaryWordSelectContext {
  uint8_t lookupDepth = 0;
  std::string headerTitle;
  std::string headerRight;
  int initialWord = -1;
  bool autoLookup = false;
};

// Word selection over the current reader or definition page: Left/Right step
// through words in reading order, Up/Down jump rows, Confirm looks the word up
// and opens DictionaryDefinitionActivity, Back returns to the caller. On touch
// devices a touch-down moves the highlight and a tap on a word looks it up
// directly. Holding a word in the reader goes to QuoteSelectActivity instead.
class DictionaryWordSelectActivity final : public Activity {
 public:
  using DefinitionContext = DictionaryWordSelectContext;

  explicit DictionaryWordSelectActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                        std::unique_ptr<Page> page, int marginLeft, int marginTop, int fontId,
                                        std::string bookTitle = {}, DefinitionContext defCtx = {})
      : Activity("DictionaryWordSelect", renderer, mappedInput),
        ownedPage(std::move(page)),
        page(ownedPage.get()),
        marginLeft(marginLeft),
        marginTop(marginTop),
        fontId(fontId),
        bookTitle(std::move(bookTitle)),
        defCtx(std::move(defCtx)) {}

  // Non-owning overload for styled HTML definition pages owned by the parent
  // DictionaryDefinitionActivity on the activity stack underneath.
  explicit DictionaryWordSelectActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                        const Page* borrowedPage, int marginLeft, int marginTop, int fontId,
                                        std::string bookTitle = {}, DefinitionContext defCtx = {})
      : Activity("DictionaryWordSelect", renderer, mappedInput),
        page(borrowedPage),
        marginLeft(marginLeft),
        marginTop(marginTop),
        fontId(fontId),
        bookTitle(std::move(bookTitle)),
        defCtx(std::move(defCtx)) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Redraws the reader's page (word boxes over it), so it follows the reading
  // surface's night-mode polarity; a normal-polarity flash mid-lookup jars.
  bool appliesNightMode() const override { return true; }

 private:
  enum class Popup : uint8_t { None, Busy, NotFound, Error };

  int wordAt(int x, int y) const;
  void moveVertical(int direction);
  void performLookup();
  bool drawHighlightWithSnapshot();
  void drawHints() const;

  std::unique_ptr<Page> ownedPage;
  const Page* page = nullptr;
  const int marginLeft;
  const int marginTop;
  const int fontId;
  const std::string bookTitle;
  const DefinitionContext defCtx;
  bool pendingAutoLookup = false;

  std::vector<PageWord> words;
  int selected = 0;
  uint16_t rowCount = 0;

  Dictionary dict;

  Popup popup = Popup::None;
  StrId popupMsg = StrId::STR_DICT_NOT_FOUND;
  unsigned long popupTime = 0;
  unsigned long lastHorizontalMoveTime = 0;

  // Differential highlight repaint: the pixels under the current highlight
  // box, so a cursor move restores them and repaints only the two affected
  // boxes instead of re-running the full two-pass page render (which also
  // reloads every SD-font glyph on the page). snapshotIdx is the word whose
  // under-pixels are saved; -1 means the framebuffer no longer holds a clean
  // page (popup drawn, sub-activity shown) and the next render must be full.
  static constexpr size_t SNAPSHOT_CAPACITY = 4096;
  std::unique_ptr<uint8_t[]> snapshot;
  int16_t snapshotX = 0;
  int16_t snapshotY = 0;
  int16_t snapshotW = 0;
  int16_t snapshotH = 0;
  int snapshotIdx = -1;
  // A popup was drawn over the page: the repaint that removes it is a HALF.
  bool cleanAfterPopup = false;
};
