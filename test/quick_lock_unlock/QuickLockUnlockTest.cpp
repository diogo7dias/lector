#include <gtest/gtest.h>

#include <string>

#include "src/util/QuickLockUnlock.h"

namespace {

TEST(QuickLockUnlock, PackRoundTripsChordAndBindings) {
  const auto chord = quick_lock::UnlockHint::chord();
  EXPECT_EQ(quick_lock::UnlockHint::unpack(chord.pack()), chord);

  for (uint8_t button = 0; button < 4; ++button) {
    for (uint8_t gesture = 0; gesture < 3; ++gesture) {
      const auto hint = quick_lock::UnlockHint::binding(button, gesture);
      EXPECT_EQ(quick_lock::UnlockHint::unpack(hint.pack()), hint);
    }
  }
}

TEST(QuickLockUnlock, FormatsBadgeForChordAndEachGesture) {
  char buf[64];
  quick_lock::formatBadge(buf, sizeof(buf), quick_lock::UnlockHint::chord(), "Locked", "Power + Up", "Press %s",
                          "Double-click %s", "Hold %s", nullptr);
  EXPECT_EQ(std::string(buf), "Locked · Power + Up");

  quick_lock::formatBadge(buf, sizeof(buf), quick_lock::UnlockHint::binding(2, 0), "Locked", "Power + Up", "Press %s",
                          "Double-click %s", "Hold %s", "Home");
  EXPECT_EQ(std::string(buf), "Locked · Press Home");

  quick_lock::formatBadge(buf, sizeof(buf), quick_lock::UnlockHint::binding(3, 1), "Locked", "Power + Up", "Press %s",
                          "Double-click %s", "Hold %s", "Power");
  EXPECT_EQ(std::string(buf), "Locked · Double-click Power");

  quick_lock::formatBadge(buf, sizeof(buf), quick_lock::UnlockHint::binding(0, 2), "Locked", "Power + Up", "Press %s",
                          "Double-click %s", "Hold %s", "Left");
  EXPECT_EQ(std::string(buf), "Locked · Hold Left");
}

TEST(QuickLockUnlock, MissingButtonLabelFallsBackToChord) {
  char buf[64];
  quick_lock::formatBadge(buf, sizeof(buf), quick_lock::UnlockHint::binding(99, 0), "Locked", "Power + Up", "Press %s",
                          "Double-click %s", "Hold %s", nullptr);
  EXPECT_EQ(std::string(buf), "Locked · Power + Up");
}

TEST(QuickLockUnlock, TruncatesCleanlyIntoSmallBuffer) {
  char buf[32];
  const volatile size_t cap = 10;
  quick_lock::formatBadge(buf, cap, quick_lock::UnlockHint::chord(), "Locked", "Power + Up", "Press %s",
                          "Double-click %s", "Hold %s", nullptr);
  EXPECT_EQ(buf[9], '\0');
  EXPECT_EQ(std::string(buf), "Locked \xC2\xB7");
}

}  // namespace
