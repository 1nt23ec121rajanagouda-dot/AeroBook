#include <gtest/gtest.h>

#include "db/db_config.hpp"
#include "db/health_check.hpp"
#include "db/migration_runner.hpp"
#include "db/mysql_client.hpp"
#include "db/seed_runner.hpp"

using namespace aerobook::db;

TEST(StageADbSmokeTest, MigrateAndIdempotentSeed) {
  auto cfg = DbConfig::fromEnv(".env", true);
  auto conn = DbConnection::connect(cfg);
  ASSERT_TRUE(conn->ping());

  MigrationRunner::applyDirectory(*conn, MigrationRunner::resolveMigrationsDir());
  SeedRunner::resetTestDatabase(*conn, cfg.test_database);

  auto first = SeedRunner::seedDemoFixture(*conn, true);
  EXPECT_EQ(first.airports_ensured, 6);
  EXPECT_EQ(first.flights_ensured, 7);
  EXPECT_GT(first.seats_created, 0);

  auto second = SeedRunner::seedDemoFixture(*conn, true);
  EXPECT_EQ(second.flights_ensured, 7);
  EXPECT_EQ(second.seats_created, 0);

  auto flight_cnt = conn->prepare("SELECT COUNT(*) FROM flights");
  flight_cnt.executeQuery();
  ASSERT_TRUE(flight_cnt.nextRow());
  EXPECT_EQ(flight_cnt.getUInt64(0), 7ULL);

  auto report = HealthCheck::verifyInvariants(*conn);
  EXPECT_TRUE(report.healthy) << (report.violations.empty() ? "" : report.violations[0]);
  EXPECT_EQ(report.session_timezone, "+00:00");
}
