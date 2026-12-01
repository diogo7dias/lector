#include "UITheme.h"

#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalGPIO.h>
#include <Logging.h>

#include <algorithm>
#include <utility>

#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "components/StatusBar.h"  // statusBarThicknessPx for the v2 height helpers
#include "components/themes/BaseTheme.h"
#include "components/themes/TouchMetrics.h"

UITheme UITheme::instance;
bool UITheme::overlayPainted = false;

UITheme::UITheme() {
  // Lector is the only look. All of it lives in BaseTheme / BaseMetrics.
  currentMetrics = &BaseMetrics::values;
}

const ThemeMetrics& UITheme::getMetrics() const {
  // A touch board gets finger-sized interactive bands; a button-only board keeps the
  // metrics exactly as the theme declares them. Cached because getMetrics() is called
  // several times per frame, and re-derived when the answer to hasTouch() changes (it
  // does once, at boot, after the panel is probed).
  const bool touch = gpio.hasTouch();
  if (!metricsValid || metricsForTouch != touch) {
    adjustedMetrics = touch ? touch_metrics::adjusted(*currentMetrics) : *currentMetrics;
    metricsForTouch = touch;
    metricsValid = true;
  }
  return adjustedMetrics;
}

// Screen area excluding the button hints
Rect UITheme::getScreenSafeArea(const GfxRenderer& renderer, bool hasFrontButtonHints, bool hasSideButtonHints) {
  auto orientation = renderer.getOrientation();
  const int screenWidth = renderer.getScreenWidth();
  const int screenHeight = renderer.getScreenHeight();
  Rect safeArea = Rect{0, 0, screenWidth, screenHeight};
  const ThemeMetrics metrics = getMetrics();
  switch (orientation) {
    case GfxRenderer::Orientation::Portrait:
      if (hasFrontButtonHints) {
        safeArea.height -= metrics.buttonHintsHeight;
      }
      break;
    case GfxRenderer::Orientation::LandscapeClockwise:
      if (hasFrontButtonHints) {
        safeArea.x += metrics.buttonHintsHeight;
        safeArea.width -= metrics.buttonHintsHeight;
      }
      break;
    case GfxRenderer::Orientation::PortraitInverted:
      if (hasFrontButtonHints) {
        safeArea.y += metrics.buttonHintsHeight;
        safeArea.height -= metrics.buttonHintsHeight;
      }
      break;
    case GfxRenderer::Orientation::LandscapeCounterClockwise:
      if (hasFrontButtonHints) {
        safeArea.width -= metrics.buttonHintsHeight;
      }
      break;
  }
  return safeArea;
}

UIIcon UITheme::getFileIcon(const std::string& filename) {
  if (filename.back() == '/') {
    return Folder;
  }
  if (FsHelpers::hasEpubExtension(filename) || FsHelpers::hasXtcExtension(filename)) {
    return Book;
  }
  if (FsHelpers::hasTextBookExtension(filename)) {
    return Text;
  }
  if (FsHelpers::hasBmpExtension(filename) || FsHelpers::hasPngExtension(filename) ||
      FsHelpers::hasJpgExtension(filename)) {
    return Image;
  }
  return File;
}

namespace {
bool sbAnchorTop(uint8_t a) {
  return a == CrossPointSettings::SB_ANCHOR_TL || a == CrossPointSettings::SB_ANCHOR_TC ||
         a == CrossPointSettings::SB_ANCHOR_TR;
}
bool sbAnchorBottom(uint8_t a) {
  return a == CrossPointSettings::SB_ANCHOR_BL || a == CrossPointSettings::SB_ANCHOR_BC ||
         a == CrossPointSettings::SB_ANCHOR_BR;
}
bool sbItemOn(uint8_t anchor, bool chapterOnly, bool hasChapters) {
  return anchor != CrossPointSettings::SB_ANCHOR_OFF && (!chapterOnly || hasChapters);
}
// Whether any enabled text item lands on the requested band (top=true / bottom).
// NOTE: this is the *native* anchor assignment; the rare title-driven reflow that
// pushes a top item down to the bottom band is not reflected here (device-tuned
// later), so a reserved band never disappears — at worst a bumped item may draw in
// a band that was already reserved for its native residents.
bool sbBandHasText(const StatusBarBlock& sb, bool top, bool hasChapters) {
  const bool clockAvailable = halClock.isAvailable();
#define SB_BAND_ITEM(id, field, chapterOnly) {sb.field, chapterOnly},
  const struct {
    uint8_t anchor;
    bool chapterOnly;
  } items[] = {STATUS_BAR_ITEMS(SB_BAND_ITEM)};
#undef SB_BAND_ITEM
  for (int i = 0; i < statusbar::kItemCount; i++) {
    if ((i == statusbar::Clock || i == statusbar::TodayTime) && !clockAvailable) continue;
    if (!sbItemOn(items[i].anchor, items[i].chapterOnly, hasChapters)) continue;
    if (top ? sbAnchorTop(items[i].anchor) : sbAnchorBottom(items[i].anchor)) return true;
  }
  return false;
}
}  // namespace

