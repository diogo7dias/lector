#pragma once

#include <BoardConfig.h>
#include <ClockZones.h>
#include <HalClock.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <I18n.h>
#include <SdCardFontRegistry.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "KOReaderCredentialStore.h"
#include "ReaderFontSizes.h"
#include "SettingInfo.h"
#include "frontlight/FrontlightBootPolicy.h"
#include "util/BoundMenuLabels.h"
#include "util/DictionaryRegistry.h"

// Labels for the three bindings that share LONG_PRESS_MENU_FUNCTION (Long-press Menu,
// Menu Hold, Double-Click Power). ENUM settings persist by INDEX, so entry i MUST be the
// label for enum value i; walking the values in order is what guarantees that, rather than
// a hand-written list that could be reordered and silently reinterpret every saved binding.
// Binding values that keep their slot but are no longer offered. Shared by all three
// binding rows so one of them cannot quietly go on offering a retired action.
inline std::vector<uint8_t> retiredBoundFunctions() {
  return {CrossPointSettings::LP_MENU_SELECT_CHAPTER, CrossPointSettings::LP_MENU_GO_TO_PERCENT,
          CrossPointSettings::LP_MENU_TEXT_SETTINGS, CrossPointSettings::LP_MENU_READING_STATS};
}

// The rows below act from inside the input a Quick Lock stops, so a lock set from one
// could never be released. Only the Buttons screen offers it.
inline std::vector<uint8_t> hiddenFromHoldRows() {
  auto hidden = retiredBoundFunctions();
  hidden.push_back(CrossPointSettings::LP_MENU_QUICK_LOCK);
  return hidden;
}

inline std::vector<StrId> boundFunctionLabels() {
  std::vector<StrId> labels;
  labels.reserve(CrossPointSettings::LONG_PRESS_MENU_FUNCTION_COUNT);
  for (uint8_t value = 0; value < CrossPointSettings::LONG_PRESS_MENU_FUNCTION_COUNT; value++) {
    labels.push_back(boundMenuActionLabel(value));
  }
  return labels;
}

// Build the font family setting dynamically. When registry is non-null, SD card fonts
// are appended after the built-in fonts. Otherwise only built-in fonts are listed.
inline SettingInfo buildFontFamilySetting(const SdCardFontRegistry* registry) {
  // Built-in font labels (StrId). One entry: ChareInk is the only compiled-in reading
  // family, and BUILTIN_FONT_COUNT is what the index arithmetic below counts on.
  std::vector<StrId> enumValues = {StrId::STR_CHAREINK};
  // Runtime string labels for SD card fonts
  std::vector<std::string> enumStringValues;

  // Reserve: first CrossPointSettings::BUILTIN_FONT_COUNT entries use StrId, rest use strings
  if (registry) {
    const auto& families = registry->getFamilies();
    enumStringValues.reserve(families.size());
    std::transform(families.begin(), families.end(), std::back_inserter(enumStringValues),
                   [](const SdCardFontFamilyInfo& f) { return f.name; });
  }

  // Capture the SD font count for the lambdas
  const int sdFontCount = static_cast<int>(enumStringValues.size());

  // Total option count = built-in + SD card families
  // For the combined enumStringValues: we need all entries as strings (built-in names + SD names)
  // The render code checks enumStringValues first, then enumValues. So we build enumStringValues
  // with all options when SD fonts are present.
  std::vector<std::string> allStringValues;
  if (sdFontCount > 0) {
    allStringValues.push_back(I18N.get(StrId::STR_CHAREINK));
    allStringValues.insert(allStringValues.end(), enumStringValues.begin(), enumStringValues.end());
  }

  SettingInfo s;
  s.nameId = StrId::STR_FONT_FAMILY;
  s.type = SettingType::ENUM;
  s.enumValues = std::move(enumValues);
  s.enumStringValues = std::move(allStringValues);
  s.key = "fontFamily";
  s.category = StrId::STR_CAT_READER;
  s.inTextSettings = true;  // matches the static font-family entry it replaces

  // Capture registry families by copy for the lambdas
  std::vector<std::string> sdFamilyNames;
  if (registry) {
    const auto& families = registry->getFamilies();
    sdFamilyNames.reserve(families.size());
    std::transform(families.begin(), families.end(), std::back_inserter(sdFamilyNames),
                   [](const SdCardFontFamilyInfo& f) { return f.name; });
  }

  s.valueGetter = [sdFamilyNames]() -> uint8_t {
    // If an SD card font is selected, find its index
    if (SETTINGS.sdFontFamilyName[0] != '\0') {
      for (int i = 0; i < static_cast<int>(sdFamilyNames.size()); i++) {
        if (sdFamilyNames[i] == SETTINGS.sdFontFamilyName) {
          return static_cast<uint8_t>(CrossPointSettings::BUILTIN_FONT_COUNT + i);
        }
      }
      // SD font name not found in registry — fall through to built-in
    }
    return SETTINGS.fontFamily < CrossPointSettings::BUILTIN_FONT_COUNT ? SETTINGS.fontFamily : 0;
  };

  s.valueSetter = [sdFamilyNames](uint8_t v) {
    if (v < CrossPointSettings::BUILTIN_FONT_COUNT) {
      SETTINGS.fontFamily = v;
      SETTINGS.sdFontFamilyName[0] = '\0';
    } else {
      int sdIdx = v - CrossPointSettings::BUILTIN_FONT_COUNT;
      if (sdIdx < static_cast<int>(sdFamilyNames.size())) {
        strncpy(SETTINGS.sdFontFamilyName, sdFamilyNames[sdIdx].c_str(), sizeof(SETTINGS.sdFontFamilyName) - 1);
        SETTINGS.sdFontFamilyName[sizeof(SETTINGS.sdFontFamilyName) - 1] = '\0';
      }
    }
  };

  return s;
}

// Build the font size setting dynamically: the options are the point sizes the
// active family actually ships, so an SD family built at 10/12/14 offers three
// sizes and a family built at 8..18 offers six. The selected point size persists
// in SETTINGS.fontPointSize (saved/loaded manually in CrossPointSettings::
// toJson/fromJson — the generic loop skips dynamic entries), while the ENUM
// contract shared with the web UI stays index-based.
inline SettingInfo buildFontSizeSetting(const SdCardFontRegistry* registry) {
  // Captured by copy: getSettingsList() returns by value and the lambdas outlive
  // this call, so they must not reference the registry.
  const std::vector<uint8_t> sizes = readerFontPointSizes(registry, SETTINGS.sdFontFamilyName);

  // "pt" is deliberately not translated — see the matching note in
  // TextSettingsActivity::rebuildSizeList().
  std::vector<std::string> labels;
  labels.reserve(sizes.size());
  for (const uint8_t pt : sizes) {
    labels.push_back(std::to_string(pt) + " pt");
  }

  SettingInfo s;
  s.nameId = StrId::STR_FONT_SIZE;
  s.type = SettingType::ENUM;
  s.enumStringValues = std::move(labels);
  s.key = "fontSize";
  s.category = StrId::STR_CAT_READER;
  s.inTextSettings = true;  // matches the static font-size entry it replaces

  s.valueGetter = [sizes]() -> uint8_t {
    const uint8_t pt = snapToNearestPointSize(sizes, SETTINGS.fontPointSize);
    for (int i = 0; i < static_cast<int>(sizes.size()); i++) {
      if (sizes[i] == pt) return static_cast<uint8_t>(i);
    }
    return 0;
  };

  s.valueSetter = [sizes](uint8_t v) {
    if (v < sizes.size()) SETTINGS.fontPointSize = sizes[v];
  };

  return s;
}

