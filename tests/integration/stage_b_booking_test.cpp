#include <gtest/gtest.h>

#include "db/db_config.hpp"
#include "db/health_check.hpp"
#include "db/migration_runner.hpp"
#include "db/mysql_client.hpp"
#include "db/mysql_transaction_runner.hpp"
#include "db/seed_runner.hpp"
#include "services/auth_service.hpp"
#include "services/booking_service.hpp"

using namespace aerobook::db;
using namespace aerobook::domain;
using namespace aerobook::services;

namespace {

class StageBIntegrationTest : public ::testing::Test {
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

  uint64_t findFlightId(const std::string& flight_no) {
    auto conn = DbConnection::connect(cfg_);
    auto st = conn->prepare("SELECT id FROM flights WHERE flight_number = ?");
    st.bindString(0, flight_no);
    st.executeQuery();
    EXPECT_TRUE(st.nextRow());
    return st.getUInt64(0);
  }

  DbConfig cfg_;
  RuntimeClockConfig clock_cfg_;
};

}  // namespace

TEST_F(StageBIntegrationTest, SingleFlightHoldConfirmReceiptDurabilityAndReplay) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  BookingService booking(runner, clock_cfg_);

  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(alice.ok()) << alice.message;
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(bob.ok()) << bob.message;

  uint64_t ab101_id = findFlightId("AB101");
  auto seat_map = booking.getSeatMap(ab101_id);
  ASSERT_TRUE(seat_map.ok());
  EXPECT_EQ(seat_map.value->size(), 180U);

  HoldRequest hreq;
  hreq.legs = {{ab101_id, {"1A"}}};
  hreq.passenger_names = {"Alice Sharma"};
  hreq.expected_total_fare = Money::fromRupees(5000);
  hreq.request_key = "stageb-hold-1";

  auto hold = booking.holdItinerary(*alice.value, hreq);
  ASSERT_TRUE(hold.ok()) << hold.message;
  EXPECT_EQ(hold.value->locked_total.paise, 500000);

  // Repeat same hold key -> idempotent replay
  auto hold_replay = booking.holdItinerary(*alice.value, hreq);
  ASSERT_TRUE(hold_replay.ok());
  EXPECT_TRUE(hold_replay.value->replayed);
  EXPECT_EQ(hold_replay.value->booking_id, hold.value->booking_id);

  // Reuse same hold key with different payload -> error
  HoldRequest bad_hreq = hreq;
  bad_hreq.legs = {{ab101_id, {"1B"}}};
  auto bad_hold = booking.holdItinerary(*alice.value, bad_hreq);
  EXPECT_FALSE(bad_hold.ok());
  EXPECT_EQ(bad_hold.code, ErrorCode::IDEMPOTENCY_MISMATCH);

  ConfirmRequest creq{hold.value->booking_id, "stageb-confirm-1", false};
  auto conf = booking.confirmBooking(*alice.value, creq);
  ASSERT_TRUE(conf.ok()) << conf.message;
  EXPECT_EQ(conf.value->pnr.size(), 6U);
  EXPECT_EQ(conf.value->charged_total.paise, 500000);

  // Replay confirmation -> exact same PNR, no duplicate charge
  auto conf_replay = booking.confirmBooking(*alice.value, creq);
  ASSERT_TRUE(conf_replay.ok()) << conf_replay.message;
  EXPECT_TRUE(conf_replay.value->replayed);
  EXPECT_EQ(conf_replay.value->pnr, conf.value->pnr);

  // Confirm key reused with different payload -> mismatch
  ConfirmRequest mismatch_creq{hold.value->booking_id, "stageb-confirm-1", true};
  auto mismatch = booking.confirmBooking(*alice.value, mismatch_creq);
  EXPECT_FALSE(mismatch.ok());
  EXPECT_EQ(mismatch.code, ErrorCode::IDEMPOTENCY_MISMATCH);

  // Second key on already-confirmed booking must not double-charge
  ConfirmRequest second_creq{hold.value->booking_id, "stageb-confirm-2", false};
  auto second_conf = booking.confirmBooking(*alice.value, second_creq);
  EXPECT_FALSE(second_conf.ok());
  EXPECT_EQ(second_conf.code, ErrorCode::CONFLICT);

  // Simulate CLI restart with brand-new runner & service instances -> verify durability
  {
    MySqlTransactionRunner fresh_runner(cfg_);
    BookingService fresh_booking(fresh_runner, clock_cfg_);

    auto receipt = fresh_booking.getReceiptByPnr(*alice.value, conf.value->pnr);
    ASSERT_TRUE(receipt.ok()) << receipt.message;
    EXPECT_EQ(receipt.value->booking.state, BookingState::CONFIRMED);
    ASSERT_EQ(receipt.value->payments.size(), 1U);
    EXPECT_EQ(receipt.value->payments[0].amount.paise, 500000);
    EXPECT_EQ(receipt.value->allocations.size(), 1U);
    EXPECT_EQ(receipt.value->allocations[0].seat_no, "1A");

    // Authorization: Bob cannot read Alice's booking
    auto unauth = fresh_booking.getReceiptByPnr(*bob.value, conf.value->pnr);
    EXPECT_FALSE(unauth.ok());
    EXPECT_EQ(unauth.code, ErrorCode::UNAUTHORIZED);
  }

  auto conn = DbConnection::connect(cfg_);
  auto report = HealthCheck::verifyInvariants(*conn);
  EXPECT_TRUE(report.healthy) << (report.violations.empty() ? "" : report.violations[0]);
}

