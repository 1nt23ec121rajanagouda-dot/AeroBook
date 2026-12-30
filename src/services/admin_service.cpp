#include "services/admin_service.hpp"

#include <algorithm>
#include <map>
#include <set>

#include "domain/policies.hpp"
#include "services/booking_service.hpp"

namespace aerobook::services {

namespace {
bool requireAdmin(const AuthSession& actor, domain::ErrorCode& err, std::string& msg) {
  if (actor.user_id == 0 || actor.role != domain::UserRole::ADMIN) {
    err = domain::ErrorCode::UNAUTHORIZED;
    msg = "Administrator privileges required";
    return false;
  }
  return true;
}
}  // namespace

AdminService::AdminService(ITransactionRunner& tx_runner, RuntimeClockConfig clock_cfg,
                           const domain::IClock* test_clock)
    : tx_runner_(tx_runner), clock_cfg_(std::move(clock_cfg)), test_clock_(test_clock) {}

domain::VoidResult AdminService::upsertAirport(const AuthSession& actor, const domain::Airport& airport) {
  domain::ErrorCode err = domain::ErrorCode::OK;
  std::string msg;
  if (!requireAdmin(actor, err, msg)) return domain::VoidResult::error(err, msg);

  std::string code = domain::Validation::normalizeAirportCode(airport.code);
  if (!domain::Validation::isValidAirportCode(code) || airport.name.empty() || airport.city.empty()) {
    return domain::VoidResult::error(domain::ErrorCode::INVALID_INPUT, "Invalid airport details");
  }
  domain::Airport clean = airport;
  clean.code = code;

  return tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    tx.upsertAirport(clean);
    tx.insertAuditLog(actor.user_id, "ADMIN_AIRPORT_UPSERT", "airport", code,
                      "Upserted airport " + clean.name);
    return domain::VoidResult::success();
  });
}

domain::Result<uint64_t> AdminService::createAircraft(const AuthSession& actor, const domain::Aircraft& aircraft) {
  domain::ErrorCode err = domain::ErrorCode::OK;
  std::string msg;
  if (!requireAdmin(actor, err, msg)) return domain::Result<uint64_t>::error(err, msg);

  if (aircraft.model_code.empty() || aircraft.rows_count == 0 || aircraft.seat_letters.empty()) {
    return domain::Result<uint64_t>::error(domain::ErrorCode::INVALID_INPUT, "Invalid aircraft layout");
  }
  domain::Aircraft ac = aircraft;
  ac.total_capacity = static_cast<uint32_t>(ac.rows_count) * static_cast<uint32_t>(ac.seat_letters.size());

  uint64_t id = 0;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    if (tx.findAircraftByModel(ac.model_code).has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::CONFLICT, "Aircraft model already exists");
    }
    id = tx.insertAircraft(ac);
    tx.insertAuditLog(actor.user_id, "ADMIN_AIRCRAFT_CREATE", "aircraft", std::to_string(id),
                      "Created aircraft " + ac.model_code + " capacity=" + std::to_string(ac.total_capacity));
    return domain::VoidResult::success();
  });
  if (!tx_res.ok()) {
    return domain::Result<uint64_t>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<uint64_t>::success(id);
}

