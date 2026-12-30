#pragma once

#include <cstdint>
#include <string>

#include "db/mysql_client.hpp"

namespace aerobook::db {

struct SeedSummary {
  int airports_ensured = 0;
  int aircraft_ensured = 0;
  int users_ensured = 0;
  int flights_ensured = 0;
  int seats_created = 0;
};

class SeedRunner {
 public:
  // Idempotent seed for deterministic 10 Jan 2030 IST demo schedule + demo users + sold-out waitlist flight.
  static SeedSummary seedDemoFixture(DbConnection& conn, bool allow_demo_clock = true);

  // Seeds only airports + aircraft + demo schedule flights (no sold-out booking unless requested).
  static SeedSummary seedCleanSchedule(DbConnection& conn, bool allow_demo_clock = true);

  // Wipes all rows in the disposable test database cleanly in reverse FK order.
  static void resetTestDatabase(DbConnection& conn, const std::string& expected_test_db_name);
};

}  // namespace aerobook::db
