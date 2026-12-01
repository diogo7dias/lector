#pragma once

#include <Epub/Page.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "PageWords.h"
#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// Paged viewer for one dictionary definition, also used for a book's description
// (File actions > Book Info). HTML definitions are laid out
// through the EPUB chapter parser into styled Pages; anything else (plain
// text, or HTML too damaged to parse) is word-wrapped once on entry and each
// page renders spans of the original string, so no per-line copies are held.
struct DictionaryVocabContext {
  std::string queriedWord;
  std::string bookTitle;
  bool enabled = false;
};

class DictionaryDefinitionActivity final : public Activity {
 public:
  using VocabContext = DictionaryVocabContext;

  explicit DictionaryDefinitionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string headword,
                                        std::string definition, bool htmlDefinition = false, bool readingSurface = true,
                                        std::string coverPath = {}, VocabContext vocab = {}, uint8_t lookupDepth = 0)
      : Activity("DictionaryDefinition", renderer, mappedInput),
        headword(std::move(headword)),
        definition(std::move(definition)),
        htmlDefinition(htmlDefinition),
        readingSurface(readingSurface),
        coverPath(std::move(coverPath)),
        vocab(std::move(vocab)),
        lookupDepth(lookupDepth) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // A lookup is part of the reading flow (opened from the page mid-read), so it
  // follows the reading surface's night-mode polarity like the word-select
  // overlay. Book Info opens from the file browser and stays a menu screen.
  bool appliesNightMode() const override { return readingSurface; }

 private:
  using Line = PlainTextLineSpan;

  // Usable body-text area between the header and the button hints.
  struct BodyArea {
    int width;
    int height;
  };

  struct BodyOrigin {
    int x;
    int y;
  };

  BodyArea bodyArea() const;
  BodyOrigin bodyOrigin() const;
  bool canLookupWords() const;
  bool openWordSelect(int tapX = -1, int tapY = -1);
  bool layoutHtmlPages();
  void wrapText();
  int measureSpan(int fontId, const char* text, size_t len) const;
  void drawBody(int fontId, int x, int startY) const;
  // Book Info: fits the cover BMP into the top third of page 1 (sets coverW/coverH).
  void measureCover();
  void drawCover(int x, int y) const;
  void saveVocabularyEntry();

#if defined(BOARD_HAS_PSRAM)
  static constexpr uint8_t MAX_LOOKUP_DEPTH = 8;
#else
  static constexpr uint8_t MAX_LOOKUP_DEPTH = 4;
#endif

  const std::string headword;
  // Not const: onEnter() normalizes embedded NULs (StarDict multi-type
  // separators) to newlines so C-string APIs see the whole text.
  std::string definition;
  const bool htmlDefinition;
  const bool readingSurface;
  // Plain-text path only: a cover drawn above page 1's text, which then holds fewer lines.
  const std::string coverPath;
  const VocabContext vocab;
  const uint8_t lookupDepth;
  std::string vocabSnippet;
  bool wordSaved = false;
  bool confirmSeen = false;
  bool confirmHoldConsumed = true;
  int coverW = 0;
  int coverH = 0;
  int coverLines = 0;  // text lines the cover displaces on page 1
  // Styled path: reader-identical Pages laid out from the HTML definition.
  // Empty means the plain-text span path below is active.
  std::vector<std::unique_ptr<Page>> pages;
  std::vector<Line> lines;
  int currentPage = 0;
  // The definition replaces the reading page: the first paint is a HALF.
  bool firstPaint = true;
  int totalPages = 1;
  int linesPerPage = 1;
  ButtonNavigator buttonNavigator;
};
