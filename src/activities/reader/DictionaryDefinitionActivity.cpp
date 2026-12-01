#include "DictionaryDefinitionActivity.h"

#include <Bitmap.h>
#include <ClockZones.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ctime>

#include "CrossPointSettings.h"
#include "DictionaryWordSelectActivity.h"
#include "ReaderUtils.h"
#include "components/ListChrome.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/DictHtmlPages.h"
#include "util/HtmlToPlainText.h"
#include "util/VocabExport.h"

namespace {

constexpr size_t MAX_LINE_BYTES = 191;
constexpr int SIDE_PADDING = 20;
constexpr unsigned long LOOKUP_HOLD_MS = 500;
// Bigger HTML definitions fall back to the span-based plain-text path to avoid
// doubling footprint while stacked over the reader.
constexpr size_t MAX_STYLED_HTML_BYTES = 16 * 1024;

}  // namespace

void DictionaryDefinitionActivity::onEnter() {
  Activity::onEnter();
  std::replace(definition.begin(), definition.end(), '\0', '\n');
  if (vocab.enabled) {
    vocabSnippet = vocab_export::makeSnippet(definition, htmlDefinition);
  }
  if (!(htmlDefinition && definition.size() <= MAX_STYLED_HTML_BYTES && layoutHtmlPages())) {
    definition = htmlToPlainText(definition);
    measureCover();
    wrapText();
  }
  requestUpdate();
}

void DictionaryDefinitionActivity::onExit() {
  Activity::onExit();
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->releaseSdFontCaches();
  }
}

DictionaryDefinitionActivity::BodyArea DictionaryDefinitionActivity::bodyArea() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto orientation = renderer.getOrientation();
  const bool isLandscape = orientation == GfxRenderer::Orientation::LandscapeClockwise ||
                           orientation == GfxRenderer::Orientation::LandscapeCounterClockwise;
  const bool isInverted = orientation == GfxRenderer::Orientation::PortraitInverted;
  const int hintGutterWidth = isLandscape ? metrics.sideButtonHintsWidth : 0;
  const int topArea = (isInverted ? metrics.buttonHintsHeight : 0) + metrics.topPadding + metrics.headerHeight;
  const int bottomArea = metrics.buttonHintsHeight + metrics.verticalSpacing;
  return {renderer.getScreenWidth() - hintGutterWidth - 2 * SIDE_PADDING,
          renderer.getScreenHeight() - topArea - bottomArea};
}

DictionaryDefinitionActivity::BodyOrigin DictionaryDefinitionActivity::bodyOrigin() const {
  const auto orientation = renderer.getOrientation();
  const bool isLandscapeCw = orientation == GfxRenderer::Orientation::LandscapeClockwise;
  const bool isLandscapeCcw = orientation == GfxRenderer::Orientation::LandscapeCounterClockwise;
  const int hintGutterWidth =
      (isLandscapeCw || isLandscapeCcw) ? UITheme::getInstance().getMetrics().sideButtonHintsWidth : 0;
  const int contentX = isLandscapeCw ? hintGutterWidth : 0;

  char counter[16] = {};
  if (totalPages > 1) snprintf(counter, sizeof(counter), "%d/%d", currentPage + 1, totalPages);
  ListChrome chrome;
  chrome.title = headword.c_str();
  if (counter[0] != '\0') chrome.headerRight = counter;
  return {contentX + SIDE_PADDING, listChromeBands(renderer, chrome).contentTop};
}

bool DictionaryDefinitionActivity::canLookupWords() const {
  return readingSurface && SETTINGS.dictionaryName[0] != '\0' && lookupDepth < MAX_LOOKUP_DEPTH;
}

