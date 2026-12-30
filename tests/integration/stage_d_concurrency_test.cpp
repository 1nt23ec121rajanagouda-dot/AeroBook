#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "db/db_config.hpp"
#include "db/health_check.hpp"
#include "db/migration_runner.hpp"
#include "db/mysql_client.hpp"
#include "db/mysql_transaction_runner.hpp"
#include "db/race_harness.hpp"
#include "db/seed_runner.hpp"
#include "services/admin_service.hpp"
#include "services/auth_service.hpp"
#include "services/booking_service.hpp"
#include "services/waitlist_service.hpp"

using namespace aerobook::db;
using namespace aerobook::domain;
using namespace aerobook::services;

namespace {

class StageDConcurrencyTest : public ::testing::Test {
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

TEST_F(StageDConcurrencyTest, LastSeatRace100ClientsRepeated) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  AdminService admin(runner, clock_cfg_);
  BookingService booking(runner, clock_cfg_);

  auto admin_sess = auth.signIn("admin@aerobook.local", "AeroAdminPass#2030");
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(admin_sess.ok() && bob.ok());

  // Create 100 independent passenger accounts upfront
  std::string dummy_hash = AuthService::hashPassword("RacePass#2030");
  std::vector<AuthSession> clients;
  clients.reserve(100);
  {
    auto conn = DbConnection::connect(cfg_);
    TransactionGuard tx(*conn);
    for (int i = 0; i < 100; ++i) {
      std::string email = "racer" + std::to_string(i) + "@aerobook.local";
      std::string name = "Racer " + std::to_string(i);
      auto st = conn->prepare(
          "INSERT INTO users (email, full_name, password_hash, role, created_at) "
          "VALUES (?, ?, ?, 'PASSENGER', UTC_TIMESTAMP(6))");
      st.bindString(0, email);
      st.bindString(1, name);
      st.bindString(2, dummy_hash);
      st.execute();
      clients.push_back(AuthSession{st.lastInsertId(), email, name, UserRole::PASSENGER});
    }
    tx.commit();
  }

  for (int round = 0; round < 2; ++round) {
    // Schedule a dedicated 6-seat flight and sell out 5 seats, leaving only 3B unheld
    auto dep = *Timestamp::fromLocalDateTime({2030, 1, 10}, 16 + round, 0, 0, 330);
    auto arr = *Timestamp::fromLocalDateTime({2030, 1, 10}, 17 + round, 30, 0, 330);
    auto fid_res = admin.scheduleFlight(*admin_sess.value,
                                        {"AB70" + std::to_string(round), "TEST-6", "BLR", "DEL", dep, arr,
                                         Money::fromRupees(4000)});
    ASSERT_TRUE(fid_res.ok()) << fid_res.message;
    uint64_t fid = *fid_res.value;

    auto pre_hold = booking.holdItinerary(
        *bob.value,
        {{{fid, {"1A", "1B", "2A", "2B", "3A"}}},
         {"P1", "P2", "P3", "P4", "P5"},
         std::nullopt,
         "prehold-round-" + std::to_string(round)});
    ASSERT_TRUE(pre_hold.ok()) << pre_hold.message;
    auto pre_conf = booking.confirmBooking(
        *bob.value, {pre_hold.value->booking_id, "preconf-round-" + std::to_string(round), false});
    ASSERT_TRUE(pre_conf.ok()) << pre_conf.message;

    auto report = RaceHarness::runLastSeatRace(cfg_, clock_cfg_, fid, "3B", clients);
    EXPECT_EQ(report.total_clients, 100U);
    EXPECT_EQ(report.transport_or_setup_errors, 0U)
        << (report.error_samples.empty() ? "" : report.error_samples[0]);
    EXPECT_EQ(report.confirmed_count, 1U);
    EXPECT_EQ(report.business_conflict_count, 99U);
    EXPECT_EQ(report.winning_pnr.size(), 6U);
    EXPECT_EQ(report.booked_rows_for_seat, 1U);
    EXPECT_EQ(report.active_allocations_for_seat, 1U);
    EXPECT_EQ(report.successful_charges_for_seat, 1U);

    auto conn = DbConnection::connect(cfg_);
    auto inv = HealthCheck::verifyInvariants(*conn);
    EXPECT_TRUE(inv.healthy) << (inv.violations.empty() ? "" : inv.violations[0]);
  }
}

TEST_F(StageDConcurrencyTest, PartialMultiLegFailureLeavesFirstLegFree) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  BookingService booking(runner, clock_cfg_);

  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(alice.ok() && bob.ok());

  uint64_t ab102_id = findFlightId("AB102");
  uint64_t ab103_id = findFlightId("AB103");

