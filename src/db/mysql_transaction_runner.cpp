#include "db/mysql_transaction_runner.hpp"

#include <chrono>
#include <sstream>
#include <thread>

#include "db/mysql_client.hpp"
#include "domain/policies.hpp"

namespace aerobook::db {

namespace {

domain::UserRole parseRole(const std::string& s) {
  return s == "ADMIN" ? domain::UserRole::ADMIN : domain::UserRole::PASSENGER;
}

domain::FlightStatus parseFlightStatus(const std::string& s) {
  return s == "CANCELLED" ? domain::FlightStatus::CANCELLED : domain::FlightStatus::SCHEDULED;
}

domain::SeatState parseSeatState(const std::string& s) {
  if (s == "HELD") return domain::SeatState::HELD;
  if (s == "BOOKED") return domain::SeatState::BOOKED;
  return domain::SeatState::FREE;
}

domain::BookingState parseBookingState(const std::string& s) {
  if (s == "CONFIRMED") return domain::BookingState::CONFIRMED;
  if (s == "CANCELLED") return domain::BookingState::CANCELLED;
  if (s == "EXPIRED") return domain::BookingState::EXPIRED;
  if (s == "FAILED") return domain::BookingState::FAILED;
  return domain::BookingState::HELD;
}

domain::AllocationStatus parseAllocStatus(const std::string& s) {
  return s == "RELEASED" ? domain::AllocationStatus::RELEASED : domain::AllocationStatus::ACTIVE;
}

domain::PaymentType parsePaymentType(const std::string& s) {
  return s == "REFUND" ? domain::PaymentType::REFUND : domain::PaymentType::CHARGE;
}

domain::PaymentOutcome parsePaymentOutcome(const std::string& s) {
  if (s == "DECLINED") return domain::PaymentOutcome::DECLINED;
  if (s == "FAILED") return domain::PaymentOutcome::FAILED;
  return domain::PaymentOutcome::SUCCESS;
}

domain::WaitlistState parseWaitlistState(const std::string& s) {
  if (s == "OFFERED") return domain::WaitlistState::OFFERED;
  if (s == "ACCEPTED") return domain::WaitlistState::ACCEPTED;
  if (s == "EXPIRED") return domain::WaitlistState::EXPIRED;
  if (s == "CANCELLED") return domain::WaitlistState::CANCELLED;
  return domain::WaitlistState::WAITING;
}

std::string buildPlaceholders(size_t count) {
  std::string out;
  out.reserve(count * 2);
  for (size_t i = 0; i < count; ++i) {
    if (i > 0) out += ",";
    out += "?";
  }
  return out;
}

class MySqlTransactionContext final : public services::ITransactionContext {
 public:
  explicit MySqlTransactionContext(DbConnection& conn) : conn_(conn) {}

  domain::Timestamp dbUtcNow() override {
    return conn_.queryUtcNow();
  }

  bool isDemoClockAllowed() override {
    auto st = conn_.prepare(
        "SELECT setting_value FROM system_settings WHERE setting_key = 'demo_clock_allowed'");
    st.executeQuery();
    if (st.nextRow()) {
      return st.getString(0) == "true";
    }
    return false;
  }

  std::optional<domain::User> findUserByEmail(const std::string& normalized_email) override {
    auto st = conn_.prepare(
        "SELECT id, email, full_name, password_hash, role, DATE_FORMAT(created_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM users WHERE email = ?");
    st.bindString(0, normalized_email);
    st.executeQuery();
    if (!st.nextRow()) return std::nullopt;
    return domain::User{st.getUInt64(0), st.getString(1), st.getString(2),
                        st.getString(3), parseRole(st.getString(4)), st.getTimestamp(5)};
  }

  std::optional<domain::User> findUserById(uint64_t user_id) override {
    auto st = conn_.prepare(
        "SELECT id, email, full_name, password_hash, role, DATE_FORMAT(created_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM users WHERE id = ?");
    st.bindUInt64(0, user_id);
    st.executeQuery();
    if (!st.nextRow()) return std::nullopt;
    return domain::User{st.getUInt64(0), st.getString(1), st.getString(2),
                        st.getString(3), parseRole(st.getString(4)), st.getTimestamp(5)};
  }

  uint64_t insertUser(const std::string& normalized_email,
                      const std::string& full_name,
                      const std::string& password_hash,
                      domain::UserRole role) override {
    auto st = conn_.prepare(
        "INSERT INTO users (email, full_name, password_hash, role, created_at) "
        "VALUES (?, ?, ?, ?, UTC_TIMESTAMP(6))");
    st.bindString(0, normalized_email);
    st.bindString(1, full_name);
    st.bindString(2, password_hash);
    st.bindString(3, domain::toString(role));
    st.execute();
    return st.lastInsertId();
  }

  std::unordered_map<std::string, domain::Airport> listAirports() override {
    std::unordered_map<std::string, domain::Airport> map;
    auto st = conn_.prepare("SELECT code, name, city, timezone, utc_offset_minutes FROM airports");
    st.executeQuery();
    while (st.nextRow()) {
      domain::Airport ap{st.getString(0), st.getString(1), st.getString(2),
                         st.getString(3), st.getInt32(4)};
      map[ap.code] = ap;
    }
    return map;
  }

  std::optional<domain::Airport> findAirport(const std::string& code) override {
    auto st = conn_.prepare(
        "SELECT code, name, city, timezone, utc_offset_minutes FROM airports WHERE code = ?");
    st.bindString(0, code);
    st.executeQuery();
    if (!st.nextRow()) return std::nullopt;
    return domain::Airport{st.getString(0), st.getString(1), st.getString(2),
                           st.getString(3), st.getInt32(4)};
  }

  void upsertAirport(const domain::Airport& airport) override {
    auto st = conn_.prepare(
        "INSERT INTO airports (code, name, city, timezone, utc_offset_minutes) VALUES (?, ?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE name=VALUES(name), city=VALUES(city), "
        "timezone=VALUES(timezone), utc_offset_minutes=VALUES(utc_offset_minutes)");
    st.bindString(0, airport.code);
    st.bindString(1, airport.name);
    st.bindString(2, airport.city);
    st.bindString(3, airport.timezone);
    st.bindInt32(4, airport.utc_offset_minutes);
    st.execute();
  }

  std::optional<domain::Aircraft> findAircraftByModel(const std::string& model_code) override {
    auto st = conn_.prepare(
        "SELECT id, model_code, description, rows_count, seat_letters, total_capacity "
        "FROM aircraft WHERE model_code = ?");
    st.bindString(0, model_code);
    st.executeQuery();
    if (!st.nextRow()) return std::nullopt;
    return domain::Aircraft{st.getUInt64(0), st.getString(1), st.getString(2),
                            static_cast<uint16_t>(st.getUInt32(3)), st.getString(4), st.getUInt32(5)};
  }

