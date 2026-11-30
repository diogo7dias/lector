#pragma once

#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>

#include "BannerStyle.h"
#include "CrossPointSettings.h"
#include "LightPanelContext.h"
#include "LightPanelDraw.h"
#include "LightPanelGeometry.h"
#include "MappedInputManager.h"
#include "SliderLook.h"
#include "fontIds.h"
#include "frontlight/FrontlightClock.h"
#include "icons/sun24.h"
#include "icons/thermometer24.h"
#include "util/BoundMenuLabels.h"
#include "util/ButtonNavigator.h"

// The light panel: a band pulled down from the top edge holding the frontlight's controls
// and the actions that make sense where you are. Drawn over the page without clearing it,
// like OptionPopup, so the page is still there to judge the light against. White with
// black text, like the message banner; the page below is stippled one pixel in two.
//
// Every light change applies to the hardware immediately; SETTINGS is written once, on
// close, so a drag across the track does not spend a file write per pixel.
class LightPanel {
 public:
  // buildContext fills in what belongs in the panel here; runAction is handed one of the
  // CrossPointSettings::LP_MENU_* values and returns whether anything took it; stepAux
  // moves the aux row by -1 or +1 and returns whether the value changed.
  void setHost(std::function<void(light_panel::Context&)> buildContext, std::function<bool(uint8_t)> runAction,
               std::function<bool(int)> stepAux, std::function<bool(int)> stepAux2 = nullptr,
               std::function<bool(int)> stepAux3 = nullptr) {
    buildContext_ = std::move(buildContext);
    runAction_ = std::move(runAction);
    stepAux_ = std::move(stepAux);
    stepAux2_ = std::move(stepAux2);
    stepAux3_ = std::move(stepAux3);
  }

  // Opens on every board. Without a frontlight (X3, X4) it is the aux row, the action grid
  // and the readout, driven by keys alone.
  void show() {
    on_ = Frontlight.isOn();
    brightness_ = Frontlight.brightness();
    warmth_ = Frontlight.warmth();
    onEdited_ = false;
    brightnessEdited_ = false;
    warmthEdited_ = false;
    actionPressed_ = -1;
    dragging_ = light_panel::Row::None;
    rebuildContext();
    // The first row the layout will show; render() has not run yet, so it is worked out here.
    if (Frontlight.present()) {
      cursor_ = {light_panel::Row::Brightness, -1};
    } else if (context_.hasAux()) {
      cursor_ = {light_panel::Row::Aux, -1};
    } else if (context_.hasAux2()) {
      cursor_ = {light_panel::Row::Aux2, -1};
    } else if (context_.hasAux3()) {
      cursor_ = {light_panel::Row::Aux3, -1};
    } else {
      cursor_ = {light_panel::Row::None, context_.actionCount > 0 ? 0 : -1};
    }
    readFreeSpace();
    active_ = true;
    LOG_DBG("PANEL", "Open (%d actions)", context_.actionCount);
  }

  bool isActive() const { return active_; }

  void close(const std::function<void()>& requestUpdate) {
    active_ = false;
    LOG_DBG("PANEL", "Close");
    const uint8_t on = on_ ? 1 : 0;
    // A panel opened and closed unchanged costs no settings write (write throttling). With no
    // frontlight the values were never the user's to change, so nothing is written either.
    // Compare and save only fields the user actually edited: hardware brightness/warmth may
    // reflect a scheduled warmth ramp or a Candle Fade rather than the stored base profile.
    if (Frontlight.present()) {
      bool changed = false;
      if (onEdited_ && SETTINGS.frontlightOn != on) {
        SETTINGS.frontlightOn = on;
        changed = true;
      }
      if (brightnessEdited_ && SETTINGS.activeFrontlightBrightness() != brightness_) {
        SETTINGS.setActiveFrontlightBrightness(brightness_);
        changed = true;
      }
      if (warmthEdited_ && SETTINGS.activeFrontlightWarmth() != warmth_) {
        SETTINGS.setActiveFrontlightWarmth(warmth_);
        changed = true;
      }
      if (changed) SETTINGS.saveToFile();
    }
    requestUpdate();
  }

