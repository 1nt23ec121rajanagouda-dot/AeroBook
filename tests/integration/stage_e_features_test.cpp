#include <gtest/gtest.h>

#include "db/db_config.hpp"
#include "db/health_check.hpp"
#include "db/migration_runner.hpp"
#include "db/mysql_client.hpp"
#include "db/mysql_transaction_runner.hpp"
#include "db/seed_runner.hpp"
#include "services/admin_service.hpp"
#include "services/auth_service.hpp"
#include "services/booking_service.hpp"
#include "services/search_service.hpp"
#include "services/waitlist_service.hpp"

using namespace aerobook::db;
using namespace aerobook::domain;
using namespace aerobook::services;

namespace {

class StageEIntegrationTest : public ::testing::Test {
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

TEST_F(StageEIntegrationTest, OccupancyPricingTiersAndFareChangePreservesExistingHolds) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  AdminService admin(runner, clock_cfg_);
  BookingService booking(runner, clock_cfg_);

  auto admin_sess = auth.signIn("admin@aerobook.local", "AeroAdminPass#2030");
  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(admin_sess.ok() && alice.ok() && bob.ok());

  auto dep = *Timestamp::fromLocalDateTime({2030, 1, 10}, 15, 0, 0, 330);
  auto arr = *Timestamp::fromLocalDateTime({2030, 1, 10}, 17, 0, 0, 330);
  auto fid_res = admin.scheduleFlight(
      *admin_sess.value, {"AB500", "DEMO-10", "BLR", "DEL", dep, arr, Money::fromRupees(5000)});
  ASSERT_TRUE(fid_res.ok());
  uint64_t fid = *fid_res.value;

  // Held seat must NOT raise occupancy tier (only BOOKED seats count)
  auto held_seat = booking.holdItinerary(*bob.value, {{{fid, {"5B"}}}, {"Bob Hold"}, std::nullopt, "held-tier"});
  ASSERT_TRUE(held_seat.ok());
  EXPECT_EQ(held_seat.value->locked_total.paise, 500000);

  // Confirm 2 seats (20%) -> 1.00x (5,000)
  auto h1 = booking.holdItinerary(*alice.value, {{{fid, {"1A", "1B"}}}, {"A1", "A2"}, Money::fromRupees(10000), "t1"});
  ASSERT_TRUE(h1.ok()) << h1.message;
  ASSERT_TRUE(booking.confirmBooking(*alice.value, {h1.value->booking_id, "tc1", false}).ok());

  // Now 2/10 booked (20% < 30%) -> next 1 seat is still 5,000; confirming makes 3/10 (30%)
  auto h2 = booking.holdItinerary(*alice.value, {{{fid, {"2A"}}}, {"A3"}, Money::fromRupees(5000), "t2"});
  ASSERT_TRUE(h2.ok()) << h2.message;
  ASSERT_TRUE(booking.confirmBooking(*alice.value, {h2.value->booking_id, "tc2", false}).ok());

  // At 3/10 (30%) -> 1.10x (5,500)
  auto h3 = booking.holdItinerary(*alice.value, {{{fid, {"2B", "3A", "3B"}}}, {"A4", "A5", "A6"}, Money::fromRupees(16500), "t3"});
  ASSERT_TRUE(h3.ok()) << h3.message;
  ASSERT_TRUE(booking.confirmBooking(*alice.value, {h3.value->booking_id, "tc3", false}).ok());

  // At 6/10 (60%) -> 1.25x (6,250)
  auto h4 = booking.holdItinerary(*alice.value, {{{fid, {"4A", "4B"}}}, {"A7", "A8"}, Money::fromRupees(12500), "t4"});
  ASSERT_TRUE(h4.ok()) << h4.message;
  ASSERT_TRUE(booking.confirmBooking(*alice.value, {h4.value->booking_id, "tc4", false}).ok());

  // At 8/10 (80%) -> 1.50x (7,500)
  auto h5 = booking.holdItinerary(*alice.value, {{{fid, {"5A"}}}, {"A9"}, Money::fromRupees(7500), "t5"});
  ASSERT_TRUE(h5.ok()) << h5.message;

  // Admin changes base fare to 6,000 while h5 (5A) is HELD at 7,500
  ASSERT_TRUE(admin.changeFlightFare(*admin_sess.value, fid, Money::fromRupees(6000)).ok());

  // Existing valid hold h5 confirms at its original locked total (7,500), unaffected by fare change
  auto c5 = booking.confirmBooking(*alice.value, {h5.value->booking_id, "tc5", false});
  ASSERT_TRUE(c5.ok()) << c5.message;
  EXPECT_EQ(c5.value->charged_total.paise, 750000);

