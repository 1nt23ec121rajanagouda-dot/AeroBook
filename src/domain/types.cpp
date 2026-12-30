#include "domain/types.hpp"

namespace aerobook::domain {

std::string toString(UserRole r) {
  return r == UserRole::ADMIN ? "ADMIN" : "PASSENGER";
}

std::string toString(FlightStatus s) {
  return s == FlightStatus::CANCELLED ? "CANCELLED" : "SCHEDULED";
}

std::string toString(SeatState s) {
  switch (s) {
    case SeatState::FREE: return "FREE";
    case SeatState::HELD: return "HELD";
    case SeatState::BOOKED: return "BOOKED";
  }
  return "FREE";
}

std::string toString(BookingState s) {
  switch (s) {
    case BookingState::HELD: return "HELD";
    case BookingState::CONFIRMED: return "CONFIRMED";
    case BookingState::CANCELLED: return "CANCELLED";
    case BookingState::EXPIRED: return "EXPIRED";
    case BookingState::FAILED: return "FAILED";
  }
  return "HELD";
}

std::string toString(PaymentType t) {
  return t == PaymentType::REFUND ? "REFUND" : "CHARGE";
}

std::string toString(PaymentOutcome o) {
  switch (o) {
    case PaymentOutcome::SUCCESS: return "SUCCESS";
    case PaymentOutcome::DECLINED: return "DECLINED";
    case PaymentOutcome::FAILED: return "FAILED";
  }
  return "FAILED";
}

std::string toString(WaitlistState s) {
  switch (s) {
    case WaitlistState::WAITING: return "WAITING";
    case WaitlistState::OFFERED: return "OFFERED";
    case WaitlistState::ACCEPTED: return "ACCEPTED";
    case WaitlistState::EXPIRED: return "EXPIRED";
    case WaitlistState::CANCELLED: return "CANCELLED";
  }
  return "WAITING";
}

std::string toString(ErrorCode e) {
  switch (e) {
    case ErrorCode::OK: return "OK";
    case ErrorCode::INVALID_INPUT: return "INVALID_INPUT";
    case ErrorCode::UNAUTHORIZED: return "UNAUTHORIZED";
    case ErrorCode::NOT_FOUND: return "NOT_FOUND";
    case ErrorCode::CONFLICT: return "CONFLICT";
    case ErrorCode::EXPIRED: return "EXPIRED";
    case ErrorCode::QUOTE_CHANGED: return "QUOTE_CHANGED";
    case ErrorCode::PAYMENT_DECLINED: return "PAYMENT_DECLINED";
    case ErrorCode::IDEMPOTENCY_MISMATCH: return "IDEMPOTENCY_MISMATCH";
    case ErrorCode::RETRYABLE_DB_ERROR: return "RETRYABLE_DB_ERROR";
    case ErrorCode::DEMO_CLOCK_FORBIDDEN: return "DEMO_CLOCK_FORBIDDEN";
    case ErrorCode::INTERNAL_ERROR: return "INTERNAL_ERROR";
  }
  return "INTERNAL_ERROR";
}

}  // namespace aerobook::domain
