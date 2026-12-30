#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "domain/money.hpp"
#include "domain/time.hpp"
#include "domain/types.hpp"

namespace aerobook::domain {

class PricingPolicy {
 public:
  // Returns multiplier in basis points (10000 = 1.00x) from confirmed (booked) seat count.
  static Result<int64_t> multiplierBps(uint32_t booked_seats, uint32_t total_capacity);

  // Computes dynamic fare per passenger for one segment (rounded half up once in paise).
  static Result<Money> segmentUnitFare(Money base_fare, uint32_t booked_seats, uint32_t total_capacity);

  // Computes total fare for a party across segments: sum(unit_fare) * party_size.
  static Money partyTotal(const std::vector<Money>& segment_unit_fares, uint32_t party_size);
};

class RefundPolicy {
 public:
  // Computes refund basis points (9000, 7500, 5000, 0) for whole-booking cancellation before departure.
  static Result<int64_t> refundBps(Timestamp cancel_time_utc, Timestamp first_departure_utc);

  // Computes refund amount in paise from original paid total.
  static Result<Money> calculateRefund(Money paid_total, Timestamp cancel_time_utc, Timestamp first_departure_utc);
};

class Validation {
 public:
  static std::string normalizeEmail(const std::string& raw);
  static bool isValidEmail(const std::string& normalized_email);
  static std::string normalizeAirportCode(const std::string& raw);
  static bool isValidAirportCode(const std::string& code);
  static std::vector<std::string> generateSeatNumbers(uint16_t rows_count, const std::string& seat_letters);
  static std::string sha256Hex(const std::string& payload);
  static std::string redactSecrets(const std::string& text);
};

}  // namespace aerobook::domain
