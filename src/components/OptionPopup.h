#pragma once
#include <I18n.h>

#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "GfxRenderer.h"
#include "MappedInputManager.h"
#include "activities/MenuReturn.h"
#include "components/OptionPopupGeometry.h"
#include "components/UITheme.h"
#include "fontIds.h"

class OptionPopup {
 public:
  void show(StrId titleId, const StrId* optionIds, int optionCount, int currentIndex,
            std::function<void(int)> onSelect) {
    ownedStrings.resize(optionCount);
    for (int i = 0; i < optionCount; i++) {
      ownedStrings[i] = I18N.get(optionIds[i]);
    }
    open(I18N.get(titleId), currentIndex, std::move(onSelect));
  }

  void show(const char* titleStr, const char* const* options, int optionCount, int currentIndex,
            std::function<void(int)> onSelect) {
    ownedStrings.resize(optionCount);
    for (int i = 0; i < optionCount; i++) {
      ownedStrings[i] = options[i];
    }
    open(titleStr, currentIndex, std::move(onSelect));
  }

  void show(StrId titleId, const std::vector<std::string>& options, int currentIndex,
            std::function<void(int)> onSelect) {
    ownedStrings = options;
    open(I18N.get(titleId), currentIndex, std::move(onSelect));
  }

  // Variant for lists whose rows are not all usable right now (the reader's Quick Menu).
  // Disabled rows stay visible and keep their place — a row that vanished when a page had
  // no footnote would move every row under it and break the muscle memory the pop-up
  // exists to reward — but the cursor steps over them and Confirm cannot land on one.
  //
  // leftAlign lines up the rows so the disabled marker occupies a fixed column instead of
  // shunting the label sideways on each row that carries it.
  void showWithDisabled(StrId titleId, const std::vector<std::string>& options, const std::vector<bool>& disabledRows,
                        int currentIndex, bool leftAlign, std::function<void(int)> onSelect) {
    show(titleId, options, currentIndex, std::move(onSelect));
    disabled = disabledRows;
    leftAligned = leftAlign;
    // Never open on a row Confirm would refuse.
    if (isDisabled(selectedIndex)) selectedIndex = nextEnabled(selectedIndex, 1);
    layoutValid = false;
  }

  bool handleInput(MappedInputManager& input, const std::function<void()>& requestUpdate) {
    if (phase != Phase::Open) return swallowClosingRelease(input);
    if (std::exchange(popupPaintOwed, false)) requestUpdate();  // see reopen()

    // The keys walk off the end of a page by themselves; a touch reader flicks to the next.
    const auto scroll = input.wasListScrollSwipe();
    if (scroll != list_swipe::Scroll::None) {
      const auto& page = getLayout(input.getRenderer()).page;
      if (page.total > 1) {
        const bool forward = scroll == list_swipe::Scroll::PageDown;
        selectRow(nextEnabled(forward ? page.first + page.count - 1 : page.first, forward ? 1 : -1), requestUpdate);
      }
      return true;
    }

    int tx = 0;
    int ty = 0;
    if (input.wasScreenTouchDown(tx, ty)) {
      const auto& hitLayout = getLayout(input.getRenderer());
      for (int i = 0; i < static_cast<int>(hitLayout.options.size()); i++) {
        if (contains(hitLayout.options[i], tx, ty)) {
          if (selectedIndex != i && !isDisabled(i)) {
            selectedIndex = i;
            requestUpdate();
          }
          break;
        }
      }
      return true;
    }
    if (input.wasScreenTapped(tx, ty)) {
      const auto& hitLayout = getLayout(input.getRenderer());
      for (int i = 0; i < static_cast<int>(hitLayout.options.size()); i++) {
        if (contains(hitLayout.options[i], tx, ty)) {
          // A tap on a disabled row is neither a choice nor a dismissal: it lands
          // inside the dialog, so the pop-up simply stays open.
          if (isDisabled(i)) return true;
          selectedIndex = i;
          phase = Phase::Closed;
          choose();
          requestUpdate();
          return true;
        }
      }
      // Taps on the dialog chrome (title, padding) keep the popup open; taps outside dismiss it
      if (contains(hitLayout.dialog, tx, ty)) return true;
      phase = Phase::Closed;
      requestUpdate();
      return true;
    }

    if (input.wasPressed(MappedInputManager::Button::NavPrevious)) {
      selectRow(nextEnabled(selectedIndex, -1), requestUpdate);
      return true;
    } else if (input.wasPressed(MappedInputManager::Button::NavNext)) {
      selectRow(nextEnabled(selectedIndex, 1), requestUpdate);
      return true;
    } else if (input.wasPressed(MappedInputManager::Button::Confirm)) {
      // Every row disabled: there is nothing to choose, so Confirm dismisses rather
      // than firing an action the caller declared impossible.
      if (isDisabled(selectedIndex)) {
        closeOnPress(requestUpdate);
        return true;
      }
      closeOnPress(requestUpdate);
      choose();
      return true;
    } else if (input.wasPressed(MappedInputManager::Button::Back)) {
      closeOnPress(requestUpdate);
      return true;
    }
    return true;
  }

