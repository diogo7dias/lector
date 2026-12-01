#pragma once
#include <ArduinoJson.h>
#include <PersistableStore.h>

#include <cstdint>
#include <string>

class CrossPointState : public PersistableStore<CrossPointState> {
  CrossPointState() = default;

  friend class PersistableStore<CrossPointState>;

 public:
  std::string openEpubPath;
  // The screen the open book was launched from: a short Back in the reader returns there.
  // Saved with openEpubPath, because the wake that reopens the book is a chip reset.
  // libraryRow is the Library row that opened it, so Back lands on the same row.
  // libraryTab, libraryGroup and libraryGroupRow preserve Authors/Series drill-down
  // across reader exit and deep sleep.
  enum class ReaderOrigin : uint8_t { Home = 0, FileBrowser = 1, Library = 2, Count };
  ReaderOrigin readerOrigin = ReaderOrigin::Home;
  uint16_t libraryRow = 0;
  uint8_t libraryTab = 0;
  uint16_t libraryGroupRow = 0;
  std::string libraryGroup;
  uint8_t readerActivityLoadCount = 0;
  bool lastSleepFromReader = false;
  // Hands out the "read order" stamp the library screens sort by: one number per reading
  // session, only ever compared with another. A counter rather than a clock because this
  // firmware sets no FAT timestamps and most boards have no RTC, so the card itself cannot
  // say which book was read last.
  uint32_t readOrderCounter = 0;
  // Set once the reading badges have been seeded from the recents list, which is a
  // one-time upgrade step for books read before the markers existed.
  bool readingBadgesSeeded = false;
  // True once the low-battery warning has been shown for this drain. Persisted because
  // sleep is a chip reset: a RAM-only flag would re-warn on every wake below the
  // threshold. Cleared again once the charge climbs back over LOW_BATTERY_CLEAR_PERCENT.
  bool lowBatteryWarned = false;
  // Wallpaper the last sleep screen actually rendered, or empty when the sleep screen
  // was not a wallpaper. Deep sleep is a chip reset, so the wake has no other way to
  // know what the panel is holding. The wake uses it to tell a wallpaper sleep from a
  // logo one (the two take different unlock paths), and the reader menu uses it to
  // favorite, pause or delete the image the lock screen last showed.
  std::string lastSleepWallpaperPath;

  // Sleep wallpaper index (/.crosspoint/sleep_index.bin) snapshot + rotation
  // cursor. The index file itself lives on SD; these scalars are all the RAM
  // the rotation ever holds. Snapshot halves detect folder changes at cold
  // boot; cursor fields drive the shuffled no-repeat lap; sleepFreshNext marks
  // the start of the fresh (appended, served-next) record region. Defaults
  // mean "no index yet" so a missing key forces a first build.
  uint32_t sleepIndexLiveCount = 0;     // wallpapers counted at last reconcile
  uint32_t sleepIndexFingerprint = 0;   // order-independent folder fingerprint
  uint8_t sleepIndexDirId = 0;          // 0 = /sleep, 1 = /.sleep
  bool sleepIndexDirty = false;         // a mutation hook flagged the folder
  bool sleepIndexNeedsRebuild = false;  // pick exhausted its skip budget
  // Records whose file is gone (deleted or moved out) but whose slot is still
  // in the index. Maintained in place by the delete hooks so a delete costs no
  // folder walk; the pick skips these slots and a compacting rebuild is
  // deferred until the lap ends or the ratio passes deadSlotsDemandRebuild().
  uint32_t sleepIndexDeadSlots = 0;
  // Last live directory slot at the last reconcile. On the Xteink boards a
  // battery lock is a full power cut, so every unlock arrives as a power-on
  // reset — this probe result is what lets those boots skip the folder walk
  // when nothing was added (FAT appends extend the slot tail).
  uint32_t sleepIndexTailSlot = 0;
  // The sleep folder's own FAT modify date and time at the last reconcile,
  // packed as (date << 16) | time. Second signal beside the slot tail: a delete
  // frees its slots in place, so files added later can reuse those holes and
  // leave the tail identical while the folder's timestamp still moves. 0 means
  // the driver reported none, and the comparison then falls back to the tail.
  uint32_t sleepIndexDirStamp = 0;
  uint32_t sleepCursorPos = 0;
  uint32_t sleepCursorMult = 1;
  uint32_t sleepCursorOff = 0;
  uint32_t sleepCursorSeededCount = 0;
  bool sleepCursorSeeded = false;
  uint32_t sleepFreshNext = 0;

  // Daily active reading time for the "Time Read Today" status bar slot. Saved on reader
  // exit alongside the rest of state.json (never per minute). todayReadDay is YYYYMMDD in
  // the user's local zone (0 = unset).
  uint32_t todayReadDay = 0;
  uint32_t todayReadSeconds = 0;

  static const char* getFilePath() { return "/.crosspoint/state.json"; }
  void toJson(JsonDocument& doc) const;
  bool fromJson(JsonVariantConst doc);
};

// Helper macro to access state
#define APP_STATE CrossPointState::getInstance()