bool DictionaryDefinitionActivity::openWordSelect(const int tapX, const int tapY) {
  if (!canLookupWords()) return false;
  const int fontId = SETTINGS.getReaderFontId();
  const BodyOrigin origin = bodyOrigin();
  std::unique_ptr<Page> ownedPage;
  const Page* pagePtr = nullptr;
  if (!pages.empty()) {
    pagePtr = pages[currentPage].get();
  } else {
    const int slot = currentPage == 0 ? coverLines : 0;
    const int firstLine = std::max(0, currentPage * linesPerPage - coverLines);
    const int lastLine = std::min((currentPage + 1) * linesPerPage - coverLines, static_cast<int>(lines.size()));
    ownedPage = buildPlainTextPage(renderer, fontId, definition.c_str(), lines.data(), firstLine, lastLine, slot,
                                   MAX_LINE_BYTES);
    pagePtr = ownedPage.get();
  }
  if (!pagePtr) return false;

  int initialWord = -1;
  const bool directTap = tapX >= 0 && tapY >= 0;
  if (directTap) {
    std::vector<PageWord> probeWords;
    extractPageWords(renderer, *pagePtr, origin.x, origin.y, fontId, /*selectableOnly=*/true, probeWords);
    initialWord = findWordAt(probeWords, tapX, tapY);
    if (initialWord < 0) return false;
  }

  DictionaryWordSelectActivity::DefinitionContext defCtx;
  defCtx.lookupDepth = static_cast<uint8_t>(lookupDepth + 1);
  defCtx.headerTitle = headword;
  if (totalPages > 1) {
    char counter[16] = {};
    snprintf(counter, sizeof(counter), "%d/%d", currentPage + 1, totalPages);
    defCtx.headerRight = counter;
  }
  defCtx.initialWord = initialWord;
  defCtx.autoLookup = directTap;

  auto picker =
      ownedPage ? makeUniqueNoThrow<DictionaryWordSelectActivity>(renderer, mappedInput, std::move(ownedPage), origin.x,
                                                                  origin.y, fontId, vocab.bookTitle, std::move(defCtx))
                : makeUniqueNoThrow<DictionaryWordSelectActivity>(renderer, mappedInput, pagePtr, origin.x, origin.y,
                                                                  fontId, vocab.bookTitle, std::move(defCtx));
  if (!picker) {
    LOG_ERR("DICT", "OOM: DictionaryWordSelectActivity");
    return false;
  }
  startActivityForResult(std::move(picker), [this](const ActivityResult&) {
    firstPaint = true;
    requestUpdate();
  });
  return true;
}

// Styled path: lay the HTML definition out through the EPUB chapter parser
// into reader-identical Pages. Frees `definition` on success (the page arenas
// own the text); any failure leaves state untouched for the plain-text path.
bool DictionaryDefinitionActivity::layoutHtmlPages() {
  const BodyArea body = bodyArea();
  if (body.width <= 0 || body.height <= 0) return false;
  if (!buildDictionaryHtmlPages(renderer, definition, static_cast<uint16_t>(body.width),
                                static_cast<uint16_t>(body.height), pages)) {
    return false;
  }
  definition.clear();
  definition.shrink_to_fit();
  totalPages = static_cast<int>(pages.size());
  currentPage = 0;
  return true;
}

int DictionaryDefinitionActivity::measureSpan(const int fontId, const char* text, size_t len) const {
  char buf[MAX_LINE_BYTES + 1];
  len = std::min(len, MAX_LINE_BYTES);
  memcpy(buf, text, len);
  buf[len] = '\0';
  return renderer.getTextAdvanceX(fontId, buf, EpdFontFamily::REGULAR);
}

