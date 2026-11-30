#pragma once

#include <Logging.h>

#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "ActivityManager.h"  // for using the ActivityManager singleton
#include "ActivityNames.h"
#include "ActivityResult.h"
#include "GfxRenderer.h"
#include "MappedInputManager.h"
#include "MenuReturn.h"
#include "RenderLock.h"
#include "util/ScreenshotInfo.h"

class Activity {
  friend class ActivityManager;

 protected:
  std::string name;
  GfxRenderer& renderer;
  MappedInputManager& mappedInput;

  ActivityResultHandler resultHandler;
  ActivityResult result;
  // The menu Back from the child on top returns to, when a menu row opened it (MenuReturn.h).
  MenuReturn menuReturn;

 public:
  explicit Activity(std::string name, GfxRenderer& renderer, MappedInputManager& mappedInput)
      : name(std::move(name)), renderer(renderer), mappedInput(mappedInput) {}
  virtual ~Activity() = default;
  virtual void onEnter();
  virtual void onExit();
  virtual void loop() {}

  virtual void render(RenderLock&&) {}

  // If immediate is true, the update will be triggered immediately.
  // Otherwise, it will be deferred until the end of the current loop iteration.
  virtual void requestUpdate(bool immediate = false);

  // Request an immediate render and block until it completes.
  virtual void requestUpdateAndWait();

  virtual bool skipLoopDelay() { return false; }
  virtual bool preventAutoSleep() { return false; }
  // True while the activity has lent the SD card to someone else (USB Drive). main.cpp
  // and ActivityManager then run only this activity's loop: no sleep, screenshots,
  // bindings or screen changes, since each of those reaches for the card.
  virtual bool requiresExclusiveStorageLoop() const { return false; }
  virtual bool isReaderActivity() const { return false; }
  // True for the reading surfaces night mode inverts (EPUB/TXT/XTC). Resolved
  // per render by ActivityManager, so menus, overlays, and every other screen
  // keep normal polarity without managing the display flag themselves.
  virtual bool appliesNightMode() const { return false; }
  // Returns true when the activity schedules its own forced refresh.
  virtual bool handleForcedRefresh() { return false; }
  // A child screen just closed over this one. Readers clean the next paint so the child
  // (menu, keyboard, popup) does not stay ghosted under the page.
  virtual void onRevealed() {}
  // A child screen is about to open over this one: drop deferrable work that holds memory.
  // Runs with the RenderLock held.
  virtual void onCovered() {}
  // A screen a silent restart can rebuild, as the place Back returns to: its
  // ActivityManager::Opener and the row it is on (ActivityManager::backTrail()).
  virtual bool restartStep(uint8_t& /*opener*/, int& /*row*/) const { return false; }

  // Turn the screen. False means this screen does not own an orientation, and the host
  // persists the setting instead: only the readers lay out against it, so everywhere else
  // the new orientation is simply what the next book opens in.
  virtual bool applyReaderOrientation(uint8_t orientation) {
    (void)orientation;
    return false;
  }

  // Per-button bindings (Settings > Controls > Buttons). The router picks the in-book set
  // of bindings while a book is open, so the same key can page a book and open the light
  // panel on the home screen.
  virtual bool isBookContext() const { return false; }
  // Run a bound action on this screen. False means "not consumed": either this screen
  // cannot run it, or it is bound but impossible right now (no footnote on the page, no
  // KOReader credentials). ActivityManager then tries the actions that work anywhere.
  virtual bool runBoundAction(uint8_t function) {
    (void)function;
    return false;
  }
  // The light panel's aux row: the one value this screen lets the panel step. Fill `out`
  // with the label and the current value ("Text Size 17") and return true; false leaves
  // the row out of the panel entirely.
  virtual bool lightPanelAuxText(char* out, size_t length) const {
    (void)out;
    (void)length;
    return false;
  }
  // Move that value by -1 or +1. True means it changed and the screen has redrawn itself.
  virtual bool lightPanelStepAux(int delta) {
    (void)delta;
    return false;
  }
  // Whether the light panel's action grid offers `action` on this screen. A reader whose
  // layout ignores a setting leaves its tile out rather than show a button that does nothing.
  virtual bool lightPanelOffers(uint8_t action) const {
    (void)action;
    return true;
  }
  // Optional second stepper row below the first aux row (e.g. Library Filter below Sort).
  virtual bool lightPanelAux2Text(char* out, size_t length) const {
    (void)out;
    (void)length;
    return false;
  }
  virtual bool lightPanelStepAux2(int delta) {
    (void)delta;
    return false;
  }
  // Optional third stepper row below Aux2 (e.g. Library View: List / Grid).
  virtual bool lightPanelAux3Text(char* out, size_t length) const {
    (void)out;
    (void)length;
    return false;
  }
  virtual bool lightPanelStepAux3(int delta) {
    (void)delta;
    return false;
  }
  // The browser order changed under this screen (the light panel's Sort row). Only the
  // file browser is laid out against it, and it has to re-read the folder rather than
  // re-sort what it drew: Last Read reads a key per book off the card.
  virtual void onBookOrderChanged() {}
  // Calm mode toggled while this screen is active: readers relayout/repaint without mutating prefs.
  virtual void onCalmModeChanged() {}
  virtual bool isHomeActivity() const { return false; }
  virtual ScreenshotInfo getScreenshotInfo() const { return {}; }

  // Start a new activity without destroying the current one
  // Note: requestUpdate() will be invoked automatically once resultHandler finishes
  void startActivityForResult(std::unique_ptr<Activity>&& activity, ActivityResultHandler resultHandler);

  // Set the result to be passed back to the previous activity when this activity finishes
  void setResult(ActivityResult&& result);

  // Finish this activity and return to the previous one on the stack (if any)
  void finish();

  // Shorthands for the two jumps most activities make.
  void onGoHome(HomeMenuItem item = HomeMenuItem::NONE);
  void onSelectBook(const std::string& path);
};