  // Existing hold held_seat (5B) ALSO keeps its locked total (5,000) when confirmed!
  auto c_bob = booking.confirmBooking(*bob.value, {held_seat.value->booking_id, "tbob-c", false});
  ASSERT_TRUE(c_bob.ok()) << c_bob.message;
  EXPECT_EQ(c_bob.value->charged_total.paise, 500000);

  // Full flight (10/10 booked) cannot be sold or quoted
  SearchService search(runner, clock_cfg_);
  auto sres = search.search({"BLR", "DEL", {2030, 1, 10}, 14, 0, 1, 0, std::nullopt, SearchRanking::CHEAPEST});
  ASSERT_TRUE(sres.ok());
  EXPECT_TRUE(sres.value->options.empty());
}

TEST_F(StageEIntegrationTest, CancellationRefund24hBoundaryHistoryAndRepeatedRefundRejected) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  BookingService booking(runner, clock_cfg_);

  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(alice.ok() && bob.ok());

  uint64_t ab102_id = findFlightId("AB102");
  uint64_t ab103_id = findFlightId("AB103");

  auto hold = booking.holdItinerary(*alice.value, {{{ab102_id, {"1A"}}, {ab103_id, {"1A"}}},
                                                   {"Alice Sharma"}, Money::fromRupees(4300), "ref-h"});
  ASSERT_TRUE(hold.ok());
  auto conf = booking.confirmBooking(*alice.value, {hold.value->booking_id, "ref-c", false});
  ASSERT_TRUE(conf.ok());

  // Set demo clock to exactly 24 hours before AB102 departure (07:00 IST on 10 Jan -> 07:00 IST on 9 Jan = 01:30 UTC)
  RuntimeClockConfig exact24_clk{Timestamp::parseIsoOrSqlUtc("2030-01-09T01:30:00Z"), "development"};
  BookingService booking_at_24h(runner, exact24_clk);

  // Bob cannot cancel Alice's booking
  auto unauth_cancel = booking_at_24h.cancelBooking(*bob.value, {hold.value->booking_id, "bob-cancel"});
  EXPECT_FALSE(unauth_cancel.ok());
  EXPECT_EQ(unauth_cancel.code, ErrorCode::UNAUTHORIZED);

  auto preview = booking_at_24h.previewCancellation(*alice.value, hold.value->booking_id);
  ASSERT_TRUE(preview.ok()) << preview.message;
  EXPECT_EQ(preview.value->refund_bps, 7500);
  EXPECT_EQ(preview.value->refund_amount.paise, 322500);

  auto cancel = booking_at_24h.cancelBooking(*alice.value, {hold.value->booking_id, "alice-cancel-1"});
  ASSERT_TRUE(cancel.ok()) << cancel.message;
  EXPECT_EQ(cancel.value->refund_amount.paise, 322500);

  // Replaying same cancel key returns stored refund without duplicating payment
  auto cancel_replay = booking_at_24h.cancelBooking(*alice.value, {hold.value->booking_id, "alice-cancel-1"});
  ASSERT_TRUE(cancel_replay.ok());
  EXPECT_TRUE(cancel_replay.value->replayed);
  EXPECT_EQ(cancel_replay.value->refund_amount.paise, 322500);

  // Repeated refund with a NEW key fails
  auto cancel_dup = booking_at_24h.cancelBooking(*alice.value, {hold.value->booking_id, "alice-cancel-2"});
  EXPECT_FALSE(cancel_dup.ok());
  EXPECT_EQ(cancel_dup.code, ErrorCode::CONFLICT);

  // History shows cancelled booking + CHARGE + REFUND
  auto hist = booking_at_24h.getHistory(*alice.value);
  ASSERT_TRUE(hist.ok());
  ASSERT_EQ(hist.value->size(), 1U);
  EXPECT_EQ((*hist.value)[0].booking.state, BookingState::CANCELLED);
  EXPECT_EQ((*hist.value)[0].payments.size(), 2U);
}

