#include "services/booking_service.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <sodium.h>
#include <sstream>

#include "algorithms/route_planner.hpp"
#include "domain/policies.hpp"
#include "services/json_codec.hpp"

namespace aerobook::services {

namespace {

std::string generateRandomPnr() {
  static constexpr char kAlphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
  unsigned char buf[6];
  randombytes_buf(buf, sizeof(buf));
  std::string pnr(6, '2');
  for (size_t i = 0; i < 6; ++i) {
    pnr[i] = kAlphabet[buf[i] % (sizeof(kAlphabet) - 1)];
  }
  return pnr;
}

std::string buildHoldPayloadHash(uint64_t actor_id, const HoldRequest& req) {
  std::ostringstream oss;
  oss << "HOLD:" << actor_id << ":";
  for (size_t i = 0; i < req.legs.size(); ++i) {
    if (i > 0) oss << ";";
    oss << req.legs[i].flight_id << "=";
    for (size_t j = 0; j < req.legs[i].seat_numbers.size(); ++j) {
      if (j > 0) oss << ",";
      oss << req.legs[i].seat_numbers[j];
    }
  }
  oss << ":pax=";
  for (size_t i = 0; i < req.passenger_names.size(); ++i) {
    if (i > 0) oss << "|";
    oss << req.passenger_names[i];
  }
  oss << ":exp=";
  if (req.expected_total_fare.has_value()) {
    oss << req.expected_total_fare->paise;
  } else {
    oss << "none";
  }
  return domain::Validation::sha256Hex(oss.str());
}

std::string buildConfirmPayloadHash(uint64_t actor_id, const ConfirmRequest& req) {
  std::ostringstream oss;
  oss << "CONFIRM:" << actor_id << ":" << req.booking_id << ":" << (req.simulate_decline ? "1" : "0");
  return domain::Validation::sha256Hex(oss.str());
}

std::string buildCancelPayloadHash(uint64_t actor_id, const CancelRequest& req) {
  std::ostringstream oss;
  oss << "CANCEL:" << actor_id << ":" << req.booking_id;
  return domain::Validation::sha256Hex(oss.str());
}

std::string encodeHoldJson(const HoldResult& res) {
  std::ostringstream segs;
  for (size_t i = 0; i < res.segment_unit_fares.size(); ++i) {
    if (i > 0) segs << ",";
    segs << res.segment_unit_fares[i].paise;
  }
  return SimpleJson::encode({
      {"booking_id", std::to_string(res.booking_id)},
      {"locked_total_paise", std::to_string(res.locked_total.paise)},
      {"segment_unit_fares", segs.str()},
      {"expires_at", res.expires_at.toSqlUtc()},
  });
}

HoldResult decodeHoldJson(const std::string& json) {
  auto m = SimpleJson::decode(json);
  HoldResult r;
  if (m.count("booking_id")) r.booking_id = std::stoull(m["booking_id"]);
  if (m.count("locked_total_paise")) r.locked_total = domain::Money::fromPaise(std::stoll(m["locked_total_paise"]));
  if (m.count("expires_at")) {
    auto ts = domain::Timestamp::parseIsoOrSqlUtc(m["expires_at"]);
    if (ts.has_value()) r.expires_at = *ts;
  }
  if (m.count("segment_unit_fares") && !m["segment_unit_fares"].empty()) {
    std::stringstream ss(m["segment_unit_fares"]);
    std::string item;
    while (std::getline(ss, item, ',')) {
      r.segment_unit_fares.push_back(domain::Money::fromPaise(std::stoll(item)));
    }
  }
  r.replayed = true;
  return r;
}

std::string encodeConfirmJson(const ConfirmResult& res) {
  return SimpleJson::encode({
      {"booking_id", std::to_string(res.booking_id)},
      {"pnr", res.pnr},
      {"charged_paise", std::to_string(res.charged_total.paise)},
      {"confirmed_at", res.confirmed_at.toSqlUtc()},
  });
}

ConfirmResult decodeConfirmJson(const std::string& json) {
  auto m = SimpleJson::decode(json);
  ConfirmResult r;
  if (m.count("booking_id")) r.booking_id = std::stoull(m["booking_id"]);
  if (m.count("pnr")) r.pnr = m["pnr"];
  if (m.count("charged_paise")) r.charged_total = domain::Money::fromPaise(std::stoll(m["charged_paise"]));
  if (m.count("confirmed_at")) {
    auto ts = domain::Timestamp::parseIsoOrSqlUtc(m["confirmed_at"]);
    if (ts.has_value()) r.confirmed_at = *ts;
  }
  r.replayed = true;
  return r;
}

std::string encodeCancelJson(const CancelResult& res) {
  return SimpleJson::encode({
      {"booking_id", std::to_string(res.booking_id)},
      {"refund_paise", std::to_string(res.refund_amount.paise)},
      {"refund_bps", std::to_string(res.refund_bps)},
  });
}

CancelResult decodeCancelJson(const std::string& json) {
  auto m = SimpleJson::decode(json);
  CancelResult r;
  if (m.count("booking_id")) r.booking_id = std::stoull(m["booking_id"]);
  if (m.count("refund_paise")) r.refund_amount = domain::Money::fromPaise(std::stoll(m["refund_paise"]));
  if (m.count("refund_bps")) r.refund_bps = std::stoll(m["refund_bps"]);
  r.replayed = true;
  return r;
}

}  // namespace

BookingService::BookingService(ITransactionRunner& tx_runner, RuntimeClockConfig clock_cfg,
                               const domain::IClock* test_clock)
    : tx_runner_(tx_runner), clock_cfg_(std::move(clock_cfg)), test_clock_(test_clock) {}

void BookingService::releaseOrPromoteSeatLocked(ITransactionContext& tx,
                                                const domain::Flight& flight,
                                                const std::string& seat_no,
                                                uint32_t current_booked_on_flight,
                                                domain::Timestamp db_now,
                                                domain::Timestamp effective_now,
                                                int64_t hold_ttl_seconds) {
  // Never promote on cancelled or already-departed flights.
  if (flight.status != domain::FlightStatus::SCHEDULED || flight.departure_utc <= effective_now) {
    tx.setSeatFree(flight.id, seat_no);
    return;
  }

  auto queue = tx.lockWaitlistForFlight(flight.id);
  const domain::WaitlistEntry* next_waiter = nullptr;
  for (const auto& entry : queue) {
    if (entry.state == domain::WaitlistState::WAITING) {
      next_waiter = &entry;
      break;
    }
  }
  if (!next_waiter) {
    tx.setSeatFree(flight.id, seat_no);
    return;
  }

  auto user = tx.findUserById(next_waiter->user_id);
  std::string pax_name = user.has_value() ? user->full_name : "Waitlist Passenger";
  auto unit_fare_res = domain::PricingPolicy::segmentUnitFare(
      flight.base_fare, current_booked_on_flight, flight.total_capacity);
  domain::Money unit_fare = unit_fare_res.ok() ? *unit_fare_res.value : flight.base_fare;

  domain::Timestamp offer_expires = db_now.addSeconds(hold_ttl_seconds);
  uint64_t offer_booking_id = tx.insertHeldBooking(next_waiter->user_id, 1, unit_fare, offer_expires);
  uint64_t seg_id = tx.insertSegment(offer_booking_id, 1, flight.id, unit_fare);
  uint64_t pax_id = tx.insertPassenger(offer_booking_id, 1, pax_name);
  tx.setSeatHeld(flight.id, seat_no, offer_booking_id, offer_expires);
  tx.insertSeatAllocation(offer_booking_id, seg_id, pax_id, flight.id, seat_no);
  tx.markWaitlistOffered(next_waiter->id, offer_booking_id, seat_no, offer_expires);
  tx.insertAuditLog(next_waiter->user_id, "WAITLIST_OFFER_CREATED", "waitlist",
                    std::to_string(next_waiter->id),
                    "Promoted seat " + seat_no + " on flight " + flight.flight_number +
                        " as booking " + std::to_string(offer_booking_id));
}

domain::Result<std::vector<domain::Seat>> BookingService::getSeatMap(uint64_t flight_id) {
  expireStaleHolds();
  std::vector<domain::Seat> seats;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    if (!tx.findFlightById(flight_id).has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::NOT_FOUND, "Flight not found");
    }
    seats = tx.listSeatsForFlight(flight_id);
    return domain::VoidResult::success();
  }, true);
  if (!tx_res.ok()) {
    return domain::Result<std::vector<domain::Seat>>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<std::vector<domain::Seat>>::success(std::move(seats));
}