  bool handleInput(MappedInputManager& input, const std::function<void()>& requestUpdate) {
    if (!active_) return false;

    // Confirm on a grid button fires it: the keys-only boards have no other way to.
    if (cursor_.onGrid() && cursor_.action < context_.actionCount &&
        input.wasPressed(MappedInputManager::Button::Confirm)) {
      runAction(context_.actions[cursor_.action], requestUpdate);
      return true;
    }

    // A second top swipe puts the panel away: the gesture that opened it is the one the
    // hand is already making.
    if (input.wasMenuGesture() || input.wasPressed(MappedInputManager::Button::Back) ||
        input.wasPressed(MappedInputManager::Button::Confirm)) {
      close(requestUpdate);
      return true;
    }

    int tx = 0;
    int ty = 0;
    const bool down = input.wasScreenTouchDown(tx, ty);
    const bool held = !down && input.isScreenTouchHeld(tx, ty);

    if (!down && !held) {
      // An action fires when the finger comes up inside the button it went down in. Every
      // one of them leaves this screen behind, so none may go off under a thumb that was
      // dragging a track and drifted low.
      const int fired = input.wasScreenTouchReleased() ? actionPressed_ : -1;
      // Cleared either way. A finger that leaves the digitiser without a release event
      // would otherwise leave the press armed, and the next unrelated release would fire
      // a button nobody was touching.
      actionPressed_ = -1;
      dragging_ = light_panel::Row::None;
      if (fired >= 0 && fired < context_.actionCount) {
        runAction(context_.actions[fired], requestUpdate);
        return true;
      }
    }

    if (down || held) {
      const int localY = ty - topInset_;
      // A drag that began on a track owns every following frame, wherever the finger has
      // wandered to: letting the hit test speak again mid-drag would hand the finger to
      // whatever it slid over. `down` repeats the landing point while the contact is a tap
      // candidate, so follow the live position or a small nudge at 0% or 100% does nothing.
      if (dragging_ != light_panel::Row::None) {
        int lx = tx;
        int ly = ty;
        input.isScreenTouchHeld(lx, ly);
        const auto& bar = dragging_ == light_panel::Row::Warmth ? layout_.warmth.bar : layout_.brightness.bar;
        if (setValue(dragging_, light_panel::valueForX(bar, lx, 0, maxFor(dragging_)))) requestUpdate();
        return true;
      }

      const auto hit = light_panel::hitTest(layout_, tx, localY);
      if (actionPressed_ >= 0) {
        // Still down: keep the press only while the finger stays on it.
        if (hit.kind != light_panel::Hit::Kind::Action || hit.action != actionPressed_) actionPressed_ = -1;
        return true;
      }

      if (!light_panel::insidePanel(layout_, tx, localY)) {
        // A tap on the page below is "put it away", not a page turn: the host returns
        // early on a consumed input, so the tap cannot also reach the reader.
        if (down) {
          input.spendTouchContact();
          close(requestUpdate);
        }
        return true;
      }
      if (!down) return true;  // a hold that started on nothing stays on nothing

      switch (hit.kind) {
        // A step or a toggle acts once per press: wasScreenTouchDown stays true for as long
        // as the finger rests, so the contact is spent here or a held finger repeats it.
        case light_panel::Hit::Kind::Toggle:
          input.spendTouchContact();
          on_ = !on_;
          onEdited_ = true;
          applyLight();
          requestUpdate();
          break;
        case light_panel::Hit::Kind::Step:
          input.spendTouchContact();
          cursor_ = {hit.row, -1};
          step(hit.row, hit.delta, requestUpdate);
          break;
        case light_panel::Hit::Kind::Track: {
          cursor_ = {hit.row, -1};
          dragging_ = hit.row;
          const auto& bar = hit.row == light_panel::Row::Warmth ? layout_.warmth.bar : layout_.brightness.bar;
          if (setValue(hit.row, light_panel::valueForX(bar, tx, 0, maxFor(hit.row)))) requestUpdate();
          break;
        }
        case light_panel::Hit::Kind::Action:
          // Armed silently: a pressed-look frame cost a refresh (~400 ms) that the action
          // then waited behind. The action leaves the panel anyway, straight back to the page.
          actionPressed_ = hit.action;
          break;
        default:
          break;
      }
      return true;
    }

    // Buttons: Up/Down move one cursor over the value rows and on through the action grid,
    // Left/Right step a row (the same small step the numeric settings rows use) or move
    // along the grid, and Confirm fires the button under the cursor (above).
    nav_.onPressAndContinuous({MappedInputManager::Button::Up}, [this, &requestUpdate] {
      moveCursor(light_panel::moveVertical(layout_, cursor_, -1), requestUpdate);
    });
    nav_.onPressAndContinuous({MappedInputManager::Button::Down}, [this, &requestUpdate] {
      moveCursor(light_panel::moveVertical(layout_, cursor_, 1), requestUpdate);
    });
    // One step per press, held or not, like the steppers on screen.
    nav_.onPress({MappedInputManager::Button::Left}, [this, &requestUpdate] { stepOrMove(-1, requestUpdate); });
    nav_.onPress({MappedInputManager::Button::Right}, [this, &requestUpdate] { stepOrMove(1, requestUpdate); });
    return true;
  }

  // Records the layout it drew, so handleInput hit-tests exactly what is on screen.
  void render(const GfxRenderer& renderer) const;

  bool processRender(GfxRenderer& renderer) const {
    if (!active_) return false;
    render(renderer);
    renderer.displayBuffer();
    return true;
  }

 private:
  void rebuildContext() {
    context_ = light_panel::Context{};
    if (buildContext_) buildContext_(context_);
  }