TEST_F(StageEIntegrationTest, AdminCancelFlightRefundsOnceCancelsWaitlistAndReportingAccuracy) {
  MySqlTransactionRunner runner(cfg_);
  AuthService auth(runner);
  AdminService admin(runner, clock_cfg_);
  BookingService booking(runner, clock_cfg_);
  WaitlistService waitlist(runner, clock_cfg_);

  auto admin_sess = auth.signIn("admin@aerobook.local", "AeroAdminPass#2030");
  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  auto carol = auth.signIn("carol@aerobook.local", "AeroDemoPass#2030");
  ASSERT_TRUE(admin_sess.ok() && alice.ok() && bob.ok() && carol.ok());

  // 1. Confirmed multi-leg booking on AB102 + AB103 (INR 4,300)
  uint64_t ab101_id = findFlightId("AB101");
  uint64_t ab102_id = findFlightId("AB102");
  uint64_t ab103_id = findFlightId("AB103");
  uint64_t ab999_id = findFlightId("AB999");

  auto ml_h = booking.holdItinerary(*alice.value, {{{ab102_id, {"1A"}}, {ab103_id, {"1A"}}},
                                                   {"Alice Sharma"}, Money::fromRupees(4300), "rep-ml"});
  ASSERT_TRUE(ml_h.ok());
  ASSERT_TRUE(booking.confirmBooking(*alice.value, {ml_h.value->booking_id, "rep-ml-c", false}).ok());

  // 2. Confirmed direct booking on AB101 (INR 5,000) + unpaid HELD booking on AB101
  auto d_h = booking.holdItinerary(*carol.value, {{{ab101_id, {"1A"}}}, {"Carol Iyer"}, Money::fromRupees(5000), "rep-d"});
  ASSERT_TRUE(d_h.ok());
  ASSERT_TRUE(booking.confirmBooking(*carol.value, {d_h.value->booking_id, "rep-d-c", false}).ok());

  auto d_held = booking.holdItinerary(*alice.value, {{{ab101_id, {"1B"}}}, {"Alice Held"}, Money::fromRupees(5000), "rep-held"});
  ASSERT_TRUE(d_held.ok());

  // Check report before AB999 cancellation:
  // Multi-leg BLR->BOM->DEL counted ONCE under BLR->DEL!
  // Seeded SOLDO1 on AB999 is BLR->HYD (INR 19,200).
  auto rep1 = admin.getOperationalReport(*admin_sess.value, CivilDate{2030, 1, 10});
  ASSERT_TRUE(rep1.ok()) << rep1.message;
  // Find AB101 occupancy: booked = 1 (excludes d_held!), held = 1
  bool checked_ab101 = false;
  for (const auto& f : rep1.value->flights) {
    if (f.flight_number == "AB101") {
      EXPECT_EQ(f.booked_seats, 1U);
      EXPECT_EQ(f.held_seats, 1U);
      checked_ab101 = true;
    }
  }
  EXPECT_TRUE(checked_ab101);
  // BLR -> DEL gross charges = 4,300 + 5,000 = 9,300 (never 2*4,300!)
  bool checked_blr_del = false;
  for (const auto& r : rep1.value->routes) {
    if (r.origin == "BLR" && r.destination == "DEL") {
      EXPECT_EQ(r.gross_charges.paise, 930000);
      EXPECT_EQ(r.net_revenue.paise, 930000);
      checked_blr_del = true;
    }
  }
  EXPECT_TRUE(checked_blr_del);

  // Flight manifest for AB101 lists only confirmed Carol (1A), not held Alice (1B)
  auto manifest = admin.getFlightManifest(*admin_sess.value, ab101_id);
  ASSERT_TRUE(manifest.ok());
  ASSERT_EQ(manifest.value->size(), 1U);
  EXPECT_EQ((*manifest.value)[0].seat_no, "1A");
  EXPECT_EQ((*manifest.value)[0].passenger_name, "Carol Iyer");

  // 3. Join waitlist on full AB999, then admin cancels AB999:
  //    Full refund of SOLDO1 (INR 19,200) issued once, waitlist cancelled without promotion.
  ASSERT_TRUE(waitlist.joinWaitlist(*alice.value, ab999_id).ok());
  ASSERT_TRUE(waitlist.joinWaitlist(*carol.value, ab999_id).ok());

  // Passenger cannot cancel flight
  EXPECT_EQ(admin.cancelFlight(*alice.value, ab999_id).code, ErrorCode::UNAUTHORIZED);

  auto fc = admin.cancelFlight(*admin_sess.value, ab999_id);
  ASSERT_TRUE(fc.ok()) << fc.message;
  EXPECT_EQ(fc.value->cancelled_confirmed_bookings, 1U);
  EXPECT_EQ(fc.value->cancelled_waitlist_entries, 2U);
  EXPECT_EQ(fc.value->total_refunded.paise, 1920000);

  auto alice_wl = waitlist.listMyWaitlist(*alice.value);
  ASSERT_TRUE(alice_wl.ok());
  EXPECT_EQ((*alice_wl.value)[0].state, WaitlistState::CANCELLED);

  // New hold on cancelled AB999 fails
  EXPECT_EQ(booking.holdItinerary(*alice.value, {{{ab999_id, {"1A"}}}, {"Alice"}, std::nullopt, "after-cancel"}).code,
            ErrorCode::CONFLICT);

  auto conn = DbConnection::connect(cfg_);
  auto inv = HealthCheck::verifyInvariants(*conn);
  EXPECT_TRUE(inv.healthy) << (inv.violations.empty() ? "" : inv.violations[0]);
}