domain::Result<HoldResult> BookingService::holdItinerary(const AuthSession& actor, const HoldRequest& req) {
  if (actor.user_id == 0) {
    return domain::Result<HoldResult>::error(domain::ErrorCode::UNAUTHORIZED, "Authentication required");
  }
  if (req.request_key.empty()) {
    return domain::Result<HoldResult>::error(domain::ErrorCode::INVALID_INPUT, "Request key is required");
  }
  if (req.legs.empty() || req.passenger_names.empty()) {
    return domain::Result<HoldResult>::error(domain::ErrorCode::INVALID_INPUT, "At least one leg and passenger required");
  }
  if (req.hold_ttl_seconds <= 0 || req.hold_ttl_seconds > 3600) {
    return domain::Result<HoldResult>::error(domain::ErrorCode::INVALID_INPUT, "Invalid hold TTL");
  }

  const size_t party_size = req.passenger_names.size();
  for (const auto& name : req.passenger_names) {
    if (name.size() < 2 || name.size() > 120) {
      return domain::Result<HoldResult>::error(domain::ErrorCode::INVALID_INPUT, "Passenger name must be 2-120 characters");
    }
  }

  std::set<uint64_t> unique_flights;
  std::vector<std::pair<uint64_t, std::string>> sorted_seat_keys;
  for (const auto& leg : req.legs) {
    if (!unique_flights.insert(leg.flight_id).second) {
      return domain::Result<HoldResult>::error(domain::ErrorCode::INVALID_INPUT, "Duplicate flight in itinerary");
    }
    if (leg.seat_numbers.size() != party_size) {
      return domain::Result<HoldResult>::error(domain::ErrorCode::INVALID_INPUT,
                                               "Seat selection count must match party size on every leg");
    }
    std::set<std::string> unique_seats;
    for (const auto& s : leg.seat_numbers) {
      if (s.empty() || !unique_seats.insert(s).second) {
        return domain::Result<HoldResult>::error(domain::ErrorCode::INVALID_INPUT,
                                                 "Duplicate or empty seat selection on flight");
      }
      sorted_seat_keys.emplace_back(leg.flight_id, s);
    }
  }
  std::sort(sorted_seat_keys.begin(), sorted_seat_keys.end());
  std::vector<uint64_t> sorted_flight_ids(unique_flights.begin(), unique_flights.end());

  // Clean up stale holds before acquiring booking locks so freed seats can be claimed or promoted cleanly.
  expireStaleHolds();

  const std::string payload_hash = buildHoldPayloadHash(actor.user_id, req);
  HoldResult out_res;
  domain::ErrorCode out_err = domain::ErrorCode::OK;
  std::string out_msg;

  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    auto now_res = EffectiveClock::nowUtc(tx, clock_cfg_, test_clock_);
    if (!now_res.ok()) {
      out_err = now_res.code;
      out_msg = now_res.message;
      return domain::VoidResult::error(out_err, out_msg);
    }
    const domain::Timestamp effective_now = *now_res.value;
    const domain::Timestamp db_now = tx.dbUtcNow();

    // Tier 1: Idempotency request lock
    auto req_row = tx.lockOrInsertRequest(actor.user_id, "HOLD", req.request_key, payload_hash);
    if (req_row.has_value()) {
      if (req_row->payload_hash != payload_hash) {
        out_err = domain::ErrorCode::IDEMPOTENCY_MISMATCH;
        out_msg = "Request key was already used with a different hold payload";
        return domain::VoidResult::error(out_err, out_msg);
      }
      if (req_row->status == "COMPLETED") {
        out_res = decodeHoldJson(req_row->result_json);
        return domain::VoidResult::success();
      }
      if (req_row->status == "FAILED") {
        out_err = domain::ErrorCode::CONFLICT;
        out_msg = req_row->result_json;
        return domain::VoidResult::error(out_err, out_msg);
      }
    }

    // Tier 2: Lock flights in ascending flight_id order
    auto locked_flights = tx.lockFlightsByIds(sorted_flight_ids);
    if (locked_flights.size() != sorted_flight_ids.size()) {
      out_err = domain::ErrorCode::NOT_FOUND;
      out_msg = "One or more flights were not found";
      return domain::VoidResult::error(out_err, out_msg);
    }
    std::map<uint64_t, domain::Flight> flight_map;
    for (const auto& f : locked_flights) flight_map[f.id] = f;

    // Validate flight statuses, times, and connection layover rules in leg sequence order
    std::vector<domain::Money> seg_fares;
    seg_fares.reserve(req.legs.size());
    for (size_t i = 0; i < req.legs.size(); ++i) {
      const auto& fl = flight_map.at(req.legs[i].flight_id);
      if (fl.status != domain::FlightStatus::SCHEDULED) {
        out_err = domain::ErrorCode::CONFLICT;
        out_msg = "Flight " + fl.flight_number + " is cancelled";
        return domain::VoidResult::error(out_err, out_msg);
      }
      if (fl.departure_utc <= effective_now) {
        out_err = domain::ErrorCode::INVALID_INPUT;
        out_msg = "Flight " + fl.flight_number + " has already departed";
        return domain::VoidResult::error(out_err, out_msg);
      }
      if (i > 0) {
        const auto& prev_fl = flight_map.at(req.legs[i - 1].flight_id);
        if (prev_fl.destination != fl.origin) {
          out_err = domain::ErrorCode::INVALID_INPUT;
          out_msg = "Connecting leg airports do not match";
          return domain::VoidResult::error(out_err, out_msg);
        }
        int64_t wait_sec = fl.departure_utc.diffSeconds(prev_fl.arrival_utc);
        if (wait_sec < algorithms::RoutePlanner::kMinConnectionSeconds ||
            wait_sec > algorithms::RoutePlanner::kMaxConnectionSeconds) {
          out_err = domain::ErrorCode::INVALID_INPUT;
          out_msg = "Connection time between legs must be 45 minutes to 6 hours";
          return domain::VoidResult::error(out_err, out_msg);
        }
      }
      if (fl.booked_seats >= fl.total_capacity || fl.free_seats < party_size) {
        out_err = domain::ErrorCode::CONFLICT;
        out_msg = "Insufficient seats remaining on flight " + fl.flight_number;
        return domain::VoidResult::error(out_err, out_msg);
      }
      auto fare_res = domain::PricingPolicy::segmentUnitFare(fl.base_fare, fl.booked_seats, fl.total_capacity);
      if (!fare_res.ok()) {
        out_err = fare_res.code;
        out_msg = fare_res.message;
        return domain::VoidResult::error(out_err, out_msg);
      }
      seg_fares.push_back(*fare_res.value);
    }

    domain::Money total_fare = domain::PricingPolicy::partyTotal(seg_fares, static_cast<uint32_t>(party_size));
    if (req.expected_total_fare.has_value() && *req.expected_total_fare != total_fare) {
      out_err = domain::ErrorCode::QUOTE_CHANGED;
      out_msg = "Fare changed from " + req.expected_total_fare->formatInr() +
                " to " + total_fare.formatInr() + "; explicit acceptance required";
      out_res.locked_total = total_fare;
      out_res.segment_unit_fares = seg_fares;
      return domain::VoidResult::error(out_err, out_msg);
    }

    // Tier 4: Lock requested seats in ascending (flight_id, seat_no) order
    auto locked_seats = tx.lockSpecificSeats(sorted_seat_keys);
    if (locked_seats.size() != sorted_seat_keys.size()) {
      out_err = domain::ErrorCode::NOT_FOUND;
      out_msg = "One or more selected seats do not exist on the aircraft";
      return domain::VoidResult::error(out_err, out_msg);
    }

    for (const auto& s : locked_seats) {
      if (s.state != domain::SeatState::FREE) {
        out_err = domain::ErrorCode::CONFLICT;
        out_msg = "Seat " + s.seat_no + " on flight " + flight_map.at(s.flight_id).flight_number +
                  " is no longer available (" + domain::toString(s.state) + "); no seats were retained";
        out_res.refreshed_conflict_seats = tx.listSeatsForFlight(s.flight_id);
        return domain::VoidResult::error(out_err, out_msg);
      }
    }

    // Tier 5: Ensure no waiting member is bypassed on any direct flight
    for (uint64_t fid : sorted_flight_ids) {
      auto wl = tx.lockWaitlistForFlight(fid);
      for (const auto& entry : wl) {
        if (entry.state == domain::WaitlistState::WAITING) {
          out_err = domain::ErrorCode::CONFLICT;
          out_msg = "Waitlisted passengers have priority on flight " + flight_map.at(fid).flight_number;
          return domain::VoidResult::error(out_err, out_msg);
        }
      }
    }

    // All checks passed under lock -> insert provisional booking, segments, passengers, and allocations
    const domain::Timestamp expires_at = db_now.addSeconds(req.hold_ttl_seconds);
    uint64_t booking_id = tx.insertHeldBooking(
        actor.user_id, static_cast<uint32_t>(party_size), total_fare, expires_at);

    std::vector<uint64_t> passenger_ids;
    passenger_ids.reserve(party_size);
    for (size_t p = 0; p < party_size; ++p) {
      passenger_ids.push_back(tx.insertPassenger(booking_id, static_cast<uint32_t>(p + 1), req.passenger_names[p]));
    }

    for (size_t l = 0; l < req.legs.size(); ++l) {
      uint64_t fid = req.legs[l].flight_id;
      uint64_t seg_id = tx.insertSegment(booking_id, static_cast<uint32_t>(l + 1), fid, seg_fares[l]);
      for (size_t p = 0; p < party_size; ++p) {
        const std::string& seat_no = req.legs[l].seat_numbers[p];
        tx.setSeatHeld(fid, seat_no, booking_id, expires_at);
        tx.insertSeatAllocation(booking_id, seg_id, passenger_ids[p], fid, seat_no);
      }
    }

    out_res = HoldResult{booking_id, total_fare, seg_fares, expires_at, false, {}};
    tx.insertAuditLog(actor.user_id, "BOOKING_HOLD_CREATED", "booking", std::to_string(booking_id),
                      "Held " + std::to_string(req.legs.size()) + " leg(s) for " +
                          std::to_string(party_size) + " pax, total=" + total_fare.formatInr());
    if (req_row.has_value()) {
      tx.updateRequestOutcome(req_row->id, "COMPLETED", booking_id, encodeHoldJson(out_res));
    }
    return domain::VoidResult::success();
  });

  if (!tx_res.ok()) {
    if (out_err == domain::ErrorCode::QUOTE_CHANGED || out_err == domain::ErrorCode::CONFLICT) {
      auto res = domain::Result<HoldResult>::error(out_err, out_msg.empty() ? tx_res.message : out_msg);
      res.value = out_res;  // Attach updated quote or refreshed conflict seat map for UI/CLI
      return res;
    }
    return domain::Result<HoldResult>::error(out_err != domain::ErrorCode::OK ? out_err : tx_res.code,
                                             out_msg.empty() ? tx_res.message : out_msg);
  }
  return domain::Result<HoldResult>::success(std::move(out_res));
}

