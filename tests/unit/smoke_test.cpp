#include <gtest/gtest.h>

#include "domain/money.hpp"
#include "domain/policies.hpp"
#include "domain/time.hpp"

using namespace aerobook::domain;

TEST(StageASmokeTest, MoneyFormattingAndRounding) {
  EXPECT_EQ(Money::fromRupees(4300).formatInr(), "INR 4,300");
  EXPECT_EQ(Money::fromPaise(430050).formatInr(), "INR 4,300.50");
  EXPECT_EQ(Money::fromPaise(105).multiplyBpsHalfUp(11000).paise, 116);
  EXPECT_EQ(Money::fromPaise(104).multiplyBpsHalfUp(11000).paise, 114);
}

TEST(StageASmokeTest, TimeConversionIstToUtc) {
  CivilDate d{2030, 1, 10};
  auto ts = Timestamp::fromLocalDateTime(d, 6, 0, 0, 330);
  ASSERT_TRUE(ts.has_value());
  EXPECT_EQ(ts->toIsoUtc(), "2030-01-10T00:30:00Z");
  EXPECT_EQ(ts->formatLocalHm(330), "06:00");
  EXPECT_EQ(ts->toLocalDate(330), d);
}

TEST(StageASmokeTest, PricingAndRefundSmoke) {
  auto unit = PricingPolicy::segmentUnitFare(Money::fromRupees(5000), 3, 10);
  ASSERT_TRUE(unit.ok());
  EXPECT_EQ(unit.value->paise, 550000);

  auto dep = *Timestamp::parseIsoOrSqlUtc("2030-01-10T06:00:00Z");
  auto cancel24 = *Timestamp::parseIsoOrSqlUtc("2030-01-09T06:00:00Z");
  auto ref = RefundPolicy::calculateRefund(Money::fromRupees(4300), cancel24, dep);
  ASSERT_TRUE(ref.ok());
  EXPECT_EQ(ref.value->paise, 322500);
}
