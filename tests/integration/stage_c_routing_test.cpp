#include <gtest/gtest.h>

#include "db/db_config.hpp"
#include "db/health_check.hpp"
#include "db/migration_runner.hpp"
#include "db/mysql_client.hpp"
#include "db/mysql_transaction_runner.hpp"
#include "db/seed_runner.hpp"
#include "services/auth_service.hpp"
#include "services/booking_service.hpp"
#include "services/search_service.hpp"

using namespace aerobook::db;
using namespace aerobook::domain;
using namespace aerobook::services;

namespace {

class StageCRoutingIntegrationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    cfg_ = DbConfig::fromEnv(".env", true);
    auto conn = DbConnection::connect(cfg_);
    MigrationRunner::applyDirectory(*conn, MigrationRunner::resolveMigrationsDir());
    SeedRunner::resetTestDatabase(*conn, cfg_.test_database);
    SeedRunner::seedDemoFixture(*conn, true);

    clock_cfg_.demo_clock_utc = Timestamp::parseIsoOrSqlUtc("2029-12-31T18:30:00Z");
    clock_cfg_.environment = "development";
  }

  DbConfig cfg_;
  RuntimeClockConfig clock_cfg_;
};

}  // namespace

TEST_F(StageCRoutingIntegrationTest, SearchBriefScheduleSoldOutExclusionAndOvernight) {
  MySqlTransactionRunner runner(cfg_);
  SearchService search(runner, clock_cfg_);

  // 1. Exact BLR -> DEL fixture
  SearchQuery q{"BLR", "DEL", {2030, 1, 10}, 5, 30, 1, 1, std::nullopt, SearchRanking::CHEAPEST};
  auto res = search.search(q);
  ASSERT_TRUE(res.ok()) << res.message;
  ASSERT_TRUE(res.value->cheapest.has_value());
  EXPECT_EQ(res.value->cheapest->total_fare.paise, 430000);
  ASSERT_EQ(res.value->cheapest->segments.size(), 2U);
  EXPECT_EQ(res.value->cheapest->segments[0].flight.flight_number, "AB102");
  EXPECT_EQ(res.value->cheapest->segments[1].flight.flight_number, "AB103");
  EXPECT_EQ(res.value->earliest_arrival->segments[0].flight.flight_number, "AB101");

  // 2. Sold-out direct flight AB999 (BLR -> HYD) must not appear
  SearchQuery sold_out_q{"BLR", "HYD", {2030, 1, 10}, 0, 0, 1, 1, std::nullopt, SearchRanking::CHEAPEST};
  auto sold_out_res = search.search(sold_out_q);
  ASSERT_TRUE(sold_out_res.ok());
  EXPECT_TRUE(sold_out_res.value->options.empty());

  // 3. Overnight transfer BLR -> CCU via MAA (AB201 + AB202)
  SearchQuery night_q{"BLR", "CCU", {2030, 1, 10}, 20, 0, 1, 1, std::nullopt, SearchRanking::CHEAPEST};
  auto night_res = search.search(night_q);
  ASSERT_TRUE(night_res.ok());
  ASSERT_EQ(night_res.value->options.size(), 1U);
  EXPECT_EQ(night_res.value->options[0].total_fare.paise, 460000);
}

TEST_F(StageCRoutingIntegrationTest, MultiLegPartyHoldAndConfirmAtomically) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  SearchService search(runner, clock_cfg_);
  BookingService booking(runner, clock_cfg_);

  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(alice.ok());

  SearchQuery q{"BLR", "DEL", {2030, 1, 10}, 5, 30, 2, 1, std::nullopt, SearchRanking::CHEAPEST};
  auto sres = search.search(q);
  ASSERT_TRUE(sres.ok());
  ASSERT_TRUE(sres.value->cheapest.has_value());
  EXPECT_EQ(sres.value->cheapest->total_fare.paise, 860000);  // 2 * INR 4,300

  uint64_t ab102_id = sres.value->cheapest->segments[0].flight.id;
  uint64_t ab103_id = sres.value->cheapest->segments[1].flight.id;

  HoldRequest hreq;
  hreq.legs = {{ab102_id, {"2A", "2B"}}, {ab103_id, {"3C", "3D"}}};
  hreq.passenger_names = {"Alice Sharma", "Rohan Sharma"};
  hreq.expected_total_fare = sres.value->cheapest->total_fare;
  hreq.request_key = "stagec-multileg-hold";

  auto hold = booking.holdItinerary(*alice.value, hreq);
  ASSERT_TRUE(hold.ok()) << hold.message;
  EXPECT_EQ(hold.value->locked_total.paise, 860000);

  auto conf = booking.confirmBooking(*alice.value, {hold.value->booking_id, "stagec-multileg-confirm", false});
  ASSERT_TRUE(conf.ok()) << conf.message;
  EXPECT_EQ(conf.value->charged_total.paise, 860000);

  auto receipt = booking.getReceiptByPnr(*alice.value, conf.value->pnr);
  ASSERT_TRUE(receipt.ok());
  EXPECT_EQ(receipt.value->segments.size(), 2U);
  EXPECT_EQ(receipt.value->passengers.size(), 2U);
  EXPECT_EQ(receipt.value->allocations.size(), 4U);
  EXPECT_EQ(receipt.value->payments.size(), 1U);

  auto conn = DbConnection::connect(cfg_);
  auto report = HealthCheck::verifyInvariants(*conn);
  EXPECT_TRUE(report.healthy) << (report.violations.empty() ? "" : report.violations[0]);
}