domain::Result<ConfirmResult> BookingService::confirmBooking(const AuthSession& actor, const ConfirmRequest& req) {
  if (actor.user_id == 0) {
    return domain::Result<ConfirmResult>::error(domain::ErrorCode::UNAUTHORIZED, "Authentication required");
  }
  if (req.request_key.empty()) {
    return domain::Result<ConfirmResult>::error(domain::ErrorCode::INVALID_INPUT, "Request key is required");
  }

  const std::string payload_hash = buildConfirmPayloadHash(actor.user_id, req);
  ConfirmResult out_res;
  domain::ErrorCode out_err = domain::ErrorCode::OK;
  std::string out_msg;

  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    auto now_res = EffectiveClock::nowUtc(tx, clock_cfg_, test_clock_);
    if (!now_res.ok()) {
      out_err = now_res.code;
      out_msg = now_res.message;
      return domain::VoidResult::error(out_err, out_msg);
    }
    const domain::Timestamp effective_now = *now_res.value;
    const domain::Timestamp db_now = tx.dbUtcNow();

    // Tier 1: Check/lock idempotency key
    auto req_row = tx.lockOrInsertRequest(actor.user_id, "CONFIRM", req.request_key, payload_hash);
    if (req_row.has_value()) {
      if (req_row->payload_hash != payload_hash) {
        out_err = domain::ErrorCode::IDEMPOTENCY_MISMATCH;
        out_msg = "Confirm request key reused with different payload";
        return domain::VoidResult::error(out_err, out_msg);
      }
      if (req_row->status == "COMPLETED") {
        out_res = decodeConfirmJson(req_row->result_json);
        return domain::VoidResult::success();
      }
      if (req_row->status == "FAILED") {
        auto m = SimpleJson::decode(req_row->result_json);
        std::string err_str = m.count("error") ? m["error"] : "CONFLICT";
        out_msg = m.count("message") ? m["message"] : "Confirmation failed previously";
        if (err_str == "PAYMENT_DECLINED") out_err = domain::ErrorCode::PAYMENT_DECLINED;
        else if (err_str == "EXPIRED") out_err = domain::ErrorCode::EXPIRED;
        else out_err = domain::ErrorCode::CONFLICT;
        return domain::VoidResult::error(out_err, out_msg);
      }
    }

    // Unlocked read of segment flight IDs so we lock flights before bookings (prevents deadlocks!)
    auto flight_ids = tx.findFlightIdsForBookingUnlocked(req.booking_id);
    if (flight_ids.empty()) {
      out_err = domain::ErrorCode::NOT_FOUND;
      out_msg = "Booking not found";
      return domain::VoidResult::error(out_err, out_msg);
    }

    // Tier 2: Lock flights in ascending id order
    auto locked_flights = tx.lockFlightsByIds(flight_ids);
    std::map<uint64_t, domain::Flight> flight_map;
    for (const auto& f : locked_flights) flight_map[f.id] = f;

    // Tier 3: Lock booking record
    auto booking_opt = tx.lockBookingById(req.booking_id);
    if (!booking_opt.has_value()) {
      out_err = domain::ErrorCode::NOT_FOUND;
      out_msg = "Booking not found";
      return domain::VoidResult::error(out_err, out_msg);
    }
    const auto& b = *booking_opt;
    if (b.user_id != actor.user_id) {
      out_err = domain::ErrorCode::UNAUTHORIZED;
      out_msg = "Only the booking owner can confirm payment";
      return domain::VoidResult::error(out_err, out_msg);
    }
    if (b.state == domain::BookingState::CONFIRMED) {
      out_err = domain::ErrorCode::CONFLICT;
      out_msg = "Booking is already confirmed; refusing duplicate charge";
      return domain::VoidResult::error(out_err, out_msg);
    }
    if (b.state != domain::BookingState::HELD) {
      out_err = (b.state == domain::BookingState::EXPIRED) ? domain::ErrorCode::EXPIRED : domain::ErrorCode::CONFLICT;
      out_msg = "Booking is not in HELD state (" + domain::toString(b.state) + ")";
      return domain::VoidResult::error(out_err, out_msg);
    }

    // Tier 4: Lock seats for booking in ascending (flight_id, seat_no) order
    auto locked_seats = tx.lockSeatsForBooking(b.id);

    // Check expiry against database UTC clock (equality with expiry counts as expired)
    if (!b.expires_at.has_value() || db_now >= *b.expires_at) {
      tx.markBookingState(b.id, domain::BookingState::EXPIRED);
      tx.releaseAllocationsForBooking(b.id);
      auto wl_offer = tx.lockWaitlistByOfferBookingId(b.id);
      if (wl_offer.has_value() && wl_offer->state == domain::WaitlistState::OFFERED) {
        tx.markWaitlistState(wl_offer->id, domain::WaitlistState::EXPIRED);
      }
      for (const auto& s : locked_seats) {
        const auto& fl = flight_map.at(s.flight_id);
        releaseOrPromoteSeatLocked(tx, fl, s.seat_no, fl.booked_seats, db_now, effective_now, kDefaultHoldTtlSeconds);
      }
      tx.insertAuditLog(actor.user_id, "BOOKING_EXPIRED_ON_CONFIRM", "booking", std::to_string(b.id),
                        "Hold expired before confirmation");
      if (req_row.has_value()) {
        tx.updateRequestOutcome(req_row->id, "FAILED", b.id,
                                SimpleJson::encode({{"error", "EXPIRED"}, {"message", "Hold expired"}}));
      }
      out_err = domain::ErrorCode::EXPIRED;
      out_msg = "Hold has expired; seats have been released";
      // Commit expiration state cleanly, returning EXPIRED to caller after tx commits
      return domain::VoidResult::success();
    }

    // Verify all flights are still SCHEDULED and in future
    for (const auto& f : locked_flights) {
      if (f.status != domain::FlightStatus::SCHEDULED || f.departure_utc <= effective_now) {
        out_err = domain::ErrorCode::CONFLICT;
        out_msg = "Flight " + f.flight_number + " is no longer available for confirmation";
        return domain::VoidResult::error(out_err, out_msg);
      }
    }

    // Verify every seat is still HELD by this booking
    if (locked_seats.empty()) {
      out_err = domain::ErrorCode::CONFLICT;
      out_msg = "No held seats found for booking";
      return domain::VoidResult::error(out_err, out_msg);
    }
    for (const auto& s : locked_seats) {
      if (s.state != domain::SeatState::HELD || !s.booking_id.has_value() || *s.booking_id != b.id) {
        out_err = domain::ErrorCode::CONFLICT;
        out_msg = "Seat " + s.seat_no + " hold state changed unexpectedly";
        return domain::VoidResult::error(out_err, out_msg);
      }
    }

    // Tier 5: Check if this booking is a waitlist offer
    auto wl_offer = tx.lockWaitlistByOfferBookingId(b.id);

    if (req.simulate_decline) {
      tx.insertPayment(b.id, domain::PaymentType::CHARGE, b.locked_total,
                       domain::PaymentOutcome::DECLINED, "Simulated payment declined");
      tx.markBookingState(b.id, domain::BookingState::FAILED);
      tx.releaseAllocationsForBooking(b.id);
      if (wl_offer.has_value() && wl_offer->state == domain::WaitlistState::OFFERED) {
        tx.markWaitlistState(wl_offer->id, domain::WaitlistState::EXPIRED);
      }
      for (const auto& s : locked_seats) {
        const auto& fl = flight_map.at(s.flight_id);
        releaseOrPromoteSeatLocked(tx, fl, s.seat_no, fl.booked_seats, db_now, effective_now, kDefaultHoldTtlSeconds);
      }
      tx.insertAuditLog(actor.user_id, "BOOKING_PAYMENT_DECLINED", "booking", std::to_string(b.id),
                        "Payment declined; released all seats");
      if (req_row.has_value()) {
        tx.updateRequestOutcome(req_row->id, "FAILED", b.id,
                                SimpleJson::encode({{"error", "PAYMENT_DECLINED"},
                                                    {"message", "Payment declined; seats released"}}));
      }
      out_err = domain::ErrorCode::PAYMENT_DECLINED;
      out_msg = "Payment declined; seats released";
      return domain::VoidResult::success();  // Commit declined failure & released seats
    }

    // Payment success: charge once, convert seats to BOOKED, issue unique PNR safely
    tx.insertPayment(b.id, domain::PaymentType::CHARGE, b.locked_total,
                     domain::PaymentOutcome::SUCCESS, "Simulated payment approved");

    std::string pnr;
    bool pnr_assigned = false;
    for (int attempt = 0; attempt < 16; ++attempt) {
      std::string cand = generateRandomPnr();
      if (tx.tryMarkBookingConfirmedWithPnr(b.id, cand)) {
        pnr = cand;
        pnr_assigned = true;
        break;
      }
    }
    if (!pnr_assigned) {
      out_err = domain::ErrorCode::INTERNAL_ERROR;
      out_msg = "Failed to generate unique PNR after retries";
      return domain::VoidResult::error(out_err, out_msg);
    }

    for (const auto& s : locked_seats) {
      tx.setSeatBooked(s.flight_id, s.seat_no, b.id);
    }
    if (wl_offer.has_value() && wl_offer->state == domain::WaitlistState::OFFERED) {
      tx.markWaitlistState(wl_offer->id, domain::WaitlistState::ACCEPTED);
    }

    out_res = ConfirmResult{b.id, pnr, b.locked_total, db_now, false};
    tx.insertAuditLog(actor.user_id, "BOOKING_CONFIRMED", "booking", std::to_string(b.id),
                      "Confirmed booking PNR=" + pnr + " charged=" + b.locked_total.formatInr());
    if (req_row.has_value()) {
      tx.updateRequestOutcome(req_row->id, "COMPLETED", b.id, encodeConfirmJson(out_res));
    }
    return domain::VoidResult::success();
  });

  if (!tx_res.ok()) {
    return domain::Result<ConfirmResult>::error(out_err != domain::ErrorCode::OK ? out_err : tx_res.code,
                                                out_msg.empty() ? tx_res.message : out_msg);
  }
  if (out_err != domain::ErrorCode::OK) {
    return domain::Result<ConfirmResult>::error(out_err, out_msg);
  }
  return domain::Result<ConfirmResult>::success(std::move(out_res));
}

