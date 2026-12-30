#include <gtest/gtest.h>

#include "domain/policies.hpp"
#include "in_memory_tx.hpp"
#include "services/admin_service.hpp"
#include "services/auth_service.hpp"
#include "services/booking_service.hpp"

using namespace aerobook::domain;
using namespace aerobook::services;
using namespace aerobook::test;

TEST(StageEPolicyTest, OccupancyBoundaryMultipliersAndErrors) {
  // Reject zero capacity & overbooking
  EXPECT_FALSE(PricingPolicy::multiplierBps(0, 0).ok());
  EXPECT_EQ(PricingPolicy::multiplierBps(0, 0).code, ErrorCode::INVALID_INPUT);
  EXPECT_FALSE(PricingPolicy::multiplierBps(11, 10).ok());
  EXPECT_EQ(PricingPolicy::multiplierBps(11, 10).code, ErrorCode::CONFLICT);
  EXPECT_FALSE(PricingPolicy::segmentUnitFare(Money::fromRupees(-1), 0, 10).ok());

  // Exact boundaries on capacity 100: 29/30, 59/60, 79/80, 89/90
  struct Case {
    uint32_t booked;
    uint32_t cap;
    int64_t expected_bps;
    int64_t expected_rupees_on_5000;
  };
  const Case cases[] = {
      {0, 100, 10000, 5000},
      {29, 100, 10000, 5000},
      {30, 100, 11000, 5500},
      {59, 100, 11000, 5500},
      {60, 100, 12500, 6250},
      {79, 100, 12500, 6250},
      {80, 100, 15000, 7500},
      {89, 100, 15000, 7500},
      {90, 100, 18000, 9000},
      {100, 100, 18000, 9000},
      // Non-divisible capacity 7
      {2, 7, 10000, 5000},  // 28.57% < 30%
      {3, 7, 11000, 5500},  // 42.85% -> 30..60%
      {4, 7, 11000, 5500},  // 57.14% -> 30..60%
      {5, 7, 12500, 6250},  // 71.42% -> 60..80%
      {6, 7, 15000, 7500},  // 85.71% -> 80..90%
      {7, 7, 18000, 9000},  // 100%   -> >=90%
  };

  for (const auto& c : cases) {
    auto bps = PricingPolicy::multiplierBps(c.booked, c.cap);
    ASSERT_TRUE(bps.ok());
    EXPECT_EQ(*bps.value, c.expected_bps) << "booked=" << c.booked << " cap=" << c.cap;
    auto fare = PricingPolicy::segmentUnitFare(Money::fromRupees(5000), c.booked, c.cap);
    ASSERT_TRUE(fare.ok());
    EXPECT_EQ(fare.value->paise, c.expected_rupees_on_5000 * 100);
  }
}

TEST(StageEPolicyTest, HalfUpPaiseRoundingPerSegment) {
  // 105 paise * 1.10 = 115.5 -> 116 paise
  EXPECT_EQ(PricingPolicy::segmentUnitFare(Money::fromPaise(105), 3, 10).value->paise, 116);
  // 104 paise * 1.10 = 114.4 -> 114 paise
  EXPECT_EQ(PricingPolicy::segmentUnitFare(Money::fromPaise(104), 3, 10).value->paise, 114);
  // 334 paise * 1.25 = 417.5 -> 418 paise
  EXPECT_EQ(PricingPolicy::segmentUnitFare(Money::fromPaise(334), 6, 10).value->paise, 418);
  // 333 paise * 1.25 = 416.25 -> 416 paise
  EXPECT_EQ(PricingPolicy::segmentUnitFare(Money::fromPaise(333), 6, 10).value->paise, 416);

  // Party total multiplies per-passenger summed rounded segments
  Money total = PricingPolicy::partyTotal({Money::fromPaise(116), Money::fromPaise(418)}, 3);
  EXPECT_EQ(total.paise, (116 + 418) * 3);
}