// Build the dictionary selection setting dynamically from the folders discovered
// under /dictionaries. "None" plus one option per dictionary; the selected folder
// name persists in SETTINGS.dictionaryName (saved/loaded manually in
// CrossPointSettings::toJson/fromJson — the generic loop skips dynamic entries).
inline SettingInfo buildDictionarySetting(const std::vector<DictionaryEntry>& dictionaries) {
  static_assert(sizeof(CrossPointSettings::dictionaryName) >= DictionaryRegistry::MAX_NAME_BYTES,
                "dictionaryName must hold any folder name DictionaryRegistry lists");
  std::vector<std::string> folderNames;
  folderNames.reserve(dictionaries.size());
  std::transform(dictionaries.begin(), dictionaries.end(), std::back_inserter(folderNames),
                 [](const DictionaryEntry& d) { return d.name; });

  SettingInfo s;
  s.nameId = StrId::STR_DICTIONARY;
  s.type = SettingType::ENUM;
  s.enumStringValues.reserve(folderNames.size() + 1);
  s.enumStringValues.push_back(I18N.get(StrId::STR_NONE_OPT));
  s.enumStringValues.insert(s.enumStringValues.end(), folderNames.begin(), folderNames.end());
  s.category = StrId::STR_CAT_READER;

  s.valueGetter = [folderNames]() -> uint8_t {
    for (size_t i = 0; i < folderNames.size(); i++) {
      if (folderNames[i] == SETTINGS.dictionaryName) {
        return static_cast<uint8_t>(i + 1);
      }
    }
    return 0;  // "None", also when the stored folder no longer exists
  };

  s.valueSetter = [folderNames](uint8_t v) {
    if (v == 0 || v > folderNames.size()) {
      SETTINGS.dictionaryName[0] = '\0';
      return;
    }
    strncpy(SETTINGS.dictionaryName, folderNames[v - 1].c_str(), sizeof(SETTINGS.dictionaryName) - 1);
    SETTINGS.dictionaryName[sizeof(SETTINGS.dictionaryName) - 1] = '\0';
  };

  return s;
}

// Shared settings list used by both the device settings UI and the web settings API.
// Each entry has a key (for JSON API) and category (for grouping).
// ACTION-type entries and entries without a key are device-only.
//
// forEachBaseSetting() builds each fixed entry, hands it to `visit`, then frees it, so the
// list costs no heap between walks and one entry at a time during one (upstream #4085).
// Persistence walks it on load and on every save, including with little heap left.
// Entries are valid only during the callback; getSettingsList() collects an owning list.
// When an SdCardFontRegistry is supplied AND has SD card fonts installed, its font-family
// entry is replaced with a registry-aware version. The font-size entry is always rebuilt,
// since its options are point sizes read from the active family rather than a fixed enum.
// noinline so every translation unit shares the one out-of-line copy of the ~15 KB builder
// below instead of inlining it into each caller.
using SettingVisitor = void (*)(void* context, SettingInfo& info);

static_assert(clock_zones::UTC_INDEX == 17, "CrossPointSettings::clockTimezone defaults to UTC");