// Greedy word-wrap of `definition` into byte spans. '\n' breaks lines (blank
// lines survive as paragraph spacing; NULs from multi-type StarDict entries
// were normalized to newlines in onEnter); '\r' is dropped by treating it as
// a space at a token edge.
void DictionaryDefinitionActivity::wrapText() {
  lines.clear();
  lines.reserve(definition.size() / 32 + 8);

  const int fontId = SETTINGS.getReaderFontId();
  // SD-card fonts: merge every definition codepoint into the persistent
  // advance table up front. Otherwise each unseen codepoint measured below
  // falls back to an on-demand glyph load from SD (8-slot overflow ring).
  renderer.ensureSdCardFontReady(fontId, definition.c_str(), 0x01 /* REGULAR */);

  const BodyArea body = bodyArea();
  const int maxWidth = body.width;
  const int spaceWidth = renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR);
  const int lineHeight = renderer.getLineHeight(fontId);
  linesPerPage = std::max(1, body.height / lineHeight);
  // The cover plus half a line of gap, rounded up to whole lines; page 1 keeps at least one.
  coverLines = coverH > 0 ? std::min(linesPerPage - 1, (coverH + lineHeight / 2 + lineHeight - 1) / lineHeight) : 0;

  const char* text = definition.c_str();
  const uint32_t n = static_cast<uint32_t>(definition.size());
  uint32_t lineStart = 0;
  uint32_t lineEnd = 0;  // one past the last token byte on the current line
  int lineWidth = 0;

  const auto flushLine = [&](uint32_t nextStart) {
    lines.push_back({lineStart, static_cast<uint16_t>(lineEnd - lineStart)});
    lineStart = nextStart;
    lineEnd = nextStart;
    lineWidth = 0;
  };

  uint32_t i = 0;
  while (i < n) {
    const char c = text[i];
    if (c == '\n' || c == '\0') {
      flushLine(i + 1);
      i++;
      continue;
    }
    if (c == ' ' || c == '\t' || c == '\r') {
      i++;
      continue;
    }

    // Token: run of non-whitespace bytes, capped at the measure buffer.
    const uint32_t tokenStart = i;
    while (i < n && text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n' && text[i] != '\0' &&
           i - tokenStart < MAX_LINE_BYTES) {
      i++;
    }
    // If the byte cap cut the token mid-UTF-8-sequence, back off to the last
    // complete codepoint so measure/draw never see a partial sequence. A
    // natural stop lands on whitespace or the terminating NUL, never on a
    // continuation byte, so this is a no-op there.
    while (i - tokenStart > 1 && (text[i] & 0xC0) == 0x80) i--;
    const uint32_t tokenLen = i - tokenStart;
    const int tokenWidth = measureSpan(fontId, text + tokenStart, tokenLen);

    if (lineEnd == lineStart) {
      lineStart = tokenStart;
      lineEnd = tokenStart + tokenLen;
      lineWidth = tokenWidth;
    } else if (lineWidth + spaceWidth + tokenWidth <= maxWidth &&
               tokenStart + tokenLen - lineStart <= UINT16_MAX) {  // span len must fit Line::len
      lineEnd = tokenStart + tokenLen;
      lineWidth += spaceWidth + tokenWidth;
    } else {
      flushLine(tokenStart);
      lineEnd = tokenStart + tokenLen;
      lineWidth = tokenWidth;
    }

    // An unbreakable token wider than the screen is now alone on the line
    // (any previous content was flushed above): split it at the widest
    // fitting UTF-8 boundary and carry the remainder forward.
    while (lineWidth > maxWidth && lineEnd - lineStart > 1) {
      const uint32_t len = lineEnd - lineStart;
      uint32_t lastFit = 0;
      for (uint32_t f = 1; f <= len; f++) {
        if (f == len || (text[lineStart + f] & 0xC0) != 0x80) {  // codepoint boundary
          if (measureSpan(fontId, text + lineStart, f) > maxWidth) break;
          lastFit = f;
        }
      }
      if (lastFit == 0) {
        // Even a single over-wide glyph must make progress; consume its whole
        // UTF-8 sequence rather than splitting it into invalid fragments.
        lastFit = 1;
        while (lastFit < len && (text[lineStart + lastFit] & 0xC0) == 0x80) lastFit++;
      }
      const uint32_t rest = lineStart + lastFit;
      lineEnd = rest;
      flushLine(rest);
      lineEnd = rest + (len - lastFit);
      lineWidth = measureSpan(fontId, text + lineStart, lineEnd - lineStart);
    }
  }
  if (lineEnd > lineStart) flushLine(n);

  // Trim trailing blank lines so the last page is not empty padding.
  while (!lines.empty() && lines.back().len == 0) lines.pop_back();

  // Page 1 holds coverLines fewer lines; counting it that much longer pages everything else alike.
  totalPages = std::max(1, (static_cast<int>(lines.size()) + coverLines + linesPerPage - 1) / linesPerPage);
  currentPage = 0;
}

