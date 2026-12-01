#include "HalClock.h"

#include <Logging.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <time.h>

#include "ClockZones.h"

HalClock halClock;  // Singleton instance

void HalClock::begin() {
  _available = _sdkRtc.begin();
  LOG_INF("CLK", _available ? "SDK RTC found" : "RTC not found");
}

bool HalClock::getTime(uint8_t& hour, uint8_t& minute) const {
  if (!_available) return false;

  const unsigned long now = millis();
  if (_lastPollMs != 0 && (now - _lastPollMs) < CLOCK_POLL_MS) {
    hour = _cachedHour;
    minute = _cachedMinute;
    return true;
  }

  Rtc::DateTime dt;
  if (!_sdkRtc.now(dt)) {
    if (!_hasCachedTime) return false;
    _lastPollMs = now;
    hour = _cachedHour;
    minute = _cachedMinute;
    return true;
  }
  _cachedHour = dt.hour;
  _cachedMinute = dt.minute;
  _lastPollMs = now;
  _hasCachedTime = true;
  hour = _cachedHour;
  minute = _cachedMinute;
  return true;
}

bool HalClock::hasDate() const {
  uint16_t year = 0;
  uint8_t month = 0, day = 0, hour = 0, minute = 0;
  return getDateTime(year, month, day, hour, minute);
}

bool HalClock::getDateTime(uint16_t& year, uint8_t& month, uint8_t& day, uint8_t& hour, uint8_t& minute) const {
  if (!_available) {
    // No RTC on this board. The system clock is only meaningful once something
    // has synced it, so reject anything before 2020-01-01 rather than hand back
    // the epoch as a valid timestamp.
    const time_t now = time(nullptr);
    if (now < SYSTEM_CLOCK_VALID_FROM) return false;
    struct tm utc;
    gmtime_r(&now, &utc);
    year = static_cast<uint16_t>(utc.tm_year + 1900);
    month = static_cast<uint8_t>(utc.tm_mon + 1);
    day = static_cast<uint8_t>(utc.tm_mday);
    hour = static_cast<uint8_t>(utc.tm_hour);
    minute = static_cast<uint8_t>(utc.tm_min);
    return true;
  }

  // Deliberately not sharing getTime()'s cache: that one only keeps hour/minute,
  // while diagnostic timestamps need the date too.
  Rtc::DateTime dt;
  if (!_sdkRtc.now(dt)) return false;
  year = dt.year;
  month = dt.month;
  day = dt.day;
  hour = dt.hour;
  minute = dt.minute;
  return true;
}

bool HalClock::localMinutes(uint16_t& minutes, const uint8_t zone, const uint8_t dst) const {
  uint8_t h, m;
  if (!getTime(h, m)) return false;

  // Summer time needs the date, so the offset comes from the zone's rule at the RTC's UTC
  // instant. Until the date has been read once, the zone's standard offset stands.
  const uint16_t key = static_cast<uint16_t>(clock_zones::activeIndex(zone) << 8 | dst);
  const unsigned long now = millis();
  if (_zoneCached != key || now - _zoneCheckedMs >= ZONE_RECHECK_MS) {
    uint16_t year;
    uint8_t month, day, hour, minute;
    if (getDateTime(year, month, day, hour, minute)) {
      _zoneOffsetMin = clock_zones::offsetMinutes(zone, dst, clock_zones::utcSeconds(year, month, day, hour, minute));
      _zoneCached = key;
      _zoneCheckedMs = now;
    }
  }
  const int offsetMinutes =
      _zoneCached == key ? _zoneOffsetMin : clock_zones::TABLE[clock_zones::activeIndex(zone)].stdOffsetQ * 15;
  const int totalMinutes = static_cast<int>(h) * 60 + static_cast<int>(m) + offsetMinutes;

  // Wrap around 24 hours
  minutes = static_cast<uint16_t>(((totalMinutes % 1440) + 1440) % 1440);
  return true;
}