domain::Result<BookingDetails> BookingService::getReceipt(const AuthSession& actor, uint64_t booking_id) {
  if (actor.user_id == 0) {
    return domain::Result<BookingDetails>::error(domain::ErrorCode::UNAUTHORIZED, "Authentication required");
  }
  std::optional<BookingDetails> details;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    details = tx.getBookingDetails(booking_id);
    if (!details.has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::NOT_FOUND, "Booking not found");
    }
    if (details->booking.user_id != actor.user_id && actor.role != domain::UserRole::ADMIN) {
      details.reset();
      return domain::VoidResult::error(domain::ErrorCode::UNAUTHORIZED, "Access denied to another user's booking");
    }
    return domain::VoidResult::success();
  }, true);
  if (!tx_res.ok()) {
    return domain::Result<BookingDetails>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<BookingDetails>::success(std::move(*details));
}

domain::Result<BookingDetails> BookingService::getReceiptByPnr(const AuthSession& actor, const std::string& pnr) {
  if (actor.user_id == 0) {
    return domain::Result<BookingDetails>::error(domain::ErrorCode::UNAUTHORIZED, "Authentication required");
  }
  std::string norm_pnr = pnr;
  for (char& c : norm_pnr) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  std::optional<BookingDetails> details;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    auto bid = tx.findBookingIdByPnr(norm_pnr);
    if (!bid.has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::NOT_FOUND, "PNR not found");
    }
    details = tx.getBookingDetails(*bid);
    if (!details.has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::NOT_FOUND, "Booking not found");
    }
    if (details->booking.user_id != actor.user_id && actor.role != domain::UserRole::ADMIN) {
      details.reset();
      return domain::VoidResult::error(domain::ErrorCode::UNAUTHORIZED, "Access denied to another user's booking");
    }
    return domain::VoidResult::success();
  }, true);
  if (!tx_res.ok()) {
    return domain::Result<BookingDetails>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<BookingDetails>::success(std::move(*details));
}