  uint64_t insertAircraft(const domain::Aircraft& aircraft) override {
    auto st = conn_.prepare(
        "INSERT INTO aircraft (model_code, description, rows_count, seat_letters, total_capacity) "
        "VALUES (?, ?, ?, ?, ?)");
    st.bindString(0, aircraft.model_code);
    st.bindString(1, aircraft.description);
    st.bindUInt32(2, aircraft.rows_count);
    st.bindString(3, aircraft.seat_letters);
    st.bindUInt32(4, aircraft.total_capacity);
    st.execute();
    return st.lastInsertId();
  }

  std::vector<domain::Flight> listFlightsWithCounts() override {
    std::vector<domain::Flight> out;
    auto st = conn_.prepare(
        "SELECT f.id, f.flight_number, f.aircraft_id, f.origin, f.destination, "
        "DATE_FORMAT(f.departure_utc, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(f.arrival_utc, '%Y-%m-%d %H:%i:%s.%f'), "
        "f.base_fare_paise, f.status, a.total_capacity, "
        "COALESCE(SUM(CASE WHEN s.state = 'FREE' THEN 1 ELSE 0 END), 0), "
        "COALESCE(SUM(CASE WHEN s.state = 'HELD' THEN 1 ELSE 0 END), 0), "
        "COALESCE(SUM(CASE WHEN s.state = 'BOOKED' THEN 1 ELSE 0 END), 0) "
        "FROM flights f "
        "JOIN aircraft a ON f.aircraft_id = a.id "
        "LEFT JOIN seats s ON s.flight_id = f.id "
        "GROUP BY f.id, f.flight_number, f.aircraft_id, f.origin, f.destination, "
        "f.departure_utc, f.arrival_utc, f.base_fare_paise, f.status, a.total_capacity "
        "ORDER BY f.departure_utc ASC, f.id ASC");
    st.executeQuery();
    while (st.nextRow()) {
      domain::Flight fl;
      fl.id = st.getUInt64(0);
      fl.flight_number = st.getString(1);
      fl.aircraft_id = st.getUInt64(2);
      fl.origin = st.getString(3);
      fl.destination = st.getString(4);
      fl.departure_utc = st.getTimestamp(5);
      fl.arrival_utc = st.getTimestamp(6);
      fl.base_fare = domain::Money::fromPaise(st.getInt64(7));
      fl.status = parseFlightStatus(st.getString(8));
      fl.total_capacity = st.getUInt32(9);
      fl.free_seats = st.getUInt32(10);
      fl.held_seats = st.getUInt32(11);
      fl.booked_seats = st.getUInt32(12);
      out.push_back(std::move(fl));
    }
    return out;
  }

  std::optional<domain::Flight> findFlightById(uint64_t flight_id) override {
    auto st = conn_.prepare(
        "SELECT f.id, f.flight_number, f.aircraft_id, f.origin, f.destination, "
        "DATE_FORMAT(f.departure_utc, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(f.arrival_utc, '%Y-%m-%d %H:%i:%s.%f'), "
        "f.base_fare_paise, f.status, a.total_capacity, "
        "COALESCE(SUM(CASE WHEN s.state = 'FREE' THEN 1 ELSE 0 END), 0), "
        "COALESCE(SUM(CASE WHEN s.state = 'HELD' THEN 1 ELSE 0 END), 0), "
        "COALESCE(SUM(CASE WHEN s.state = 'BOOKED' THEN 1 ELSE 0 END), 0) "
        "FROM flights f "
        "JOIN aircraft a ON f.aircraft_id = a.id "
        "LEFT JOIN seats s ON s.flight_id = f.id "
        "WHERE f.id = ? "
        "GROUP BY f.id, f.flight_number, f.aircraft_id, f.origin, f.destination, "
        "f.departure_utc, f.arrival_utc, f.base_fare_paise, f.status, a.total_capacity");
    st.bindUInt64(0, flight_id);
    st.executeQuery();
    if (!st.nextRow()) return std::nullopt;
    domain::Flight fl;
    fl.id = st.getUInt64(0);
    fl.flight_number = st.getString(1);
    fl.aircraft_id = st.getUInt64(2);
    fl.origin = st.getString(3);
    fl.destination = st.getString(4);
    fl.departure_utc = st.getTimestamp(5);
    fl.arrival_utc = st.getTimestamp(6);
    fl.base_fare = domain::Money::fromPaise(st.getInt64(7));
    fl.status = parseFlightStatus(st.getString(8));
    fl.total_capacity = st.getUInt32(9);
    fl.free_seats = st.getUInt32(10);
    fl.held_seats = st.getUInt32(11);
    fl.booked_seats = st.getUInt32(12);
    return fl;
  }

  uint64_t insertFlightWithSeats(const domain::Flight& flight,
                                 const std::vector<std::string>& seat_numbers) override {
    auto ins = conn_.prepare(
        "INSERT INTO flights "
        "(flight_number, aircraft_id, origin, destination, departure_utc, arrival_utc, base_fare_paise, status, created_at, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, UTC_TIMESTAMP(6), UTC_TIMESTAMP(6))");
    ins.bindString(0, flight.flight_number);
    ins.bindUInt64(1, flight.aircraft_id);
    ins.bindString(2, flight.origin);
    ins.bindString(3, flight.destination);
    ins.bindTimestamp(4, flight.departure_utc);
    ins.bindTimestamp(5, flight.arrival_utc);
    ins.bindInt64(6, flight.base_fare.paise);
    ins.bindString(7, domain::toString(flight.status));
    ins.execute();
    uint64_t fid = ins.lastInsertId();

    constexpr size_t kBatchSize = 60;
    for (size_t offset = 0; offset < seat_numbers.size(); offset += kBatchSize) {
      size_t count = std::min(kBatchSize, seat_numbers.size() - offset);
      std::string sql = "INSERT INTO seats (flight_id, seat_no, state, booking_id, expires_at) VALUES ";
      for (size_t i = 0; i < count; ++i) {
        if (i > 0) sql += ",";
        sql += "(?, ?, 'FREE', NULL, NULL)";
      }
      auto seat_ins = conn_.prepare(sql);
      size_t p = 0;
      for (size_t i = 0; i < count; ++i) {
        seat_ins.bindUInt64(p++, fid);
        seat_ins.bindString(p++, seat_numbers[offset + i]);
      }
      seat_ins.execute();
    }
    return fid;
  }

