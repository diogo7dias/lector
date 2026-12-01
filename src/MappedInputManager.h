#pragma once

#include <HalGPIO.h>

#include "ButtonMapping.h"
#include "ListSwipeGesture.h"
#include "activities/reader/ReaderTouchZones.h"
#include "components/HintBandGeometry.h"
#include "components/KeyFocus.h"
#include "util/ReleaseGate.h"

class GfxRenderer;

class MappedInputManager {
 public:
  using Button = button_mapping::Button;
  enum class SwipeDir { None, Left, Right, Up, Down };

  struct Labels {
    const char* btn1;
    const char* btn2;
    const char* btn3;
    const char* btn4;
  };

  MappedInputManager(HalGPIO& gpio, const GfxRenderer& renderer) : gpio(gpio), renderer(renderer) {}

  void update() const {
    gpio.update();
    // HalGPIO exposes touch taps as one-shot release events. Latch once per poll so
    // settings' button, row, and FreeInkUI routes all see the same tap.
    touchTapValid = gpio.wasTouchTap(touchTapX, touchTapY);
    if (!touchTapValid) hintStroke.tapOver();
    // After the poll and before anything queries the buttons: the gate has to see this
    // pass's edges to decide whether the release it is waiting for has gone by.
    releaseGate.tick(buttonMask(&HalGPIO::isPressed), buttonMask(&HalGPIO::wasReleased));
    listScrollPolled_ = false;
    backSeen_ = false;
    if (buttonMask(&HalGPIO::wasPressed) != 0) key_focus::keyPressedHere() = true;
    float heldX = 0.0f;
    float heldY = 0.0f;
    if (!gpio.isTouchHeldAt(heldX, heldY)) {
      menuDrag_ = EdgeDrag::Idle;
      bottomDrag_ = EdgeDrag::Idle;
      sideDrag_ = EdgeDrag::Idle;
    }
  }
  // See components/KeyFocus.h.
  bool showsSelection() const { return key_focus::showsSelection(gpio.hasTouch()); }

  // Swallow the release of whatever button is held right now. A screen that acted on the
  // press and opened another screen calls this, so the lift cannot act again on what it
  // opened. Button counterpart of the touch path's takeScreenTouchDown(). A hint-band
  // tap owes its release the same way, with no key held to gate on, so the owed one is
  // dropped here too: a pop-back (a confirmation answered by tap) never re-enters the
  // screen it returns to.
  void suppressHeldButtonRelease() const {
    releaseGate.arm(buttonMask(&HalGPIO::isPressed));
    hintStroke.clear();
    confirmReleaseSuppressed = true;
  }

  // True while any physical button is down.
  bool isAnyPressed() const;
  // One bit per physical button for which `query` holds this pass.
  uint8_t buttonMask(bool (HalGPIO::*query)(uint8_t) const) const;
  bool wasPressed(Button button) const;
  bool wasReleased(Button button) const;
  bool isPressed(Button button) const;
  bool hasTouch() const;
  // The front-button hardware id a tap on the hint band stands for, or -1. Non-consuming.
  int tappedHintHardware() const;
  // True when a tap landed on one of the rows the last list draw painted; `item` is that
  // row. False when the tap was somewhere else, nothing tappable was drawn, or the board
  // has no touch panel. The routing point for the screens that paint their own rows
  // instead of going through FreeInkUI (home, the file browser, the end-of-book
  // suggestions). None of them holds an action that cannot be undone, so a tap opens.
  bool wasRowTapped(int& item) const;
  // True when a logical point sits in the button-hint band. A tap there belongs
  // to the button painted under it, so a screen that also routes taps of its own
  // (every FreeInkUI screen) has to leave it alone, or the row under the band
  // eats the press.
  bool isInHintBand(int x, int y) const;
  // Both answer false for a contact in the hint band: those pixels are the button painted
  // there, and it is answered through wasPressed()/wasReleased(). A screen that routes taps
  // of its own therefore never has to test the band itself, and cannot forget to.
  bool wasScreenTapped(int& x, int& y) const;
  bool wasScreenTouchDown(int& x, int& y) const;
  // Same query, but the contact is spent by asking: it answers true once and the rest of
  // the contact, including its lift, reaches nobody. A screen that acts on the touch-down
  // itself must use this. wasScreenTouchDown() is level-triggered, so a finger still down
  // on the next pass answers true again, and a screen that changed what its cells mean
  // (a category opening, a value toggling) would act a second time on whatever now sits
  // under the finger.
  bool takeScreenTouchDown(int& x, int& y);
  // Drops the rest of the current contact, lift included. For a screen that acted on a
  // touch it did not spend by asking (a control that has to keep the contact alive for a
  // drag, and only then decides the touch was a button press instead).
  void spendTouchContact();
  bool isScreenTouchHeld(int& x, int& y) const;
  bool wasScreenLongPress(int& x, int& y, bool keepContact = false) const;
  // Two fingers on the panel, in logical (oriented) coordinates.
  bool getTwoFingerTouch(int& x1, int& y1, int& x2, int& y2) const;
  bool wasScreenTouchReleased() const;
  SwipeDir wasSwipe() const;
  bool wasHomeGesture(bool allowBottomSwipe = true) const;
  bool wasBottomEdgeUpSwipe(float edgeFrac = list_swipe::HOME_EDGE_FRAC_Y) const;
  bool wasReaderMenuSwipeUp() const;
  reader_touch::EdgeSwipe wasSideEdgeInwardSwipe(bool checkLeft, bool checkRight) const;
  bool wasMenuGesture() const;
  // Reader surfaces use this to keep a page-back swipe from becoming an exit.
  bool wasBackGesture() const;
  // A screen read Back this pass, by key, hint tap or edge swipe. ActivityManager asks when
  // a screen closes, to tell Back from any other way out (MenuReturn).
  bool backSeenThisPass() const { return backSeen_; }
  // A touch control that stands for Back (a status screen's Cancel) says so here.
  void noteBack() const { backSeen_ = true; }
  // Vertical swipe over the body of a list screen, with the gesture bands excluded.
  // ButtonNavigator turns it into the same movement the nav buttons make.
  list_swipe::Scroll wasListScrollSwipe() const;
  bool wasAnyPressed() const;
  bool wasAnyReleased() const;
  // The user is interacting right now: a press/release edge this pass, a button
  // down, or a finger on the panel. Background layout defers on it.
  bool isInputActive() const;
  unsigned long getHeldTime() const;
  const GfxRenderer& getRenderer() const { return renderer; }
  Labels mapLabels(const char* back, const char* confirm, const char* previous, const char* next) const;
  // Maps four screen-direction labels onto the two physical front-button roles
  // using the same live-orientation transform as ScreenLeft/Right/Up/Down.
  Labels mapDirectionalLabels(const char* back, const char* confirm, const char* left, const char* right,
                              const char* up, const char* down) const;
  // Returns the raw front button index that was pressed this frame (or -1 if none).
  int getPressedFrontButton() const;

