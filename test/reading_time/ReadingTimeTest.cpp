#include <gtest/gtest.h>

#include <limits>
#include <string>

#include "ReadingTime.h"

using namespace reading_time;

TEST(ReadingTime, UnseededWaitsForThreeTimedPagesThenAverages) {
  Tracker t;
  t.anchorIfUnset(0);
  EXPECT_EQ(-1, t.msPerPage());
  EXPECT_EQ(0u, t.paceDeciSec());

  t.onTurn(30000, true);
  t.onTurn(60000, true);
  EXPECT_EQ(-1, t.msPerPage());

  t.onTurn(90000, true);
  EXPECT_EQ(30000, t.msPerPage());
  EXPECT_EQ(300u, t.paceDeciSec());
  EXPECT_EQ(90u, t.sessionSeconds());
  EXPECT_EQ(1, t.sessionMinutes());
}

TEST(ReadingTime, RollingEwmaUpdatesSmoothlyAfterInitialization) {
  Tracker t;
  t.seed(400);  // 40.0 s/page
  EXPECT_EQ(40000, t.msPerPage());
  EXPECT_EQ(400u, t.paceDeciSec());

  t.anchorIfUnset(1000);
  // One faster turn (32 s): (40000 * 7 + 32000 + 4) / 8 = 39000 ms
  t.onTurn(33000, true);
  EXPECT_EQ(39000, t.msPerPage());
  EXPECT_EQ(390u, t.paceDeciSec());
  EXPECT_EQ(32u, t.sessionSeconds());
}

TEST(ReadingTime, SeedRejectsOutOfRangeValues) {
  Tracker t;
  t.seed(0);
  EXPECT_EQ(-1, t.msPerPage());
  t.seed(MIN_PACE_DECISEC - 1);
  EXPECT_EQ(-1, t.msPerPage());
  t.seed(MAX_PACE_DECISEC + 1);
  EXPECT_EQ(-1, t.msPerPage());
  t.seed(MIN_PACE_DECISEC);
  EXPECT_EQ(static_cast<int32_t>(MIN_PAGE_MS), t.msPerPage());
}

TEST(ReadingTime, FlicksIdleGapsBackTurnsAndJumps) {
  Tracker t;
  t.anchorIfUnset(0);
  // Flick (< 2s): banks tiny elapsed time, does not count as pace sample.
  t.onTurn(500, true);
  EXPECT_EQ(0u, t.initSamples);
  EXPECT_EQ(500u, t.sessionMs);

  // Idle gap (> 10 min): neither banked into sitting time nor counted for pace.
  const uint32_t afterIdle = 500 + MAX_PAGE_MS + 1;
  t.onTurn(afterIdle, true);
  EXPECT_EQ(0u, t.initSamples);
  EXPECT_EQ(500u, t.sessionMs);

  // Back turn: banks elapsed reading time, moves anchor, does not add pace sample.
  t.onTurn(afterIdle + 20000, false);
  EXPECT_EQ(0u, t.initSamples);
  EXPECT_EQ(20500u, t.sessionMs);

  // Jump: banks elapsed reading time, moves anchor, does not add pace sample.
  t.onJump(afterIdle + 45000);
  EXPECT_EQ(0u, t.initSamples);
  EXPECT_EQ(45500u, t.sessionMs);

  // Forward turn after jump is timed from the jump.
  t.onTurn(afterIdle + 75000, true);
  EXPECT_EQ(1u, t.initSamples);
  EXPECT_EQ(30000u, t.initSumMs);
  EXPECT_EQ(75500u, t.sessionMs);
}

TEST(ReadingTime, AnchorIfUnsetDoesNotOverwriteExistingAnchor) {
  Tracker t;
  t.anchorIfUnset(1000);
  t.anchorIfUnset(5000);
  t.onTurn(31000, true);
  EXPECT_EQ(30000u, t.sessionMs);
}