  void updateFlightBaseFare(uint64_t flight_id, domain::Money new_base_fare) override {
    auto st = conn_.prepare(
        "UPDATE flights SET base_fare_paise = ?, updated_at = UTC_TIMESTAMP(6) WHERE id = ?");
    st.bindInt64(0, new_base_fare.paise);
    st.bindUInt64(1, flight_id);
    st.execute();
  }

  void updateFlightStatus(uint64_t flight_id, domain::FlightStatus status) override {
    auto st = conn_.prepare(
        "UPDATE flights SET status = ?, updated_at = UTC_TIMESTAMP(6) WHERE id = ?");
    st.bindString(0, domain::toString(status));
    st.bindUInt64(1, flight_id);
    st.execute();
  }

  std::optional<services::IdempotencyRecord> lockOrInsertRequest(
      uint64_t actor_user_id,
      const std::string& operation,
      const std::string& request_key,
      const std::string& payload_hash) override {
    auto selectExisting = [&]() -> std::optional<services::IdempotencyRecord> {
      auto st = conn_.prepare(
          "SELECT id, actor_user_id, operation, request_key, payload_hash, status, booking_id, COALESCE(result_json, '') "
          "FROM requests WHERE actor_user_id = ? AND operation = ? AND request_key = ? FOR UPDATE");
      st.bindUInt64(0, actor_user_id);
      st.bindString(1, operation);
      st.bindString(2, request_key);
      st.executeQuery();
      if (!st.nextRow()) return std::nullopt;
      return services::IdempotencyRecord{
          st.getUInt64(0), st.getUInt64(1), st.getString(2), st.getString(3),
          st.getString(4), st.getString(5), st.getOptionalUInt64(6), st.getString(7)};
    };

    // Insert first to avoid InnoDB REPEATABLE READ gap-lock + insert-intention deadlocks
    // when many concurrent sessions insert distinct request keys simultaneously.
    try {
      auto ins = conn_.prepare(
          "INSERT INTO requests "
          "(actor_user_id, operation, request_key, payload_hash, status, created_at, updated_at) "
          "VALUES (?, ?, ?, ?, 'IN_PROGRESS', UTC_TIMESTAMP(6), UTC_TIMESTAMP(6))");
      ins.bindUInt64(0, actor_user_id);
      ins.bindString(1, operation);
      ins.bindString(2, request_key);
      ins.bindString(3, payload_hash);
      ins.execute();
      return services::IdempotencyRecord{
          ins.lastInsertId(), actor_user_id, operation, request_key, payload_hash, "IN_PROGRESS", std::nullopt, ""};
    } catch (const DbException& ex) {
      if (ex.isDuplicateKey()) {
        return selectExisting();
      }
      throw;
    }
  }

  void updateRequestOutcome(uint64_t request_id,
                            const std::string& status,
                            std::optional<uint64_t> booking_id,
                            const std::string& result_json) override {
    auto st = conn_.prepare(
        "UPDATE requests SET status = ?, booking_id = ?, result_json = ?, updated_at = UTC_TIMESTAMP(6) "
        "WHERE id = ?");
    st.bindString(0, status);
    st.bindOptionalUInt64(1, booking_id);
    st.bindString(2, result_json);
    st.bindUInt64(3, request_id);
    st.execute();
  }

  std::vector<domain::Flight> lockFlightsByIds(const std::vector<uint64_t>& sorted_flight_ids) override {
    std::vector<domain::Flight> out;
    if (sorted_flight_ids.empty()) return out;

    std::string ph = buildPlaceholders(sorted_flight_ids.size());
    std::string sql =
        "SELECT f.id, f.flight_number, f.aircraft_id, f.origin, f.destination, "
        "DATE_FORMAT(f.departure_utc, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(f.arrival_utc, '%Y-%m-%d %H:%i:%s.%f'), "
        "f.base_fare_paise, f.status, a.total_capacity "
        "FROM flights f JOIN aircraft a ON f.aircraft_id = a.id "
        "WHERE f.id IN (" + ph + ") ORDER BY f.id ASC FOR UPDATE OF f";
    auto st = conn_.prepare(sql);
    for (size_t i = 0; i < sorted_flight_ids.size(); ++i) {
      st.bindUInt64(i, sorted_flight_ids[i]);
    }
    st.executeQuery();
    while (st.nextRow()) {
      domain::Flight fl;
      fl.id = st.getUInt64(0);
      fl.flight_number = st.getString(1);
      fl.aircraft_id = st.getUInt64(2);
      fl.origin = st.getString(3);
      fl.destination = st.getString(4);
      fl.departure_utc = st.getTimestamp(5);
      fl.arrival_utc = st.getTimestamp(6);
      fl.base_fare = domain::Money::fromPaise(st.getInt64(7));
      fl.status = parseFlightStatus(st.getString(8));
      fl.total_capacity = st.getUInt32(9);
      out.push_back(std::move(fl));
    }

    // Read seat counts under the acquired flight locks
    std::string cnt_sql =
        "SELECT flight_id, "
        "COALESCE(SUM(CASE WHEN state='FREE' THEN 1 ELSE 0 END), 0), "
        "COALESCE(SUM(CASE WHEN state='HELD' THEN 1 ELSE 0 END), 0), "
        "COALESCE(SUM(CASE WHEN state='BOOKED' THEN 1 ELSE 0 END), 0) "
        "FROM seats WHERE flight_id IN (" + ph + ") GROUP BY flight_id";
    auto cst = conn_.prepare(cnt_sql);
    for (size_t i = 0; i < sorted_flight_ids.size(); ++i) {
      cst.bindUInt64(i, sorted_flight_ids[i]);
    }
    cst.executeQuery();
    std::unordered_map<uint64_t, std::tuple<uint32_t, uint32_t, uint32_t>> counts;
    while (cst.nextRow()) {
      counts[cst.getUInt64(0)] = {cst.getUInt32(1), cst.getUInt32(2), cst.getUInt32(3)};
    }
    for (auto& fl : out) {
      auto it = counts.find(fl.id);
      if (it != counts.end()) {
        fl.free_seats = std::get<0>(it->second);
        fl.held_seats = std::get<1>(it->second);
        fl.booked_seats = std::get<2>(it->second);
      }
    }
    return out;
  }

  std::vector<uint64_t> findFlightIdsForBookingUnlocked(uint64_t booking_id) override {
    std::vector<uint64_t> ids;
    auto st = conn_.prepare(
        "SELECT DISTINCT flight_id FROM booking_segments WHERE booking_id = ? ORDER BY flight_id ASC");
    st.bindUInt64(0, booking_id);
    st.executeQuery();
    while (st.nextRow()) ids.push_back(st.getUInt64(0));
    return ids;
  }