  // Reserve 1A on the second leg (AB103) by Bob first
  auto bob_hold = booking.holdItinerary(*bob.value, {{{ab103_id, {"1A"}}}, {"Bob Nair"}, std::nullopt, "bob-leg2"});
  ASSERT_TRUE(bob_hold.ok());
  auto bob_conf = booking.confirmBooking(*bob.value, {bob_hold.value->booking_id, "bob-leg2-c", false});
  ASSERT_TRUE(bob_conf.ok());

  // Alice tries multi-leg hold AB102(1A) + AB103(1A) -> must fail cleanly and roll back AB102(1A)!
  auto fail_hold = booking.holdItinerary(
      *alice.value,
      {{{ab102_id, {"1A"}}, {ab103_id, {"1A"}}}, {"Alice Sharma"}, std::nullopt, "alice-fail-ml"});
  EXPECT_FALSE(fail_hold.ok());
  EXPECT_EQ(fail_hold.code, ErrorCode::CONFLICT);
  ASSERT_TRUE(fail_hold.value.has_value());
  EXPECT_FALSE(fail_hold.value->refreshed_conflict_seats.empty());

  // Verify AB102 seat 1A is STILL FREE and Alice has 0 bookings & 0 payments
  auto map102 = booking.getSeatMap(ab102_id);
  ASSERT_TRUE(map102.ok());
  for (const auto& s : *map102.value) {
    if (s.seat_no == "1A") {
      EXPECT_EQ(s.state, SeatState::FREE);
    }
  }
  auto hist = booking.getHistory(*alice.value);
  ASSERT_TRUE(hist.ok());
  EXPECT_TRUE(hist.value->empty());

  auto conn = DbConnection::connect(cfg_);
  auto inv = HealthCheck::verifyInvariants(*conn);
  EXPECT_TRUE(inv.healthy);
}

TEST_F(StageDConcurrencyTest, AtomicJourneyExpiryAndHistoricalAssignmentsPreserved) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  BookingService booking(runner, clock_cfg_);

  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(alice.ok() && bob.ok());

  uint64_t ab102_id = findFlightId("AB102");
  uint64_t ab103_id = findFlightId("AB103");

  auto hold = booking.holdItinerary(
      *alice.value,
      {{{ab102_id, {"2C"}}, {ab103_id, {"2C"}}}, {"Alice Sharma"}, std::nullopt, "ml-exp-hold"});
  ASSERT_TRUE(hold.ok());

  // Expire the hold in DB
  {
    auto conn = DbConnection::connect(cfg_);
    auto st1 = conn->prepare("UPDATE bookings SET expires_at = DATE_SUB(UTC_TIMESTAMP(6), INTERVAL 1 SECOND) WHERE id = ?");
    st1.bindUInt64(0, hold.value->booking_id);
    st1.execute();
    auto st2 = conn->prepare("UPDATE seats SET expires_at = (SELECT expires_at FROM bookings WHERE id = ?) WHERE booking_id = ?");
    st2.bindUInt64(0, hold.value->booking_id);
    st2.bindUInt64(1, hold.value->booking_id);
    st2.execute();
  }

  auto exp_res = booking.expireStaleHolds();
  ASSERT_TRUE(exp_res.ok());
  EXPECT_EQ(*exp_res.value, 1U);

  // Both legs must be FREE and Alice's allocations must be preserved as RELEASED
  auto receipt = booking.getReceipt(*alice.value, hold.value->booking_id);
  ASSERT_TRUE(receipt.ok());
  EXPECT_EQ(receipt.value->booking.state, BookingState::EXPIRED);
  ASSERT_EQ(receipt.value->allocations.size(), 2U);
  for (const auto& alloc : receipt.value->allocations) {
    EXPECT_EQ(alloc.status, AllocationStatus::RELEASED);
    EXPECT_TRUE(alloc.released_at.has_value());
  }

  // Now Bob books the exact same seats (historical RELEASED + new ACTIVE coexist cleanly!)
  auto bob_hold = booking.holdItinerary(
      *bob.value,
      {{{ab102_id, {"2C"}}, {ab103_id, {"2C"}}}, {"Bob Nair"}, std::nullopt, "bob-reuse-2c"});
  ASSERT_TRUE(bob_hold.ok());
  auto bob_conf = booking.confirmBooking(*bob.value, {bob_hold.value->booking_id, "bob-reuse-c", false});
  ASSERT_TRUE(bob_conf.ok());

  auto conn = DbConnection::connect(cfg_);
  auto cnt = conn->prepare("SELECT COUNT(*) FROM seat_allocations WHERE flight_id = ? AND seat_no = '2C'");
  cnt.bindUInt64(0, ab102_id);
  cnt.executeQuery();
  ASSERT_TRUE(cnt.nextRow());
  EXPECT_EQ(cnt.getUInt64(0), 2ULL);  // 1 RELEASED + 1 ACTIVE

  auto inv = HealthCheck::verifyInvariants(*conn);
  EXPECT_TRUE(inv.healthy);
}

