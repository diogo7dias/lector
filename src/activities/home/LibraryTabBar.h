#pragma once

#include <I18n.h>

#include <cstdint>

#include "activities/home/LibraryTab.h"
#include "components/UiAppHost.h"

// Reserves a compact segmented switcher bar at the bottom of the Library body
// (so the top rows keep their exact vertical positions) with Books | Authors | Series | Shelves.
inline void drawLibraryTabBar(UiAppHost::UiScreen& screen, const LibraryTab active,
                              const freeink::ui::ActionId tabAction) {
  namespace fui = freeink::ui;
  const auto& theme = screen.theme();
  const int16_t height = static_cast<int16_t>(theme.rowHeight);
  const fui::Rect band = screen.takeBottom(height, theme.spaceSm);
  constexpr int kTabCount = static_cast<int>(LibraryTab::Count);
  const int16_t gap = theme.spaceSm;
  const int16_t w = static_cast<int16_t>((band.width - (kTabCount - 1) * gap) / kTabCount);

  static constexpr StrId kLabels[kTabCount] = {StrId::STR_TAB_BOOKS, StrId::STR_TAB_AUTHORS, StrId::STR_TAB_SERIES,
                                               StrId::STR_TAB_SHELVES};
  for (int i = 0; i < kTabCount; ++i) {
    fui::ButtonProps props;
    props.label = I18N.get(kLabels[i]);
    props.text = theme.bodyText;
    props.styles = theme.button;
    if (static_cast<int>(active) == i) {
      props.styles.normal = theme.button.active;
    }
    props.action = tabAction;
    props.value = static_cast<int16_t>(i);
    props.minTouchSize = screen.frame().device().minTouchSize;
    props.radius = static_cast<uint8_t>(theme.controlRadius);
    const int16_t x = static_cast<int16_t>(band.x + i * (w + gap));
    const int16_t bw = (i == kTabCount - 1) ? static_cast<int16_t>(band.x + band.width - x) : w;
    screen.button(props, fui::Rect{x, band.y, bw, band.height});
  }
}
