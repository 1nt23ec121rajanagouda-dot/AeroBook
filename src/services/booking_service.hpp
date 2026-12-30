#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "domain/money.hpp"
#include "domain/time.hpp"
#include "domain/types.hpp"
#include "services/auth_service.hpp"
#include "services/clock_service.hpp"
#include "services/repositories.hpp"

namespace aerobook::services {

struct LegSeatSelection {
  uint64_t flight_id = 0;
  std::vector<std::string> seat_numbers;  // One seat per passenger in passenger order
};

struct HoldRequest {
  std::vector<LegSeatSelection> legs;
  std::vector<std::string> passenger_names;
  std::optional<domain::Money> expected_total_fare;
  std::string request_key;
  int64_t hold_ttl_seconds = 300;
};

struct HoldResult {
  uint64_t booking_id = 0;
  domain::Money locked_total;
  std::vector<domain::Money> segment_unit_fares;
  domain::Timestamp expires_at;
  bool replayed = false;
  std::vector<domain::Seat> refreshed_conflict_seats;
};

struct ConfirmRequest {
  uint64_t booking_id = 0;
  std::string request_key;
  bool simulate_decline = false;
};

struct ConfirmResult {
  uint64_t booking_id = 0;
  std::string pnr;
  domain::Money charged_total;
  domain::Timestamp confirmed_at;
  bool replayed = false;
};

struct CancelRequest {
  uint64_t booking_id = 0;
  std::string request_key;
};

struct CancelPreview {
  uint64_t booking_id = 0;
  domain::Money paid_total;
  domain::Money refund_amount;
  int64_t refund_bps = 0;
  domain::Timestamp first_departure_utc;
};

struct CancelResult {
  uint64_t booking_id = 0;
  domain::Money refund_amount;
  int64_t refund_bps = 0;
  bool replayed = false;
};

class BookingService {
 public:
  static constexpr int64_t kDefaultHoldTtlSeconds = 300;

  BookingService(ITransactionRunner& tx_runner, RuntimeClockConfig clock_cfg,
                 const domain::IClock* test_clock = nullptr);

  domain::Result<std::vector<domain::Seat>> getSeatMap(uint64_t flight_id);

  domain::Result<HoldResult> holdItinerary(const AuthSession& actor, const HoldRequest& req);

  domain::Result<ConfirmResult> confirmBooking(const AuthSession& actor, const ConfirmRequest& req);

  domain::Result<BookingDetails> getReceipt(const AuthSession& actor, uint64_t booking_id);
  domain::Result<BookingDetails> getReceiptByPnr(const AuthSession& actor, const std::string& pnr);
  domain::Result<std::vector<BookingDetails>> getHistory(const AuthSession& actor);

  domain::Result<CancelPreview> previewCancellation(const AuthSession& actor, uint64_t booking_id);
  domain::Result<CancelResult> cancelBooking(const AuthSession& actor, const CancelRequest& req);

  // Atomically expires stale holds and promotes waiting queue entries without recursion loops.
  domain::Result<size_t> expireStaleHolds(size_t batch_limit = 100);

  // Shared helper: releases a seat to FREE or promotes the oldest WAITING waitlist entry to a fresh OFFERED hold.
  // Caller MUST already hold locks on flight, booking, seat, and waitlist for `flight.id` in strict tier order.
  static void releaseOrPromoteSeatLocked(ITransactionContext& tx,
                                         const domain::Flight& flight,
                                         const std::string& seat_no,
                                         uint32_t current_booked_on_flight,
                                         domain::Timestamp db_now,
                                         domain::Timestamp effective_now,
                                         int64_t hold_ttl_seconds);

 private:
  ITransactionRunner& tx_runner_;
  RuntimeClockConfig clock_cfg_;
  const domain::IClock* test_clock_ = nullptr;
};

}  // namespace aerobook::services