TEST(StageEPolicyTest, RefundTiersAndExactSecondBoundaries) {
  Timestamp dep = *Timestamp::parseIsoOrSqlUtc("2030-01-10T06:00:00Z");

  EXPECT_EQ(*RefundPolicy::refundBps(dep.addSeconds(-(48 * 3600 + 1)), dep).value, 9000);
  EXPECT_EQ(*RefundPolicy::refundBps(dep.addSeconds(-(48 * 3600)), dep).value, 7500);
  EXPECT_EQ(*RefundPolicy::refundBps(dep.addSeconds(-(24 * 3600)), dep).value, 7500);
  EXPECT_EQ(*RefundPolicy::refundBps(dep.addSeconds(-(24 * 3600 - 1)), dep).value, 5000);
  EXPECT_EQ(*RefundPolicy::refundBps(dep.addSeconds(-(6 * 3600)), dep).value, 5000);
  EXPECT_EQ(*RefundPolicy::refundBps(dep.addSeconds(-(6 * 3600 - 1)), dep).value, 0);
  EXPECT_EQ(*RefundPolicy::refundBps(dep.addSeconds(-1), dep).value, 0);

  // At or after departure is rejected
  EXPECT_FALSE(RefundPolicy::refundBps(dep, dep).ok());
  EXPECT_FALSE(RefundPolicy::refundBps(dep.addSeconds(1), dep).ok());

  // Exact brief example: INR 4,300 cancelled at 24h -> INR 3,225
  auto ref = RefundPolicy::calculateRefund(Money::fromRupees(4300), dep.addSeconds(-(24 * 3600)), dep);
  ASSERT_TRUE(ref.ok());
  EXPECT_EQ(ref.value->paise, 322500);
}

TEST(StageEPolicyTest, AdminAuthorizationAndMissingDataChecks) {
  InMemoryStore store;
  InMemoryTransactionRunner runner(store);
  AuthService auth(runner);
  RuntimeClockConfig clk{Timestamp::parseIsoOrSqlUtc("2029-12-31T18:30:00Z"), "development"};
  AdminService admin(runner, clk);
  BookingService booking(runner, clk);

  auto pax = auth.registerPassenger("pax@aerobook.local", "Pax User", "StrongPass#123");
  ASSERT_TRUE(pax.ok());

  // Passenger cannot perform any admin action
  EXPECT_EQ(admin.upsertAirport(*pax.value, {"BLR", "Blr", "Blr", "Asia/Kolkata", 330}).code,
            ErrorCode::UNAUTHORIZED);
  EXPECT_EQ(admin.createAircraft(*pax.value, {0, "A320", "Desc", 30, "ABCDEF", 180}).code,
            ErrorCode::UNAUTHORIZED);
  EXPECT_EQ(admin.scheduleFlight(*pax.value, {"AB1", "A320", "BLR", "DEL", {}, {}, Money::fromRupees(1000)}).code,
            ErrorCode::UNAUTHORIZED);
  EXPECT_EQ(admin.changeFlightFare(*pax.value, 1, Money::fromRupees(2000)).code,
            ErrorCode::UNAUTHORIZED);
  EXPECT_EQ(admin.cancelFlight(*pax.value, 1).code, ErrorCode::UNAUTHORIZED);
  EXPECT_EQ(admin.getOperationalReport(*pax.value).code, ErrorCode::UNAUTHORIZED);
  EXPECT_EQ(admin.getFlightManifest(*pax.value, 1).code, ErrorCode::UNAUTHORIZED);

  // Missing booking / flight checks
  EXPECT_EQ(booking.getSeatMap(9999).code, ErrorCode::NOT_FOUND);
  EXPECT_EQ(booking.getReceipt(*pax.value, 9999).code, ErrorCode::NOT_FOUND);
  EXPECT_EQ(booking.getReceiptByPnr(*pax.value, "ZZZZZZ").code, ErrorCode::NOT_FOUND);
}
