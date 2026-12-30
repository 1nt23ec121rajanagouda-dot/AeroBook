#pragma once

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "services/repositories.hpp"

namespace aerobook::test {

// Pure C++ in-memory ITransactionRunner for fast unit testing of validation,
// authorization, and policy rules. Never used to claim concurrency safety.
class InMemoryStore {
 public:
  bool demo_clock_allowed = true;
  domain::Timestamp fixed_db_now = *domain::Timestamp::parseIsoOrSqlUtc("2029-12-31T18:30:00Z");
  uint64_t next_id = 1;

  std::unordered_map<uint64_t, domain::User> users;
  std::unordered_map<std::string, domain::Airport> airports;
  std::unordered_map<std::string, domain::Aircraft> aircraft;
  std::map<uint64_t, domain::Flight> flights;
  std::map<std::pair<uint64_t, std::string>, domain::Seat> seats;
  std::map<uint64_t, domain::Booking> bookings;
  std::vector<domain::BookingSegment> segments;
  std::vector<domain::Passenger> passengers;
  std::vector<domain::SeatAllocation> allocations;
  std::vector<domain::PaymentRecord> payments;
  std::vector<services::IdempotencyRecord> requests;
  std::vector<domain::WaitlistEntry> waitlist;
  std::vector<domain::AuditLogEntry> audit_logs;
};

class InMemoryTransactionRunner final : public services::ITransactionRunner {
 public:
  explicit InMemoryTransactionRunner(InMemoryStore& store) : store_(store) {}

  domain::VoidResult runInTransaction(
      const std::function<domain::VoidResult(services::ITransactionContext&)>& fn,
      bool read_only = false) override;

 private:
  InMemoryStore& store_;
};

class InMemoryTransactionContext final : public services::ITransactionContext {
 public:
  explicit InMemoryTransactionContext(InMemoryStore& s) : s_(s) {}

  domain::Timestamp dbUtcNow() override { return s_.fixed_db_now; }
  bool isDemoClockAllowed() override { return s_.demo_clock_allowed; }

  std::optional<domain::User> findUserByEmail(const std::string& email) override {
    for (const auto& kv : s_.users) {
      if (kv.second.email == email) return kv.second;
    }
    return std::nullopt;
  }

  std::optional<domain::User> findUserById(uint64_t user_id) override {
    auto it = s_.users.find(user_id);
    return it == s_.users.end() ? std::nullopt : std::optional<domain::User>(it->second);
  }

  uint64_t insertUser(const std::string& email, const std::string& full_name,
                      const std::string& password_hash, domain::UserRole role) override {
    uint64_t id = s_.next_id++;
    s_.users[id] = domain::User{id, email, full_name, password_hash, role, s_.fixed_db_now};
    return id;
  }

  std::unordered_map<std::string, domain::Airport> listAirports() override { return s_.airports; }
  std::optional<domain::Airport> findAirport(const std::string& code) override {
    auto it = s_.airports.find(code);
    return it == s_.airports.end() ? std::nullopt : std::optional<domain::Airport>(it->second);
  }
  void upsertAirport(const domain::Airport& airport) override { s_.airports[airport.code] = airport; }

  std::optional<domain::Aircraft> findAircraftByModel(const std::string& model_code) override {
    auto it = s_.aircraft.find(model_code);
    return it == s_.aircraft.end() ? std::nullopt : std::optional<domain::Aircraft>(it->second);
  }
  uint64_t insertAircraft(const domain::Aircraft& ac) override {
    domain::Aircraft copy = ac;
    copy.id = s_.next_id++;
    s_.aircraft[copy.model_code] = copy;
    return copy.id;
  }

  std::vector<domain::Flight> listFlightsWithCounts() override {
    std::vector<domain::Flight> out;
    for (const auto& kv : s_.flights) out.push_back(withCounts(kv.second));
    return out;
  }
  std::optional<domain::Flight> findFlightById(uint64_t flight_id) override {
    auto it = s_.flights.find(flight_id);
    return it == s_.flights.end() ? std::nullopt : std::optional<domain::Flight>(withCounts(it->second));
  }
  uint64_t insertFlightWithSeats(const domain::Flight& fl,
                                 const std::vector<std::string>& seat_numbers) override {
    domain::Flight copy = fl;
    copy.id = s_.next_id++;
    s_.flights[copy.id] = copy;
    for (const auto& sn : seat_numbers) {
      s_.seats[{copy.id, sn}] = domain::Seat{copy.id, sn, domain::SeatState::FREE, std::nullopt, std::nullopt};
    }
    return copy.id;
  }
  void updateFlightBaseFare(uint64_t flight_id, domain::Money new_base_fare) override {
    s_.flights.at(flight_id).base_fare = new_base_fare;
  }
  void updateFlightStatus(uint64_t flight_id, domain::FlightStatus status) override {
    s_.flights.at(flight_id).status = status;
  }