TEST_F(StageDConcurrencyTest, ExpiryVsConfirmationRaceAndNonRecursiveQueuePromotion) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  BookingService booking(runner, clock_cfg_);
  WaitlistService waitlist(runner, clock_cfg_);

  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  auto carol = auth.signIn("carol@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(alice.ok() && bob.ok() && carol.ok());

  // 1. Expiry vs Confirmation race around short 50ms expiry window
  uint64_t ab101_id = findFlightId("AB101");
  for (int trial = 0; trial < 5; ++trial) {
    std::string seat = std::to_string(trial + 5) + "A";
    auto hold = booking.holdItinerary(
        *alice.value, {{{ab101_id, {seat}}}, {"Alice Sharma"}, std::nullopt, "exp-race-" + std::to_string(trial)});
    ASSERT_TRUE(hold.ok());

    {
      auto conn = DbConnection::connect(cfg_);
      auto st1 = conn->prepare("UPDATE bookings SET expires_at = DATE_ADD(UTC_TIMESTAMP(6), INTERVAL 20000 MICROSECOND) WHERE id = ?");
      st1.bindUInt64(0, hold.value->booking_id);
      st1.execute();
      auto st2 = conn->prepare("UPDATE seats SET expires_at = (SELECT expires_at FROM bookings WHERE id = ?) WHERE booking_id = ?");
      st2.bindUInt64(0, hold.value->booking_id);
      st2.bindUInt64(1, hold.value->booking_id);
      st2.execute();
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    std::mutex mu;
    std::condition_variable cv;
    int ready = 0;
    bool go = false;

    Result<ConfirmResult> conf_res = Result<ConfirmResult>::error(ErrorCode::INTERNAL_ERROR, "");
    Result<size_t> exp_res = Result<size_t>::error(ErrorCode::INTERNAL_ERROR, "");

    std::thread t_confirm([&]() {
      MySqlTransactionRunner r(cfg_);
      BookingService b(r, clock_cfg_);
      {
        std::unique_lock<std::mutex> lk(mu);
        if (++ready == 2) cv.notify_all();
        cv.wait(lk, [&]() { return go; });
      }
      conf_res = b.confirmBooking(*alice.value, {hold.value->booking_id, "r-conf-" + std::to_string(trial), false});
    });

    std::thread t_expire([&]() {
      MySqlTransactionRunner r(cfg_);
      BookingService b(r, clock_cfg_);
      {
        std::unique_lock<std::mutex> lk(mu);
        if (++ready == 2) cv.notify_all();
        cv.wait(lk, [&]() { return go; });
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(6));
      exp_res = b.expireStaleHolds();
    });

    {
      std::unique_lock<std::mutex> lk(mu);
      cv.wait(lk, [&]() { return ready == 2; });
      go = true;
      cv.notify_all();
    }
    t_confirm.join();
    t_expire.join();

    auto receipt = booking.getReceipt(*alice.value, hold.value->booking_id);
    ASSERT_TRUE(receipt.ok());
    // Exactly one outcome: either CONFIRMED (with BOOKED seat & 1 payment) or EXPIRED (with FREE seat & 0 payments)
    if (conf_res.ok()) {
      EXPECT_EQ(receipt.value->booking.state, BookingState::CONFIRMED);
      EXPECT_EQ(receipt.value->payments.size(), 1U);
    } else {
      EXPECT_EQ(conf_res.code, ErrorCode::EXPIRED);
      EXPECT_EQ(receipt.value->booking.state, BookingState::EXPIRED);
      EXPECT_TRUE(receipt.value->payments.empty());
    }
  }

  // 2. Non-recursive waitlist promotion on a full flight when 1 seat is released
  auto dep = *Timestamp::fromLocalDateTime({2030, 1, 10}, 19, 0, 0, 330);
  auto arr = *Timestamp::fromLocalDateTime({2030, 1, 10}, 20, 30, 0, 330);
  auto admin_sess = auth.signIn("admin@aerobook.local", "AeroAdminPass#2030");
  ASSERT_TRUE(admin_sess.ok());
  AdminService admin(runner, clock_cfg_);
  auto wl_fid_res = admin.scheduleFlight(
      *admin_sess.value, {"AB888", "TEST-6", "BLR", "HYD", dep, arr, Money::fromRupees(3000)});
  ASSERT_TRUE(wl_fid_res.ok());
  uint64_t wl_fid = *wl_fid_res.value;

  // Book 5 seats to Carol and 1 seat (3B) to Bob so the flight is 100% full
  auto h_carol5 = booking.holdItinerary(
      *carol.value, {{{wl_fid, {"1A", "1B", "2A", "2B", "3A"}}}, {"C1", "C2", "C3", "C4", "C5"}, std::nullopt, "c5"});
  ASSERT_TRUE(h_carol5.ok());
  ASSERT_TRUE(booking.confirmBooking(*carol.value, {h_carol5.value->booking_id, "c5-conf", false}).ok());

  auto h_bob1 = booking.holdItinerary(*bob.value, {{{wl_fid, {"3B"}}}, {"Bob Nair"}, std::nullopt, "b1"});
  ASSERT_TRUE(h_bob1.ok());
  ASSERT_TRUE(booking.confirmBooking(*bob.value, {h_bob1.value->booking_id, "b1-conf", false}).ok());

  // Alice joins waitlist 1st, then a 4th user joins 2nd
  auto dave = auth.registerPassenger("dave@aerobook.local", "Dave Rao", "DavePass#2030");
  ASSERT_TRUE(dave.ok());
  auto w_alice = waitlist.joinWaitlist(*alice.value, wl_fid);
  ASSERT_TRUE(w_alice.ok()) << w_alice.message;
  auto w_dave = waitlist.joinWaitlist(*dave.value, wl_fid);
  ASSERT_TRUE(w_dave.ok()) << w_dave.message;

  // Bob cancels his 1 seat -> Alice receives OFFERED, Dave remains WAITING, flight still has 0 FREE seats
  auto cancel_bob = booking.cancelBooking(*bob.value, {h_bob1.value->booking_id, "cancel-b1"});
  ASSERT_TRUE(cancel_bob.ok()) << cancel_bob.message;

  auto alice_wl = waitlist.listMyWaitlist(*alice.value);
  auto dave_wl = waitlist.listMyWaitlist(*dave.value);
  ASSERT_TRUE(alice_wl.ok() && dave_wl.ok());
  ASSERT_EQ(alice_wl.value->size(), 1U);
  ASSERT_EQ(dave_wl.value->size(), 1U);
  EXPECT_EQ((*alice_wl.value)[0].state, WaitlistState::OFFERED);
  EXPECT_EQ((*dave_wl.value)[0].state, WaitlistState::WAITING);
  uint64_t alice_offer_bid = *(*alice_wl.value)[0].offer_booking_id;

  // A newcomer (Bob) cannot bypass Alice's pending offer
  auto bypass = booking.holdItinerary(*bob.value, {{{wl_fid, {"3B"}}}, {"Bob Nair"}, std::nullopt, "bypass-3b"});
  EXPECT_FALSE(bypass.ok());
  EXPECT_EQ(bypass.code, ErrorCode::CONFLICT);

  // Backdate Alice's offer to expire, then run expireStaleHolds() ONCE:
  // Alice becomes EXPIRED, Dave receives a fresh OFFERED booking (not recursively expired!).
  {
    auto conn = DbConnection::connect(cfg_);
    auto st1 = conn->prepare("UPDATE bookings SET expires_at = DATE_SUB(UTC_TIMESTAMP(6), INTERVAL 2 SECOND) WHERE id = ?");
    st1.bindUInt64(0, alice_offer_bid);
    st1.execute();
    auto st2 = conn->prepare("UPDATE seats SET expires_at = (SELECT expires_at FROM bookings WHERE id = ?) WHERE booking_id = ?");
    st2.bindUInt64(0, alice_offer_bid);
    st2.bindUInt64(1, alice_offer_bid);
    st2.execute();
  }

  auto sweep = booking.expireStaleHolds();
  ASSERT_TRUE(sweep.ok());
  EXPECT_EQ(*sweep.value, 1U);

  auto alice_wl2 = waitlist.listMyWaitlist(*alice.value);
  auto dave_wl2 = waitlist.listMyWaitlist(*dave.value);
  EXPECT_EQ((*alice_wl2.value)[0].state, WaitlistState::EXPIRED);
  EXPECT_EQ((*dave_wl2.value)[0].state, WaitlistState::OFFERED);
  EXPECT_NE(*(*dave_wl2.value)[0].offer_booking_id, alice_offer_bid);

  auto conn = DbConnection::connect(cfg_);
  auto inv = HealthCheck::verifyInvariants(*conn);
  EXPECT_TRUE(inv.healthy) << (inv.violations.empty() ? "" : inv.violations[0]);
}