domain::Result<uint64_t> AdminService::scheduleFlight(const AuthSession& actor, const ScheduleFlightInput& input) {
  domain::ErrorCode err = domain::ErrorCode::OK;
  std::string msg;
  if (!requireAdmin(actor, err, msg)) return domain::Result<uint64_t>::error(err, msg);

  std::string orig = domain::Validation::normalizeAirportCode(input.origin);
  std::string dest = domain::Validation::normalizeAirportCode(input.destination);
  if (input.flight_number.empty() || !domain::Validation::isValidAirportCode(orig) ||
      !domain::Validation::isValidAirportCode(dest) || orig == dest ||
      input.arrival_utc <= input.departure_utc || input.base_fare.paise < 0) {
    return domain::Result<uint64_t>::error(domain::ErrorCode::INVALID_INPUT, "Invalid flight schedule parameters");
  }

  uint64_t fid = 0;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    if (!tx.findAirport(orig).has_value() || !tx.findAirport(dest).has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::INVALID_INPUT, "Unknown origin or destination airport");
    }
    auto ac = tx.findAircraftByModel(input.aircraft_model);
    if (!ac.has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::NOT_FOUND, "Aircraft model not found");
    }
    domain::Flight f;
    f.flight_number = input.flight_number;
    f.aircraft_id = ac->id;
    f.origin = orig;
    f.destination = dest;
    f.departure_utc = input.departure_utc;
    f.arrival_utc = input.arrival_utc;
    f.base_fare = input.base_fare;
    f.status = domain::FlightStatus::SCHEDULED;
    f.total_capacity = ac->total_capacity;

    auto seat_names = domain::Validation::generateSeatNumbers(ac->rows_count, ac->seat_letters);
    fid = tx.insertFlightWithSeats(f, seat_names);
    tx.insertAuditLog(actor.user_id, "ADMIN_FLIGHT_SCHEDULED", "flight", std::to_string(fid),
                      "Scheduled " + f.flight_number + " " + orig + "->" + dest +
                          " seats=" + std::to_string(seat_names.size()));
    return domain::VoidResult::success();
  });
  if (!tx_res.ok()) {
    return domain::Result<uint64_t>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<uint64_t>::success(fid);
}

domain::VoidResult AdminService::changeFlightFare(const AuthSession& actor, uint64_t flight_id,
                                                  domain::Money new_base_fare) {
  domain::ErrorCode err = domain::ErrorCode::OK;
  std::string msg;
  if (!requireAdmin(actor, err, msg)) return domain::VoidResult::error(err, msg);

  if (new_base_fare.paise < 0) {
    return domain::VoidResult::error(domain::ErrorCode::INVALID_INPUT, "Fare cannot be negative");
  }

  return tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    // Tier 2: Lock flight
    auto flights = tx.lockFlightsByIds({flight_id});
    if (flights.empty()) {
      return domain::VoidResult::error(domain::ErrorCode::NOT_FOUND, "Flight not found");
    }
    tx.updateFlightBaseFare(flight_id, new_base_fare);
    tx.insertAuditLog(actor.user_id, "ADMIN_FARE_CHANGED", "flight", std::to_string(flight_id),
                      "Updated base fare to " + new_base_fare.formatInr());
    return domain::VoidResult::success();
  });
}

