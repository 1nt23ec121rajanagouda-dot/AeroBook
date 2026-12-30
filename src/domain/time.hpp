#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace aerobook::domain {

struct CivilDate {
  int year = 1970;
  int month = 1;
  int day = 1;

  bool operator==(const CivilDate& other) const noexcept {
    return year == other.year && month == other.month && day == other.day;
  }
  bool operator<(const CivilDate& other) const noexcept {
    if (year != other.year) return year < other.year;
    if (month != other.month) return month < other.month;
    return day < other.day;
  }
  bool operator<=(const CivilDate& other) const noexcept { return *this < other || *this == other; }

  std::string toString() const;
  static std::optional<CivilDate> parse(const std::string& iso_date);
};

struct Timestamp {
  int64_t epoch_micros = 0;

  static constexpr int64_t kMicrosPerSecond = 1'000'000LL;
  static constexpr int64_t kMicrosPerMinute = 60LL * kMicrosPerSecond;
  static constexpr int64_t kMicrosPerHour = 3600LL * kMicrosPerSecond;
  static constexpr int64_t kMicrosPerDay = 86400LL * kMicrosPerSecond;

  bool operator==(const Timestamp& o) const noexcept { return epoch_micros == o.epoch_micros; }
  bool operator!=(const Timestamp& o) const noexcept { return epoch_micros != o.epoch_micros; }
  bool operator<(const Timestamp& o) const noexcept { return epoch_micros < o.epoch_micros; }
  bool operator<=(const Timestamp& o) const noexcept { return epoch_micros <= o.epoch_micros; }
  bool operator>(const Timestamp& o) const noexcept { return epoch_micros > o.epoch_micros; }
  bool operator>=(const Timestamp& o) const noexcept { return epoch_micros >= o.epoch_micros; }

  Timestamp addSeconds(int64_t seconds) const noexcept {
    return Timestamp{epoch_micros + seconds * kMicrosPerSecond};
  }
  int64_t diffSeconds(const Timestamp& earlier) const noexcept {
    int64_t diff = epoch_micros - earlier.epoch_micros;
    if (diff >= 0) return diff / kMicrosPerSecond;
    return -((-diff + kMicrosPerSecond - 1) / kMicrosPerSecond);
  }

  std::string toSqlUtc() const;
  std::string toIsoUtc() const;
  std::string formatLocalHm(int utc_offset_minutes) const;
  std::string formatLocalDateTime(int utc_offset_minutes) const;
  CivilDate toLocalDate(int utc_offset_minutes) const;

  static std::optional<Timestamp> parseIsoOrSqlUtc(const std::string& str);
  static std::optional<Timestamp> fromLocalDateTime(
      const CivilDate& date, int hour, int minute, int second, int utc_offset_minutes);
};

class IClock {
 public:
  virtual ~IClock() = default;
  virtual Timestamp nowUtc() const = 0;
};

class SystemClock final : public IClock {
 public:
  Timestamp nowUtc() const override;
};

class FixedClock final : public IClock {
 public:
  explicit FixedClock(Timestamp fixed_utc) : fixed_utc_(fixed_utc) {}
  void setNowUtc(Timestamp t) noexcept { fixed_utc_ = t; }
  Timestamp nowUtc() const override { return fixed_utc_; }

 private:
  Timestamp fixed_utc_;
};

}  // namespace aerobook::domain
