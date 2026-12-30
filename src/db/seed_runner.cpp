#include "db/seed_runner.hpp"

#include <sodium.h>
#include <stdexcept>
#include <vector>

#include "domain/policies.hpp"
#include "domain/time.hpp"

namespace aerobook::db {

namespace {

std::string hashDemoPassword(const std::string& plaintext) {
  if (sodium_init() < 0) {
    throw std::runtime_error("libsodium init failed");
  }
  char hashed[crypto_pwhash_STRBYTES];
  if (crypto_pwhash_str(hashed, plaintext.c_str(), plaintext.size(),
                        crypto_pwhash_OPSLIMIT_INTERACTIVE,
                        crypto_pwhash_MEMLIMIT_INTERACTIVE) != 0) {
    throw std::runtime_error("crypto_pwhash_str failed");
  }
  return std::string(hashed);
}

void ensureAirport(DbConnection& conn, const std::string& code, const std::string& name,
                   const std::string& city, const std::string& tz, int offset_min) {
  auto stmt = conn.prepare(
      "INSERT INTO airports (code, name, city, timezone, utc_offset_minutes) "
      "VALUES (?, ?, ?, ?, ?) "
      "ON DUPLICATE KEY UPDATE name = VALUES(name), city = VALUES(city), "
      "timezone = VALUES(timezone), utc_offset_minutes = VALUES(utc_offset_minutes)");
  stmt.bindString(0, code);
  stmt.bindString(1, name);
  stmt.bindString(2, city);
  stmt.bindString(3, tz);
  stmt.bindInt32(4, offset_min);
  stmt.execute();
}

uint64_t ensureAircraft(DbConnection& conn, const std::string& model, const std::string& desc,
                        uint16_t rows, const std::string& letters) {
  uint32_t cap = static_cast<uint32_t>(rows) * static_cast<uint32_t>(letters.size());
  auto ins = conn.prepare(
      "INSERT IGNORE INTO aircraft (model_code, description, rows_count, seat_letters, total_capacity) "
      "VALUES (?, ?, ?, ?, ?)");
  ins.bindString(0, model);
  ins.bindString(1, desc);
  ins.bindUInt32(2, rows);
  ins.bindString(3, letters);
  ins.bindUInt32(4, cap);
  ins.execute();

  auto sel = conn.prepare("SELECT id FROM aircraft WHERE model_code = ?");
  sel.bindString(0, model);
  sel.executeQuery();
  if (!sel.nextRow()) throw std::runtime_error("Failed to fetch aircraft: " + model);
  return sel.getUInt64(0);
}

uint64_t ensureUser(DbConnection& conn, const std::string& email, const std::string& full_name,
                    const std::string& raw_password, const std::string& role) {
  std::string norm = domain::Validation::normalizeEmail(email);
  auto check = conn.prepare("SELECT id FROM users WHERE email = ?");
  check.bindString(0, norm);
  check.executeQuery();
  if (check.nextRow()) {
    return check.getUInt64(0);
  }
  std::string hash = hashDemoPassword(raw_password);
  auto ins = conn.prepare(
      "INSERT IGNORE INTO users (email, full_name, password_hash, role, created_at) "
      "VALUES (?, ?, ?, ?, UTC_TIMESTAMP(6))");
  ins.bindString(0, norm);
  ins.bindString(1, full_name);
  ins.bindString(2, hash);
  ins.bindString(3, role);
  ins.execute();

  auto sel = conn.prepare("SELECT id FROM users WHERE email = ?");
  sel.bindString(0, norm);
  sel.executeQuery();
  if (!sel.nextRow()) throw std::runtime_error("Failed to fetch user: " + norm);
  return sel.getUInt64(0);
}

struct SeedFlightResult {
  uint64_t flight_id = 0;
  int seats_created = 0;
};

SeedFlightResult ensureFlightWithSeats(DbConnection& conn, const std::string& flight_no,
                                       uint64_t aircraft_id, uint16_t rows, const std::string& letters,
                                       const std::string& origin, const std::string& dest,
                                       const domain::Timestamp& dep_utc, const domain::Timestamp& arr_utc,
                                       int64_t base_fare_paise) {
  auto ins = conn.prepare(
      "INSERT IGNORE INTO flights "
      "(flight_number, aircraft_id, origin, destination, departure_utc, arrival_utc, base_fare_paise, status, created_at, updated_at) "
      "VALUES (?, ?, ?, ?, ?, ?, ?, 'SCHEDULED', UTC_TIMESTAMP(6), UTC_TIMESTAMP(6))");
  ins.bindString(0, flight_no);
  ins.bindUInt64(1, aircraft_id);
  ins.bindString(2, origin);
  ins.bindString(3, dest);
  ins.bindTimestamp(4, dep_utc);
  ins.bindTimestamp(5, arr_utc);
  ins.bindInt64(6, base_fare_paise);
  ins.execute();

  auto sel = conn.prepare("SELECT id FROM flights WHERE flight_number = ? AND departure_utc = ?");
  sel.bindString(0, flight_no);
  sel.bindTimestamp(1, dep_utc);
  sel.executeQuery();
  if (!sel.nextRow()) throw std::runtime_error("Failed to fetch flight: " + flight_no);
  uint64_t fid = sel.getUInt64(0);

  auto cnt = conn.prepare("SELECT COUNT(*) FROM seats WHERE flight_id = ?");
  cnt.bindUInt64(0, fid);
  cnt.executeQuery();
  cnt.nextRow();
  int created = 0;
  if (cnt.getUInt64(0) == 0) {
    auto seat_names = domain::Validation::generateSeatNumbers(rows, letters);
    auto seat_ins = conn.prepare(
        "INSERT IGNORE INTO seats (flight_id, seat_no, state, booking_id, expires_at) "
        "VALUES (?, ?, 'FREE', NULL, NULL)");
    for (const auto& s : seat_names) {
      seat_ins.bindUInt64(0, fid);
      seat_ins.bindString(1, s);
      created += static_cast<int>(seat_ins.execute());
    }
  }
  return SeedFlightResult{fid, created};
}

}  // namespace

SeedSummary SeedRunner::seedCleanSchedule(DbConnection& conn, bool allow_demo_clock) {
  SeedSummary summary;
  TransactionGuard tx(conn);

  auto meta = conn.prepare(
      "INSERT INTO system_settings (setting_key, setting_value) VALUES ('demo_clock_allowed', ?) "
      "ON DUPLICATE KEY UPDATE setting_value = VALUES(setting_value)");
  meta.bindString(0, allow_demo_clock ? "true" : "false");
  meta.execute();

  ensureAirport(conn, "BLR", "Kempegowda International", "Bengaluru", "Asia/Kolkata", 330);
  ensureAirport(conn, "BOM", "Chhatrapati Shivaji Maharaj", "Mumbai", "Asia/Kolkata", 330);
  ensureAirport(conn, "DEL", "Indira Gandhi International", "New Delhi", "Asia/Kolkata", 330);
  ensureAirport(conn, "HYD", "Rajiv Gandhi International", "Hyderabad", "Asia/Kolkata", 330);
  ensureAirport(conn, "MAA", "Chennai International", "Chennai", "Asia/Kolkata", 330);
  ensureAirport(conn, "CCU", "Netaji Subhas Chandra Bose", "Kolkata", "Asia/Kolkata", 330);
  summary.airports_ensured = 6;

  uint64_t a320_id = ensureAircraft(conn, "A320-180", "Airbus A320 Standard 180", 30, "ABCDEF");
  uint64_t test6_id = ensureAircraft(conn, "TEST-6", "Regional Demo 6-Seater", 3, "AB");
  uint64_t demo10_id = ensureAircraft(conn, "DEMO-10", "Pricing Tier 10-Seater", 5, "AB");
  summary.aircraft_ensured = 3;

  ensureUser(conn, "admin@aerobook.local", "AeroBook Admin", "AeroAdminPass#2030", "ADMIN");
  ensureUser(conn, "alice@aerobook.local", "Alice Sharma", "AeroDemoPass#2030", "PASSENGER");
  ensureUser(conn, "bob@aerobook.local", "Bob Nair", "AeroDemoPass#2030", "PASSENGER");
  ensureUser(conn, "carol@aerobook.local", "Carol Iyer", "AeroDemoPass#2030", "PASSENGER");
  summary.users_ensured = 4;

  const domain::CivilDate jan10{2030, 1, 10};
  const domain::CivilDate jan11{2030, 1, 11};
  auto ist = [&](const domain::CivilDate& d, int h, int m) {
    return *domain::Timestamp::fromLocalDateTime(d, h, m, 0, 330);
  };

  struct FlightSpec {
    const char* num;
    uint64_t ac_id;
    uint16_t rows;
    const char* letters;
    const char* orig;
    const char* dest;
    domain::Timestamp dep;
    domain::Timestamp arr;
    int64_t fare_paise;
  };

  const std::vector<FlightSpec> specs = {
      {"AB101", a320_id, 30, "ABCDEF", "BLR", "DEL", ist(jan10, 6, 0), ist(jan10, 8, 45), 500000},
      {"AB102", a320_id, 30, "ABCDEF", "BLR", "BOM", ist(jan10, 7, 0), ist(jan10, 8, 30), 250000},
      {"AB103", a320_id, 30, "ABCDEF", "BOM", "DEL", ist(jan10, 10, 0), ist(jan10, 12, 0), 180000},
      {"AB104", a320_id, 30, "ABCDEF", "BOM", "DEL", ist(jan10, 9, 0), ist(jan10, 11, 0), 100000},
      // Overnight transfer demo: BLR->MAA 22:00-23:10 IST (Jan 10), MAA->CCU 00:30-02:45 IST (Jan 11)
      {"AB201", demo10_id, 5, "AB", "BLR", "MAA", ist(jan10, 22, 0), ist(jan10, 23, 10), 220000},
      {"AB202", demo10_id, 5, "AB", "MAA", "CCU", ist(jan11, 0, 30), ist(jan11, 2, 45), 240000},
      // Direct 6-seater flight used for sold-out / waitlist fixture
      {"AB999", test6_id, 3, "AB", "BLR", "HYD", ist(jan10, 14, 0), ist(jan10, 15, 15), 320000},
  };

  for (const auto& sp : specs) {
    auto r = ensureFlightWithSeats(conn, sp.num, sp.ac_id, sp.rows, sp.letters,
                                   sp.orig, sp.dest, sp.dep, sp.arr, sp.fare_paise);
    ++summary.flights_ensured;
    summary.seats_created += r.seats_created;
  }

  tx.commit();
  return summary;
}

SeedSummary SeedRunner::seedDemoFixture(DbConnection& conn, bool allow_demo_clock) {
  SeedSummary summary = seedCleanSchedule(conn, allow_demo_clock);

  // Ensure AB999 (TEST-6) is deterministically sold out exactly once if still untouched.
  TransactionGuard tx(conn);
  auto fl = conn.prepare(
      "SELECT id FROM flights WHERE flight_number = 'AB999' FOR UPDATE");
  fl.executeQuery();
  if (fl.nextRow()) {
    uint64_t ab999_id = fl.getUInt64(0);
    auto check_pnr = conn.prepare("SELECT id FROM bookings WHERE pnr = 'SOLDO1'");
    check_pnr.executeQuery();
    if (!check_pnr.nextRow()) {
      auto bob = conn.prepare("SELECT id FROM users WHERE email = 'bob@aerobook.local'");
      bob.executeQuery();
      bob.nextRow();
      uint64_t bob_id = bob.getUInt64(0);

      auto free_cnt = conn.prepare(
          "SELECT COUNT(*) FROM seats WHERE flight_id = ? AND state = 'FREE' FOR UPDATE");
      free_cnt.bindUInt64(0, ab999_id);
      free_cnt.executeQuery();
      free_cnt.nextRow();
      if (free_cnt.getUInt64(0) == 6) {
        auto b_ins = conn.prepare(
            "INSERT INTO bookings (user_id, pnr, state, party_size, locked_total_paise, currency, "
            "expires_at, confirmed_at, created_at, updated_at) "
            "VALUES (?, 'SOLDO1', 'CONFIRMED', 6, 1920000, 'INR', NULL, UTC_TIMESTAMP(6), UTC_TIMESTAMP(6), UTC_TIMESTAMP(6))");
        b_ins.bindUInt64(0, bob_id);
        b_ins.execute();
        uint64_t booking_id = b_ins.lastInsertId();

        auto seg_ins = conn.prepare(
            "INSERT INTO booking_segments (booking_id, segment_seq, flight_id, unit_fare_paise) "
            "VALUES (?, 1, ?, 320000)");
        seg_ins.bindUInt64(0, booking_id);
        seg_ins.bindUInt64(1, ab999_id);
        seg_ins.execute();
        uint64_t seg_id = seg_ins.lastInsertId();

        const std::vector<std::string> seat_list = {"1A", "1B", "2A", "2B", "3A", "3B"};
        for (uint32_t i = 0; i < seat_list.size(); ++i) {
          auto p_ins = conn.prepare(
              "INSERT INTO passengers (booking_id, passenger_seq, full_name) VALUES (?, ?, ?)");
          p_ins.bindUInt64(0, booking_id);
          p_ins.bindUInt32(1, i + 1);
          p_ins.bindString(2, "Fixture Pax " + std::to_string(i + 1));
          p_ins.execute();
          uint64_t pax_id = p_ins.lastInsertId();

          auto s_upd = conn.prepare(
              "UPDATE seats SET state = 'BOOKED', booking_id = ?, expires_at = NULL "
              "WHERE flight_id = ? AND seat_no = ?");
          s_upd.bindUInt64(0, booking_id);
          s_upd.bindUInt64(1, ab999_id);
          s_upd.bindString(2, seat_list[i]);
          s_upd.execute();

          auto a_ins = conn.prepare(
              "INSERT INTO seat_allocations "
              "(booking_id, segment_id, passenger_id, flight_id, seat_no, status, assigned_at) "
              "VALUES (?, ?, ?, ?, ?, 'ACTIVE', UTC_TIMESTAMP(6))");
          a_ins.bindUInt64(0, booking_id);
          a_ins.bindUInt64(1, seg_id);
          a_ins.bindUInt64(2, pax_id);
          a_ins.bindUInt64(3, ab999_id);
          a_ins.bindString(4, seat_list[i]);
          a_ins.execute();
        }

        auto pay_ins = conn.prepare(
            "INSERT INTO payments (booking_id, tx_type, amount_paise, outcome, reason, created_at) "
            "VALUES (?, 'CHARGE', 1920000, 'SUCCESS', 'Fixture full-flight booking', UTC_TIMESTAMP(6))");
        pay_ins.bindUInt64(0, booking_id);
        pay_ins.execute();
      }
    }
  }
  tx.commit();
  return summary;
}

void SeedRunner::resetTestDatabase(DbConnection& conn, const std::string& expected_test_db_name) {
  auto db_stmt = conn.prepare("SELECT DATABASE()");
  db_stmt.executeQuery();
  db_stmt.nextRow();
  std::string current_db = db_stmt.getString(0);
  if (current_db != expected_test_db_name || current_db.find("test") == std::string::npos) {
    throw std::runtime_error("Refusing to reset non-test database: " + current_db);
  }
  conn.executeSql("SET FOREIGN_KEY_CHECKS = 0");
  const char* tables[] = {
      "audit_logs", "waitlist", "requests", "payments", "seat_allocations",
      "booking_segments", "passengers", "seats", "bookings",
      "flights", "aircraft", "airports", "users", "system_settings"};
  for (const char* t : tables) {
    conn.executeSql(std::string("TRUNCATE TABLE ") + t);
  }
  conn.executeSql("SET FOREIGN_KEY_CHECKS = 1");
}

}  // namespace aerobook::db