  bool processRender(GfxRenderer& renderer, const MappedInputManager& input) const {
    if (phase != Phase::Open) return false;
    if (std::exchange(hostPaintOwed, false)) {
      popupPaintOwed = true;
      return false;  // the host paints its own screen this time
    }
    const auto popupLabels = input.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, popupLabels.btn1, popupLabels.btn2, popupLabels.btn3, popupLabels.btn4);
    render(renderer);
    renderer.displayBuffer();
    return true;
  }

  void render(const GfxRenderer& renderer) const {
    if (phase != Phase::Open) return;
    GUI.drawOptionPopup(renderer, title.c_str(), ownedStrings, selectedIndex, leftAligned);
  }

  bool isActive() const { return phase == Phase::Open; }

 private:
  // Every show() ends here, so no overload can leave the previous list's disabled rows
  // or alignment behind.
  void open(const char* titleStr, const int currentIndex, std::function<void(int)> onSelect) {
    title = titleStr;
    disabled.clear();
    leftAligned = false;
    // Every show() fills ownedStrings first. A stored value past the list (a setting from
    // a newer or corrupt file) would leave no row highlighted, and Confirm would hand that
    // out-of-range index to the setter.
    const int count = static_cast<int>(ownedStrings.size());
    selectedIndex = count > 0 ? std::clamp(currentIndex, 0, count - 1) : 0;
    onSelectCallback = std::move(onSelect);
    layoutValid = false;
    hostPaintOwed = false;
    popupPaintOwed = false;
    phase = Phase::Open;
  }

  // Runs the chosen row. A screen the row opens comes back here on Back: the pop-up keeps
  // its rows, callback and selection after closing, so reopening is only showing it again.
  void choose() {
    if (!onSelectCallback) return;
    // Copy the target before calling so a nested show() inside the callback can
    // replace onSelectCallback without destroying the running closure.
    auto cb = onSelectCallback;
    MenuReturn::Scope backHere(&OptionPopup::reopen, this, selectedIndex);
    cb(selectedIndex);
  }
  static void reopen(void* self, int) {
    auto* popup = static_cast<OptionPopup*>(self);
    popup->layoutValid = false;
    popup->phase = Phase::Open;
    // The framebuffer still holds the screen that closed, and hosts paint the pop-up over
    // what is there. The next render paints the host instead; the one after, the pop-up.
    popup->hostPaintOwed = true;
  }

  // The selection decides the page, so the tap targets go with it.
  void selectRow(const int index, const std::function<void()>& requestUpdate) {
    selectedIndex = index;
    layoutValid = false;
    requestUpdate();
  }

  void closeOnPress(const std::function<void()>& requestUpdate) {
    phase = Phase::ClosingPressHeld;
    requestUpdate();
  }

  // The pop-up acts on the press, and the release of that same press still arrives a
  // frame later: from the key coming up, or as the synthetic release a hint-band tap
  // owes. A host that acts on releases (every list screen) read it as its own: Back
  // left the screen, Confirm re-activated the row that had opened the pop-up. Held
  // here until it has gone by, once, for every host.
  bool swallowClosingRelease(const MappedInputManager& input) {
    if (phase != Phase::ClosingPressHeld) return false;
    if (input.isPressed(MappedInputManager::Button::Back) || input.isPressed(MappedInputManager::Button::Confirm)) {
      return true;  // closing press still held
    }
    phase = Phase::Closed;
    return input.wasReleased(MappedInputManager::Button::Back) ||
           input.wasReleased(MappedInputManager::Button::Confirm);
  }

  bool isDisabled(const int index) const {
    return index >= 0 && index < static_cast<int>(disabled.size()) && disabled[index];
  }

  // Next selectable row in `step` direction, wrapping. Returns the starting index
  // unchanged when every row is disabled, so a fully disabled pop-up cannot spin forever.
  int nextEnabled(const int from, const int step) const {
    const int count = static_cast<int>(ownedStrings.size());
    if (count <= 0) return from;
    int index = from;
    for (int tried = 0; tried < count; tried++) {
      index = (index + step + count) % count;
      if (!isDisabled(index)) return index;
    }
    return from;
  }

  struct Layout {
    Rect dialog{0, 0, 0, 0};
    std::vector<Rect> options;
    option_popup::Page page;
  };

  // Text measurement is expensive and wasScreenTouchDown() is level-triggered, so the
  // layout is computed once per show() and cached rather than rebuilt every loop().
  const Layout& getLayout(const GfxRenderer& renderer) const {
    if (layoutValid) return layout;

    const auto& metrics = UITheme::getInstance().getMetrics();
    const auto g = option_popup::compute(renderer, metrics, title.c_str(), ownedStrings, selectedIndex);

    const int optionCount = static_cast<int>(ownedStrings.size());
    layout.dialog = Rect{g.dialogX, g.dialogY, g.dialogW, g.dialogH};
    layout.page = g.page;
    layout.options.clear();
    layout.options.reserve(optionCount);
    for (int i = 0; i < optionCount; i++) {
      layout.options.push_back(Rect{g.itemRectX, g.rowTop[i], g.itemRectW, g.rowHeight[i]});
    }
    layoutValid = true;
    return layout;
  }

  static bool contains(const Rect& rect, const int x, const int y) {
    return x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height;
  }

  // ClosingPressHeld: closed, with the release of the closing press still to swallow.
  enum class Phase : uint8_t { Closed, Open, ClosingPressHeld };
  Phase phase = Phase::Closed;
  std::string title;
  std::vector<std::string> ownedStrings;
  // Empty when every row is selectable, which is every caller except the Quick Menu.
  std::vector<bool> disabled;
  bool leftAligned = false;
  int selectedIndex = 0;
  std::function<void(int)> onSelectCallback;
  // reopen(): the host's own paint is owed before the pop-up's (render task), then the
  // pop-up's own paint is asked for from the loop. ponytail: plain flags, one set and the
  // other cleared by each task; a lost race only delays the pop-up to the next repaint.
  // Not atomics: releaseStorage() swaps the pop-up.
  mutable bool hostPaintOwed = false;
  mutable bool popupPaintOwed = false;
  mutable Layout layout;
  mutable bool layoutValid = false;
};