  // Read once per opening, not per frame: sdUsedBytes walks the allocation table, which is
  // far too much work to repeat on every drag of the brightness track.
  void readFreeSpace() {
    const uint64_t total = Storage.sdTotalBytes();
    const uint64_t used = Storage.sdUsedBytes();
    freeBytes_ = total > used ? total - used : 0;
    LOG_INF("PANEL", "SD free %lu KB", static_cast<unsigned long>(freeBytes_ / 1024));
  }

  void runAction(const uint8_t function, const std::function<void()>& requestUpdate) {
    // Every action leaves this screen behind, so the panel's own values are written first
    // and the panel is shut before the host acts. The page is repainted once, after the
    // action: repainting on close painted the old page with a full cleanup refresh (about
    // 1.7 s) only for a relayout to replace it straight away.
    close([] {});
    if (runAction_) runAction_(function);
    requestUpdate();
  }

  void drawToggleRow(const GfxRenderer& renderer) const;
  void drawBox(const GfxRenderer& renderer, const light_panel::Rect& rect, const char* label, bool selected) const;
  void drawSliderRow(const GfxRenderer& renderer, const light_panel::StepRow& row, const freeink::Icon& icon,
                     uint8_t value) const;
  void drawAuxRow(const GfxRenderer& renderer, const light_panel::StepRow& row, const char* label) const;
  void drawSteppers(const GfxRenderer& renderer, const light_panel::StepRow& row, bool ink) const;
  void drawCentered(const GfxRenderer& renderer, const light_panel::Rect& rect, const char* text, bool center,
                    bool ink) const;
  bool drawSelection(const GfxRenderer& renderer, const light_panel::StepRow& row) const;

  void applyLight() {
    frontlight::cancelCandleFade();
    Frontlight.setOn(on_);
    if (on_) {
      Frontlight.setBrightness(brightness_);
      Frontlight.setWarmth(warmth_);
    }
  }

  // The top of a row's range: brightness stops at Settings > Max Brightness, warmth runs
  // the whole 0-100.
  static int maxFor(const light_panel::Row row) {
    return row == light_panel::Row::Brightness ? std::max<int>(1, SETTINGS.frontlightMaxBrightness) : 100;
  }

  // Moving either track off zero turns the light back on: the user dragged brightness up,
  // so asking them to also find the toggle would be a puzzle, not a control.
  bool setValue(const light_panel::Row row, const int raw) {
    if (row != light_panel::Row::Brightness && row != light_panel::Row::Warmth) return false;
    const auto next = static_cast<uint8_t>(std::clamp(raw, 0, maxFor(row)));
    uint8_t& target = row == light_panel::Row::Warmth ? warmth_ : brightness_;
    if (target == next) return false;
    target = next;
    if (row == light_panel::Row::Warmth) {
      warmthEdited_ = true;
    } else {
      brightnessEdited_ = true;
      if (next > 0 && !on_) {
        on_ = true;
        onEdited_ = true;
      }
    }
    applyLight();
    return true;
  }

  void step(const light_panel::Row row, const int delta, const std::function<void()>& requestUpdate) {
    if (row == light_panel::Row::Aux || row == light_panel::Row::Aux2 || row == light_panel::Row::Aux3) {
      const auto& fn =
          row == light_panel::Row::Aux3 ? stepAux3_ : (row == light_panel::Row::Aux2 ? stepAux2_ : stepAux_);
      if (!fn || !fn(delta)) return;
      // The row shows the value it just moved, so the text has to be asked for again.
      rebuildContext();
      requestUpdate();
      return;
    }
    const uint8_t current = row == light_panel::Row::Warmth ? warmth_ : brightness_;
    if (setValue(row, current + delta)) requestUpdate();
  }

  void moveCursor(const light_panel::Cursor next, const std::function<void()>& requestUpdate) {
    if (next == cursor_) return;
    cursor_ = next;
    requestUpdate();
  }

  void stepOrMove(const int delta, const std::function<void()>& requestUpdate) {
    if (cursor_.onGrid()) {
      moveCursor(light_panel::moveHorizontal(layout_, cursor_, delta), requestUpdate);
    } else {
      step(cursor_.row, delta, requestUpdate);
    }
  }

  bool active_ = false;
  bool on_ = false;
  bool onEdited_ = false;
  bool brightnessEdited_ = false;
  bool warmthEdited_ = false;
  uint8_t brightness_ = 0;
  uint8_t warmth_ = 0;
  uint64_t freeBytes_ = 0;
  light_panel::Cursor cursor_{light_panel::Row::Brightness, -1};
  light_panel::Row dragging_ = light_panel::Row::None;
  int actionPressed_ = -1;
  light_panel::Context context_{};
  std::function<void(light_panel::Context&)> buildContext_;
  std::function<bool(uint8_t)> runAction_;
  std::function<bool(int)> stepAux_;
  std::function<bool(int)> stepAux2_;
  std::function<bool(int)> stepAux3_;
  mutable int topInset_ = 0;
  mutable light_panel::Layout layout_{};
  ButtonNavigator nav_{120, 350};
};