TEST(ReadingTime, Handles32BitMillisWraparound) {
  Tracker t;
  const uint32_t nearMax = std::numeric_limits<uint32_t>::max() - 9999u;
  t.anchorIfUnset(nearMax);
  t.onTurn(nearMax + 30000u, true);
  EXPECT_EQ(30000u, t.sessionMs);
  EXPECT_EQ(1u, t.initSamples);
  EXPECT_EQ(30000u, t.initSumMs);
}

TEST(ReadingTime, MinutesRoundUpAndUnknownStaysUnknown) {
  EXPECT_EQ(-1, minutesFor(10, -1));
  EXPECT_EQ(-1, minutesFor(10, 0));
  EXPECT_EQ(-1, minutesFor(-1, 30000));
  EXPECT_EQ(0, minutesFor(0, 30000));
  EXPECT_EQ(1, minutesFor(1, 30000));  // half a minute shows as 1, never 0
  EXPECT_EQ(5, minutesFor(10, 30000));
  EXPECT_EQ(6, minutesFor(11, 30000));
}

TEST(ReadingTime, BookPagesLeftScalesRestByCurrentChapter) {
  EXPECT_EQ(145, bookPagesLeft(5, 20, 0.2f, 0.3f));
  EXPECT_EQ(5, bookPagesLeft(5, 20, 0.9f, 1.0f));
  EXPECT_EQ(-1, bookPagesLeft(5, 20, 0.3f, 0.3f));
  EXPECT_EQ(-1, bookPagesLeft(0, 0, 0.2f, 0.3f));
}

TEST(ReadingTime, TodayAccumulatesAcrossSittingsAndResetsOnNewDay) {
  uint32_t day = 0;
  uint32_t secs = 0;

  // No clock date: hidden and merge is a no-op.
  EXPECT_EQ(-1, todayBaseSeconds(day, secs, 0));
  EXPECT_EQ(-1, todayMinutes(-1, 120));
  mergeToday(day, secs, 0, 300);
  EXPECT_EQ(0u, day);
  EXPECT_EQ(0u, secs);

  // First sitting on 2026-12-01.
  EXPECT_EQ(0, todayBaseSeconds(day, secs, 20261201));
  EXPECT_EQ(5, todayMinutes(0, 300));
  mergeToday(day, secs, 20261201, 300);
  EXPECT_EQ(20261201u, day);
  EXPECT_EQ(300u, secs);

  // Second sitting same day adds on top.
  const int64_t base = todayBaseSeconds(day, secs, 20261201);
  EXPECT_EQ(300, base);
  EXPECT_EQ(12, todayMinutes(base, 420));
  mergeToday(day, secs, 20261201, 420);
  EXPECT_EQ(720u, secs);

  // Next day resets base to 0 and replaces stored total on exit.
  EXPECT_EQ(0, todayBaseSeconds(day, secs, 20261202));
  EXPECT_EQ(3, todayMinutes(0, 180));
  mergeToday(day, secs, 20261202, 180);
  EXPECT_EQ(20261202u, day);
  EXPECT_EQ(180u, secs);
}

TEST(ReadingTime, FormatDurationMatchesStatusBarScheme) {
  char buf[12];
  formatDuration(buf, sizeof(buf), "C:", 0);
  EXPECT_STREQ("C:0m", buf);
  formatDuration(buf, sizeof(buf), "C:", 12);
  EXPECT_STREQ("C:12m", buf);
  formatDuration(buf, sizeof(buf), "B:", 185);
  EXPECT_STREQ("B:3h05", buf);
  formatDuration(buf, sizeof(buf), "+", 14);
  EXPECT_STREQ("+14m", buf);
  formatDuration(buf, sizeof(buf), "+", 60);
  EXPECT_STREQ("+1h00", buf);
  formatDuration(buf, sizeof(buf), "T:", 42);
  EXPECT_STREQ("T:42m", buf);
}
