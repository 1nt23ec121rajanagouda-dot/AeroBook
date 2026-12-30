#include "domain/money.hpp"

#include <cstdlib>
#include <stdexcept>

namespace aerobook::domain {

Money Money::multiplyBpsHalfUp(int64_t bps) const {
  if (paise < 0 || bps < 0) {
    throw std::invalid_argument("Money::multiplyBpsHalfUp requires non-negative operands");
  }
#if defined(__SIZEOF_INT128__)
  __int128 product = static_cast<__int128>(paise) * static_cast<__int128>(bps);
  __int128 rounded = (product + 5000) / 10000;
  return Money{static_cast<int64_t>(rounded)};
#else
  int64_t q = paise / 10000;
  int64_t r = paise % 10000;
  int64_t rem_product = r * bps + 5000;
  return Money{q * bps + (rem_product / 10000)};
#endif
}

namespace {
std::string groupIndianOrThousands(int64_t value) {
  std::string digits = std::to_string(value);
  std::string out;
  int count = 0;
  for (auto it = digits.rbegin(); it != digits.rend(); ++it) {
    if (count > 0 && count % 3 == 0) {
      out.push_back(',');
    }
    out.push_back(*it);
    ++count;
  }
  return std::string(out.rbegin(), out.rend());
}
}  // namespace

std::string Money::formatInr() const {
  bool neg = paise < 0;
  int64_t abs_paise = neg ? -paise : paise;
  int64_t rupees = abs_paise / 100;
  int64_t rem_paise = abs_paise % 100;
  std::string res = neg ? "-INR " : "INR ";
  res += groupIndianOrThousands(rupees);
  if (rem_paise != 0) {
    res.push_back('.');
    if (rem_paise < 10) {
      res.push_back('0');
    }
    res += std::to_string(rem_paise);
  }
  return res;
}

}  // namespace aerobook::domain