domain::Result<FlightCancelSummary> AdminService::cancelFlight(const AuthSession& actor, uint64_t flight_id) {
  domain::ErrorCode err = domain::ErrorCode::OK;
  std::string msg;
  if (!requireAdmin(actor, err, msg)) return domain::Result<FlightCancelSummary>::error(err, msg);

  FlightCancelSummary summary;
  summary.flight_id = flight_id;

  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    auto now_res = EffectiveClock::nowUtc(tx, clock_cfg_, test_clock_);
    if (!now_res.ok()) return domain::VoidResult::error(now_res.code, now_res.message);
    const domain::Timestamp effective_now = *now_res.value;
    const domain::Timestamp db_now = tx.dbUtcNow();

    // Unlocked discovery of affected bookings and all flights they touch (for multi-leg lock ordering)
    auto affected_booking_ids = tx.findActiveBookingIdsForFlightUnlocked(flight_id);
    std::set<uint64_t> all_flight_ids{flight_id};
    for (uint64_t bid : affected_booking_ids) {
      for (uint64_t fid : tx.findFlightIdsForBookingUnlocked(bid)) {
        all_flight_ids.insert(fid);
      }
    }
    std::vector<uint64_t> sorted_fids(all_flight_ids.begin(), all_flight_ids.end());

    // Tier 2: Lock all involved flights in ascending id order
    auto locked_flights = tx.lockFlightsByIds(sorted_fids);
    std::map<uint64_t, domain::Flight> flight_map;
    for (const auto& f : locked_flights) flight_map[f.id] = f;
    if (flight_map.find(flight_id) == flight_map.end()) {
      return domain::VoidResult::error(domain::ErrorCode::NOT_FOUND, "Flight not found");
    }
    if (flight_map.at(flight_id).status == domain::FlightStatus::CANCELLED) {
      return domain::VoidResult::error(domain::ErrorCode::CONFLICT, "Flight is already cancelled");
    }

    // Stop new sales immediately
    tx.updateFlightStatus(flight_id, domain::FlightStatus::CANCELLED);
    flight_map[flight_id].status = domain::FlightStatus::CANCELLED;

    // Tier 3: Lock all active bookings referencing this flight in ascending id order
    std::sort(affected_booking_ids.begin(), affected_booking_ids.end());
    auto locked_bookings = tx.lockBookingsByIds(affected_booking_ids);

    // Tier 4 & Tier 5: Lock waitlist for cancelled flight and cancel all active entries (never promote!)
    auto wl = tx.lockWaitlistForFlight(flight_id);
    for (const auto& entry : wl) {
      if (entry.state == domain::WaitlistState::WAITING || entry.state == domain::WaitlistState::OFFERED) {
        tx.markWaitlistState(entry.id, domain::WaitlistState::CANCELLED);
        ++summary.cancelled_waitlist_entries;
      }
    }

    for (const auto& b : locked_bookings) {
      if (b.state != domain::BookingState::CONFIRMED && b.state != domain::BookingState::HELD) continue;
      auto b_seats = tx.lockSeatsForBooking(b.id);
      if (b.state == domain::BookingState::CONFIRMED) {
        auto charge = tx.findSuccessfulCharge(b.id);
        domain::Money full_refund = charge.has_value() ? charge->amount : b.locked_total;
        tx.insertPayment(b.id, domain::PaymentType::REFUND, full_refund,
                         domain::PaymentOutcome::SUCCESS,
                         "Full refund due to flight cancellation");
        summary.total_refunded = summary.total_refunded + full_refund;
        ++summary.cancelled_confirmed_bookings;
      } else {
        ++summary.released_held_bookings;
      }
      tx.markBookingState(b.id, domain::BookingState::CANCELLED);
      tx.releaseAllocationsForBooking(b.id);

      for (const auto& s : b_seats) {
        const auto& seg_flight = flight_map.at(s.flight_id);
        if (s.flight_id == flight_id || seg_flight.status == domain::FlightStatus::CANCELLED) {
          tx.setSeatFree(s.flight_id, s.seat_no);
        } else {
          uint32_t adj_booked = seg_flight.booked_seats > 0 ? seg_flight.booked_seats - 1 : 0;
          BookingService::releaseOrPromoteSeatLocked(
              tx, seg_flight, s.seat_no, adj_booked, db_now, effective_now,
              BookingService::kDefaultHoldTtlSeconds);
        }
      }
    }

    tx.insertAuditLog(actor.user_id, "ADMIN_FLIGHT_CANCELLED", "flight", std::to_string(flight_id),
                      "Cancelled flight; confirmed_refunded=" +
                          std::to_string(summary.cancelled_confirmed_bookings) +
                          ", total_refund=" + summary.total_refunded.formatInr());
    return domain::VoidResult::success();
  });

  if (!tx_res.ok()) {
    return domain::Result<FlightCancelSummary>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<FlightCancelSummary>::success(summary);
}

domain::Result<OperationalReport> AdminService::getOperationalReport(
    const AuthSession& actor, const std::optional<domain::CivilDate>& date_filter) {
  domain::ErrorCode err = domain::ErrorCode::OK;
  std::string msg;
  if (!requireAdmin(actor, err, msg)) return domain::Result<OperationalReport>::error(err, msg);

  OperationalReport report;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    report = tx.buildOperationalReport(date_filter);
    return domain::VoidResult::success();
  }, true);
  if (!tx_res.ok()) {
    return domain::Result<OperationalReport>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<OperationalReport>::success(std::move(report));
}

domain::Result<std::vector<ManifestEntry>> AdminService::getFlightManifest(
    const AuthSession& actor, uint64_t flight_id) {
  domain::ErrorCode err = domain::ErrorCode::OK;
  std::string msg;
  if (!requireAdmin(actor, err, msg)) return domain::Result<std::vector<ManifestEntry>>::error(err, msg);

  std::vector<ManifestEntry> manifest;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    if (!tx.findFlightById(flight_id).has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::NOT_FOUND, "Flight not found");
    }
    manifest = tx.getFlightManifest(flight_id);
    return domain::VoidResult::success();
  }, true);
  if (!tx_res.ok()) {
    return domain::Result<std::vector<ManifestEntry>>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<std::vector<ManifestEntry>>::success(std::move(manifest));
}

}  // namespace aerobook::services
