#include <gtest/gtest.h>

#include "domain/policies.hpp"
#include "in_memory_tx.hpp"
#include "services/admin_service.hpp"
#include "services/auth_service.hpp"
#include "services/booking_service.hpp"
#include "services/clock_service.hpp"

using namespace aerobook::domain;
using namespace aerobook::services;
using namespace aerobook::test;

TEST(StageBUnitTest, RegisterAndSignInWithArgon2id) {
  InMemoryStore store;
  InMemoryTransactionRunner runner(store);
  AuthService auth(runner);

  auto reg = auth.registerPassenger("  Alice.Test@Example.COM ", "Alice Test", "StrongPass#123");
  ASSERT_TRUE(reg.ok()) << reg.message;
  EXPECT_EQ(reg.value->email, "alice.test@example.com");
  EXPECT_EQ(reg.value->role, UserRole::PASSENGER);

  // Stored password must never be plaintext.
  const auto& stored_user = store.users.at(reg.value->user_id);
  EXPECT_NE(stored_user.password_hash, "StrongPass#123");
  EXPECT_EQ(stored_user.password_hash.rfind("$argon2", 0), 0U);

  // Duplicate email (case-insensitive) fails.
  auto dup = auth.registerPassenger("alice.test@example.com", "Alice Duplicate", "StrongPass#123");
  EXPECT_FALSE(dup.ok());
  EXPECT_EQ(dup.code, ErrorCode::CONFLICT);

  // Weak password rejected.
  auto weak = auth.registerPassenger("bob@example.com", "Bob", "short");
  EXPECT_FALSE(weak.ok());
  EXPECT_EQ(weak.code, ErrorCode::INVALID_INPUT);

  // Sign-in succeeds with right password, fails with wrong password.
  auto ok_login = auth.signIn("ALICE.TEST@EXAMPLE.COM", "StrongPass#123");
  ASSERT_TRUE(ok_login.ok());
  EXPECT_EQ(ok_login.value->user_id, reg.value->user_id);

  auto bad_login = auth.signIn("alice.test@example.com", "WrongPassword");
  EXPECT_FALSE(bad_login.ok());
  EXPECT_EQ(bad_login.code, ErrorCode::UNAUTHORIZED);
}

TEST(StageBUnitTest, DemoClockForbiddenOnOrdinaryAndProductionDatabases) {
  InMemoryStore store;
  InMemoryTransactionContext tx(store);

  RuntimeClockConfig cfg;
  cfg.demo_clock_utc = Timestamp::parseIsoOrSqlUtc("2029-12-31T18:30:00Z");

  // Allowed when demo_clock_allowed=true and non-production
  store.demo_clock_allowed = true;
  cfg.environment = "development";
  auto ok = EffectiveClock::nowUtc(tx, cfg);
  ASSERT_TRUE(ok.ok());
  EXPECT_EQ(*ok.value, *cfg.demo_clock_utc);

  // Forbidden when database disables demo clock
  store.demo_clock_allowed = false;
  auto blocked_db = EffectiveClock::nowUtc(tx, cfg);
  EXPECT_FALSE(blocked_db.ok());
  EXPECT_EQ(blocked_db.code, ErrorCode::DEMO_CLOCK_FORBIDDEN);

  // Forbidden in production even if setting were true
  store.demo_clock_allowed = true;
  cfg.environment = "production";
  auto blocked_prod = EffectiveClock::nowUtc(tx, cfg);
  EXPECT_FALSE(blocked_prod.ok());
  EXPECT_EQ(blocked_prod.code, ErrorCode::DEMO_CLOCK_FORBIDDEN);
}

TEST(StageBUnitTest, QuoteChangeRequiresExplicitAcceptance) {
  InMemoryStore store;
  InMemoryTransactionRunner runner(store);
  AuthService auth(runner);
  RuntimeClockConfig clk{Timestamp::parseIsoOrSqlUtc("2029-12-31T18:30:00Z"), "development"};

  auto pax = auth.registerPassenger("pax@example.com", "Pax One", "Password#123");
  ASSERT_TRUE(pax.ok());

  store.airports["BLR"] = Airport{"BLR", "Bengaluru", "Bengaluru", "Asia/Kolkata", 330};
  store.airports["DEL"] = Airport{"DEL", "Delhi", "Delhi", "Asia/Kolkata", 330};
  store.aircraft["TEST-6"] = Aircraft{100, "TEST-6", "Test", 3, "AB", 6};

  Flight fl;
  fl.id = 1;
  fl.flight_number = "AB101";
  fl.aircraft_id = 100;
  fl.origin = "BLR";
  fl.destination = "DEL";
  fl.departure_utc = *Timestamp::parseIsoOrSqlUtc("2030-01-10T00:30:00Z");
  fl.arrival_utc = *Timestamp::parseIsoOrSqlUtc("2030-01-10T03:15:00Z");
  fl.base_fare = Money::fromRupees(5500);
  fl.status = FlightStatus::SCHEDULED;
  fl.total_capacity = 6;
  store.flights[1] = fl;
  for (const auto& sn : Validation::generateSeatNumbers(3, "AB")) {
    store.seats[{1, sn}] = Seat{1, sn, SeatState::FREE, std::nullopt, std::nullopt};
  }

  BookingService svc(runner, clk);
  HoldRequest req;
  req.legs = {{1, {"1A"}}};
  req.passenger_names = {"Pax One"};
  req.expected_total_fare = Money::fromRupees(5000);  // Stale search quote
  req.request_key = "hold-stale-quote";

  auto res = svc.holdItinerary(*pax.value, req);
  EXPECT_FALSE(res.ok());
  EXPECT_EQ(res.code, ErrorCode::QUOTE_CHANGED);
  ASSERT_TRUE(res.value.has_value());
  EXPECT_EQ(res.value->locked_total.paise, 550000);
  EXPECT_TRUE(store.bookings.empty());
  EXPECT_EQ(store.seats.at({1, "1A"}).state, SeatState::FREE);
}
