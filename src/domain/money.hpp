#pragma once

#include <cstdint>
#include <string>

namespace aerobook::domain {

struct Money {
  int64_t paise = 0;

  static constexpr Money fromRupees(int64_t rupees) noexcept {
    return Money{rupees * 100};
  }

  static constexpr Money fromPaise(int64_t p) noexcept {
    return Money{p};
  }

  bool operator==(const Money& other) const noexcept { return paise == other.paise; }
  bool operator!=(const Money& other) const noexcept { return paise != other.paise; }
  bool operator<(const Money& other) const noexcept { return paise < other.paise; }
  bool operator<=(const Money& other) const noexcept { return paise <= other.paise; }
  bool operator>(const Money& other) const noexcept { return paise > other.paise; }
  bool operator>=(const Money& other) const noexcept { return paise >= other.paise; }

  Money operator+(const Money& other) const noexcept { return Money{paise + other.paise}; }
  Money operator-(const Money& other) const noexcept { return Money{paise - other.paise}; }
  Money operator*(int64_t factor) const noexcept { return Money{paise * factor}; }

  // Multiplies paise by basis points (10000 = 100%) and rounds half up using 128-bit integer math.
  Money multiplyBpsHalfUp(int64_t bps) const;

  // Formats as e.g. "INR 4,300" or "INR 4,300.50" when non-zero paise remainder exists.
  std::string formatInr() const;
};

}  // namespace aerobook::domain