  std::vector<uint64_t> findExpiredHeldBookingIdsUnlocked(size_t limit) override {
    std::vector<uint64_t> ids;
    auto st = conn_.prepare(
        "SELECT id FROM bookings WHERE state = 'HELD' AND expires_at <= UTC_TIMESTAMP(6) "
        "ORDER BY id ASC LIMIT ?");
    st.bindUInt64(0, limit);
    st.executeQuery();
    while (st.nextRow()) ids.push_back(st.getUInt64(0));
    return ids;
  }

  std::vector<uint64_t> findActiveBookingIdsForFlightUnlocked(uint64_t flight_id) override {
    std::vector<uint64_t> ids;
    auto st = conn_.prepare(
        "SELECT DISTINCT b.id FROM bookings b "
        "JOIN booking_segments bs ON bs.booking_id = b.id "
        "WHERE bs.flight_id = ? AND b.state IN ('HELD', 'CONFIRMED') ORDER BY b.id ASC");
    st.bindUInt64(0, flight_id);
    st.executeQuery();
    while (st.nextRow()) ids.push_back(st.getUInt64(0));
    return ids;
  }

  std::optional<domain::Booking> lockBookingById(uint64_t booking_id) override {
    auto list = lockBookingsByIds({booking_id});
    if (list.empty()) return std::nullopt;
    return list.front();
  }

  std::vector<domain::Booking> lockBookingsByIds(const std::vector<uint64_t>& sorted_booking_ids) override {
    std::vector<domain::Booking> out;
    if (sorted_booking_ids.empty()) return out;
    std::string sql =
        "SELECT id, user_id, pnr, state, party_size, locked_total_paise, currency, "
        "DATE_FORMAT(expires_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(confirmed_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(cancelled_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(created_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(updated_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM bookings WHERE id IN (" + buildPlaceholders(sorted_booking_ids.size()) +
        ") ORDER BY id ASC FOR UPDATE";
    auto st = conn_.prepare(sql);
    for (size_t i = 0; i < sorted_booking_ids.size(); ++i) st.bindUInt64(i, sorted_booking_ids[i]);
    st.executeQuery();
    while (st.nextRow()) {
      domain::Booking b;
      b.id = st.getUInt64(0);
      b.user_id = st.getUInt64(1);
      b.pnr = st.getOptionalString(2);
      b.state = parseBookingState(st.getString(3));
      b.party_size = st.getUInt32(4);
      b.locked_total = domain::Money::fromPaise(st.getInt64(5));
      b.currency = st.getString(6);
      b.expires_at = st.getOptionalTimestamp(7);
      b.confirmed_at = st.getOptionalTimestamp(8);
      b.cancelled_at = st.getOptionalTimestamp(9);
      b.created_at = st.getTimestamp(10);
      b.updated_at = st.getTimestamp(11);
      out.push_back(std::move(b));
    }
    return out;
  }