void DictionaryDefinitionActivity::measureCover() {
  if (coverPath.empty()) return;
  HalFile file;
  if (!Storage.openFileForRead("DICT", coverPath, file)) return;
  Bitmap bitmap(file);
  if (bitmap.parseHeaders() != BmpReaderError::Ok || bitmap.getWidth() <= 0 || bitmap.getHeight() <= 0) return;
  const BodyArea body = bodyArea();
  const float scale = std::min({1.0f, static_cast<float>(body.width) / bitmap.getWidth(),
                                static_cast<float>(body.height / 3) / bitmap.getHeight()});
  coverW = static_cast<int>(bitmap.getWidth() * scale);
  coverH = static_cast<int>(bitmap.getHeight() * scale);
}

void DictionaryDefinitionActivity::drawCover(const int x, const int y) const {
  HalFile file;
  if (!Storage.openFileForRead("DICT", coverPath, file)) return;
  Bitmap bitmap(file, /*dithering=*/true);
  if (bitmap.parseHeaders() != BmpReaderError::Ok) return;
  // Shrink while decoding, so the dither lands on panel pixels (as the sleep cover does).
  bitmap.ditherToFit(coverW, coverH);
  renderer.drawBitmap(bitmap, x, y, coverW, coverH);
}

void DictionaryDefinitionActivity::saveVocabularyEntry() {
  char dateBuf[16] = "";
  uint16_t year = 0;
  uint8_t month = 0, day = 0, hour = 0, minute = 0;
  if (halClock.getDateTime(year, month, day, hour, minute)) {
    const int64_t utc = clock_zones::utcSeconds(year, month, day, hour, minute);
    const time_t local =
        static_cast<time_t>(utc + clock_zones::offsetMinutes(SETTINGS.clockTimezone, SETTINGS.clockDst, utc) * 60);
    tm t{};
    gmtime_r(&local, &t);
    snprintf(dateBuf, sizeof(dateBuf), "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
  }
  const std::string row =
      vocab_export::formatTsvRow(vocab.queriedWord, headword, vocabSnippet, vocab.bookTitle, dateBuf);
  HalFile file = Storage.open(vocab_export::VOCAB_PATH, O_RDWR | O_CREAT | O_APPEND);
  if (!file) {
    LOG_ERR("DICT", "Cannot open %s", vocab_export::VOCAB_PATH);
    return;
  }
  if (file.write(row.data(), row.size()) != row.size()) {
    LOG_ERR("DICT", "Failed to append to %s", vocab_export::VOCAB_PATH);
    return;
  }
  wordSaved = true;
  LOG_INF("DICT", "Saved word '%s' to %s", headword.c_str(), vocab_export::VOCAB_PATH);
  requestUpdate();
}

void DictionaryDefinitionActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    finish();
    return;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) confirmSeen = true;
  if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) confirmHoldConsumed = false;
  if (canLookupWords() && !confirmHoldConsumed && confirmSeen &&
      mappedInput.isPressed(MappedInputManager::Button::Confirm) && mappedInput.getHeldTime() >= LOOKUP_HOLD_MS) {
    confirmHoldConsumed = true;
    confirmSeen = false;
    mappedInput.suppressHeldButtonRelease();
    if (openWordSelect()) return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    const bool paired = confirmSeen;
    confirmSeen = false;
    if (paired && !confirmHoldConsumed && vocab.enabled && !wordSaved) {
      saveVocabularyEntry();
      return;
    }
  }

  const auto turnForward = [this] {
    if (currentPage + 1 < totalPages) {
      currentPage++;
      requestUpdate();
    }
  };
  const auto turnBack = [this] {
    if (currentPage > 0) {
      currentPage--;
      requestUpdate();
    }
  };

  // Page buttons follow the side-button layout like the EPUB reader; the front pair follows the
  // orientation swap. A body swipe pages through the list-scroll gesture (Nav* would pull in the
  // raw side keys and bypass the layout).
  const bool swapped = mappedInput.isNavDirectionSwapped();
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::PageForward,
                                        swapped ? MappedInputManager::Button::Left : MappedInputManager::Button::Right},
                                       turnForward);
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::PageBack,
                                        swapped ? MappedInputManager::Button::Right : MappedInputManager::Button::Left},
                                       turnBack);
  const auto swipe = mappedInput.wasListScrollSwipe();
  if (swipe == list_swipe::Scroll::PageDown) {
    turnForward();
    return;
  } else if (swipe == list_swipe::Scroll::PageUp) {
    turnBack();
    return;
  }

  // On touch, tapping a word in the definition looks that word up directly; taps on
  // empty space fall through to the page-turn zones below.
  int tx = 0;
  int ty = 0;
  if (canLookupWords() && mappedInput.wasScreenTapped(tx, ty) && openWordSelect(tx, ty)) {
    return;
  }

  // A definition has no reader menu, so the tap that would open it turns forward.
  const auto touch = ReaderUtils::detectTouchPageTurn(renderer, mappedInput);
  if (touch.prev) {
    turnBack();
  } else if (touch.next || touch.menu) {
    turnForward();
  }
}