  // Power-release gating for the reader's double-click detector. main.cpp owns the state and
  // sets this once per loop pass, before any consumer reads an edge.
  //
  //  - suppress: hide this pass's power release from everyone while the detector waits to
  //    see whether a second click is coming. Without it the release would still reach
  //    main's FORCE_REFRESH check and the reader's page-turn / footnote handlers, and the
  //    delay would buy nothing.
  //  - inject: manufacture a release on the pass the detector rules the click Single. Every
  //    downstream consumer then sees exactly the edge it would have seen without the
  //    feature, only ~280 ms later, so none of them needs to know the detector exists.
  //
  // Only Button::Power is affected, and only until the next call — main.cpp clears it every
  // pass, so a stale override cannot outlive the loop iteration that set it.
  void setPowerReleaseOverride(const bool suppress, const bool inject) {
    powerReleaseSuppressed = suppress;
    powerReleaseInjected = inject;
  }

  // The same gating for the two side keys and for the capacitive Home key, driven by the
  // per-button bindings router (see util/ButtonRouter.h). main.cpp sets these once per
  // loop pass, before any consumer reads an edge, and clears them every pass.
  //
  //  - suppressEdges: hide this key's press and release from everyone while the router
  //    decides which gesture it was. Without it the release would still turn the page
  //    before the double-click window closed.
  //  - suppressHeld: hide the key's held state too. Only a bound hold needs this, and it
  //    is what costs that key its hold-to-repeat: one key cannot both repeat while held
  //    and fire a different action at half a second.
  //  - injectPress / injectRelease: manufacture the held-back edges on the pass the router
  //    rules the gesture a plain single click, and on the pass after it. Both are needed and
  //    they cannot share a pass: every side-key consumer in the firmware steps on the PRESS
  //    (ReaderUtils::detectPageTurn, ButtonNavigator::onStep), while release-stepping lists
  //    take the release, and a key that pressed and released in one frame would move twice.
  //
  // A key the router does not intercept is never touched, which is why nobody who leaves
  // the bindings alone can feel this.
  void setSideKeyOverride(uint8_t hardware, bool suppressEdges, bool suppressHeld, bool injectPress,
                          bool injectRelease);
  // The Home key reports taps, not edges, so it needs only hiding and replaying.
  void setHomeKeyOverride(const bool suppress, const bool inject) {
    homeKeySuppressed = suppress;
    homeKeyInjected = inject;
  }
  // Synthesizes a two-pass Confirm press+release for the LP_MENU_CONFIRM button binding.
  void setConfirmOverride(const bool injectPress, const bool injectRelease) {
    confirmInjectPress = injectPress;
    confirmInjectRelease = injectRelease;
  }
  bool takeConfirmReleaseSuppressed() const {
    const bool suppressed = confirmReleaseSuppressed;
    confirmReleaseSuppressed = false;
    return suppressed;
  }
  void clearBindingOverrides();

