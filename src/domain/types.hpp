#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "domain/money.hpp"
#include "domain/time.hpp"

namespace aerobook::domain {

enum class UserRole { PASSENGER, ADMIN };
enum class FlightStatus { SCHEDULED, CANCELLED };
enum class SeatState { FREE, HELD, BOOKED };
enum class BookingState { HELD, CONFIRMED, CANCELLED, EXPIRED, FAILED };
enum class AllocationStatus { ACTIVE, RELEASED };
enum class PaymentType { CHARGE, REFUND };
enum class PaymentOutcome { SUCCESS, DECLINED, FAILED };
enum class WaitlistState { WAITING, OFFERED, ACCEPTED, EXPIRED, CANCELLED };
enum class SearchRanking { CHEAPEST, EARLIEST_ARRIVAL, FEWEST_STOPS };

enum class ErrorCode {
  OK,
  INVALID_INPUT,
  UNAUTHORIZED,
  NOT_FOUND,
  CONFLICT,
  EXPIRED,
  QUOTE_CHANGED,
  PAYMENT_DECLINED,
  IDEMPOTENCY_MISMATCH,
  RETRYABLE_DB_ERROR,
  DEMO_CLOCK_FORBIDDEN,
  INTERNAL_ERROR
};

template <typename T>
struct Result {
  ErrorCode code = ErrorCode::OK;
  std::string message;
  std::optional<T> value;

  bool ok() const noexcept { return code == ErrorCode::OK; }

  static Result<T> success(T val, std::string msg = "") {
    return Result<T>{ErrorCode::OK, std::move(msg), std::move(val)};
  }
  static Result<T> error(ErrorCode err, std::string msg) {
    return Result<T>{err, std::move(msg), std::nullopt};
  }
};

struct VoidResult {
  ErrorCode code = ErrorCode::OK;
  std::string message;

  bool ok() const noexcept { return code == ErrorCode::OK; }
  static VoidResult success(std::string msg = "") { return VoidResult{ErrorCode::OK, std::move(msg)}; }
  static VoidResult error(ErrorCode err, std::string msg) { return VoidResult{err, std::move(msg)}; }
};

struct User {
  uint64_t id = 0;
  std::string email;
  std::string full_name;
  std::string password_hash;
  UserRole role = UserRole::PASSENGER;
  Timestamp created_at;
};

struct Airport {
  std::string code;
  std::string name;
  std::string city;
  std::string timezone;
  int utc_offset_minutes = 0;
};

struct Aircraft {
  uint64_t id = 0;
  std::string model_code;
  std::string description;
  uint16_t rows_count = 0;
  std::string seat_letters;
  uint32_t total_capacity = 0;
};

struct Flight {
  uint64_t id = 0;
  std::string flight_number;
  uint64_t aircraft_id = 0;
  std::string origin;
  std::string destination;
  Timestamp departure_utc;
  Timestamp arrival_utc;
  Money base_fare;
  FlightStatus status = FlightStatus::SCHEDULED;
  uint32_t total_capacity = 0;
  uint32_t free_seats = 0;
  uint32_t held_seats = 0;
  uint32_t booked_seats = 0;
};

struct Seat {
  uint64_t flight_id = 0;
  std::string seat_no;
  SeatState state = SeatState::FREE;
  std::optional<uint64_t> booking_id;
  std::optional<Timestamp> expires_at;
};

struct Booking {
  uint64_t id = 0;
  uint64_t user_id = 0;
  std::optional<std::string> pnr;
  BookingState state = BookingState::HELD;
  uint32_t party_size = 1;
  Money locked_total;
  std::string currency = "INR";
  std::optional<Timestamp> expires_at;
  std::optional<Timestamp> confirmed_at;
  std::optional<Timestamp> cancelled_at;
  Timestamp created_at;
  Timestamp updated_at;
};

struct BookingSegment {
  uint64_t id = 0;
  uint64_t booking_id = 0;
  uint32_t segment_seq = 1;
  uint64_t flight_id = 0;
  Money unit_fare;
  std::string flight_number;
  std::string origin;
  std::string destination;
  Timestamp departure_utc;
  Timestamp arrival_utc;
};

struct Passenger {
  uint64_t id = 0;
  uint64_t booking_id = 0;
  uint32_t passenger_seq = 1;
  std::string full_name;
};

struct SeatAllocation {
  uint64_t id = 0;
  uint64_t booking_id = 0;
  uint64_t segment_id = 0;
  uint64_t passenger_id = 0;
  uint64_t flight_id = 0;
  std::string seat_no;
  AllocationStatus status = AllocationStatus::ACTIVE;
  Timestamp assigned_at;
  std::optional<Timestamp> released_at;
};

struct PaymentRecord {
  uint64_t id = 0;
  uint64_t booking_id = 0;
  PaymentType tx_type = PaymentType::CHARGE;
  Money amount;
  PaymentOutcome outcome = PaymentOutcome::SUCCESS;
  std::string reason;
  Timestamp created_at;
};

struct WaitlistEntry {
  uint64_t id = 0;
  uint64_t flight_id = 0;
  uint64_t user_id = 0;
  WaitlistState state = WaitlistState::WAITING;
  Timestamp joined_at;
  std::optional<uint64_t> offer_booking_id;
  std::optional<std::string> offer_seat_no;
  std::optional<Timestamp> offer_expires_at;
  std::string flight_number;
  std::string origin;
  std::string destination;
};

struct AuditLogEntry {
  uint64_t id = 0;
  std::optional<uint64_t> actor_user_id;
  std::string action;
  std::string object_type;
  std::string object_id;
  std::string details;
  Timestamp created_at;
};

struct SearchQuery {
  std::string origin;
  std::string destination;
  CivilDate departure_local_date;
  int earliest_local_hour = 0;
  int earliest_local_minute = 0;
  uint32_t party_size = 1;
  uint32_t max_stops = 1;
  std::optional<Money> max_total_fare;
  SearchRanking ranking = SearchRanking::CHEAPEST;
};

struct SegmentQuote {
  Flight flight;
  Money unit_fare;
  int64_t multiplier_bps = 10000;
  int64_t connection_wait_minutes = 0;  // 0 for first segment
};

struct Itinerary {
  std::vector<SegmentQuote> segments;
  Money per_passenger_fare;
  Money total_fare;
  Timestamp departure_utc;
  Timestamp arrival_utc;
  uint32_t min_free_seats = 0;

  size_t legCount() const noexcept { return segments.size(); }
  size_t stopCount() const noexcept { return segments.empty() ? 0 : segments.size() - 1; }
};

struct SearchResult {
  std::optional<Itinerary> cheapest;
  std::optional<Itinerary> earliest_arrival;
  std::optional<Itinerary> fewest_stops;
  std::vector<Itinerary> options;
};

std::string toString(UserRole r);
std::string toString(FlightStatus s);
std::string toString(SeatState s);
std::string toString(BookingState s);
std::string toString(PaymentType t);
std::string toString(PaymentOutcome o);
std::string toString(WaitlistState s);
std::string toString(ErrorCode e);

}  // namespace aerobook::domain