TEST_F(StageBIntegrationTest, PaymentDeclineReleasesSeatAndRecordsOutcome) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  BookingService booking(runner, clock_cfg_);

  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(alice.ok() && bob.ok());
  uint64_t ab101_id = findFlightId("AB101");

  auto hold = booking.holdItinerary(*alice.value, {{{ab101_id, {"2A"}}}, {"Alice Sharma"}, std::nullopt, "dec-hold"});
  ASSERT_TRUE(hold.ok());

  auto decl = booking.confirmBooking(*alice.value, {hold.value->booking_id, "dec-conf", true});
  EXPECT_FALSE(decl.ok());
  EXPECT_EQ(decl.code, ErrorCode::PAYMENT_DECLINED);

  auto receipt = booking.getReceipt(*alice.value, hold.value->booking_id);
  ASSERT_TRUE(receipt.ok());
  EXPECT_EQ(receipt.value->booking.state, BookingState::FAILED);
  ASSERT_EQ(receipt.value->payments.size(), 1U);
  EXPECT_EQ(receipt.value->payments[0].outcome, PaymentOutcome::DECLINED);

  // Seat 2A is FREE again so Bob can hold and confirm it
  auto bob_hold = booking.holdItinerary(*bob.value, {{{ab101_id, {"2A"}}}, {"Bob Nair"}, std::nullopt, "bob-2a"});
  ASSERT_TRUE(bob_hold.ok()) << bob_hold.message;

  auto conn = DbConnection::connect(cfg_);
  auto report = HealthCheck::verifyInvariants(*conn);
  EXPECT_TRUE(report.healthy);
}

TEST_F(StageBIntegrationTest, HoldExpiryCleanupAndConfirmAtExpiryBoundary) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  BookingService booking(runner, clock_cfg_);

  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(alice.ok());
  uint64_t ab101_id = findFlightId("AB101");

  auto hold = booking.holdItinerary(*alice.value, {{{ab101_id, {"3A"}}}, {"Alice Sharma"}, std::nullopt, "exp-hold"});
  ASSERT_TRUE(hold.ok());

  // Deterministically move expiry to UTC_TIMESTAMP(6) (testing exact equality boundary without sleeping 5 minutes)
  {
    auto conn = DbConnection::connect(cfg_);
    auto st1 = conn->prepare("UPDATE bookings SET expires_at = UTC_TIMESTAMP(6) WHERE id = ?");
    st1.bindUInt64(0, hold.value->booking_id);
    st1.execute();
    auto st2 = conn->prepare("UPDATE seats SET expires_at = (SELECT expires_at FROM bookings WHERE id = ?) WHERE booking_id = ?");
    st2.bindUInt64(0, hold.value->booking_id);
    st2.bindUInt64(1, hold.value->booking_id);
    st2.execute();
  }

  // Confirming at or past expiry must fail with EXPIRED and release seat 3A
  auto conf = booking.confirmBooking(*alice.value, {hold.value->booking_id, "exp-conf", false});
  EXPECT_FALSE(conf.ok());
  EXPECT_EQ(conf.code, ErrorCode::EXPIRED);

  auto seat_map = booking.getSeatMap(ab101_id);
  ASSERT_TRUE(seat_map.ok());
  bool found_free = false;
  for (const auto& s : *seat_map.value) {
    if (s.seat_no == "3A") {
      EXPECT_EQ(s.state, SeatState::FREE);
      found_free = true;
    }
  }
  EXPECT_TRUE(found_free);

  auto conn = DbConnection::connect(cfg_);
  auto report = HealthCheck::verifyInvariants(*conn);
  EXPECT_TRUE(report.healthy);
}