domain::Result<std::vector<BookingDetails>> BookingService::getHistory(const AuthSession& actor) {
  if (actor.user_id == 0) {
    return domain::Result<std::vector<BookingDetails>>::error(domain::ErrorCode::UNAUTHORIZED, "Authentication required");
  }
  std::vector<BookingDetails> list;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    list = tx.listBookingsForUser(actor.user_id);
    return domain::VoidResult::success();
  }, true);
  if (!tx_res.ok()) {
    return domain::Result<std::vector<BookingDetails>>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<std::vector<BookingDetails>>::success(std::move(list));
}

domain::Result<CancelPreview> BookingService::previewCancellation(const AuthSession& actor, uint64_t booking_id) {
  if (actor.user_id == 0) {
    return domain::Result<CancelPreview>::error(domain::ErrorCode::UNAUTHORIZED, "Authentication required");
  }
  CancelPreview preview;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    auto now_res = EffectiveClock::nowUtc(tx, clock_cfg_, test_clock_);
    if (!now_res.ok()) return domain::VoidResult::error(now_res.code, now_res.message);
    auto details = tx.getBookingDetails(booking_id);
    if (!details.has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::NOT_FOUND, "Booking not found");
    }
    if (details->booking.user_id != actor.user_id && actor.role != domain::UserRole::ADMIN) {
      return domain::VoidResult::error(domain::ErrorCode::UNAUTHORIZED, "Access denied to another user's booking");
    }
    if (details->booking.state != domain::BookingState::CONFIRMED &&
        details->booking.state != domain::BookingState::HELD) {
      return domain::VoidResult::error(domain::ErrorCode::CONFLICT, "Booking cannot be cancelled in current state");
    }
    if (details->segments.empty()) {
      return domain::VoidResult::error(domain::ErrorCode::INTERNAL_ERROR, "Booking has no segments");
    }
    domain::Timestamp first_dep = details->segments.front().departure_utc;
    if (details->booking.state == domain::BookingState::HELD) {
      if (*now_res.value >= first_dep) {
        return domain::VoidResult::error(domain::ErrorCode::CONFLICT, "Cannot cancel after departure");
      }
      preview = CancelPreview{booking_id, domain::Money::fromPaise(0), domain::Money::fromPaise(0), 0, first_dep};
      return domain::VoidResult::success();
    }
    auto charge = tx.findSuccessfulCharge(booking_id);
    domain::Money paid = charge.has_value() ? charge->amount : details->booking.locked_total;
    auto bps_res = domain::RefundPolicy::refundBps(*now_res.value, first_dep);
    if (!bps_res.ok()) return domain::VoidResult::error(bps_res.code, bps_res.message);
    auto ref_res = domain::RefundPolicy::calculateRefund(paid, *now_res.value, first_dep);
    if (!ref_res.ok()) return domain::VoidResult::error(ref_res.code, ref_res.message);
    preview = CancelPreview{booking_id, paid, *ref_res.value, *bps_res.value, first_dep};
    return domain::VoidResult::success();
  }, true);

  if (!tx_res.ok()) {
    return domain::Result<CancelPreview>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<CancelPreview>::success(preview);
}

