#include "services/waitlist_service.hpp"

#include "services/booking_service.hpp"

namespace aerobook::services {

WaitlistService::WaitlistService(ITransactionRunner& tx_runner, RuntimeClockConfig clock_cfg,
                                 const domain::IClock* test_clock)
    : tx_runner_(tx_runner), clock_cfg_(std::move(clock_cfg)), test_clock_(test_clock) {}

domain::Result<domain::WaitlistEntry> WaitlistService::joinWaitlist(const AuthSession& actor, uint64_t flight_id) {
  if (actor.user_id == 0) {
    return domain::Result<domain::WaitlistEntry>::error(domain::ErrorCode::UNAUTHORIZED, "Authentication required");
  }

  BookingService cleanup(tx_runner_, clock_cfg_, test_clock_);
  cleanup.expireStaleHolds();

  domain::WaitlistEntry out;
  domain::ErrorCode out_err = domain::ErrorCode::OK;
  std::string out_msg;

  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    auto now_res = EffectiveClock::nowUtc(tx, clock_cfg_, test_clock_);
    if (!now_res.ok()) {
      out_err = now_res.code;
      out_msg = now_res.message;
      return domain::VoidResult::error(out_err, out_msg);
    }

    // Tier 2: Lock flight
    auto locked = tx.lockFlightsByIds({flight_id});
    if (locked.empty()) {
      out_err = domain::ErrorCode::NOT_FOUND;
      out_msg = "Flight not found";
      return domain::VoidResult::error(out_err, out_msg);
    }
    const auto& fl = locked.front();
    if (fl.status != domain::FlightStatus::SCHEDULED) {
      out_err = domain::ErrorCode::CONFLICT;
      out_msg = "Cannot join waitlist for cancelled flight";
      return domain::VoidResult::error(out_err, out_msg);
    }
    if (fl.departure_utc <= *now_res.value) {
      out_err = domain::ErrorCode::INVALID_INPUT;
      out_msg = "Cannot join waitlist for past departure";
      return domain::VoidResult::error(out_err, out_msg);
    }

    // Tier 4: Check seats under lock (direct flight must be full: 0 free seats)
    auto seats = tx.lockSeatsForFlight(flight_id);
    uint32_t free_count = 0;
    for (const auto& s : seats) {
      if (s.state == domain::SeatState::FREE) ++free_count;
    }
    if (free_count > 0) {
      out_err = domain::ErrorCode::CONFLICT;
      out_msg = "Flight still has free seats; book directly instead of joining waitlist";
      return domain::VoidResult::error(out_err, out_msg);
    }

    // Tier 5: Check active membership per flight
    auto queue = tx.lockWaitlistForFlight(flight_id);
    for (const auto& w : queue) {
      if (w.user_id == actor.user_id &&
          (w.state == domain::WaitlistState::WAITING || w.state == domain::WaitlistState::OFFERED)) {
        out_err = domain::ErrorCode::CONFLICT;
        out_msg = "You already have an active waitlist entry on this flight";
        return domain::VoidResult::error(out_err, out_msg);
      }
    }

    uint64_t wid = tx.insertWaitlistEntry(flight_id, actor.user_id);
    tx.insertAuditLog(actor.user_id, "WAITLIST_JOINED", "waitlist", std::to_string(wid),
                      "Joined waitlist for flight " + fl.flight_number);
    out = domain::WaitlistEntry{wid, flight_id, actor.user_id, domain::WaitlistState::WAITING,
                                tx.dbUtcNow(), std::nullopt, std::nullopt, std::nullopt,
                                fl.flight_number, fl.origin, fl.destination};
    return domain::VoidResult::success();
  });

  if (!tx_res.ok()) {
    return domain::Result<domain::WaitlistEntry>::error(out_err != domain::ErrorCode::OK ? out_err : tx_res.code,
                                                        out_msg.empty() ? tx_res.message : out_msg);
  }
  return domain::Result<domain::WaitlistEntry>::success(std::move(out));
}

domain::Result<std::vector<domain::WaitlistEntry>> WaitlistService::listMyWaitlist(const AuthSession& actor) {
  if (actor.user_id == 0) {
    return domain::Result<std::vector<domain::WaitlistEntry>>::error(
        domain::ErrorCode::UNAUTHORIZED, "Authentication required");
  }
  BookingService cleanup(tx_runner_, clock_cfg_, test_clock_);
  cleanup.expireStaleHolds();

  std::vector<domain::WaitlistEntry> list;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    list = tx.listWaitlistForUser(actor.user_id);
    return domain::VoidResult::success();
  }, true);
  if (!tx_res.ok()) {
    return domain::Result<std::vector<domain::WaitlistEntry>>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<std::vector<domain::WaitlistEntry>>::success(std::move(list));
}

domain::Result<std::vector<domain::WaitlistEntry>> WaitlistService::listFlightWaitlist(
    const AuthSession& actor, uint64_t flight_id) {
  if (actor.role != domain::UserRole::ADMIN) {
    return domain::Result<std::vector<domain::WaitlistEntry>>::error(
        domain::ErrorCode::UNAUTHORIZED, "Administrator role required");
  }
  std::vector<domain::WaitlistEntry> list;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    list = tx.lockWaitlistForFlight(flight_id);
    return domain::VoidResult::success();
  }, true);
  if (!tx_res.ok()) {
    return domain::Result<std::vector<domain::WaitlistEntry>>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<std::vector<domain::WaitlistEntry>>::success(std::move(list));
}

}  // namespace aerobook::services
