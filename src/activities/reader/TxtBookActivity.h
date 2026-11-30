#pragma once

#include <Txt.h>

#include "ReaderPrefs.h"
#include "activities/Activity.h"

// What the TXT and Markdown readers share: both read a Txt file and keep a per-book
// ReaderPrefs sidecar, and both offer Text Settings, Reading Themes, Reset Settings and
// Delete Book from their book pop-up. The screens and what they do on a result live here
// once; each reader says how to relayout after its prefs change.
class TxtBookActivity : public Activity {
 protected:
  // Per-book look (loaded from <cachePath>/reader_override.bin, or global default).
  ReaderPrefs prefs_;
  bool prefsCustom_ = false;
  ReaderPrefs readerEdit_;
  // Set when Delete Book has been confirmed; the file and its cache are removed in onExit,
  // after the Txt handle is released.
  bool pendingDeleteBook_ = false;

  TxtBookActivity(std::string name, const char* prefsLogTag, GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity(std::move(name), renderer, mappedInput), prefsLogTag_(prefsLogTag) {}

  virtual Txt* book() const = 0;
  // Relayout after prefs_ changed, keeping the reader's place.
  virtual void onPrefsChanged() = 0;

  void loadReaderPrefs();
  void writeReaderOverride() const;
  void openReaderSettings();
  void openReadingThemes();
  void askResetReaderSettings();
  void askDeleteBook();

 private:
  const char* prefsLogTag_;

  static void readerEditSinkThunk(void* ctx, const ReaderPrefs& live);
};