  std::optional<services::BookingDetails> getBookingDetails(uint64_t booking_id) override {
    auto st = conn_.prepare(
        "SELECT id, user_id, pnr, state, party_size, locked_total_paise, currency, "
        "DATE_FORMAT(expires_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(confirmed_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(cancelled_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(created_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(updated_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM bookings WHERE id = ?");
    st.bindUInt64(0, booking_id);
    st.executeQuery();
    if (!st.nextRow()) return std::nullopt;

    services::BookingDetails d;
    d.booking.id = st.getUInt64(0);
    d.booking.user_id = st.getUInt64(1);
    d.booking.pnr = st.getOptionalString(2);
    d.booking.state = parseBookingState(st.getString(3));
    d.booking.party_size = st.getUInt32(4);
    d.booking.locked_total = domain::Money::fromPaise(st.getInt64(5));
    d.booking.currency = st.getString(6);
    d.booking.expires_at = st.getOptionalTimestamp(7);
    d.booking.confirmed_at = st.getOptionalTimestamp(8);
    d.booking.cancelled_at = st.getOptionalTimestamp(9);
    d.booking.created_at = st.getTimestamp(10);
    d.booking.updated_at = st.getTimestamp(11);

    auto seg_st = conn_.prepare(
        "SELECT bs.id, bs.booking_id, bs.segment_seq, bs.flight_id, bs.unit_fare_paise, "
        "f.flight_number, f.origin, f.destination, "
        "DATE_FORMAT(f.departure_utc, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(f.arrival_utc, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM booking_segments bs JOIN flights f ON bs.flight_id = f.id "
        "WHERE bs.booking_id = ? ORDER BY bs.segment_seq ASC");
    seg_st.bindUInt64(0, booking_id);
    seg_st.executeQuery();
    while (seg_st.nextRow()) {
      d.segments.push_back(domain::BookingSegment{
          seg_st.getUInt64(0), seg_st.getUInt64(1), seg_st.getUInt32(2), seg_st.getUInt64(3),
          domain::Money::fromPaise(seg_st.getInt64(4)), seg_st.getString(5),
          seg_st.getString(6), seg_st.getString(7), seg_st.getTimestamp(8), seg_st.getTimestamp(9)});
    }

    auto pax_st = conn_.prepare(
        "SELECT id, booking_id, passenger_seq, full_name FROM passengers "
        "WHERE booking_id = ? ORDER BY passenger_seq ASC");
    pax_st.bindUInt64(0, booking_id);
    pax_st.executeQuery();
    while (pax_st.nextRow()) {
      d.passengers.push_back(domain::Passenger{
          pax_st.getUInt64(0), pax_st.getUInt64(1), pax_st.getUInt32(2), pax_st.getString(3)});
    }

    auto alloc_st = conn_.prepare(
        "SELECT id, booking_id, segment_id, passenger_id, flight_id, seat_no, status, "
        "DATE_FORMAT(assigned_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "DATE_FORMAT(released_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM seat_allocations WHERE booking_id = ? ORDER BY id ASC");
    alloc_st.bindUInt64(0, booking_id);
    alloc_st.executeQuery();
    while (alloc_st.nextRow()) {
      d.allocations.push_back(domain::SeatAllocation{
          alloc_st.getUInt64(0), alloc_st.getUInt64(1), alloc_st.getUInt64(2),
          alloc_st.getUInt64(3), alloc_st.getUInt64(4), alloc_st.getString(5),
          parseAllocStatus(alloc_st.getString(6)), alloc_st.getTimestamp(7), alloc_st.getOptionalTimestamp(8)});
    }

    auto pay_st = conn_.prepare(
        "SELECT id, booking_id, tx_type, amount_paise, outcome, COALESCE(reason, ''), "
        "DATE_FORMAT(created_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM payments WHERE booking_id = ? ORDER BY id ASC");
    pay_st.bindUInt64(0, booking_id);
    pay_st.executeQuery();
    while (pay_st.nextRow()) {
      d.payments.push_back(domain::PaymentRecord{
          pay_st.getUInt64(0), pay_st.getUInt64(1), parsePaymentType(pay_st.getString(2)),
          domain::Money::fromPaise(pay_st.getInt64(3)), parsePaymentOutcome(pay_st.getString(4)),
          pay_st.getString(5), pay_st.getTimestamp(6)});
    }
    return d;
  }

  std::optional<uint64_t> findBookingIdByPnr(const std::string& pnr) override {
    auto st = conn_.prepare("SELECT id FROM bookings WHERE pnr = ?");
    st.bindString(0, pnr);
    st.executeQuery();
    if (!st.nextRow()) return std::nullopt;
    return st.getUInt64(0);
  }

  std::vector<services::BookingDetails> listBookingsForUser(uint64_t user_id) override {
    std::vector<uint64_t> ids;
    auto st = conn_.prepare(
        "SELECT id FROM bookings WHERE user_id = ? ORDER BY created_at DESC, id DESC");
    st.bindUInt64(0, user_id);
    st.executeQuery();
    while (st.nextRow()) ids.push_back(st.getUInt64(0));

    std::vector<services::BookingDetails> res;
    res.reserve(ids.size());
    for (uint64_t bid : ids) {
      if (auto d = getBookingDetails(bid)) res.push_back(std::move(*d));
    }
    return res;
  }

  uint64_t insertHeldBooking(uint64_t user_id,
                             uint32_t party_size,
                             domain::Money locked_total,
                             domain::Timestamp expires_at) override {
    auto st = conn_.prepare(
        "INSERT INTO bookings (user_id, pnr, state, party_size, locked_total_paise, currency, "
        "expires_at, confirmed_at, cancelled_at, created_at, updated_at) "
        "VALUES (?, NULL, 'HELD', ?, ?, 'INR', ?, NULL, NULL, UTC_TIMESTAMP(6), UTC_TIMESTAMP(6))");
    st.bindUInt64(0, user_id);
    st.bindUInt32(1, party_size);
    st.bindInt64(2, locked_total.paise);
    st.bindTimestamp(3, expires_at);
    st.execute();
    return st.lastInsertId();
  }

  uint64_t insertSegment(uint64_t booking_id,
                         uint32_t segment_seq,
                         uint64_t flight_id,
                         domain::Money unit_fare) override {
    auto st = conn_.prepare(
        "INSERT INTO booking_segments (booking_id, segment_seq, flight_id, unit_fare_paise) "
        "VALUES (?, ?, ?, ?)");
    st.bindUInt64(0, booking_id);
    st.bindUInt32(1, segment_seq);
    st.bindUInt64(2, flight_id);
    st.bindInt64(3, unit_fare.paise);
    st.execute();
    return st.lastInsertId();
  }

  uint64_t insertPassenger(uint64_t booking_id,
                           uint32_t passenger_seq,
                           const std::string& full_name) override {
    auto st = conn_.prepare(
        "INSERT INTO passengers (booking_id, passenger_seq, full_name) VALUES (?, ?, ?)");
    st.bindUInt64(0, booking_id);
    st.bindUInt32(1, passenger_seq);
    st.bindString(2, full_name);
    st.execute();
    return st.lastInsertId();
  }

  void markBookingConfirmed(uint64_t booking_id, const std::string& pnr) override {
    auto st = conn_.prepare(
        "UPDATE bookings SET state='CONFIRMED', pnr=?, expires_at=NULL, confirmed_at=UTC_TIMESTAMP(6), "
        "updated_at=UTC_TIMESTAMP(6) WHERE id=?");
    st.bindString(0, pnr);
    st.bindUInt64(1, booking_id);
    st.execute();
  }

  bool tryMarkBookingConfirmedWithPnr(uint64_t booking_id, const std::string& pnr) override {
    try {
      markBookingConfirmed(booking_id, pnr);
      return true;
    } catch (const DbException& ex) {
      if (ex.isDuplicateKey()) return false;
      throw;
    }
  }

  void markBookingState(uint64_t booking_id, domain::BookingState new_state) override {
    std::string sql =
        "UPDATE bookings SET state=?, expires_at=NULL, updated_at=UTC_TIMESTAMP(6)";
    if (new_state == domain::BookingState::CANCELLED) {
      sql += ", cancelled_at=UTC_TIMESTAMP(6)";
    }
    sql += " WHERE id=?";
    auto st = conn_.prepare(sql);
    st.bindString(0, domain::toString(new_state));
    st.bindUInt64(1, booking_id);
    st.execute();
  }

  std::vector<domain::Seat> listSeatsForFlight(uint64_t flight_id) override {
    std::vector<domain::Seat> out;
    auto st = conn_.prepare(
        "SELECT flight_id, seat_no, state, booking_id, "
        "DATE_FORMAT(expires_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM seats WHERE flight_id = ? "
        "ORDER BY CAST(REGEXP_SUBSTR(seat_no, '^[0-9]+') AS UNSIGNED), seat_no");
    st.bindUInt64(0, flight_id);
    st.executeQuery();
    while (st.nextRow()) {
      out.push_back(domain::Seat{
          st.getUInt64(0), st.getString(1), parseSeatState(st.getString(2)),
          st.getOptionalUInt64(3), st.getOptionalTimestamp(4)});
    }
    return out;
  }

  std::vector<domain::Seat> lockSpecificSeats(
      const std::vector<std::pair<uint64_t, std::string>>& sorted_flight_seats) override {
    std::vector<domain::Seat> out;
    if (sorted_flight_seats.empty()) return out;

    std::string tuple_ph;
    for (size_t i = 0; i < sorted_flight_seats.size(); ++i) {
      if (i > 0) tuple_ph += ",";
      tuple_ph += "(?,?)";
    }
    std::string sql =
        "SELECT flight_id, seat_no, state, booking_id, DATE_FORMAT(expires_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM seats WHERE (flight_id, seat_no) IN (" + tuple_ph + ") "
        "ORDER BY flight_id ASC, seat_no ASC FOR UPDATE";
    auto st = conn_.prepare(sql);
    size_t idx = 0;
    for (const auto& pair : sorted_flight_seats) {
      st.bindUInt64(idx++, pair.first);
      st.bindString(idx++, pair.second);
    }
    st.executeQuery();
    while (st.nextRow()) {
      out.push_back(domain::Seat{
          st.getUInt64(0), st.getString(1), parseSeatState(st.getString(2)),
          st.getOptionalUInt64(3), st.getOptionalTimestamp(4)});
    }
    return out;
  }

  std::vector<domain::Seat> lockSeatsForFlight(uint64_t flight_id) override {
    std::vector<domain::Seat> out;
    auto st = conn_.prepare(
        "SELECT flight_id, seat_no, state, booking_id, DATE_FORMAT(expires_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM seats WHERE flight_id = ? ORDER BY flight_id ASC, seat_no ASC FOR UPDATE");
    st.bindUInt64(0, flight_id);
    st.executeQuery();
    while (st.nextRow()) {
      out.push_back(domain::Seat{
          st.getUInt64(0), st.getString(1), parseSeatState(st.getString(2)),
          st.getOptionalUInt64(3), st.getOptionalTimestamp(4)});
    }
    return out;
  }

  std::vector<domain::Seat> lockSeatsForBooking(uint64_t booking_id) override {
    std::vector<domain::Seat> out;
    auto st = conn_.prepare(
        "SELECT flight_id, seat_no, state, booking_id, DATE_FORMAT(expires_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM seats WHERE booking_id = ? ORDER BY flight_id ASC, seat_no ASC FOR UPDATE");
    st.bindUInt64(0, booking_id);
    st.executeQuery();
    while (st.nextRow()) {
      out.push_back(domain::Seat{
          st.getUInt64(0), st.getString(1), parseSeatState(st.getString(2)),
          st.getOptionalUInt64(3), st.getOptionalTimestamp(4)});
    }
    return out;
  }

  void setSeatHeld(uint64_t flight_id, const std::string& seat_no,
                   uint64_t booking_id, domain::Timestamp expires_at) override {
    auto st = conn_.prepare(
        "UPDATE seats SET state='HELD', booking_id=?, expires_at=? WHERE flight_id=? AND seat_no=?");
    st.bindUInt64(0, booking_id);
    st.bindTimestamp(1, expires_at);
    st.bindUInt64(2, flight_id);
    st.bindString(3, seat_no);
    st.execute();
  }

  void setSeatBooked(uint64_t flight_id, const std::string& seat_no,
                     uint64_t booking_id) override {
    auto st = conn_.prepare(
        "UPDATE seats SET state='BOOKED', booking_id=?, expires_at=NULL WHERE flight_id=? AND seat_no=?");
    st.bindUInt64(0, booking_id);
    st.bindUInt64(1, flight_id);
    st.bindString(2, seat_no);
    st.execute();
  }

  void setSeatFree(uint64_t flight_id, const std::string& seat_no) override {
    auto st = conn_.prepare(
        "UPDATE seats SET state='FREE', booking_id=NULL, expires_at=NULL WHERE flight_id=? AND seat_no=?");
    st.bindUInt64(0, flight_id);
    st.bindString(1, seat_no);
    st.execute();
  }

  void insertSeatAllocation(uint64_t booking_id, uint64_t segment_id, uint64_t passenger_id,
                            uint64_t flight_id, const std::string& seat_no) override {
    auto st = conn_.prepare(
        "INSERT INTO seat_allocations "
        "(booking_id, segment_id, passenger_id, flight_id, seat_no, status, assigned_at, released_at) "
        "VALUES (?, ?, ?, ?, ?, 'ACTIVE', UTC_TIMESTAMP(6), NULL)");
    st.bindUInt64(0, booking_id);
    st.bindUInt64(1, segment_id);
    st.bindUInt64(2, passenger_id);
    st.bindUInt64(3, flight_id);
    st.bindString(4, seat_no);
    st.execute();
  }

  void releaseAllocationsForBooking(uint64_t booking_id) override {
    auto st = conn_.prepare(
        "UPDATE seat_allocations SET status='RELEASED', released_at=UTC_TIMESTAMP(6) "
        "WHERE booking_id=? AND status='ACTIVE'");
    st.bindUInt64(0, booking_id);
    st.execute();
  }

  void insertPayment(uint64_t booking_id, domain::PaymentType tx_type, domain::Money amount,
                     domain::PaymentOutcome outcome, const std::string& reason) override {
    auto st = conn_.prepare(
        "INSERT INTO payments (booking_id, tx_type, amount_paise, outcome, reason, created_at) "
        "VALUES (?, ?, ?, ?, ?, UTC_TIMESTAMP(6))");
    st.bindUInt64(0, booking_id);
    st.bindString(1, domain::toString(tx_type));
    st.bindInt64(2, amount.paise);
    st.bindString(3, domain::toString(outcome));
    st.bindString(4, reason);
    st.execute();
  }

  std::optional<domain::PaymentRecord> findSuccessfulCharge(uint64_t booking_id) override {
    auto st = conn_.prepare(
        "SELECT id, booking_id, tx_type, amount_paise, outcome, COALESCE(reason, ''), "
        "DATE_FORMAT(created_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM payments WHERE booking_id = ? AND tx_type = 'CHARGE' AND outcome = 'SUCCESS'");
    st.bindUInt64(0, booking_id);
    st.executeQuery();
    if (!st.nextRow()) return std::nullopt;
    return domain::PaymentRecord{
        st.getUInt64(0), st.getUInt64(1), parsePaymentType(st.getString(2)),
        domain::Money::fromPaise(st.getInt64(3)), parsePaymentOutcome(st.getString(4)),
        st.getString(5), st.getTimestamp(6)};
  }

  std::vector<domain::WaitlistEntry> lockWaitlistForFlight(uint64_t flight_id) override {
    std::vector<domain::WaitlistEntry> out;
    auto st = conn_.prepare(
        "SELECT w.id, w.flight_id, w.user_id, w.state, "
        "DATE_FORMAT(w.joined_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "w.offer_booking_id, w.offer_seat_no, "
        "DATE_FORMAT(w.offer_expires_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "f.flight_number, f.origin, f.destination "
        "FROM waitlist w JOIN flights f ON w.flight_id = f.id "
        "WHERE w.flight_id = ? "
        "ORDER BY w.joined_at ASC, w.id ASC FOR UPDATE OF w");
    st.bindUInt64(0, flight_id);
    st.executeQuery();
    while (st.nextRow()) {
      out.push_back(domain::WaitlistEntry{
          st.getUInt64(0), st.getUInt64(1), st.getUInt64(2),
          parseWaitlistState(st.getString(3)), st.getTimestamp(4),
          st.getOptionalUInt64(5), st.getOptionalString(6), st.getOptionalTimestamp(7),
          st.getString(8), st.getString(9), st.getString(10)});
    }
    return out;
  }

  std::vector<domain::WaitlistEntry> listWaitlistForUser(uint64_t user_id) override {
    std::vector<domain::WaitlistEntry> out;
    auto st = conn_.prepare(
        "SELECT w.id, w.flight_id, w.user_id, w.state, "
        "DATE_FORMAT(w.joined_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "w.offer_booking_id, w.offer_seat_no, "
        "DATE_FORMAT(w.offer_expires_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "f.flight_number, f.origin, f.destination "
        "FROM waitlist w JOIN flights f ON w.flight_id = f.id "
        "WHERE w.user_id = ? ORDER BY w.joined_at DESC, w.id DESC");
    st.bindUInt64(0, user_id);
    st.executeQuery();
    while (st.nextRow()) {
      out.push_back(domain::WaitlistEntry{
          st.getUInt64(0), st.getUInt64(1), st.getUInt64(2),
          parseWaitlistState(st.getString(3)), st.getTimestamp(4),
          st.getOptionalUInt64(5), st.getOptionalString(6), st.getOptionalTimestamp(7),
          st.getString(8), st.getString(9), st.getString(10)});
    }
    return out;
  }

  uint64_t insertWaitlistEntry(uint64_t flight_id, uint64_t user_id) override {
    auto st = conn_.prepare(
        "INSERT INTO waitlist (flight_id, user_id, state, joined_at, offer_booking_id, offer_seat_no, "
        "offer_expires_at, created_at, updated_at) "
        "VALUES (?, ?, 'WAITING', UTC_TIMESTAMP(6), NULL, NULL, NULL, UTC_TIMESTAMP(6), UTC_TIMESTAMP(6))");
    st.bindUInt64(0, flight_id);
    st.bindUInt64(1, user_id);
    st.execute();
    return st.lastInsertId();
  }

  void markWaitlistOffered(uint64_t waitlist_id, uint64_t offer_booking_id,
                           const std::string& seat_no, domain::Timestamp offer_expires_at) override {
    auto st = conn_.prepare(
        "UPDATE waitlist SET state='OFFERED', offer_booking_id=?, offer_seat_no=?, offer_expires_at=?, "
        "updated_at=UTC_TIMESTAMP(6) WHERE id=?");
    st.bindUInt64(0, offer_booking_id);
    st.bindString(1, seat_no);
    st.bindTimestamp(2, offer_expires_at);
    st.bindUInt64(3, waitlist_id);
    st.execute();
  }

  void markWaitlistState(uint64_t waitlist_id, domain::WaitlistState new_state) override {
    auto st = conn_.prepare(
        "UPDATE waitlist SET state=?, updated_at=UTC_TIMESTAMP(6) WHERE id=?");
    st.bindString(0, domain::toString(new_state));
    st.bindUInt64(1, waitlist_id);
    st.execute();
  }

  std::optional<domain::WaitlistEntry> lockWaitlistByOfferBookingId(uint64_t booking_id) override {
    auto st = conn_.prepare(
        "SELECT w.id, w.flight_id, w.user_id, w.state, "
        "DATE_FORMAT(w.joined_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "w.offer_booking_id, w.offer_seat_no, "
        "DATE_FORMAT(w.offer_expires_at, '%Y-%m-%d %H:%i:%s.%f'), "
        "f.flight_number, f.origin, f.destination "
        "FROM waitlist w JOIN flights f ON w.flight_id = f.id "
        "WHERE w.offer_booking_id = ? FOR UPDATE OF w");
    st.bindUInt64(0, booking_id);
    st.executeQuery();
    if (!st.nextRow()) return std::nullopt;
    return domain::WaitlistEntry{
        st.getUInt64(0), st.getUInt64(1), st.getUInt64(2),
        parseWaitlistState(st.getString(3)), st.getTimestamp(4),
        st.getOptionalUInt64(5), st.getOptionalString(6), st.getOptionalTimestamp(7),
        st.getString(8), st.getString(9), st.getString(10)};
  }

  void insertAuditLog(std::optional<uint64_t> actor_user_id,
                      const std::string& action,
                      const std::string& object_type,
                      const std::string& object_id,
                      const std::string& details) override {
    auto st = conn_.prepare(
        "INSERT INTO audit_logs (actor_user_id, action, object_type, object_id, details, created_at) "
        "VALUES (?, ?, ?, ?, ?, UTC_TIMESTAMP(6))");
    st.bindOptionalUInt64(0, actor_user_id);
    st.bindString(1, action);
    st.bindString(2, object_type);
    st.bindString(3, object_id);
    st.bindString(4, domain::Validation::redactSecrets(details));
    st.execute();
  }

  std::vector<domain::AuditLogEntry> listAuditLogsForObject(const std::string& object_type,
                                                            const std::string& object_id) override {
    std::vector<domain::AuditLogEntry> out;
    auto st = conn_.prepare(
        "SELECT id, actor_user_id, action, object_type, object_id, COALESCE(details, ''), "
        "DATE_FORMAT(created_at, '%Y-%m-%d %H:%i:%s.%f') "
        "FROM audit_logs WHERE object_type = ? AND object_id = ? ORDER BY id ASC");
    st.bindString(0, object_type);
    st.bindString(1, object_id);
    st.executeQuery();
    while (st.nextRow()) {
      out.push_back(domain::AuditLogEntry{
          st.getUInt64(0), st.getOptionalUInt64(1), st.getString(2),
          st.getString(3), st.getString(4), st.getString(5), st.getTimestamp(6)});
    }
    return out;
  }

  services::OperationalReport buildOperationalReport(
      const std::optional<domain::CivilDate>& date_filter) override {
    services::OperationalReport report;

    std::string flight_sql =
        "SELECT f.id, f.flight_number, f.origin, f.destination, "
        "DATE_FORMAT(f.departure_utc, '%Y-%m-%d %H:%i:%s.%f'), f.status, a.total_capacity, "
        "COALESCE(SUM(CASE WHEN s.state='BOOKED' THEN 1 ELSE 0 END), 0), "
        "COALESCE(SUM(CASE WHEN s.state='HELD' THEN 1 ELSE 0 END), 0), "
        "COALESCE(SUM(CASE WHEN s.state='FREE' THEN 1 ELSE 0 END), 0), "
        "f.base_fare_paise "
        "FROM flights f "
        "JOIN aircraft a ON f.aircraft_id = a.id "
        "JOIN airports ap ON f.origin = ap.code "
        "LEFT JOIN seats s ON s.flight_id = f.id ";
    if (date_filter.has_value()) {
      flight_sql += "WHERE DATE(DATE_ADD(f.departure_utc, INTERVAL ap.utc_offset_minutes MINUTE)) = ? ";
    }
    flight_sql +=
        "GROUP BY f.id, f.flight_number, f.origin, f.destination, f.departure_utc, f.status, a.total_capacity, f.base_fare_paise "
        "ORDER BY f.departure_utc ASC, f.id ASC";

    auto fst = conn_.prepare(flight_sql);
    if (date_filter.has_value()) {
      fst.bindString(0, date_filter->toString());
    }
    fst.executeQuery();
    while (fst.nextRow()) {
      services::FlightOccupancyRow row;
      row.flight_id = fst.getUInt64(0);
      row.flight_number = fst.getString(1);
      row.origin = fst.getString(2);
      row.destination = fst.getString(3);
      row.departure_utc = fst.getTimestamp(4);
      row.status = parseFlightStatus(fst.getString(5));
      row.total_capacity = fst.getUInt32(6);
      row.booked_seats = fst.getUInt32(7);
      row.held_seats = fst.getUInt32(8);
      row.free_seats = fst.getUInt32(9);
      row.current_base_fare = domain::Money::fromPaise(fst.getInt64(10));
      report.flights.push_back(std::move(row));
    }

    // Aggregate revenue per full itinerary (origin of first segment -> destination of last segment)
    // avoiding duplicating multi-segment payments.
    std::string route_sql =
        "SELECT "
        "  f_first.origin AS route_origin, "
        "  f_last.destination AS route_dest, "
        "  SUM(CASE WHEN b.state = 'CONFIRMED' THEN 1 ELSE 0 END) AS confirmed_cnt, "
        "  SUM(CASE WHEN b.state = 'CANCELLED' THEN 1 ELSE 0 END) AS cancelled_cnt, "
        "  COALESCE(SUM(pay_agg.charges), 0) AS gross_charges, "
        "  COALESCE(SUM(pay_agg.refunds), 0) AS total_refunds "
        "FROM bookings b "
        "JOIN ("
        "  SELECT booking_id, MIN(segment_seq) AS min_seq, MAX(segment_seq) AS max_seq "
        "  FROM booking_segments GROUP BY booking_id"
        ") seg_bounds ON seg_bounds.booking_id = b.id "
        "JOIN booking_segments bs_first ON bs_first.booking_id = b.id AND bs_first.segment_seq = seg_bounds.min_seq "
        "JOIN booking_segments bs_last ON bs_last.booking_id = b.id AND bs_last.segment_seq = seg_bounds.max_seq "
        "JOIN flights f_first ON f_first.id = bs_first.flight_id "
        "JOIN flights f_last ON f_last.id = bs_last.flight_id "
        "JOIN airports ap_first ON ap_first.code = f_first.origin "
        "LEFT JOIN ("
        "  SELECT booking_id, "
        "    SUM(CASE WHEN tx_type='CHARGE' AND outcome='SUCCESS' THEN amount_paise ELSE 0 END) AS charges, "
        "    SUM(CASE WHEN tx_type='REFUND' AND outcome='SUCCESS' THEN amount_paise ELSE 0 END) AS refunds "
        "  FROM payments GROUP BY booking_id"
        ") pay_agg ON pay_agg.booking_id = b.id ";
    if (date_filter.has_value()) {
      route_sql += "WHERE DATE(DATE_ADD(f_first.departure_utc, INTERVAL ap_first.utc_offset_minutes MINUTE)) = ? ";
    }
    route_sql += "GROUP BY f_first.origin, f_last.destination ORDER BY f_first.origin ASC, f_last.destination ASC";

    auto rst = conn_.prepare(route_sql);
    if (date_filter.has_value()) {
      rst.bindString(0, date_filter->toString());
    }
    rst.executeQuery();
    while (rst.nextRow()) {
      services::RouteRevenueRow rr;
      rr.origin = rst.getString(0);
      rr.destination = rst.getString(1);
      rr.confirmed_bookings = rst.getUInt64(2);
      rr.cancelled_bookings = rst.getUInt64(3);
      rr.gross_charges = domain::Money::fromPaise(rst.getInt64(4));
      rr.total_refunds = domain::Money::fromPaise(rst.getInt64(5));
      rr.net_revenue = rr.gross_charges - rr.total_refunds;

      report.total_confirmed_bookings += rr.confirmed_bookings;
      report.total_cancelled_bookings += rr.cancelled_bookings;
      report.total_charges = report.total_charges + rr.gross_charges;
      report.total_refunds = report.total_refunds + rr.total_refunds;
      report.routes.push_back(std::move(rr));
    }
    report.total_net_revenue = report.total_charges - report.total_refunds;
    return report;
  }

  std::vector<services::ManifestEntry> getFlightManifest(uint64_t flight_id) override {
    std::vector<services::ManifestEntry> out;
    auto st = conn_.prepare(
        "SELECT b.pnr, p.full_name, sa.seat_no, u.email "
        "FROM seat_allocations sa "
        "JOIN bookings b ON sa.booking_id = b.id "
        "JOIN passengers p ON sa.passenger_id = p.id "
        "JOIN users u ON b.user_id = u.id "
        "WHERE sa.flight_id = ? AND sa.status = 'ACTIVE' AND b.state = 'CONFIRMED' "
        "ORDER BY CAST(REGEXP_SUBSTR(sa.seat_no, '^[0-9]+') AS UNSIGNED), sa.seat_no");
    st.bindUInt64(0, flight_id);
    st.executeQuery();
    while (st.nextRow()) {
      out.push_back(services::ManifestEntry{
          st.getString(0), st.getString(1), st.getString(2), st.getString(3)});
    }
    return out;
  }

 private:
  DbConnection& conn_;
};

}  // namespace

MySqlTransactionRunner::MySqlTransactionRunner(DbConfig cfg, int max_retries)
    : cfg_(std::move(cfg)), max_retries_(max_retries) {}

domain::VoidResult MySqlTransactionRunner::runInTransaction(
    const std::function<domain::VoidResult(services::ITransactionContext&)>& fn,
    bool read_only) {
  for (int attempt = 0; attempt <= max_retries_; ++attempt) {
    try {
      auto conn = DbConnection::connect(cfg_);
      if (read_only) {
        conn->executeSql("SET TRANSACTION READ ONLY");
      }
      TransactionGuard tx(*conn);
      MySqlTransactionContext ctx(*conn);
      domain::VoidResult res = fn(ctx);
      if (res.ok()) {
        tx.commit();
        return res;
      }
      tx.rollback();
      return res;
    } catch (const DbException& ex) {
      if (ex.isRetryable() && attempt < max_retries_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10 * (attempt + 1)));
        continue;
      }
      if (ex.isRetryable()) {
        return domain::VoidResult::error(domain::ErrorCode::RETRYABLE_DB_ERROR, ex.what());
      }
      return domain::VoidResult::error(domain::ErrorCode::INTERNAL_ERROR, ex.what());
    } catch (const std::exception& ex) {
      return domain::VoidResult::error(domain::ErrorCode::INTERNAL_ERROR, ex.what());
    }
  }
  return domain::VoidResult::error(domain::ErrorCode::RETRYABLE_DB_ERROR, "Exceeded database transaction retries");
}

}  // namespace aerobook::db