  // True when the control axis is flipped relative to the physical buttons: the user opted into
  // orientation-following front buttons AND the screen is *currently rendered* rotated (INVERTED /
  // LANDSCAPE_CCW). Keyed on the live renderer orientation rather than the persisted reader setting,
  // so portrait UI (home, settings) never swaps while the reader and its menus do.
  [[nodiscard]] bool isNavDirectionSwapped() const;

 private:
  HalGPIO& gpio;
  // Logical-to-physical button mapping depends on what the user is actually looking at: when the
  // screen is rendered rotated, the directional buttons must flip to match. The renderer is the only
  // authority on the *live* orientation (the reader rotates it and restores portrait on exit), so we
  // read it here instead of CrossPointSettings.orientation, which is just the persisted reader
  // preference and stays "rotated" even while portrait UI like home/settings is on screen.
  const GfxRenderer& renderer;

  button_mapping::Config mappingConfig() const;
  Button mapScreenDirection(Button button) const;
  Labels mapFrontLabels(const char* back, const char* confirm, const char* left, const char* right) const;
  bool mapButton(Button button, bool (HalGPIO::*fn)(uint8_t) const) const;
  // Fetch the pending swipe (if any) and map both endpoints to logical screen coords
  bool decodeSwipe(int& sx, int& sy, int& ex, int& ey) const;
  void rememberTouchHeldTime() const;

 public:
  // Drops a synthetic hint-band release that has not been delivered yet. See
  // hint_band::TapStroke::clear().
  void clearHintTap() { hintStroke.clear(); }

 private:
  // A tap on the hint band stands for a whole button stroke: see hint_band::TapStroke.
  mutable hint_band::TapStroke hintStroke;

  // See suppressHeldButtonRelease().
  mutable input_gate::ReleaseGate releaseGate;

  // Top-edge pull-down state (see wasMenuGesture). The SDK's swipe is a flick: under
  // 700 ms, over 60 px. A hand pulling a panel down from the edge is slower than that far
  // more often than not, so the gesture is also tracked directly here, across passes,
  // with no time limit at all. -1 = not armed.
  mutable int menuDragStartX_ = -1;
  mutable int menuDragStartY_ = -1;
  // Idle: no contact. Tracking: a contact is live and the drag has not fired. Fired: it
  // already fired for this contact and stays quiet until the contact lifts. The start point
  // is taken on the pass Tracking begins, which is the only way to catch a finger that is
  // already moving: the tap-candidate query (wasScreenTouchDown) is false for anything past
  // tap slop, so a swipe never reports a "down" at all.
  enum class EdgeDrag : uint8_t { Idle, Tracking, Fired };
  mutable EdgeDrag menuDrag_ = EdgeDrag::Idle;

  // Bottom-edge pull-up state (see wasBottomEdgeUpSwipe). Mirrors the top-edge drag
  // tracker so slow deliberate pulls work alongside fast flicks.
  mutable int bottomDragStartX_ = -1;
  mutable int bottomDragStartY_ = -1;
  mutable EdgeDrag bottomDrag_ = EdgeDrag::Idle;

  // Left/right outer-edge inward drag state (see wasSideEdgeInwardSwipe). Only tracks when
  // the reader actually has a left or right edge swipe action bound.
  mutable int sideDragStartX_ = -1;
  mutable int sideDragStartY_ = -1;
  mutable EdgeDrag sideDrag_ = EdgeDrag::Idle;

  // List scroll drag (see wasListScrollSwipe): the same per-pass tracking, so a slow drag
  // pages a list the way a flick does. One page per contact.
  mutable int listDragStartX_ = 0;
  mutable int listDragStartY_ = 0;
  mutable bool listDragTracking_ = false;
  // A list asks once per direction each pass, and the drag suppresses the contact when it
  // fires, so the pass's answer is latched for every later ask.
  mutable bool listScrollPolled_ = false;
  mutable list_swipe::Scroll listScrollThisPass_ = list_swipe::Scroll::None;
  // Some query this pass answered yes to a Back press or release (backSeenThisPass).
  mutable bool backSeen_ = false;

  bool powerReleaseSuppressed = false;
  bool powerReleaseInjected = false;

  // Router gating, one slot per side key. Indexed by sideKeySlot(); a hardware id that is
  // not a side key has no slot and is never gated.
  struct SideKeyOverride {
    bool suppressEdges = false;
    bool suppressHeld = false;
    bool injectPress = false;
    bool injectRelease = false;
  };
  static int sideKeySlot(uint8_t hardware);
  SideKeyOverride sideKeyOverrides[2];
  bool homeKeySuppressed = false;
  bool homeKeyInjected = false;
  bool confirmInjectPress = false;
  bool confirmInjectRelease = false;
  mutable bool confirmReleaseSuppressed = false;

  // A touch tap is latched in update(); all consumers must read the same release event.
  mutable bool touchTapValid = false;
  mutable float touchTapX = 0.0f;
  mutable float touchTapY = 0.0f;

  mutable bool touchHeldOverrideValid = false;
  mutable unsigned long touchHeldOverrideMs = 0;
  mutable unsigned long touchHeldOverrideAt = 0;
};
