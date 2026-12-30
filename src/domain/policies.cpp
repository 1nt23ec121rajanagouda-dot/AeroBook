#include "domain/policies.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sodium.h>

namespace aerobook::domain {

Result<int64_t> PricingPolicy::multiplierBps(uint32_t booked_seats, uint32_t total_capacity) {
  if (total_capacity == 0) {
    return Result<int64_t>::error(ErrorCode::INVALID_INPUT, "Aircraft capacity must be positive");
  }
  if (booked_seats > total_capacity) {
    return Result<int64_t>::error(ErrorCode::CONFLICT, "Booked seats exceed aircraft capacity");
  }
  const uint64_t b = booked_seats;
  const uint64_t c = total_capacity;
  if (b * 100ULL < c * 30ULL) return Result<int64_t>::success(10000);
  if (b * 100ULL < c * 60ULL) return Result<int64_t>::success(11000);
  if (b * 100ULL < c * 80ULL) return Result<int64_t>::success(12500);
  if (b * 100ULL < c * 90ULL) return Result<int64_t>::success(15000);
  return Result<int64_t>::success(18000);
}

Result<Money> PricingPolicy::segmentUnitFare(Money base_fare, uint32_t booked_seats, uint32_t total_capacity) {
  if (base_fare.paise < 0) {
    return Result<Money>::error(ErrorCode::INVALID_INPUT, "Base fare cannot be negative");
  }
  auto bps_res = multiplierBps(booked_seats, total_capacity);
  if (!bps_res.ok()) {
    return Result<Money>::error(bps_res.code, bps_res.message);
  }
  return Result<Money>::success(base_fare.multiplyBpsHalfUp(*bps_res.value));
}

Money PricingPolicy::partyTotal(const std::vector<Money>& segment_unit_fares, uint32_t party_size) {
  Money per_person{0};
  for (const auto& fare : segment_unit_fares) {
    per_person = per_person + fare;
  }
  return per_person * static_cast<int64_t>(party_size);
}

Result<int64_t> RefundPolicy::refundBps(Timestamp cancel_time_utc, Timestamp first_departure_utc) {
  if (cancel_time_utc >= first_departure_utc) {
    return Result<int64_t>::error(ErrorCode::CONFLICT, "Cannot cancel after first flight departure");
  }
  const int64_t diff_micros = first_departure_utc.epoch_micros - cancel_time_utc.epoch_micros;
  const int64_t k48h = 48LL * Timestamp::kMicrosPerHour;
  const int64_t k24h = 24LL * Timestamp::kMicrosPerHour;
  const int64_t k6h = 6LL * Timestamp::kMicrosPerHour;

  if (diff_micros > k48h) return Result<int64_t>::success(9000);
  if (diff_micros >= k24h) return Result<int64_t>::success(7500);
  if (diff_micros >= k6h) return Result<int64_t>::success(5000);
  return Result<int64_t>::success(0);
}

Result<Money> RefundPolicy::calculateRefund(Money paid_total, Timestamp cancel_time_utc, Timestamp first_departure_utc) {
  if (paid_total.paise < 0) {
    return Result<Money>::error(ErrorCode::INVALID_INPUT, "Paid total cannot be negative");
  }
  auto bps_res = refundBps(cancel_time_utc, first_departure_utc);
  if (!bps_res.ok()) {
    return Result<Money>::error(bps_res.code, bps_res.message);
  }
  return Result<Money>::success(paid_total.multiplyBpsHalfUp(*bps_res.value));
}

std::string Validation::normalizeEmail(const std::string& raw) {
  size_t start = 0;
  while (start < raw.size() && std::isspace(static_cast<unsigned char>(raw[start]))) {
    ++start;
  }
  size_t end = raw.size();
  while (end > start && std::isspace(static_cast<unsigned char>(raw[end - 1]))) {
    --end;
  }
  std::string out;
  out.reserve(end - start);
  for (size_t i = start; i < end; ++i) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(raw[i]))));
  }
  return out;
}

bool Validation::isValidEmail(const std::string& normalized_email) {
  if (normalized_email.size() < 5 || normalized_email.size() > 254) return false;
  auto at_pos = normalized_email.find('@');
  if (at_pos == std::string::npos || at_pos == 0) return false;
  if (normalized_email.find('@', at_pos + 1) != std::string::npos) return false;
  auto dot_pos = normalized_email.find('.', at_pos + 1);
  if (dot_pos == std::string::npos || dot_pos == at_pos + 1 || dot_pos + 1 >= normalized_email.size()) {
    return false;
  }
  for (char c : normalized_email) {
    if (std::isspace(static_cast<unsigned char>(c))) return false;
  }
  return true;
}

std::string Validation::normalizeAirportCode(const std::string& raw) {
  std::string out;
  for (char c : raw) {
    if (!std::isspace(static_cast<unsigned char>(c))) {
      out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
  }
  return out;
}

bool Validation::isValidAirportCode(const std::string& code) {
  if (code.size() != 3) return false;
  return std::all_of(code.begin(), code.end(), [](unsigned char c) {
    return c >= 'A' && c <= 'Z';
  });
}

std::vector<std::string> Validation::generateSeatNumbers(uint16_t rows_count, const std::string& seat_letters) {
  std::vector<std::string> seats;
  seats.reserve(static_cast<size_t>(rows_count) * seat_letters.size());
  for (uint16_t r = 1; r <= rows_count; ++r) {
    for (char letter : seat_letters) {
      seats.push_back(std::to_string(r) + static_cast<char>(std::toupper(static_cast<unsigned char>(letter))));
    }
  }
  return seats;
}

std::string Validation::sha256Hex(const std::string& payload) {
  if (sodium_init() < 0) {
    return "";
  }
  unsigned char hash[crypto_hash_sha256_BYTES];
  crypto_hash_sha256(hash, reinterpret_cast<const unsigned char*>(payload.data()), payload.size());
  char hex[crypto_hash_sha256_BYTES * 2 + 1];
  sodium_bin2hex(hex, sizeof(hex), hash, sizeof(hash));
  return std::string(hex);
}

std::string Validation::redactSecrets(const std::string& text) {
  // Ensures password-like key=value fields never accidentally appear in audit text.
  std::string out = text;
  const std::string markers[] = {"password=", "secret=", "token="};
  for (const auto& marker : markers) {
    size_t pos = 0;
    while ((pos = out.find(marker, pos)) != std::string::npos) {
      size_t val_start = pos + marker.size();
      size_t val_end = out.find_first_of(" \t\r\n&;", val_start);
      if (val_end == std::string::npos) val_end = out.size();
      out.replace(val_start, val_end - val_start, "[REDACTED]");
      pos = val_start + 10;
    }
  }
  return out;
}

}  // namespace aerobook::domain