  std::optional<services::IdempotencyRecord> lockOrInsertRequest(
      uint64_t actor_user_id, const std::string& operation,
      const std::string& request_key, const std::string& payload_hash) override {
    for (const auto& r : s_.requests) {
      if (r.actor_user_id == actor_user_id && r.operation == operation && r.request_key == request_key) {
        return r;
      }
    }
    services::IdempotencyRecord rec{s_.next_id++, actor_user_id, operation, request_key,
                                    payload_hash, "IN_PROGRESS", std::nullopt, ""};
    s_.requests.push_back(rec);
    return rec;
  }
  void updateRequestOutcome(uint64_t request_id, const std::string& status,
                            std::optional<uint64_t> booking_id,
                            const std::string& result_json) override {
    for (auto& r : s_.requests) {
      if (r.id == request_id) {
        r.status = status;
        r.booking_id = booking_id;
        r.result_json = result_json;
      }
    }
  }

  std::vector<domain::Flight> lockFlightsByIds(const std::vector<uint64_t>& ids) override {
    std::vector<domain::Flight> out;
    for (uint64_t id : ids) {
      if (s_.flights.count(id)) out.push_back(withCounts(s_.flights.at(id)));
    }
    return out;
  }

  std::vector<uint64_t> findFlightIdsForBookingUnlocked(uint64_t booking_id) override {
    std::vector<uint64_t> ids;
    for (const auto& seg : s_.segments) {
      if (seg.booking_id == booking_id) ids.push_back(seg.flight_id);
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
  }

  std::vector<uint64_t> findExpiredHeldBookingIdsUnlocked(size_t limit) override {
    std::vector<uint64_t> ids;
    for (const auto& kv : s_.bookings) {
      if (kv.second.state == domain::BookingState::HELD && kv.second.expires_at.has_value() &&
          s_.fixed_db_now >= *kv.second.expires_at) {
        ids.push_back(kv.first);
        if (ids.size() >= limit) break;
      }
    }
    return ids;
  }

  std::vector<uint64_t> findActiveBookingIdsForFlightUnlocked(uint64_t flight_id) override {
    std::vector<uint64_t> ids;
    for (const auto& seg : s_.segments) {
      if (seg.flight_id == flight_id) {
        const auto& b = s_.bookings.at(seg.booking_id);
        if (b.state == domain::BookingState::HELD || b.state == domain::BookingState::CONFIRMED) {
          ids.push_back(b.id);
        }
      }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
  }

  std::optional<domain::Booking> lockBookingById(uint64_t booking_id) override {
    auto it = s_.bookings.find(booking_id);
    return it == s_.bookings.end() ? std::nullopt : std::optional<domain::Booking>(it->second);
  }
  std::vector<domain::Booking> lockBookingsByIds(const std::vector<uint64_t>& ids) override {
    std::vector<domain::Booking> out;
    for (uint64_t id : ids) {
      if (s_.bookings.count(id)) out.push_back(s_.bookings.at(id));
    }
    return out;
  }

  std::optional<services::BookingDetails> getBookingDetails(uint64_t booking_id) override {
    auto it = s_.bookings.find(booking_id);
    if (it == s_.bookings.end()) return std::nullopt;
    services::BookingDetails d;
    d.booking = it->second;
    for (auto seg : s_.segments) {
      if (seg.booking_id == booking_id) {
        const auto& fl = s_.flights.at(seg.flight_id);
        seg.flight_number = fl.flight_number;
        seg.origin = fl.origin;
        seg.destination = fl.destination;
        seg.departure_utc = fl.departure_utc;
        seg.arrival_utc = fl.arrival_utc;
        d.segments.push_back(seg);
      }
    }
    for (const auto& p : s_.passengers) if (p.booking_id == booking_id) d.passengers.push_back(p);
    for (const auto& a : s_.allocations) if (a.booking_id == booking_id) d.allocations.push_back(a);
    for (const auto& py : s_.payments) if (py.booking_id == booking_id) d.payments.push_back(py);
    return d;
  }

  std::optional<uint64_t> findBookingIdByPnr(const std::string& pnr) override {
    for (const auto& kv : s_.bookings) {
      if (kv.second.pnr.has_value() && *kv.second.pnr == pnr) return kv.first;
    }
    return std::nullopt;
  }

  std::vector<services::BookingDetails> listBookingsForUser(uint64_t user_id) override {
    std::vector<services::BookingDetails> res;
    for (const auto& kv : s_.bookings) {
      if (kv.second.user_id == user_id) res.push_back(*getBookingDetails(kv.first));
    }
    return res;
  }

  uint64_t insertHeldBooking(uint64_t user_id, uint32_t party_size,
                             domain::Money locked_total, domain::Timestamp expires_at) override {
    uint64_t id = s_.next_id++;
    s_.bookings[id] = domain::Booking{id, user_id, std::nullopt, domain::BookingState::HELD,
                                      party_size, locked_total, "INR", expires_at,
                                      std::nullopt, std::nullopt, s_.fixed_db_now, s_.fixed_db_now};
    return id;
  }
  uint64_t insertSegment(uint64_t booking_id, uint32_t segment_seq,
                         uint64_t flight_id, domain::Money unit_fare) override {
    uint64_t id = s_.next_id++;
    s_.segments.push_back(domain::BookingSegment{id, booking_id, segment_seq, flight_id, unit_fare,
                                                 "", "", "", {}, {}});
    return id;
  }
  uint64_t insertPassenger(uint64_t booking_id, uint32_t passenger_seq,
                           const std::string& full_name) override {
    uint64_t id = s_.next_id++;
    s_.passengers.push_back(domain::Passenger{id, booking_id, passenger_seq, full_name});
    return id;
  }
  void markBookingConfirmed(uint64_t booking_id, const std::string& pnr) override {
    auto& b = s_.bookings.at(booking_id);
    b.state = domain::BookingState::CONFIRMED;
    b.pnr = pnr;
    b.expires_at.reset();
    b.confirmed_at = s_.fixed_db_now;
  }
  bool tryMarkBookingConfirmedWithPnr(uint64_t booking_id, const std::string& pnr) override {
    if (findBookingIdByPnr(pnr).has_value()) return false;
    markBookingConfirmed(booking_id, pnr);
    return true;
  }
  void markBookingState(uint64_t booking_id, domain::BookingState new_state) override {
    auto& b = s_.bookings.at(booking_id);
    b.state = new_state;
    b.expires_at.reset();
    if (new_state == domain::BookingState::CANCELLED) b.cancelled_at = s_.fixed_db_now;
  }

  std::vector<domain::Seat> listSeatsForFlight(uint64_t flight_id) override {
    std::vector<domain::Seat> out;
    for (const auto& kv : s_.seats) {
      if (kv.first.first == flight_id) out.push_back(kv.second);
    }
    return out;
  }
  std::vector<domain::Seat> lockSpecificSeats(
      const std::vector<std::pair<uint64_t, std::string>>& keys) override {
    std::vector<domain::Seat> out;
    for (const auto& k : keys) {
      if (s_.seats.count(k)) out.push_back(s_.seats.at(k));
    }
    return out;
  }
  std::vector<domain::Seat> lockSeatsForFlight(uint64_t flight_id) override {
    return listSeatsForFlight(flight_id);
  }
  std::vector<domain::Seat> lockSeatsForBooking(uint64_t booking_id) override {
    std::vector<domain::Seat> out;
    for (const auto& kv : s_.seats) {
      if (kv.second.booking_id.has_value() && *kv.second.booking_id == booking_id) {
        out.push_back(kv.second);
      }
    }
    return out;
  }

  void setSeatHeld(uint64_t flight_id, const std::string& seat_no,
                   uint64_t booking_id, domain::Timestamp expires_at) override {
    auto& seat = s_.seats.at({flight_id, seat_no});
    seat.state = domain::SeatState::HELD;
    seat.booking_id = booking_id;
    seat.expires_at = expires_at;
  }
  void setSeatBooked(uint64_t flight_id, const std::string& seat_no, uint64_t booking_id) override {
    auto& seat = s_.seats.at({flight_id, seat_no});
    seat.state = domain::SeatState::BOOKED;
    seat.booking_id = booking_id;
    seat.expires_at.reset();
  }
  void setSeatFree(uint64_t flight_id, const std::string& seat_no) override {
    auto& seat = s_.seats.at({flight_id, seat_no});
    seat.state = domain::SeatState::FREE;
    seat.booking_id.reset();
    seat.expires_at.reset();
  }

  void insertSeatAllocation(uint64_t booking_id, uint64_t segment_id, uint64_t passenger_id,
                            uint64_t flight_id, const std::string& seat_no) override {
    s_.allocations.push_back(domain::SeatAllocation{
        s_.next_id++, booking_id, segment_id, passenger_id, flight_id, seat_no,
        domain::AllocationStatus::ACTIVE, s_.fixed_db_now, std::nullopt});
  }
  void releaseAllocationsForBooking(uint64_t booking_id) override {
    for (auto& a : s_.allocations) {
      if (a.booking_id == booking_id && a.status == domain::AllocationStatus::ACTIVE) {
        a.status = domain::AllocationStatus::RELEASED;
        a.released_at = s_.fixed_db_now;
      }
    }
  }

  void insertPayment(uint64_t booking_id, domain::PaymentType tx_type, domain::Money amount,
                     domain::PaymentOutcome outcome, const std::string& reason) override {
    s_.payments.push_back(domain::PaymentRecord{
        s_.next_id++, booking_id, tx_type, amount, outcome, reason, s_.fixed_db_now});
  }
  std::optional<domain::PaymentRecord> findSuccessfulCharge(uint64_t booking_id) override {
    for (const auto& p : s_.payments) {
      if (p.booking_id == booking_id && p.tx_type == domain::PaymentType::CHARGE &&
          p.outcome == domain::PaymentOutcome::SUCCESS) {
        return p;
      }
    }
    return std::nullopt;
  }

  std::vector<domain::WaitlistEntry> lockWaitlistForFlight(uint64_t flight_id) override {
    std::vector<domain::WaitlistEntry> out;
    for (const auto& w : s_.waitlist) if (w.flight_id == flight_id) out.push_back(w);
    return out;
  }
  std::vector<domain::WaitlistEntry> listWaitlistForUser(uint64_t user_id) override {
    std::vector<domain::WaitlistEntry> out;
    for (const auto& w : s_.waitlist) if (w.user_id == user_id) out.push_back(w);
    return out;
  }
  uint64_t insertWaitlistEntry(uint64_t flight_id, uint64_t user_id) override {
    uint64_t id = s_.next_id++;
    s_.waitlist.push_back(domain::WaitlistEntry{
        id, flight_id, user_id, domain::WaitlistState::WAITING, s_.fixed_db_now,
        std::nullopt, std::nullopt, std::nullopt, "", "", ""});
    return id;
  }
  void markWaitlistOffered(uint64_t waitlist_id, uint64_t offer_booking_id,
                           const std::string& seat_no, domain::Timestamp offer_expires_at) override {
    for (auto& w : s_.waitlist) {
      if (w.id == waitlist_id) {
        w.state = domain::WaitlistState::OFFERED;
        w.offer_booking_id = offer_booking_id;
        w.offer_seat_no = seat_no;
        w.offer_expires_at = offer_expires_at;
      }
    }
  }
  void markWaitlistState(uint64_t waitlist_id, domain::WaitlistState new_state) override {
    for (auto& w : s_.waitlist) if (w.id == waitlist_id) w.state = new_state;
  }
  std::optional<domain::WaitlistEntry> lockWaitlistByOfferBookingId(uint64_t booking_id) override {
    for (const auto& w : s_.waitlist) {
      if (w.offer_booking_id.has_value() && *w.offer_booking_id == booking_id) return w;
    }
    return std::nullopt;
  }

  void insertAuditLog(std::optional<uint64_t> actor_user_id, const std::string& action,
                      const std::string& object_type, const std::string& object_id,
                      const std::string& details) override {
    s_.audit_logs.push_back(domain::AuditLogEntry{
        s_.next_id++, actor_user_id, action, object_type, object_id, details, s_.fixed_db_now});
  }
  std::vector<domain::AuditLogEntry> listAuditLogsForObject(const std::string& obj_type,
                                                            const std::string& obj_id) override {
    std::vector<domain::AuditLogEntry> out;
    for (const auto& a : s_.audit_logs) {
      if (a.object_type == obj_type && a.object_id == obj_id) out.push_back(a);
    }
    return out;
  }
  services::OperationalReport buildOperationalReport(
      const std::optional<domain::CivilDate>&) override {
    return {};
  }
  std::vector<services::ManifestEntry> getFlightManifest(uint64_t) override { return {}; }

 private:
  domain::Flight withCounts(domain::Flight fl) const {
    fl.free_seats = 0;
    fl.held_seats = 0;
    fl.booked_seats = 0;
    for (const auto& kv : s_.seats) {
      if (kv.first.first == fl.id) {
        if (kv.second.state == domain::SeatState::FREE) ++fl.free_seats;
        else if (kv.second.state == domain::SeatState::HELD) ++fl.held_seats;
        else if (kv.second.state == domain::SeatState::BOOKED) ++fl.booked_seats;
      }
    }
    return fl;
  }

  InMemoryStore& s_;
};

inline domain::VoidResult InMemoryTransactionRunner::runInTransaction(
    const std::function<domain::VoidResult(services::ITransactionContext&)>& fn,
    bool /*read_only*/) {
  InMemoryStore backup = store_;
  InMemoryTransactionContext ctx(store_);
  auto res = fn(ctx);
  if (!res.ok()) {
    store_ = std::move(backup);
  }
  return res;
}

}  // namespace aerobook::test
