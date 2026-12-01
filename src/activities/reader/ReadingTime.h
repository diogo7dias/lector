#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>

// Reading-pace and active reading-time tracker for the status bar.
// Pure integer/float math, no Arduino or heap, so test/reading_time pins it on the host.
namespace reading_time {

// Gaps outside this window are not normal page reading: a flick through pages, or the book
// left open on a table.
inline constexpr uint32_t MIN_PAGE_MS = 2000;
inline constexpr uint32_t MAX_PAGE_MS = 10UL * 60 * 1000;
// Timed forward pages required on an unseeded book before showing a time-left estimate.
inline constexpr uint8_t MIN_SAMPLES = 3;
// Saved pace unit in percent.bin: tenths of a second per page (20..6000 for 2s..10m).
inline constexpr uint16_t MIN_PACE_DECISEC = static_cast<uint16_t>(MIN_PAGE_MS / 100u);
inline constexpr uint16_t MAX_PACE_DECISEC = static_cast<uint16_t>(MAX_PAGE_MS / 100u);

// Rolling pages-per-minute (kept as ms/page to stay integer-only on RV32IMC) plus active
// reading time for the current sitting. Seeded per book from BookProgressFile::paceDeciSec.
struct Tracker {
  uint32_t rollingMsPerPage = 0;  // 0 = unknown/unseeded
  uint32_t initSumMs = 0;
  uint8_t initSamples = 0;
  uint32_t sessionMs = 0;
  uint32_t lastActivityMs = 0;
  bool haveAnchor = false;

  void seed(const uint16_t savedPaceDeciSec) {
    if (savedPaceDeciSec < MIN_PACE_DECISEC || savedPaceDeciSec > MAX_PACE_DECISEC) return;
    rollingMsPerPage = static_cast<uint32_t>(savedPaceDeciSec) * 100u;
    initSumMs = 0;
    initSamples = 0;
  }

  // Called once when the opening page lands on screen, so slow chapter builds are excluded
  // from both reading time and the first page's turn pace.
  void anchorIfUnset(const uint32_t nowMs) {
    if (haveAnchor) return;
    lastActivityMs = nowMs;
    haveAnchor = true;
  }

  // Every page turn moves the anchor and banks active reading time (when within MAX_PAGE_MS).
  // Only forward turns inside [MIN_PAGE_MS, MAX_PAGE_MS] feed the rolling pace.
  void onTurn(const uint32_t nowMs, const bool forward) {
    if (haveAnchor) {
      const uint32_t gap = nowMs - lastActivityMs;
      if (gap <= MAX_PAGE_MS) {
        const uint32_t headroom = std::numeric_limits<uint32_t>::max() - sessionMs;
        sessionMs += (gap < headroom) ? gap : headroom;
        if (forward && gap >= MIN_PAGE_MS) {
          if (rollingMsPerPage == 0) {
            initSumMs += gap;
            ++initSamples;
            if (initSamples >= MIN_SAMPLES) {
              rollingMsPerPage = initSumMs / initSamples;
            }
          } else {
            // 7/8 old + 1/8 new (EWMA, alpha = 0.125): smooths short/long pages while
            // adapting across ~8-12 turns after a font-size or density change.
            uint32_t next = (rollingMsPerPage * 7u + gap + 4u) / 8u;
            if (next < MIN_PAGE_MS) next = MIN_PAGE_MS;
            if (next > MAX_PAGE_MS) next = MAX_PAGE_MS;
            rollingMsPerPage = next;
          }
        }
      }
    }
    lastActivityMs = nowMs;
    haveAnchor = true;
  }

  // Non-sequential jump (TOC, bookmark, chapter skip, percent jump): bank elapsed active
  // reading time on the page just left without feeding the jump into page-turn pace.
  void onJump(const uint32_t nowMs) { onTurn(nowMs, false); }

  // Rolling milliseconds per page, or -1 until seeded or MIN_SAMPLES pages were timed.
  int32_t msPerPage() const { return rollingMsPerPage > 0 ? static_cast<int32_t>(rollingMsPerPage) : -1; }

  // Persisted pace in tenths of a second per page, or 0 when still unknown.
  uint16_t paceDeciSec() const {
    if (rollingMsPerPage == 0) return 0;
    const uint32_t ds = (rollingMsPerPage + 50u) / 100u;
    if (ds < MIN_PACE_DECISEC) return MIN_PACE_DECISEC;
    if (ds > MAX_PACE_DECISEC) return MAX_PACE_DECISEC;
    return static_cast<uint16_t>(ds);
  }

  uint32_t sessionSeconds() const { return sessionMs / 1000u; }
  int sessionMinutes() const { return static_cast<int>(sessionMs / 60000u); }
};

// Whole minutes for `pages` at `msPerPage`, rounded up so a remaining page never shows 0m.
// Returns -1 when either input is unknown/negative.
inline int minutesFor(const int pages, const int32_t msPerPage) {
  if (msPerPage <= 0 || pages < 0) return -1;
  if (pages == 0) return 0;
  const int64_t ms = static_cast<int64_t>(pages) * msPerPage;
  return static_cast<int>((ms + 59999) / 60000);
}

// Pages left in an EPUB: the rest of this chapter, plus the book after it scaled by this
// chapter's pages per progress span. Returns -1 when the chapter has no measurable span.
inline int bookPagesLeft(const int chapterPagesLeft, const int chapterPages, const float chapterStart,
                         const float chapterEnd) {
  const float span = chapterEnd - chapterStart;
  if (chapterPages <= 0 || span <= 0.0001f) return -1;
  const float after = chapterEnd < 1.0f ? (1.0f - chapterEnd) * static_cast<float>(chapterPages) / span : 0.0f;
  return chapterPagesLeft + static_cast<int>(after + 0.5f);
}

// Stored seconds already read on `currentDay` (YYYYMMDD), or -1 when `currentDay == 0`
// (no valid RTC/clock date, so "Time Read Today" stays hidden rather than mixing days).
inline int64_t todayBaseSeconds(const uint32_t storedDay, const uint32_t storedSeconds, const uint32_t currentDay) {
  if (currentDay == 0) return -1;
  return storedDay == currentDay ? static_cast<int64_t>(storedSeconds) : 0;
}

// Total whole minutes read today, or -1 when the clock date is unavailable.
inline int todayMinutes(const int64_t baseSeconds, const uint32_t sessionSeconds) {
  if (baseSeconds < 0) return -1;
  return static_cast<int>((baseSeconds + static_cast<int64_t>(sessionSeconds)) / 60);
}

// Fold a finished sitting's active seconds into the persisted daily total on reader exit.
inline void mergeToday(uint32_t& storedDay, uint32_t& storedSeconds, const uint32_t currentDay,
                       const uint32_t addedSeconds) {
  if (currentDay == 0) return;
  if (storedDay != currentDay) {
    storedDay = currentDay;
    storedSeconds = 0;
  }
  const uint32_t headroom = std::numeric_limits<uint32_t>::max() - storedSeconds;
  storedSeconds += (addedSeconds < headroom) ? addedSeconds : headroom;
}

// Compact status bar duration: "<prefix>12m" under an hour, "<prefix>3h05" at an hour or more.
inline void formatDuration(char* buf, const size_t size, const char* prefix, const int minutes) {
  if (!buf || size == 0) return;
  const int m = minutes < 0 ? 0 : minutes;
  if (m < 60) {
    snprintf(buf, size, "%s%dm", prefix, m);
  } else {
    snprintf(buf, size, "%s%dh%02d", prefix, m / 60, m % 60);
  }
}

}  // namespace reading_time
