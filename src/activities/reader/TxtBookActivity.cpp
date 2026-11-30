#include "TxtBookActivity.h"

#include <I18n.h>
#include <Memory.h>

#include <cstring>

#include "BookReaderPrefs.h"
#include "ReaderPresetMigration.h"
#include "ReaderPresetStore.h"
#include "ReaderPresetsActivity.h"
#include "SdCardFontSystem.h"
#include "activities/settings/TextSettingsActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "util/BookFilingNames.h"

void TxtBookActivity::loadReaderPrefs() {
  const BookReaderPrefs loaded = loadBookReaderPrefs(book()->getCachePath(), ReaderPrefs::fromGlobal());
  prefs_ = loaded.prefs;
  prefsCustom_ = loaded.custom;
  if (loaded.migrated) writeReaderOverride();
}

void TxtBookActivity::writeReaderOverride() const {
  book_reader_prefs::writeOverride(prefsLogTag_, book()->getCachePath(), prefs_);
}

void TxtBookActivity::readerEditSinkThunk(void* ctx, const ReaderPrefs& live) {
  auto* self = static_cast<TxtBookActivity*>(ctx);
  self->readerEdit_ = live;
  book_reader_prefs::persistLiveEdit(self->prefsLogTag_, self->book()->getCachePath(), live, self->prefs_,
                                     self->prefsCustom_);
}

void TxtBookActivity::openReaderSettings() {
  readerEdit_ = prefs_;
  startActivityForResult(
      std::make_unique<TextSettingsActivity>(renderer, mappedInput, &sdFontSystem.registry(), prefs_,
                                             &TxtBookActivity::readerEditSinkThunk, this),
      [this](const ActivityResult&) {
        if (book_reader_prefs::commitEdit(prefsLogTag_, book()->getCachePath(), readerEdit_, prefs_, prefsCustom_)) {
          onPrefsChanged();
        } else {
          requestUpdate();
        }
      });
}

void TxtBookActivity::openReadingThemes() {
  // No Send row: these readers have no path that releases the book for the radio, and a
  // send result would read here as "apply theme 0".
  startActivityForResult(makeUniqueNoThrow<ReaderPresetsActivity>(renderer, mappedInput, prefs_, /*inBook=*/true,
                                                                  /*canSendNearby=*/false),
                         [this](const ActivityResult& res) {
                           const auto* pr = res.isCancelled ? nullptr : std::get_if<PresetResult>(&res.data);
                           const ReaderPreset* preset = pr && !pr->sendNearby ? READER_PRESETS.get(pr->index) : nullptr;
                           if (!preset) {
                             requestUpdate();
                             return;
                           }
                           ReaderPrefs stored = preset->prefs;
                           reader_preset_migration::keepStatusBarWhenAbsent(preset->carriesStatusBar, prefs_, stored);
                           ReaderPrefs adopted;
                           const bool changed = book_reader_prefs::applyIncoming(
                               prefsLogTag_, book()->getCachePath(), stored, prefs_, prefsCustom_, &adopted);
                           if (std::memcmp(&adopted, &stored, sizeof(ReaderPrefs)) != 0) {
                             READER_PRESETS.overwrite(pr->index, adopted);
                           }
                           if (changed) {
                             onPrefsChanged();
                           } else {
                             requestUpdate();
                           }
                         });
}

void TxtBookActivity::askResetReaderSettings() {
  if (!book()) return;
  const std::string name = std::string(bookfiling::fileNameOf(book()->getPath()));
  startActivityForResult(std::make_unique<ConfirmationActivity>(renderer, mappedInput,
                                                                tr(STR_RESET_READER_SETTINGS) + std::string("?"), name),
                         [this](const ActivityResult& res) {
                           if (res.isCancelled) {
                             requestUpdate();
                             return;
                           }
                           book_reader_prefs::resetToGlobal(book()->getCachePath(), prefs_, prefsCustom_);
                           onPrefsChanged();
                         });
}

void TxtBookActivity::askDeleteBook() {
  if (!book()) return;
  // The file name, deliberately, where the EPUB prompt uses the book's title: a TXT
  // "title" is only the file name with its extension removed, so naming the file is both
  // the same information and the more precise answer to "which file is about to go".
  const std::string name = std::string(bookfiling::fileNameOf(book()->getPath()));
  // Deleting a book file is not undoable, so it asks first, the same as deleting a
  // sleep wallpaper does.
  startActivityForResult(
      std::make_unique<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE_BOOK) + std::string("?"), name),
      [this](const ActivityResult& res) {
        if (res.isCancelled) {
          requestUpdate();
          return;
        }
        pendingDeleteBook_ = true;
        onGoHome();
      });
}