int UITheme::statusBarFontId(const GfxRenderer& renderer, const StatusBarBlock& sb, const int readingFontId) {
  switch (sb.fontSize) {
    case CrossPointSettings::SB_FONT_12PT:
      return UI_12_FONT_ID;
    case CrossPointSettings::SB_FONT_READING_SMALL: {
      const int base = readingFontId != 0 ? readingFontId : SETTINGS.getReaderFontId();
      if (base != 0) {
        const int variant = renderer.resolveFontVariant(base, 0.75f);
        if (variant != 0 && renderer.ensureFontLoaded(variant)) return variant;
        if (renderer.getFontMap().count(base) != 0) return base;
      }
      return renderer.getFontMap().count(CHAREINK_12_FONT_ID) != 0 ? CHAREINK_12_FONT_ID : UI_10_FONT_ID;
    }
    case CrossPointSettings::SB_FONT_10PT:
    default:
      return UI_10_FONT_ID;
  }
}

int UITheme::getStatusBarV2TopHeight(const StatusBarBlock& sb, bool hasChapters, int extraTitleHeightPx,
                                     int fontLineHeight) {
  // The bars can outlive the text: with the status bar hidden and sbOffBar set, this
  // band reserves the bar only. See StatusBarBlock::progressBarsVisible().
  if (!sb.progressBarsVisible()) return 0;
  const ThemeMetrics& metrics = UITheme::getInstance().getMetrics();
  const int barPx = statusBarThicknessPx(sb.activeBarThickness());
  int bars = 0;
  if (sb.bookBar == CrossPointSettings::SB_EDGE_TOP) bars += barPx;
  if (sb.chapterBar == CrossPointSettings::SB_EDGE_TOP && hasChapters) bars += barPx;
  const bool hasText = sb.textOn() && sbBandHasText(sb, true, hasChapters);
  const int bandPx = statusbar::bandTextHeight(metrics.statusBarVerticalMargin, fontLineHeight,
                                               sb.divider == CrossPointSettings::SB_DIVIDER_HAIRLINE);
  const int text = hasText ? bandPx + (extraTitleHeightPx > 0 ? extraTitleHeightPx : 0) : 0;
  return text + (bars > 0 ? bars + metrics.progressBarMarginTop : 0);
}

int UITheme::getStatusBarV2BottomHeight(const StatusBarBlock& sb, bool hasChapters, int extraTitleHeightPx,
                                        int fontLineHeight) {
  if (!sb.progressBarsVisible()) return 0;
  const ThemeMetrics& metrics = UITheme::getInstance().getMetrics();
  const int barPx = statusBarThicknessPx(sb.activeBarThickness());
  int bars = 0;
  if (sb.bookBar == CrossPointSettings::SB_EDGE_BOTTOM) bars += barPx;
  if (sb.chapterBar == CrossPointSettings::SB_EDGE_BOTTOM && hasChapters) bars += barPx;
  const bool hasText = sb.textOn() && sbBandHasText(sb, false, hasChapters);
  const int bandPx = statusbar::bandTextHeight(metrics.statusBarVerticalMargin, fontLineHeight,
                                               sb.divider == CrossPointSettings::SB_DIVIDER_HAIRLINE);
  const int text = hasText ? bandPx + (extraTitleHeightPx > 0 ? extraTitleHeightPx : 0) : 0;
  return text + (bars > 0 ? bars + metrics.progressBarMarginTop : 0);
}

int UITheme::getStatusBarV2BandWidth(const GfxRenderer& renderer) {
  const ThemeMetrics& metrics = UITheme::getInstance().getMetrics();
  int mt, mr, mb, ml;
  renderer.getOrientedViewableTRBL(&mt, &mr, &mb, &ml);
  int leftEdge, rightEdge;
  statusbar::bandEdges(renderer.getScreenWidth(), ml, mr, metrics.statusBarHorizontalMargin, &leftEdge, &rightEdge);
  return rightEdge - leftEdge;
}

int UITheme::getStatusBarV2TitleLines(const StatusBarBlock& sb, const GfxRenderer& renderer, const bool hasChapters,
                                      const char* chapterTitle, const char* bookTitle, bool* onTop, const int fontId) {
  const StatusBarBlock::TitleSlot slot = sb.titleSlot(hasChapters);
  if (onTop) *onTop = sbAnchorTop(slot.anchor);
  if (!sb.textOn() || slot.anchor == CrossPointSettings::SB_ANCHOR_OFF) return 1;
  // The same pick drawStatusBarV2 makes: the slot's own title, the book title above it
  // when stacked, and the book title alone when the chapter has no title.
  const char* title = slot.chapter ? chapterTitle : bookTitle;
  const char* above = slot.bookAbove ? bookTitle : nullptr;
  if ((!title || title[0] == '\0') && above) std::swap(title, above);
  const int bandWidth = getStatusBarV2BandWidth(renderer);
  auto linesOf = [&](const char* t) {
    if (!t || t[0] == '\0') return 0;
    if (sb.titleTruncate != 0 || bandWidth <= 0) return 1;  // a clipping title stays one line
    const int n = static_cast<int>(renderer.wrappedText(fontId, t, bandWidth, kMaxStatusBarTitleLines).size());
    return n < 1 ? 1 : n;
  };
  const int lines = linesOf(title) + linesOf(above);
  return lines < 1 ? 1 : lines;
}

// Centered text implementation that takes the safe area into account
void UITheme::drawCenteredText(const GfxRenderer& renderer, Rect screen, int fontId, int y, const char* text,
                               bool black, EpdFontFamily::Style style) {
  const int x = screen.x + (screen.width - renderer.getTextWidth(fontId, text, style)) / 2;
  renderer.drawText(fontId, x, y, text, black, style);
}