domain::Result<CancelResult> BookingService::cancelBooking(const AuthSession& actor, const CancelRequest& req) {
  if (actor.user_id == 0) {
    return domain::Result<CancelResult>::error(domain::ErrorCode::UNAUTHORIZED, "Authentication required");
  }
  if (req.request_key.empty()) {
    return domain::Result<CancelResult>::error(domain::ErrorCode::INVALID_INPUT, "Request key is required");
  }

  const std::string payload_hash = buildCancelPayloadHash(actor.user_id, req);
  CancelResult out_res;
  domain::ErrorCode out_err = domain::ErrorCode::OK;
  std::string out_msg;

  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    auto now_res = EffectiveClock::nowUtc(tx, clock_cfg_, test_clock_);
    if (!now_res.ok()) {
      out_err = now_res.code;
      out_msg = now_res.message;
      return domain::VoidResult::error(out_err, out_msg);
    }
    const domain::Timestamp effective_now = *now_res.value;
    const domain::Timestamp db_now = tx.dbUtcNow();

    // Tier 1: Idempotency check
    auto req_row = tx.lockOrInsertRequest(actor.user_id, "CANCEL", req.request_key, payload_hash);
    if (req_row.has_value()) {
      if (req_row->payload_hash != payload_hash) {
        out_err = domain::ErrorCode::IDEMPOTENCY_MISMATCH;
        out_msg = "Cancel request key reused with different payload";
        return domain::VoidResult::error(out_err, out_msg);
      }
      if (req_row->status == "COMPLETED") {
        out_res = decodeCancelJson(req_row->result_json);
        return domain::VoidResult::success();
      }
      if (req_row->status == "FAILED") {
        out_err = domain::ErrorCode::CONFLICT;
        out_msg = req_row->result_json;
        return domain::VoidResult::error(out_err, out_msg);
      }
    }

    // Unlocked read of flight IDs for strict global lock ordering
    auto flight_ids = tx.findFlightIdsForBookingUnlocked(req.booking_id);
    if (flight_ids.empty()) {
      out_err = domain::ErrorCode::NOT_FOUND;
      out_msg = "Booking not found";
      return domain::VoidResult::error(out_err, out_msg);
    }

    // Tier 2: Lock flights ascending
    auto locked_flights = tx.lockFlightsByIds(flight_ids);
    std::map<uint64_t, domain::Flight> flight_map;
    for (const auto& f : locked_flights) flight_map[f.id] = f;

    // Tier 3: Lock booking
    auto booking_opt = tx.lockBookingById(req.booking_id);
    if (!booking_opt.has_value()) {
      out_err = domain::ErrorCode::NOT_FOUND;
      out_msg = "Booking not found";
      return domain::VoidResult::error(out_err, out_msg);
    }
    const auto& b = *booking_opt;
    if (b.user_id != actor.user_id && actor.role != domain::UserRole::ADMIN) {
      out_err = domain::ErrorCode::UNAUTHORIZED;
      out_msg = "Only the booking owner or an administrator can cancel this booking";
      return domain::VoidResult::error(out_err, out_msg);
    }
    if (b.state != domain::BookingState::CONFIRMED && b.state != domain::BookingState::HELD) {
      out_err = domain::ErrorCode::CONFLICT;
      out_msg = "Booking is already " + domain::toString(b.state) + " and cannot be cancelled again";
      return domain::VoidResult::error(out_err, out_msg);
    }

    auto details = tx.getBookingDetails(b.id);
    if (!details.has_value() || details->segments.empty()) {
      out_err = domain::ErrorCode::INTERNAL_ERROR;
      out_msg = "Booking segments missing";
      return domain::VoidResult::error(out_err, out_msg);
    }
    const domain::Timestamp first_dep = details->segments.front().departure_utc;

    domain::Money refund_amount = domain::Money::fromPaise(0);
    int64_t refund_bps = 0;

    if (b.state == domain::BookingState::CONFIRMED) {
      auto bps_res = domain::RefundPolicy::refundBps(effective_now, first_dep);
      if (!bps_res.ok()) {
        out_err = bps_res.code;
        out_msg = bps_res.message;
        return domain::VoidResult::error(out_err, out_msg);
      }
      auto charge = tx.findSuccessfulCharge(b.id);
      domain::Money paid = charge.has_value() ? charge->amount : b.locked_total;
      auto ref_res = domain::RefundPolicy::calculateRefund(paid, effective_now, first_dep);
      if (!ref_res.ok()) {
        out_err = ref_res.code;
        out_msg = ref_res.message;
        return domain::VoidResult::error(out_err, out_msg);
      }
      refund_bps = *bps_res.value;
      refund_amount = *ref_res.value;
      tx.insertPayment(b.id, domain::PaymentType::REFUND, refund_amount,
                       domain::PaymentOutcome::SUCCESS,
                       "Whole-booking cancellation refund (" + std::to_string(refund_bps / 100) + "%)");
    } else if (effective_now >= first_dep) {
      out_err = domain::ErrorCode::CONFLICT;
      out_msg = "Cannot cancel after first departure";
      return domain::VoidResult::error(out_err, out_msg);
    }

    // Tier 4: Lock seats for booking
    auto locked_seats = tx.lockSeatsForBooking(b.id);

    // Count released booked seats per flight so waitlist offer quotes reflect post-cancellation occupancy
    std::map<uint64_t, uint32_t> released_booked_per_flight;
    for (const auto& s : locked_seats) {
      if (s.state == domain::SeatState::BOOKED) {
        released_booked_per_flight[s.flight_id] += 1;
      }
    }

    tx.markBookingState(b.id, domain::BookingState::CANCELLED);
    tx.releaseAllocationsForBooking(b.id);

    auto wl_offer = tx.lockWaitlistByOfferBookingId(b.id);
    if (wl_offer.has_value() && wl_offer->state == domain::WaitlistState::OFFERED) {
      tx.markWaitlistState(wl_offer->id, domain::WaitlistState::CANCELLED);
    }

    for (const auto& s : locked_seats) {
      const auto& fl = flight_map.at(s.flight_id);
      uint32_t adj_booked = fl.booked_seats > released_booked_per_flight[fl.id]
                                ? fl.booked_seats - released_booked_per_flight[fl.id]
                                : 0;
      releaseOrPromoteSeatLocked(tx, fl, s.seat_no, adj_booked, db_now, effective_now, kDefaultHoldTtlSeconds);
    }

    out_res = CancelResult{b.id, refund_amount, refund_bps, false};
    tx.insertAuditLog(actor.user_id, "BOOKING_CANCELLED", "booking", std::to_string(b.id),
                      "Cancelled booking; refund=" + refund_amount.formatInr());
    if (req_row.has_value()) {
      tx.updateRequestOutcome(req_row->id, "COMPLETED", b.id, encodeCancelJson(out_res));
    }
    return domain::VoidResult::success();
  });

  if (!tx_res.ok()) {
    return domain::Result<CancelResult>::error(out_err != domain::ErrorCode::OK ? out_err : tx_res.code,
                                               out_msg.empty() ? tx_res.message : out_msg);
  }
  return domain::Result<CancelResult>::success(out_res);
}