// Draws the current page: a styled Page when the HTML layout succeeded,
// otherwise the wrapped line spans (copied into a stack buffer for NUL
// termination). Called twice per render: once in font-cache scan mode, once
// for the real paint.
void DictionaryDefinitionActivity::drawBody(const int fontId, const int x, const int startY) const {
  if (!pages.empty()) {
    pages[currentPage]->render(renderer, fontId, x, startY);
    return;
  }
  const int lineHeight = renderer.getLineHeight(fontId);
  char buf[MAX_LINE_BYTES + 1];
  // Page 1 starts below the cover, so every later page starts coverLines earlier.
  const int slot = currentPage == 0 ? coverLines : 0;
  const int firstLine = std::max(0, currentPage * linesPerPage - coverLines);
  const int lastLine = std::min((currentPage + 1) * linesPerPage - coverLines, static_cast<int>(lines.size()));
  for (int i = firstLine; i < lastLine; i++) {
    if (lines[i].len == 0) continue;
    const size_t len = std::min(static_cast<size_t>(lines[i].len), MAX_LINE_BYTES);
    memcpy(buf, definition.c_str() + lines[i].start, len);
    buf[len] = '\0';
    renderer.drawText(fontId, x, startY + (slot + i - firstLine) * lineHeight, buf);
  }
}

void DictionaryDefinitionActivity::render(RenderLock&&) {
  renderer.clearScreen();

  // The definition itself is a page of laid-out text, so it stays a raw paint;
  // the chrome around it is the shared one, headword in the band and the page
  // counter beside it.
  char counter[16] = {};
  if (totalPages > 1) snprintf(counter, sizeof(counter), "%d/%d", currentPage + 1, totalPages);
  ListChrome chrome;
  chrome.title = headword.c_str();
  if (counter[0] != '\0') chrome.headerRight = counter;
  drawListChromeTop(renderer, chrome);

  // Body: two-pass draw inside a prewarm scope (same pattern as the reader's
  // renderContents) so SD-card font glyphs load from SD in one batch instead
  // of one on-demand overflow read per character on every page turn.
  const int fontId = SETTINGS.getReaderFontId();
  const BodyOrigin origin = bodyOrigin();
  auto* fcm = renderer.getFontCacheManager();
  auto scope = fcm->createPrewarmScope();
  drawBody(fontId, origin.x, origin.y);  // scan pass: records codepoints only
  scope.endScanAndPrewarm();
  drawBody(fontId, origin.x, origin.y);
  if (currentPage == 0 && coverH > 0) drawCover(origin.x + (bodyArea().width - coverW) / 2, origin.y);

  // Draw hints directly rather than via drawListChromeBottom, which hides the
  // confirm slot on touch boards when no list row is selected; Save Word is a
  // screen-level action that must stay tappable on touch devices.
  const auto labels =
      mappedInput.mapLabels(tr(STR_BACK), vocab.enabled ? (wordSaved ? tr(STR_SAVED) : tr(STR_SAVE_WORD)) : "",
                            currentPage > 0 ? "<" : "", currentPage + 1 < totalPages ? ">" : "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(firstPaint ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  firstPaint = false;
}