[[gnu::noinline]] inline void forEachBaseSetting(const SettingVisitor visit, void* const context) {
  const auto emit = [visit, context](auto&& info) { visit(context, info); };
  // Enum settings are persisted as numeric values. Assign these labels by enum
  // value so a reordered menu or enum cannot silently swap their behavior.
  // Index-aligned with SLEEP_SCREEN_MODE: every face is offered, in CrossPoint's order.
  std::vector<StrId> sleepScreenValues(CrossPointSettings::SLEEP_SCREEN_MODE_COUNT, StrId::STR_NONE_OPT);
  sleepScreenValues[CrossPointSettings::DARK] = StrId::STR_DARK;
  sleepScreenValues[CrossPointSettings::LIGHT] = StrId::STR_LIGHT;
  sleepScreenValues[CrossPointSettings::CUSTOM] = StrId::STR_CUSTOM;
  sleepScreenValues[CrossPointSettings::COVER] = StrId::STR_COVER;
  sleepScreenValues[CrossPointSettings::COVER_CUSTOM] = StrId::STR_COVER_CUSTOM;
  sleepScreenValues[CrossPointSettings::BLANK] = StrId::STR_NONE_OPT;
  sleepScreenValues[CrossPointSettings::QUICK_RESUME] = StrId::STR_QUICK_RESUME;
  sleepScreenValues[CrossPointSettings::TRANSPARENT_CUSTOM] = StrId::STR_TRANSPARENT;
  sleepScreenValues[CrossPointSettings::COVER_TRANSPARENT] = StrId::STR_COVER_TRANSPARENT;
  sleepScreenValues[CrossPointSettings::QUOTE] = StrId::STR_SLEEP_QUOTE;

  // One entry at a time, never a single braced initializer: a braced list materializes ALL
  // entries as one temporary array in this frame; at 86 entries that array alone was ~15.5 KB
  // and overflowed the 16 KB Arduino loop task stack, panicking with a "Stack protection
  // fault" during boot before anything painted.
  // --- Display ---
  emit(SettingInfo::Enum(StrId::STR_SLEEP_SCREEN, &CrossPointSettings::sleepScreen, std::move(sleepScreenValues),
                         "sleepScreen", StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Toggle(StrId::STR_QUICK_RESUME_TIMEOUT, &CrossPointSettings::quickResumeSleepScreen,
                           "quickResumeSleepScreen", StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Enum(StrId::STR_SLEEP_COVER_MODE, &CrossPointSettings::sleepScreenCoverMode,
                         {StrId::STR_FIT, StrId::STR_CROP}, "sleepScreenCoverMode", StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Enum(StrId::STR_SLEEP_COVER_FILTER, &CrossPointSettings::sleepScreenCoverFilter,
                         {StrId::STR_NONE_OPT, StrId::STR_FILTER_CONTRAST, StrId::STR_INVERTED},
                         "sleepScreenCoverFilter", StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Toggle(StrId::STR_SHOW_SLEEP_IMAGE_FILENAME, &CrossPointSettings::showSleepImageFilename,
                           "showSleepImageFilename", StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Toggle(StrId::STR_FAST_UNLOCK, &CrossPointSettings::fastUnlock, "fastUnlock",
                           StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Toggle(StrId::STR_SHOW_SLEEP_WALLPAPER_POSITION, &CrossPointSettings::showSleepWallpaperPosition,
                           "showSleepWallpaperPosition", StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Enum(StrId::STR_REFRESH_FREQ, &CrossPointSettings::refreshFrequency,
                         {StrId::STR_PAGES_1, StrId::STR_PAGES_5, StrId::STR_PAGES_10, StrId::STR_PAGES_15,
                          StrId::STR_PAGES_30, StrId::STR_REFRESH_NEVER},
                         "refreshFrequency", StrId::STR_CAT_DISPLAY));
  emit(SettingInfo::Toggle(StrId::STR_CHAPTER_START_REFRESH, &CrossPointSettings::chapterStartRefresh,
                           "chapterStartRefresh", StrId::STR_CAT_DISPLAY));
  emit(SettingInfo::Toggle(StrId::STR_CHAPTER_WIPE, &CrossPointSettings::chapterWipe, "chapterWipe",
                           StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Toggle(StrId::STR_SUNLIGHT_FADING_FIX, &CrossPointSettings::fadingFix, "fadingFix",
                           StrId::STR_CAT_DISPLAY));

  // Frontlight. Dropped below on a board the SDK reports no frontlight for. On the device
  // the light panel owns on/off, brightness and warmth; these rows persist and reach the
  // web settings page only.
  emit(SettingInfo::Toggle(StrId::STR_FRONTLIGHT, &CrossPointSettings::frontlightOn, "frontlightOn",
                           StrId::STR_CAT_DISPLAY)
           .withWebOnly());

  // Step 5 rather than 1: the panel's perceived brightness moves in coarse
  // jumps, and a 0-100 row stepped by one takes twenty presses to cross.
  emit(SettingInfo::Value(StrId::STR_FRONTLIGHT_BRIGHTNESS, &CrossPointSettings::frontlightBrightness, {0, 100, 5},
                          "frontlightBrightness", StrId::STR_CAT_DISPLAY)
           .withWebOnly());
  emit(SettingInfo::Value(StrId::STR_FRONTLIGHT_MAX_BRIGHTNESS, &CrossPointSettings::frontlightMaxBrightness,
                          {10, 100, 5}, "frontlightMaxBrightness", StrId::STR_CAT_DISPLAY)
           .withWebOnly());

  emit(SettingInfo::Value(StrId::STR_FRONTLIGHT_WARMTH, &CrossPointSettings::frontlightWarmth, {0, 100, 5},
                          "frontlightWarmth", StrId::STR_CAT_DISPLAY)
           .withWebOnly());

  emit(SettingInfo::Toggle(StrId::STR_FRONTLIGHT_RESTORE_ON_WAKE, &CrossPointSettings::frontlightRestoreOnWake,
                           "frontlightRestoreOnWake", StrId::STR_CAT_DISPLAY)
           .withWebOnly());
  emit(SettingInfo::Toggle(StrId::STR_FRONTLIGHT, &CrossPointSettings::nightFrontlightCustomized,
                           "nightFrontlightCustomized", StrId::STR_NONE_OPT));
  emit(SettingInfo::Value(StrId::STR_FRONTLIGHT_BRIGHTNESS, &CrossPointSettings::nightFrontlightBrightness, {0, 100, 5},
                          "nightFrontlightBrightness", StrId::STR_NONE_OPT));
  emit(SettingInfo::Value(StrId::STR_FRONTLIGHT_WARMTH, &CrossPointSettings::nightFrontlightWarmth, {0, 100, 5},
                          "nightFrontlightWarmth", StrId::STR_NONE_OPT));
  emit(SettingInfo::Toggle(StrId::STR_FRONTLIGHT_SCHEDULE, &CrossPointSettings::frontlightScheduleEnabled,
                           "frontlightScheduleEnabled", StrId::STR_CAT_DISPLAY));
  emit(SettingInfo::Value(StrId::STR_FRONTLIGHT_SCHEDULE_ON, &CrossPointSettings::frontlightScheduleOn,
                          {0, frontlight::SCHEDULE_LAST_STEP, 1}, "frontlightScheduleOn", StrId::STR_CAT_DISPLAY)
           .withMinutesPerStep(frontlight::SCHEDULE_STEP_MINUTES));
  emit(SettingInfo::Value(StrId::STR_FRONTLIGHT_SCHEDULE_OFF, &CrossPointSettings::frontlightScheduleOff,
                          {0, frontlight::SCHEDULE_LAST_STEP, 1}, "frontlightScheduleOff", StrId::STR_CAT_DISPLAY)
           .withMinutesPerStep(frontlight::SCHEDULE_STEP_MINUTES));

  emit(SettingInfo::Enum(StrId::STR_HIDE_BATTERY, &CrossPointSettings::hideBatteryPercentage,
                         {StrId::STR_NEVER, StrId::STR_IN_READER, StrId::STR_ALWAYS}, "hideBatteryPercentage",
                         StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Enum(StrId::STR_AUTHOR_DISPLAY, &CrossPointSettings::authorDisplay,
                         {StrId::STR_AUTHOR_INITIALS, StrId::STR_AUTHOR_FULL_NAME}, "authorDisplay",
                         StrId::STR_CAT_DISPLAY));

  emit(SettingInfo::Toggle(StrId::STR_TOUCH_READER_CONTROLS, &CrossPointSettings::touchReaderControls,
                           "touchReaderControls", StrId::STR_CAT_CONTROLS));
  const std::vector<StrId> pageGestures = {StrId::STR_TAP_AND_SWIPE, StrId::STR_TAP_ONLY, StrId::STR_SWIPE_ONLY,
                                           StrId::STR_STATE_INVERTED_TAP, StrId::STR_DISABLED};
  emit(SettingInfo::Enum(StrId::STR_NEXT_PAGE_GESTURE, &CrossPointSettings::pageTurnGesture, pageGestures,
                         "pageTurnGesture", StrId::STR_CAT_CONTROLS));
  emit(SettingInfo::Enum(StrId::STR_PREV_PAGE_GESTURE, &CrossPointSettings::previousPageGesture, pageGestures,
                         "previousPageGesture", StrId::STR_CAT_CONTROLS));

  // Persisted under CrossPoint's legacy "tapForReaderMenu" key: the old values
  // line up (0 = Off, 1 = Tap), so a settings file carries over either way.
  emit(SettingInfo::Enum(StrId::STR_SHOW_READER_MENU, &CrossPointSettings::showReaderMenu,
                         {StrId::STR_STATE_OFF, StrId::STR_STATE_TAP}, "tapForReaderMenu", StrId::STR_CAT_CONTROLS));

  emit(SettingInfo::Enum(StrId::STR_TAP_ZONE_LAYOUT, &CrossPointSettings::tapZoneLayout,
                         {StrId::STR_TAP_ZONE_RIGHT_HANDED, StrId::STR_TAP_ZONE_LEFT_HANDED,
                          StrId::STR_TAP_ZONE_TOP_BOTTOM, StrId::STR_TAP_ZONE_EQUAL_THIRDS},
                         "tapZoneLayout", StrId::STR_CAT_CONTROLS));

  // Edge and corner touch bindings while reading. Emitted via a compact table loop to keep
  // stack usage minimal on ESP32-C3; hidden on non-touch boards in getSettingsList() below.
  {
    struct TouchActionRow {
      StrId label;
      uint8_t CrossPointSettings::* field;
      const char* key;
    };
    static constexpr TouchActionRow kTouchActionRows[] = {
        {StrId::STR_TOUCH_CORNER_TOP_LEFT, &CrossPointSettings::touchCornerTopLeft, "touchCornerTopLeft"},
        {StrId::STR_TOUCH_CORNER_TOP_RIGHT, &CrossPointSettings::touchCornerTopRight, "touchCornerTopRight"},
        {StrId::STR_TOUCH_CORNER_BOTTOM_LEFT, &CrossPointSettings::touchCornerBottomLeft, "touchCornerBottomLeft"},
        {StrId::STR_TOUCH_CORNER_BOTTOM_RIGHT, &CrossPointSettings::touchCornerBottomRight, "touchCornerBottomRight"},
        {StrId::STR_TOUCH_EDGE_TOP_SWIPE, &CrossPointSettings::touchEdgeTopSwipe, "touchEdgeTopSwipe"},
        {StrId::STR_TOUCH_EDGE_BOTTOM_SWIPE, &CrossPointSettings::touchEdgeBottomSwipe, "touchEdgeBottomSwipe"},
        {StrId::STR_TOUCH_EDGE_LEFT_SWIPE, &CrossPointSettings::touchEdgeLeftSwipe, "touchEdgeLeftSwipe"},
        {StrId::STR_TOUCH_EDGE_RIGHT_SWIPE, &CrossPointSettings::touchEdgeRightSwipe, "touchEdgeRightSwipe"},
    };
    for (const auto& row : kTouchActionRows) {
      emit(SettingInfo::Enum(row.label, row.field, boundFunctionLabels(), row.key, StrId::STR_CAT_CONTROLS)
               .withHiddenEnumValues(hiddenFromHoldRows()));
    }
  }

  emit(SettingInfo::Enum(StrId::STR_HOME_BACK_ACTION, &CrossPointSettings::homeBackAction,
                         {StrId::STR_NONE_OPT, StrId::STR_RESUME, StrId::STR_NONE_OPT, StrId::STR_SORTES},
                         "homeBackAction", StrId::STR_CAT_CONTROLS)
           .withHiddenEnumValues({CrossPointSettings::HOME_BACK_STATS}));

  // --- Reader ---
  // Built-in font-family entry. Replaced per-call with a registry-aware
  // version when SD fonts are installed.
  emit(SettingInfo::Toggle(StrId::STR_DICTIONARY_FALLBACK, &CrossPointSettings::dictionaryFallback,
                           "dictionaryFallback", StrId::STR_CAT_READER));

  emit(SettingInfo::Enum(StrId::STR_FONT_FAMILY, &CrossPointSettings::fontFamily, {StrId::STR_CHAREINK}, "fontFamily",
                         StrId::STR_CAT_READER)
           .withTextSettings());

  // Placeholder: the selectable sizes depend on the active font family, so
  // this entry is always replaced by buildFontSizeSetting() below. It only
  // fixes the setting's position in the Reader category.
  emit(SettingInfo::Enum(StrId::STR_FONT_SIZE, nullptr, {}, "fontSize", StrId::STR_CAT_READER).withTextSettings());

  // Granular line spacing as a percentage of natural line height (restored from
  // old lector; supersedes the coarse Tight/Normal/Wide enum).
  emit(SettingInfo::Value(
           StrId::STR_LINE_SPACING, &CrossPointSettings::lineSpacingPercent,
           {CrossPointSettings::MIN_LINE_SPACING_PERCENT, CrossPointSettings::MAX_LINE_SPACING_PERCENT, 5},
           "lineSpacingPercent", StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Toggle(StrId::STR_EXTRA_SPACING, &CrossPointSettings::extraParagraphSpacing,
                           "extraParagraphSpacing", StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Enum(StrId::STR_PARA_ALIGNMENT, &CrossPointSettings::paragraphAlignment,
                         {StrId::STR_JUSTIFY, StrId::STR_ALIGN_LEFT, StrId::STR_CENTER, StrId::STR_ALIGN_RIGHT,
                          StrId::STR_BOOK_S_STYLE},
                         "paragraphAlignment", StrId::STR_CAT_READER)
           .withTextSettings());

  // First-line indent, in spaces of the reading font.
  emit(SettingInfo::Value(StrId::STR_PARAGRAPH_INDENTATION, &CrossPointSettings::paragraphIndentSpaces,
                          {0, reader_defaults::MAX_PARAGRAPH_INDENT_SPACES, 1}, "paragraphIndentSpaces",
                          StrId::STR_CAT_READER)
           .withTextSettings());

  // The web settings API can write this key straight into the field, so the mode's own
  // consequences (All Sides carries the horizontal margin onto every side and turns
  // Dynamic Margins off) are re-applied by CrossPointSettings::normalizeMargins().
  emit(SettingInfo::Enum(StrId::STR_LINK_MARGINS, &CrossPointSettings::marginLinkMode,
                         {StrId::STR_MARGIN_LINK_OFF, StrId::STR_MARGIN_LINK_TOP_BOTTOM, StrId::STR_MARGIN_LINK_ALL},
                         "marginLinkMode", StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Value(StrId::STR_HORIZONTAL_MARGIN, &CrossPointSettings::screenMargin,
                          {CrossPointSettings::HORIZONTAL_MARGIN_MIN, CrossPointSettings::HORIZONTAL_MARGIN_MAX,
                           CrossPointSettings::HORIZONTAL_MARGIN_STEP},
                          "screenMargin", StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Value(StrId::STR_SCREEN_MARGIN_TOP, &CrossPointSettings::screenMarginTop,
                          {CrossPointSettings::SCREEN_MARGIN_MIN, CrossPointSettings::SCREEN_MARGIN_MAX, 5},
                          "screenMarginTop", StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Value(StrId::STR_SCREEN_MARGIN_BOTTOM, &CrossPointSettings::screenMarginBottom,
                          {CrossPointSettings::SCREEN_MARGIN_MIN, CrossPointSettings::SCREEN_MARGIN_MAX, 5},
                          "screenMarginBottom", StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Enum(StrId::STR_DYNAMIC_MARGINS, &CrossPointSettings::dynamicMargins,
                         {StrId::STR_DYNAMIC_MARGINS_OFF, StrId::STR_DYNAMIC_MARGINS_10, StrId::STR_DYNAMIC_MARGINS_20},
                         "dynamicMargins", StrId::STR_CAT_READER)
           .withTextSettings());

  // 3-way publisher styling: Off / Text Only / Full. New key "embeddedStyleMode" avoids
  // misreading legacy 2-way "embeddedStyle" (where 1 meant Full).
  emit(SettingInfo::Enum(StrId::STR_EMBEDDED_STYLE, &CrossPointSettings::embeddedStyle,
                         {StrId::STR_STATE_OFF, StrId::STR_EMBEDDED_STYLE_TEXT_ONLY, StrId::STR_EMBEDDED_STYLE_FULL},
                         "embeddedStyleMode", StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Value(StrId::STR_WORD_SPACING, &CrossPointSettings::wordSpacing,
                          {CrossPointSettings::MIN_WORD_SPACING, CrossPointSettings::MAX_WORD_SPACING,
                           reader_defaults::WORD_SPACING_STEP},
                          "wordSpacing", StrId::STR_CAT_READER)
           .withTextSettings());

  // Whole pixels, stored 0..4 and shown -2..+2. A new key: "characterSpacing" held half pixels.
  emit(SettingInfo::Value(StrId::STR_CHARACTER_SPACING, &CrossPointSettings::characterSpacing,
                          {0, reader_defaults::MAX_CHARACTER_SPACING, 1}, "characterSpacingPx", StrId::STR_CAT_READER)
           .withTextSettings()
           .withDisplayOffset(-static_cast<int8_t>(reader_defaults::CHARACTER_SPACING)));

  // 5-step ink weight, stored 0..4 and shown -2..+2 (default 2 = 0).
  emit(SettingInfo::Value(StrId::STR_INK_WEIGHT, &CrossPointSettings::inkWeight,
                          {0, reader_defaults::MAX_INK_WEIGHT, 1}, "inkWeight", StrId::STR_CAT_READER)
           .withTextSettings()
           .withDisplayOffset(-static_cast<int8_t>(reader_defaults::INK_WEIGHT)));

  emit(SettingInfo::Enum(StrId::STR_IMAGES, &CrossPointSettings::imageRendering,
                         {StrId::STR_IMAGES_DISPLAY, StrId::STR_IMAGES_PLACEHOLDER, StrId::STR_IMAGES_SUPPRESS,
                          StrId::STR_IMAGES_DISPLAY_BW},
                         "imageRendering", StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Toggle(StrId::STR_FOCUS_READING, &CrossPointSettings::focusReadingEnabled, "focusReadingEnabled",
                           StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Toggle(StrId::STR_GUIDE_DOTS, &CrossPointSettings::guideDotsEnabled, "guideDotsEnabled",
                           StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Toggle(StrId::STR_HIDDEN_DOTS, &CrossPointSettings::guideDotsHidden, "guideDotsHidden",
                           StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Toggle(StrId::STR_KEEP_HEADINGS, &CrossPointSettings::keepHeadingsWithText, "keepHeadingsWithText",
                           StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Toggle(StrId::STR_DEBUG_BORDERS, &CrossPointSettings::debugBorders, "debugBorders",
                           StrId::STR_CAT_READER)
           .withTextSettings());

  emit(SettingInfo::Enum(
      StrId::STR_ORIENTATION, &CrossPointSettings::orientation,
      {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW, StrId::STR_ORIENTATION_INVERTED, StrId::STR_LANDSCAPE_CCW},
      "orientation", StrId::STR_CAT_READER));

  // Off / On / Bolder. Stored 0/1/2, so a file written when this was a toggle reads the same.
  emit(SettingInfo::Enum(StrId::STR_PAPERBACK_LOOK, &CrossPointSettings::paperbackLookBody,
                         {StrId::STR_STATE_OFF, StrId::STR_STATE_ON, StrId::STR_BOLDER}, "paperbackLookBody",
                         StrId::STR_CAT_READER));

  emit(SettingInfo::Enum(StrId::STR_RULED_LINES, &CrossPointSettings::ruledLines,
                         {StrId::STR_STATE_OFF, StrId::STR_LIGHT, StrId::STR_MEDIUM, StrId::STR_DARK}, "ruledLines",
                         StrId::STR_CAT_READER));

  // Defaults for the three per-book looks that used to be reachable only from the
  // in-book menu. Changing one here sets what the NEXT freshly opened book starts
  // with; a book that already has its own override keeps its own value, and the
  // in-book menu still overrides any of them per book.
  emit(SettingInfo::Enum(StrId::STR_PARAGRAPH_NUMBERS, &CrossPointSettings::paragraphNumbering,
                         {StrId::STR_PARA_NUM_OFF, StrId::STR_PARA_NUM_CHAPTER}, "paragraphNumbering",
                         StrId::STR_CAT_READER));

  emit(SettingInfo::Enum(
      StrId::STR_PARAGRAPH_NUMBER_SIZE, &CrossPointSettings::paragraphNumberSize,
      {StrId::STR_PARA_NUM_SIZE_SMALL, StrId::STR_PARA_NUM_SIZE_MEDIUM, StrId::STR_PARA_NUM_SIZE_LARGE},
      "paragraphNumberSize", StrId::STR_CAT_READER));

  emit(SettingInfo::Enum(StrId::STR_PARAGRAPH_NUMBER_PLACE, &CrossPointSettings::paragraphNumberPlace,
                         {StrId::STR_PARA_NUM_PLACE_EDGE, StrId::STR_PARA_NUM_PLACE_TEXT}, "paragraphNumberPlace",
                         StrId::STR_CAT_READER));

  emit(SettingInfo::Toggle(StrId::STR_PAPERBACK_STATUS, &CrossPointSettings::paperbackLookStatus, "paperbackLookStatus",
                           StrId::STR_CAT_READER));

  // Night mode = inverted output polarity on the reading surfaces only
  // (EPUB/TXT/XTC; ActivityManager resolves the polarity per render).
  // Reader category, since it does not affect the rest of the UI.
  emit(SettingInfo::Toggle(StrId::STR_NIGHT_MODE, &CrossPointSettings::screenInverted, "screenInverted",
                           StrId::STR_CAT_READER));

  emit(SettingInfo::Enum(StrId::STR_READER_MENU_STYLE, &CrossPointSettings::readerMenuStyle,
                         {StrId::STR_MENU_STYLE_LIST, StrId::STR_MENU_STYLE_TOOLBAR}, "readerMenuStyle",
                         StrId::STR_CAT_READER));

  emit(SettingInfo::Enum(StrId::STR_NIGHT_MODE_IMAGES, &CrossPointSettings::nightModeImages,
                         {StrId::STR_NIGHT_IMAGES_NORMAL, StrId::STR_NIGHT_IMAGES_INVERT}, "nightModeImages",
                         StrId::STR_CAT_READER));

  emit(SettingInfo::Toggle(StrId::STR_NIGHT_MODE_SCHEDULE, &CrossPointSettings::nightModeScheduleEnabled,
                           "nightModeScheduleEnabled", StrId::STR_CAT_READER));
  emit(SettingInfo::Value(StrId::STR_NIGHT_MODE_SCHEDULE_ON, &CrossPointSettings::nightModeScheduleOn,
                          {0, frontlight::SCHEDULE_LAST_STEP, 1}, "nightModeScheduleOn", StrId::STR_CAT_READER)
           .withMinutesPerStep(frontlight::SCHEDULE_STEP_MINUTES));
  emit(SettingInfo::Value(StrId::STR_NIGHT_MODE_SCHEDULE_OFF, &CrossPointSettings::nightModeScheduleOff,
                          {0, frontlight::SCHEDULE_LAST_STEP, 1}, "nightModeScheduleOff", StrId::STR_CAT_READER)
           .withMinutesPerStep(frontlight::SCHEDULE_STEP_MINUTES));

  // --- Controls ---
  emit(SettingInfo::Enum(
      StrId::STR_SIDE_BTN_LAYOUT, &CrossPointSettings::sideButtonLayout,
      {StrId::STR_PREV_NEXT, StrId::STR_NEXT_PREV, StrId::STR_DISABLED, StrId::STR_NEXT_NEXT, StrId::STR_PREV_PREV},
      "sideButtonLayout", StrId::STR_CAT_CONTROLS));

  emit(SettingInfo::Toggle(StrId::STR_FRONT_BTN_FOLLOW_ORIENTATION, &CrossPointSettings::frontButtonFollowOrientation,
                           "frontButtonFollowOrientation", StrId::STR_CAT_CONTROLS));

  emit(SettingInfo::Enum(StrId::STR_LONG_PRESS_MENU, &CrossPointSettings::longPressMenuFunction, boundFunctionLabels(),
                         "longPressMenuFunction", StrId::STR_CAT_CONTROLS)
           .withHiddenEnumValues(hiddenFromHoldRows()));

  emit(SettingInfo::Enum(StrId::STR_MENU_HOLD, &CrossPointSettings::menuHoldFunction, boundFunctionLabels(),
                         "menuHoldFunction", StrId::STR_CAT_CONTROLS)
           .withHiddenEnumValues(hiddenFromHoldRows()));

  emit(SettingInfo::Toggle(StrId::STR_PWR_BTN_FOOTNOTE_BACK, &CrossPointSettings::pwrBtnFootnoteBack,
                           "pwrBtnFootnoteBack", StrId::STR_CAT_CONTROLS));

  emit(SettingInfo::Toggle(StrId::STR_BACK_SHORT_TO_FILE_BROWSER, &CrossPointSettings::backShortToFileBrowser,
                           "backShortToFileBrowser", StrId::STR_CAT_CONTROLS));

  // The per-button bindings. Registered here so they persist and reach the web API;
  // the Buttons screen is what actually lists them (withButtons keeps them out of the
  // flat Controls list). Key names match the field names so a settings file reads as
  // context + button + gesture.
  // Same [context][button][gesture] layout as CrossPointSettings::bindingField, walked
  // book first, one row per push_back (see the stack note above).
  {
    static constexpr const char* kBindingKeys[2][CrossPointSettings::BOUND_BTN_COUNT]
                                             [CrossPointSettings::BOUND_GESTURE_COUNT] = {
                                                 {{"btnUiLeftSingle", "btnUiLeftDouble", "btnUiLeftHold"},
                                                  {"btnUiRightSingle", "btnUiRightDouble", "btnUiRightHold"},
                                                  {"btnUiHomeSingle", "btnUiHomeDouble", "btnUiHomeHold"},
                                                  {"btnUiPowerSingle", "btnUiPowerDouble", "btnUiPowerHold"}},
                                                 {{"btnBookLeftSingle", "btnBookLeftDouble", "btnBookLeftHold"},
                                                  {"btnBookRightSingle", "btnBookRightDouble", "btnBookRightHold"},
                                                  {"btnBookHomeSingle", "btnBookHomeDouble", "btnBookHomeHold"},
                                                  {"btnBookPowerSingle", "btnBookPowerDouble", "btnBookPowerHold"}}};
    static constexpr StrId kButtonLabels[CrossPointSettings::BOUND_BTN_COUNT] = {
        StrId::STR_BTN_LEFT, StrId::STR_BTN_RIGHT, StrId::STR_BTN_HOME, StrId::STR_BTN_POWER};
    for (const bool inBook : {true, false}) {
      for (uint8_t button = 0; button < CrossPointSettings::BOUND_BTN_COUNT; ++button) {
        for (uint8_t gesture = 0; gesture < CrossPointSettings::BOUND_GESTURE_COUNT; ++gesture) {
          emit(SettingInfo::Enum(kButtonLabels[button], CrossPointSettings::bindingField(inBook, button, gesture),
                                 boundFunctionLabels(), kBindingKeys[inBook][button][gesture], StrId::STR_CAT_CONTROLS)
                   .withHiddenEnumValues(retiredBoundFunctions())
                   .withButtons());
        }
      }
    }
  }

  // --- System ---
  emit(SettingInfo::Value(
      StrId::STR_TIME_TO_SLEEP, &CrossPointSettings::sleepTimeoutMinutes,
      {CrossPointSettings::MIN_SLEEP_TIMEOUT_MINUTES, CrossPointSettings::MAX_SLEEP_TIMEOUT_MINUTES, 1},
      "sleepTimeoutMinutes", StrId::STR_CAT_SYSTEM));
  emit(SettingInfo::Enum(
      StrId::STR_TOUCH_SLEEP, &CrossPointSettings::touchSleep,
      {StrId::STR_TOUCH_SLEEP_OFF, StrId::STR_TOUCH_SLEEP_15S, StrId::STR_TOUCH_SLEEP_30S, StrId::STR_TOUCH_SLEEP_1M},
      "touchSleep", StrId::STR_CAT_SYSTEM));
  // X4 Pro only (hidden elsewhere below); the sleep path reads it, see HalPowerManager::setChargeWake().
  emit(SettingInfo::Toggle(StrId::STR_WAKE_ON_USB_PLUG_IN, &CrossPointSettings::wakeOnUsbPlugIn, "wakeOnUsbPlugIn",
                           StrId::STR_CAT_SYSTEM));

  // How this reader introduces itself during Nearby Position Sync. Left empty
  // it falls back to a generated "Lector-XXXX" from the MAC.
  emit(SettingInfo::String(StrId::STR_DEVICE_NAME, &SETTINGS.deviceName[0], sizeof(SETTINGS.deviceName), "deviceName",
                           StrId::STR_CAT_SYSTEM));

  // "Off" is retired: an unlock always lands on a book. Its slot stays in the array so
  // the labels remain index-aligned with the enum, and is hidden from the picker and
  // the web API the same way the retired sleep faces are.
  emit(SettingInfo::Enum(StrId::STR_OPEN_BOOK_ON_BOOT, &CrossPointSettings::bootBookMode,
                         {StrId::STR_BOOT_BOOK_OFF, StrId::STR_BOOT_BOOK_LAST, StrId::STR_BOOT_BOOK_RANDOM},
                         "bootBookMode", StrId::STR_CAT_SYSTEM)
           .withHiddenEnumValues({CrossPointSettings::BOOT_BOOK_OFF}));

  emit(SettingInfo::Toggle(StrId::STR_SHOW_HIDDEN_FILES, &CrossPointSettings::showHiddenFiles, "showHiddenFiles",
                           StrId::STR_CAT_SYSTEM));

  emit(SettingInfo::Toggle(StrId::STR_LIBRARY_USE_METADATA, &CrossPointSettings::libraryUseMetadata,
                           "libraryUseMetadata", StrId::STR_CAT_SYSTEM));
  emit(SettingInfo::Enum(StrId::STR_VIEW, &CrossPointSettings::libraryViewMode,
                         {StrId::STR_VIEW_LIST, StrId::STR_VIEW_GRID}, "libraryViewMode", StrId::STR_NONE_OPT));

  emit(SettingInfo::Enum(StrId::STR_BOOK_BROWSER_ORDER, &CrossPointSettings::bookBrowserOrder,
                         {StrId::STR_BOOK_ORDER_ALPHABETICAL, StrId::STR_BOOK_ORDER_RANDOM,
                          StrId::STR_BOOK_ORDER_RECENTLY_ADDED, StrId::STR_BOOK_ORDER_LAST_READ},
                         "bookBrowserOrder", StrId::STR_CAT_SYSTEM));

  emit(SettingInfo::Toggle(StrId::STR_REMOVE_READ_FROM_RECENTS, &CrossPointSettings::removeReadBooksFromRecents,
                           "removeReadBooksFromRecents", StrId::STR_CAT_SYSTEM));

  emit(SettingInfo::Toggle(StrId::STR_MOVE_FINISHED_TO_READ, &CrossPointSettings::moveFinishedToReadFolder,
                           "moveFinishedToReadFolder", StrId::STR_CAT_SYSTEM));

  emit(SettingInfo::Toggle(StrId::STR_MOVE_OPENED_TO_RECENTS, &CrossPointSettings::moveOpenedToRecentsFolder,
                           "moveOpenedToRecentsFolder", StrId::STR_CAT_SYSTEM));

  // OPDS download folder: persisted + web-exposed, but category-less so it
  // is hidden from the on-device Settings screen (edited via OPDS UI).
  emit(SettingInfo::String(StrId::STR_OPDS_DOWNLOAD_FOLDER, &SETTINGS.opdsDownloadFolder[0],
                           sizeof(SETTINGS.opdsDownloadFolder), "opdsDownloadFolder"));

  // OPDS download filename format: persisted + web-exposed, category-less so it
  // is hidden from the on-device Settings screen (cycled from the OPDS UI).
  emit(SettingInfo::Enum(StrId::STR_OPDS_FILENAME_FORMAT, &CrossPointSettings::opdsFilenameFormat,
                         {StrId::STR_FMT_AUTHOR_TITLE, StrId::STR_FMT_TITLE_AUTHOR, StrId::STR_FMT_TITLE},
                         "opdsFilenameFormat"));

  // Library sort and filter: cycled from the Quick Panel while in Library.
  emit(SettingInfo::Enum(StrId::STR_SORT, &CrossPointSettings::librarySort,
                         {StrId::STR_SORT_TITLE, StrId::STR_SORT_AUTHOR, StrId::STR_BOOK_ORDER_RECENTLY_ADDED,
                          StrId::STR_BOOK_ORDER_LAST_READ},
                         "librarySort"));
  emit(SettingInfo::Enum(
      StrId::STR_FILTER, &CrossPointSettings::libraryFilter,
      {StrId::STR_FILTER_ALL, StrId::STR_FILTER_READING, StrId::STR_FILTER_UNREAD, StrId::STR_FILTER_READ},
      "libraryFilter"));

  // --- KOReader Sync (web-only, uses KOReaderCredentialStore) ---
  emit(SettingInfo::DynamicString(
      StrId::STR_KOREADER_USERNAME, [] { return KOREADER_STORE.getUsername(); },
      [](const std::string& v) {
        KOREADER_STORE.setCredentials(v, KOREADER_STORE.getPassword());
        KOREADER_STORE.saveToFile();
      },
      "koUsername", StrId::STR_KOREADER_SYNC));

  emit(SettingInfo::DynamicString(
      StrId::STR_KOREADER_PASSWORD, [] { return KOREADER_STORE.getPassword(); },
      [](const std::string& v) {
        KOREADER_STORE.setCredentials(KOREADER_STORE.getUsername(), v);
        KOREADER_STORE.saveToFile();
      },
      "koPassword", StrId::STR_KOREADER_SYNC));

  emit(SettingInfo::DynamicString(
      StrId::STR_SYNC_SERVER_URL, [] { return KOREADER_STORE.getServerUrl(); },
      [](const std::string& v) {
        KOREADER_STORE.setServerUrl(v);
        KOREADER_STORE.saveToFile();
      },
      "koServerUrl", StrId::STR_KOREADER_SYNC));

  emit(SettingInfo::DynamicEnum(
      StrId::STR_DOCUMENT_MATCHING, {StrId::STR_FILENAME, StrId::STR_BINARY},
      [] { return static_cast<uint8_t>(KOREADER_STORE.getMatchMethod()); },
      [](uint8_t v) {
        KOREADER_STORE.setMatchMethod(static_cast<DocumentMatchMethod>(v));
        KOREADER_STORE.saveToFile();
      },
      "koMatchMethod", StrId::STR_KOREADER_SYNC));

  emit(SettingInfo::DynamicEnum(
      StrId::STR_SEND_METADATA, {StrId::STR_STATE_OFF, StrId::STR_STATE_ON},
      [] { return static_cast<uint8_t>(KOREADER_STORE.getSendMetadata()); },
      [](uint8_t v) {
        KOREADER_STORE.setSendMetadata(v != 0);
        KOREADER_STORE.saveToFile();
      },
      "koSendMetadata", StrId::STR_KOREADER_SYNC));

  emit(SettingInfo::DynamicEnum(
      StrId::STR_SYNC_BEHAVIOR, {StrId::STR_ASK_EVERY_TIME, StrId::STR_SMART_SYNC},
      [] { return static_cast<uint8_t>(KOREADER_STORE.getSyncBehavior()); },
      [](uint8_t v) {
        KOREADER_STORE.setSyncBehavior(static_cast<KOReaderSyncBehavior>(v));
        KOREADER_STORE.saveToFile();
      },
      "koSyncBehavior", StrId::STR_KOREADER_SYNC));

  emit(SettingInfo::DynamicEnum(
      StrId::STR_AUTO_SYNC, {StrId::STR_STATE_OFF, StrId::STR_STATE_ON},
      [] { return static_cast<uint8_t>(KOREADER_STORE.getAutoSync()); },
      [](uint8_t v) {
        KOREADER_STORE.setAutoSync(v != 0);
        KOREADER_STORE.saveToFile();
      },
      "koAutoSync", StrId::STR_KOREADER_SYNC));

  // --- Per-item status bar model (v2). Position enums share the same 7-value
  // list {Off, TL, TC, TR, BL, BC, BR}; the device UI (StatusBarSettingsActivity)
  // renders these as the [XX] position popup. ---
  // Every position enum shares the same 7-value list; built once, copied per entry.
  const std::vector<StrId> anchorPositions = {StrId::STR_STATE_OFF, StrId::STR_ANCHOR_TL, StrId::STR_ANCHOR_TC,
                                              StrId::STR_ANCHOR_TR, StrId::STR_ANCHOR_BL, StrId::STR_ANCHOR_BC,
                                              StrId::STR_ANCHOR_BR};
  emit(SettingInfo::Toggle(StrId::STR_STATUS_BAR, &CrossPointSettings::sbEnabled, "sbEnabled",
                           StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_BATTERY, &CrossPointSettings::sbBatteryPos, anchorPositions, "sbBatteryPos",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_CLOCK, &CrossPointSettings::sbClockPos, anchorPositions, "sbClockPos",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_CHAPTER_TITLE, &CrossPointSettings::sbTitlePos, anchorPositions, "sbTitlePos",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_BOOK_TITLE, &CrossPointSettings::sbBookTitlePos, anchorPositions, "sbBookTitlePos",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_AUTHOR, &CrossPointSettings::sbAuthorPos, anchorPositions, "sbAuthorPos",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Toggle(StrId::STR_TRUNCATE_TITLE, &CrossPointSettings::sbTitleTruncate, "sbTitleTruncate",
                           StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_SB_FONT_SIZE, &CrossPointSettings::sbFontSize,
                         {StrId::STR_SB_FONT_10PT, StrId::STR_SB_FONT_12PT, StrId::STR_SB_FONT_READING_SMALL},
                         "sbFontSize", StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_SB_DIVIDER, &CrossPointSettings::sbDivider,
                         {StrId::STR_STATE_OFF, StrId::STR_SB_DIVIDER_HAIRLINE}, "sbDivider",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Toggle(StrId::STR_SB_HIDE_TOP_CHAPTER_START, &CrossPointSettings::sbHideTopOnChapterStart,
                           "sbHideTopOnChapterStart", StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_PAGE_IN_CHAPTER, &CrossPointSettings::sbPagePos, anchorPositions, "sbPagePos",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_PAGE_FORMAT, &CrossPointSettings::sbPageFormat,
                         {StrId::STR_PAGE_FRACTION, StrId::STR_PAGE_LEFT, StrId::STR_BOOK_PERCENT}, "sbPageFormat",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_BOOK_PERCENT, &CrossPointSettings::sbBookPctPos, anchorPositions, "sbBookPctPos",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_CHAPTER_PERCENT, &CrossPointSettings::sbChapterPctPos, anchorPositions,
                         "sbChapterPctPos", StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_CHAPTER_NUMBER, &CrossPointSettings::sbChapterNumPos, anchorPositions,
                         "sbChapterNumPos", StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_SESSION_PAGES, &CrossPointSettings::sbSessionPagesPos, anchorPositions,
                         "sbSessionPagesPos", StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_PARA_PAGES, &CrossPointSettings::sbParaPagesPos, anchorPositions, "sbParaPagesPos",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_CHAPTER_TIME_LEFT, &CrossPointSettings::sbChapterTimePos, anchorPositions,
                         "sbChapterTimePos", StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_BOOK_TIME_LEFT, &CrossPointSettings::sbBookTimePos, anchorPositions,
                         "sbBookTimePos", StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_SESSION_TIME, &CrossPointSettings::sbSessionTimePos, anchorPositions,
                         "sbSessionTimePos", StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_TODAY_TIME, &CrossPointSettings::sbTodayTimePos, anchorPositions, "sbTodayTimePos",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_BOOK_BAR, &CrossPointSettings::sbBookBar,
                         {StrId::STR_STATE_OFF, StrId::STR_TOP, StrId::STR_BOTTOM}, "sbBookBar",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_CHAPTER_BAR, &CrossPointSettings::sbChapterBar,
                         {StrId::STR_STATE_OFF, StrId::STR_TOP, StrId::STR_BOTTOM}, "sbChapterBar",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_BAR_THICKNESS, &CrossPointSettings::sbBarThickness,
                         {StrId::STR_SLIM, StrId::STR_PROGRESS_BAR_MEDIUM, StrId::STR_FAT}, "sbBarThickness",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  // Keeps the Book Bar / Chapter Bar edges drawing while the status bar itself is
  // hidden, at its own thickness. Ignored while the status bar is on.
  emit(SettingInfo::Enum(StrId::STR_PROGRESS_BAR, &CrossPointSettings::sbOffBar,
                         {StrId::STR_STATE_OFF, StrId::STR_SLIM, StrId::STR_PROGRESS_BAR_MEDIUM, StrId::STR_FAT},
                         "sbOffBar", StrId::STR_CUSTOMISE_STATUS_BAR));

  emit(SettingInfo::Enum(StrId::STR_XTC_STATUS_BAR, &CrossPointSettings::xtcStatusBarMode,
                         {StrId::STR_HIDE, StrId::STR_BOTTOM, StrId::STR_TOP}, "xtcStatusBarMode",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  // Clock entries (web settings only, except the two time zone rows).
  // The zone is a pick from CrossPoint's table. The device's row for it is the Time Zone action,
  // a screen of its own; this row is the web page's drop-down and the file's key.
  emit(SettingInfo::Enum(StrId::STR_TIMEZONE, &CrossPointSettings::clockTimezone, {}, "clockTimezone",
                         StrId::STR_CAT_SYSTEM)
           .withTableEnum(clock_zones::COUNT, clock_zones::label)
           .withWebOnly());
  emit(SettingInfo::Enum(StrId::STR_CLOCK_DST, &CrossPointSettings::clockDst,
                         {StrId::STR_CLOCK_DST_AUTO, StrId::STR_STATE_ON, StrId::STR_STATE_OFF}, "clockDst",
                         StrId::STR_CAT_SYSTEM));

  emit(SettingInfo::Enum(StrId::STR_CLOCK_FORMAT, &CrossPointSettings::clockFormat,
                         {StrId::STR_CLOCK_FORMAT_24H, StrId::STR_CLOCK_FORMAT_12H}, "clockFormat",
                         StrId::STR_CUSTOMISE_STATUS_BAR));

  // Persistence flag for NTP debounce. Resetting from the web UI forces a re-sync
  // on next WiFi connect, which is useful when crossing time zones.
  emit(SettingInfo::Toggle(StrId::STR_CLOCK_SYNCED, &CrossPointSettings::clockHasBeenSynced, "clockHasBeenSynced",
                           StrId::STR_CUSTOMISE_STATUS_BAR));
}

template <typename Fn>
void forEachBaseSetting(Fn& fn) {
  forEachBaseSetting([](void* context, SettingInfo& info) { (*static_cast<Fn*>(context))(info); }, &fn);
}

// withAbsentHardware keeps the rows this board cannot use. Saving and loading pass it:
// the values still persist, so a card moved between devices keeps them. Screens do not.
inline std::vector<SettingInfo> getSettingsList(const SdCardFontRegistry* registry = nullptr,
                                                const std::vector<DictionaryEntry>* dictionaries = nullptr,
                                                const bool withAbsentHardware = false) {
  // Counted first so the vector never grows: each growth holds two copies of the list.
  size_t fixedCount = 0;
  auto count = [&fixedCount](SettingInfo&) { fixedCount++; };
  forEachBaseSetting(count);
  std::vector<SettingInfo> v;
  v.reserve(fixedCount + (dictionaries && !dictionaries->empty() ? 1 : 0));
  auto collect = [&v](SettingInfo& info) { v.push_back(std::move(info)); };
  forEachBaseSetting(collect);
  // The status-bar clock reads the RTC, which only the X3 carries. HalClock does have
  // a system-clock fallback for boards without one, but deep sleep here is a full chip
  // reset, so that clock would be lost every time the reader sleeps — a clock that is
  // right only until you close the cover is worse than no clock. So the item stays
  // RTC-only, and its row is dropped on a board that cannot ever show it rather than
  // offering a setting that does nothing.
  //
  // Filtered here rather than in forEachBaseSetting(): persistence walks that before
  // HalClock::begin() has run, and has to keep the key anyway.
  // No frontlight on this board: drop the four light rows rather than offer
  // controls that move nothing. Filtered here for the same reason: persistence walks
  // the fixed entries before HalFrontlight::begin() has run.
  if (!withAbsentHardware && !Frontlight.present()) {
    static constexpr StrId FRONTLIGHT_ROWS[] = {StrId::STR_FRONTLIGHT,
                                                StrId::STR_FRONTLIGHT_BRIGHTNESS,
                                                StrId::STR_FRONTLIGHT_MAX_BRIGHTNESS,
                                                StrId::STR_FRONTLIGHT_WARMTH,
                                                StrId::STR_FRONTLIGHT_RESTORE_ON_WAKE,
                                                StrId::STR_FRONTLIGHT_SCHEDULE,
                                                StrId::STR_FRONTLIGHT_SCHEDULE_ON,
                                                StrId::STR_FRONTLIGHT_SCHEDULE_OFF};
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](const SettingInfo& s) {
                             return std::find(std::begin(FRONTLIGHT_ROWS), std::end(FRONTLIGHT_ROWS), s.nameId) !=
                                    std::end(FRONTLIGHT_ROWS);
                           }),
            v.end());
  } else if (!withAbsentHardware && !Frontlight.hasColorTemperature()) {
    // Single-colour light: brightness applies; warmth and sunset schedule do not.
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](const SettingInfo& s) {
                             return s.nameId == StrId::STR_FRONTLIGHT_WARMTH ||
                                    s.nameId == StrId::STR_FRONTLIGHT_SCHEDULE ||
                                    s.nameId == StrId::STR_FRONTLIGHT_SCHEDULE_ON ||
                                    s.nameId == StrId::STR_FRONTLIGHT_SCHEDULE_OFF;
                           }),
            v.end());
  }
  if (!withAbsentHardware && !gpio.hasTouch()) {
    static constexpr StrId TOUCH_ONLY_ROWS[] = {StrId::STR_TOUCH_SLEEP,
                                                StrId::STR_TOUCH_CORNER_TOP_LEFT,
                                                StrId::STR_TOUCH_CORNER_TOP_RIGHT,
                                                StrId::STR_TOUCH_CORNER_BOTTOM_LEFT,
                                                StrId::STR_TOUCH_CORNER_BOTTOM_RIGHT,
                                                StrId::STR_TOUCH_EDGE_TOP_SWIPE,
                                                StrId::STR_TOUCH_EDGE_BOTTOM_SWIPE,
                                                StrId::STR_TOUCH_EDGE_LEFT_SWIPE,
                                                StrId::STR_TOUCH_EDGE_RIGHT_SWIPE};
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](const SettingInfo& s) {
                             return std::find(std::begin(TOUCH_ONLY_ROWS), std::end(TOUCH_ONLY_ROWS), s.nameId) !=
                                    std::end(TOUCH_ONLY_ROWS);
                           }),
            v.end());
  } else if (!withAbsentHardware) {
    // Touch boards: these three do nothing there, so CrossPoint hides them too.
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](const SettingInfo& s) {
                             return s.nameId == StrId::STR_SUNLIGHT_FADING_FIX ||
                                    s.nameId == StrId::STR_FRONT_BTN_FOLLOW_ORIENTATION ||
                                    s.nameId == StrId::STR_BACK_SHORT_TO_FILE_BROWSER;
                           }),
            v.end());
  }
  if (!withAbsentHardware && !HalPowerManager::supportsChargeWake()) {
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](const SettingInfo& s) { return s.nameId == StrId::STR_WAKE_ON_USB_PLUG_IN; }),
            v.end());
  }
  if (!withAbsentHardware && !halClock.isAvailable()) {
    // The schedule reads the same clock, at a wake, so the same reasoning drops it. The time
    // zone rows go too, as in CrossPoint: with no clock chip nothing on the device shows a time.
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](const SettingInfo& s) {
                             return s.nameId == StrId::STR_CLOCK || s.nameId == StrId::STR_TIMEZONE ||
                                    s.nameId == StrId::STR_CLOCK_DST || s.nameId == StrId::STR_FRONTLIGHT_SCHEDULE ||
                                    s.nameId == StrId::STR_FRONTLIGHT_SCHEDULE_ON ||
                                    s.nameId == StrId::STR_FRONTLIGHT_SCHEDULE_OFF ||
                                    s.nameId == StrId::STR_NIGHT_MODE_SCHEDULE ||
                                    s.nameId == StrId::STR_NIGHT_MODE_SCHEDULE_ON ||
                                    s.nameId == StrId::STR_NIGHT_MODE_SCHEDULE_OFF;
                           }),
            v.end());
  }
  if (registry && registry->getFamilyCount() > 0) {
    auto it = std::find_if(v.begin(), v.end(), [](const SettingInfo& s) { return s.nameId == StrId::STR_FONT_FAMILY; });
    if (it != v.end()) {
      *it = buildFontFamilySetting(registry);
    }
  }
  {
    // Unconditional: even with no SD fonts installed the sizes come from the
    // built-in family rather than a fixed Small/Medium/Large/XL enum.
    auto it = std::find_if(v.begin(), v.end(), [](const SettingInfo& s) { return s.nameId == StrId::STR_FONT_SIZE; });
    if (it != v.end()) {
      *it = buildFontSizeSetting(registry);
    }
  }
  if (!withAbsentHardware && (!dictionaries || dictionaries->size() < 2)) {
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](const SettingInfo& s) { return s.nameId == StrId::STR_DICTIONARY_FALLBACK; }),
            v.end());
  }
  if (dictionaries && !dictionaries->empty()) {
    // Insert at the end of the Reader category (just before the first Controls entry).
    auto it =
        std::find_if(v.begin(), v.end(), [](const SettingInfo& s) { return s.category == StrId::STR_CAT_CONTROLS; });
    v.insert(it, buildDictionarySetting(*dictionaries));
  }
  return v;
}