uint32_t HalClock::localDateKey(const uint8_t zone, const uint8_t dst) const {
  uint16_t year;
  uint8_t month, day, hour, minute;
  if (!getDateTime(year, month, day, hour, minute)) return 0;
  const int64_t utc = clock_zones::utcSeconds(year, month, day, hour, minute);
  const time_t local = static_cast<time_t>(utc + clock_zones::offsetMinutes(zone, dst, utc) * 60);
  struct tm t{};
  gmtime_r(&local, &t);
  return static_cast<uint32_t>((t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday);
}

bool HalClock::formatTime(char* buf, size_t bufSize, const bool use12Hour, const uint8_t zone,
                          const uint8_t dst) const {
  if (bufSize < (use12Hour ? 9u : 6u)) return false;
  uint16_t totalMinutes;
  if (!localMinutes(totalMinutes, zone, dst)) return false;

  const int hour24 = totalMinutes / 60;
  const int min = totalMinutes % 60;
  if (use12Hour) {
    const bool pm = hour24 >= 12;
    int hour12 = hour24 % 12;
    if (hour12 == 0) hour12 = 12;
    snprintf(buf, bufSize, "%d:%02d %s", hour12, min, pm ? "PM" : "AM");
  } else {
    snprintf(buf, bufSize, "%02d:%02d", hour24, min);
  }
  return true;
}

bool HalClock::syncFromNTP() {
  // Runs with or without an RTC. A board with none still gets its system clock set,
  // which is what getDateTime() falls back to for diagnostic timestamps. That clock
  // does not survive sleep on a board that latches its battery off, so the sync is
  // repeated on later connects rather than once ever.
  if (WiFi.status() != WL_CONNECTED) {
    LOG_ERR("CLK", "WiFi not connected, cannot sync NTP");
    return false;
  }

  LOG_INF("CLK", "Starting NTP sync...");
  configTzTime("UTC0", "pool.ntp.org", "time.nist.gov");

  // Wait for SNTP sync to complete (up to 5 seconds)
  constexpr int maxAttempts = 50;
  for (int i = 0; i < maxAttempts; i++) {
    if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
      time_t now = time(nullptr);
      struct tm timeinfo;
      gmtime_r(&now, &timeinfo);

      if (!_available) {
        LOG_INF("CLK", "System clock set to %04u-%02u-%02u %02u:%02u:%02u UTC (no RTC on this board)",
                static_cast<unsigned>(timeinfo.tm_year + 1900), static_cast<unsigned>(timeinfo.tm_mon + 1),
                static_cast<unsigned>(timeinfo.tm_mday), static_cast<unsigned>(timeinfo.tm_hour),
                static_cast<unsigned>(timeinfo.tm_min), static_cast<unsigned>(timeinfo.tm_sec));
        return true;
      }

      Rtc::DateTime dt;
      dt.year = static_cast<uint16_t>(timeinfo.tm_year + 1900);
      dt.month = static_cast<uint8_t>(timeinfo.tm_mon + 1);
      dt.day = static_cast<uint8_t>(timeinfo.tm_mday);
      dt.hour = static_cast<uint8_t>(timeinfo.tm_hour);
      dt.minute = static_cast<uint8_t>(timeinfo.tm_min);
      dt.second = static_cast<uint8_t>(timeinfo.tm_sec);
      dt.weekday = static_cast<uint8_t>(timeinfo.tm_wday);
      if (_sdkRtc.set(dt)) {
        _lastPollMs = 0;
        _cachedHour = dt.hour;
        _cachedMinute = dt.minute;
        _hasCachedTime = true;
        LOG_INF("CLK", "RTC set to %04u-%02u-%02u %02u:%02u:%02u UTC", dt.year, dt.month, dt.day, dt.hour, dt.minute,
                dt.second);
        return true;
      }
      return false;
    }
    delay(100);
  }

  LOG_ERR("CLK", "NTP sync timed out");
  return false;
}
