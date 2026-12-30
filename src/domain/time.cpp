#include "domain/time.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <tuple>

namespace aerobook::domain {

namespace {

// Howard Hinnant civil-from-days / days-from-civil algorithms (public domain, C++17 portable).
constexpr int64_t daysFromCivil(int y, unsigned m, unsigned d) noexcept {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

constexpr std::tuple<int, unsigned, unsigned> civilFromDays(int64_t z) noexcept {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int y = static_cast<int>(yoe) + static_cast<int>(era) * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned d = doy - (153 * mp + 2) / 5 + 1;
  const unsigned m = mp + (mp < 10 ? 3 : -9);
  return {y + (m <= 2), m, d};
}

constexpr bool isLeapYear(int y) noexcept {
  return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
}

constexpr unsigned daysInMonth(int y, unsigned m) noexcept {
  constexpr unsigned kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m < 1 || m > 12) return 0;
  if (m == 2 && isLeapYear(y)) return 29;
  return kDays[m - 1];
}

void splitMicros(int64_t micros, int& year, unsigned& month, unsigned& day,
                 int& hour, int& minute, int& second, int& frac_micros) {
  int64_t total_sec = micros >= 0 ? (micros / Timestamp::kMicrosPerSecond)
                                  : ((micros - Timestamp::kMicrosPerSecond + 1) / Timestamp::kMicrosPerSecond);
  frac_micros = static_cast<int>(micros - total_sec * Timestamp::kMicrosPerSecond);
  int64_t days = total_sec >= 0 ? (total_sec / 86400) : ((total_sec - 86399) / 86400);
  int64_t rem_sec = total_sec - days * 86400;
  hour = static_cast<int>(rem_sec / 3600);
  rem_sec %= 3600;
  minute = static_cast<int>(rem_sec / 60);
  second = static_cast<int>(rem_sec % 60);
  std::tie(year, month, day) = civilFromDays(days);
}

bool parseUnsigned(const char* p, size_t len, int& out) {
  int val = 0;
  for (size_t i = 0; i < len; ++i) {
    if (p[i] < '0' || p[i] > '9') return false;
    val = val * 10 + (p[i] - '0');
  }
  out = val;
  return true;
}

}  // namespace

std::string CivilDate::toString() const {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
  return std::string(buf);
}

std::optional<CivilDate> CivilDate::parse(const std::string& iso_date) {
  if (iso_date.size() != 10 || iso_date[4] != '-' || iso_date[7] != '-') {
    return std::nullopt;
  }
  int y = 0, m = 0, d = 0;
  if (!parseUnsigned(iso_date.data(), 4, y) ||
      !parseUnsigned(iso_date.data() + 5, 2, m) ||
      !parseUnsigned(iso_date.data() + 8, 2, d)) {
    return std::nullopt;
  }
  if (m < 1 || m > 12 || d < 1 || static_cast<unsigned>(d) > daysInMonth(y, static_cast<unsigned>(m))) {
    return std::nullopt;
  }
  return CivilDate{y, m, d};
}

std::string Timestamp::toSqlUtc() const {
  int y = 0, h = 0, mi = 0, s = 0, us = 0;
  unsigned mo = 0, d = 0;
  splitMicros(epoch_micros, y, mo, d, h, mi, s, us);
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d-%02u-%02u %02d:%02d:%02d.%06d", y, mo, d, h, mi, s, us);
  return std::string(buf);
}

std::string Timestamp::toIsoUtc() const {
  int y = 0, h = 0, mi = 0, s = 0, us = 0;
  unsigned mo = 0, d = 0;
  splitMicros(epoch_micros, y, mo, d, h, mi, s, us);
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d-%02u-%02uT%02d:%02d:%02dZ", y, mo, d, h, mi, s);
  return std::string(buf);
}

std::string Timestamp::formatLocalHm(int utc_offset_minutes) const {
  int y = 0, h = 0, mi = 0, s = 0, us = 0;
  unsigned mo = 0, d = 0;
  int64_t shifted = epoch_micros + static_cast<int64_t>(utc_offset_minutes) * kMicrosPerMinute;
  splitMicros(shifted, y, mo, d, h, mi, s, us);
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%02d:%02d", h, mi);
  return std::string(buf);
}

std::string Timestamp::formatLocalDateTime(int utc_offset_minutes) const {
  int y = 0, h = 0, mi = 0, s = 0, us = 0;
  unsigned mo = 0, d = 0;
  int64_t shifted = epoch_micros + static_cast<int64_t>(utc_offset_minutes) * kMicrosPerMinute;
  splitMicros(shifted, y, mo, d, h, mi, s, us);
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d-%02u-%02u %02d:%02d", y, mo, d, h, mi);
  return std::string(buf);
}

CivilDate Timestamp::toLocalDate(int utc_offset_minutes) const {
  int y = 0, h = 0, mi = 0, s = 0, us = 0;
  unsigned mo = 0, d = 0;
  int64_t shifted = epoch_micros + static_cast<int64_t>(utc_offset_minutes) * kMicrosPerMinute;
  splitMicros(shifted, y, mo, d, h, mi, s, us);
  return CivilDate{y, static_cast<int>(mo), static_cast<int>(d)};
}

std::optional<Timestamp> Timestamp::parseIsoOrSqlUtc(const std::string& str) {
  if (str.size() < 19) return std::nullopt;
  if ((str[10] != 'T' && str[10] != ' ') || str[13] != ':' || str[16] != ':') {
    return std::nullopt;
  }
  auto date = CivilDate::parse(str.substr(0, 10));
  if (!date.has_value()) return std::nullopt;
  int h = 0, mi = 0, s = 0;
  if (!parseUnsigned(str.data() + 11, 2, h) ||
      !parseUnsigned(str.data() + 14, 2, mi) ||
      !parseUnsigned(str.data() + 17, 2, s)) {
    return std::nullopt;
  }
  if (h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59) return std::nullopt;
  int us = 0;
  size_t pos = 19;
  if (pos < str.size() && str[pos] == '.') {
    ++pos;
    int mult = 100000;
    while (pos < str.size() && str[pos] >= '0' && str[pos] <= '9') {
      if (mult > 0) {
        us += (str[pos] - '0') * mult;
        mult /= 10;
      }
      ++pos;
    }
  }
  if (pos < str.size() && str[pos] == 'Z') {
    ++pos;
  }
  if (pos != str.size()) return std::nullopt;
  int64_t days = daysFromCivil(date->year, static_cast<unsigned>(date->month),
                               static_cast<unsigned>(date->day));
  int64_t sec = days * 86400LL + h * 3600LL + mi * 60LL + s;
  return Timestamp{sec * kMicrosPerSecond + us};
}

std::optional<Timestamp> Timestamp::fromLocalDateTime(
    const CivilDate& date, int hour, int minute, int second, int utc_offset_minutes) {
  if (date.month < 1 || date.month > 12 || date.day < 1 ||
      static_cast<unsigned>(date.day) > daysInMonth(date.year, static_cast<unsigned>(date.month))) {
    return std::nullopt;
  }
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) {
    return std::nullopt;
  }
  int64_t days = daysFromCivil(date.year, static_cast<unsigned>(date.month),
                               static_cast<unsigned>(date.day));
  int64_t local_sec = days * 86400LL + hour * 3600LL + minute * 60LL + second;
  int64_t utc_sec = local_sec - static_cast<int64_t>(utc_offset_minutes) * 60LL;
  return Timestamp{utc_sec * kMicrosPerSecond};
}

Timestamp SystemClock::nowUtc() const {
  auto now = std::chrono::system_clock::now();
  auto micros = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
  return Timestamp{micros};
}

}  // namespace aerobook::domain