domain::Result<size_t> BookingService::expireStaleHolds(size_t batch_limit) {
  std::vector<uint64_t> expired_candidates;
  auto scan_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    expired_candidates = tx.findExpiredHeldBookingIdsUnlocked(batch_limit);
    return domain::VoidResult::success();
  }, true);
  if (!scan_res.ok()) {
    return domain::Result<size_t>::error(scan_res.code, scan_res.message);
  }

  size_t expired_count = 0;
  // Iterate strictly over the fixed snapshot list (never newly promoted bookings) -> zero recursion loops.
  for (uint64_t bid : expired_candidates) {
    auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
      auto now_res = EffectiveClock::nowUtc(tx, clock_cfg_, test_clock_);
      if (!now_res.ok()) return domain::VoidResult::error(now_res.code, now_res.message);
      const domain::Timestamp effective_now = *now_res.value;
      const domain::Timestamp db_now = tx.dbUtcNow();

      auto flight_ids = tx.findFlightIdsForBookingUnlocked(bid);
      if (flight_ids.empty()) return domain::VoidResult::success();

      // Tier 2: Lock flights ascending
      auto locked_flights = tx.lockFlightsByIds(flight_ids);
      std::map<uint64_t, domain::Flight> flight_map;
      for (const auto& f : locked_flights) flight_map[f.id] = f;

      // Tier 3: Lock booking and re-read state under lock!
      auto booking_opt = tx.lockBookingById(bid);
      if (!booking_opt.has_value()) return domain::VoidResult::success();
      const auto& b = *booking_opt;
      // If Confirm won the race, never touch a confirmed or non-held booking!
      if (b.state != domain::BookingState::HELD || !b.expires_at.has_value() || db_now < *b.expires_at) {
        return domain::VoidResult::success();
      }

      // Tier 4: Lock seats for booking
      auto locked_seats = tx.lockSeatsForBooking(b.id);
      tx.markBookingState(b.id, domain::BookingState::EXPIRED);
      tx.releaseAllocationsForBooking(b.id);

      // Tier 5: If this booking was a waitlist offer, mark it EXPIRED before promoting next WAITING member
      auto wl_offer = tx.lockWaitlistByOfferBookingId(b.id);
      if (wl_offer.has_value() && wl_offer->state == domain::WaitlistState::OFFERED) {
        tx.markWaitlistState(wl_offer->id, domain::WaitlistState::EXPIRED);
      }

      for (const auto& s : locked_seats) {
        const auto& fl = flight_map.at(s.flight_id);
        releaseOrPromoteSeatLocked(tx, fl, s.seat_no, fl.booked_seats, db_now, effective_now, kDefaultHoldTtlSeconds);
      }

      tx.insertAuditLog(std::nullopt, "BOOKING_HOLD_EXPIRED", "booking", std::to_string(b.id),
                        "Expired stale hold across " + std::to_string(flight_ids.size()) + " leg(s)");
      ++expired_count;
      return domain::VoidResult::success();
    });
    if (!tx_res.ok()) {
      return domain::Result<size_t>::error(tx_res.code, tx_res.message);
    }
  }
  return domain::Result<size_t>::success(expired_count);
}

}  // namespace aerobook::services
