#include <gtest/gtest.h>

#include <random>
#include <unordered_map>
#include <vector>

#include "algorithms/route_planner.hpp"
#include "domain/policies.hpp"

using namespace aerobook::algorithms;
using namespace aerobook::domain;

namespace {

std::unordered_map<std::string, Airport> makeIstAirports() {
  return {
      {"BLR", Airport{"BLR", "Bengaluru", "Bengaluru", "Asia/Kolkata", 330}},
      {"BOM", Airport{"BOM", "Mumbai", "Mumbai", "Asia/Kolkata", 330}},
      {"DEL", Airport{"DEL", "Delhi", "Delhi", "Asia/Kolkata", 330}},
      {"MAA", Airport{"MAA", "Chennai", "Chennai", "Asia/Kolkata", 330}},
      {"CCU", Airport{"CCU", "Kolkata", "Kolkata", "Asia/Kolkata", 330}},
      {"HYD", Airport{"HYD", "Hyderabad", "Hyderabad", "Asia/Kolkata", 330}},
  };
}

Flight makeFlight(uint64_t id, const std::string& no, const std::string& orig,
                  const std::string& dest, const CivilDate& dep_date,
                  int dep_h, int dep_m, const CivilDate& arr_date, int arr_h, int arr_m,
                  int64_t base_rupees, uint32_t cap = 180, uint32_t free = 180,
                  uint32_t booked = 0, FlightStatus st = FlightStatus::SCHEDULED) {
  Flight f;
  f.id = id;
  f.flight_number = no;
  f.aircraft_id = 1;
  f.origin = orig;
  f.destination = dest;
  f.departure_utc = *Timestamp::fromLocalDateTime(dep_date, dep_h, dep_m, 0, 330);
  f.arrival_utc = *Timestamp::fromLocalDateTime(arr_date, arr_h, arr_m, 0, 330);
  f.base_fare = Money::fromRupees(base_rupees);
  f.status = st;
  f.total_capacity = cap;
  f.free_seats = free;
  f.booked_seats = booked;
  return f;
}

std::vector<Flight> makeBriefSchedule() {
  CivilDate jan10{2030, 1, 10};
  return {
      makeFlight(1, "AB101", "BLR", "DEL", jan10, 6, 0, jan10, 8, 45, 5000),
      makeFlight(2, "AB102", "BLR", "BOM", jan10, 7, 0, jan10, 8, 30, 2500),
      makeFlight(3, "AB103", "BOM", "DEL", jan10, 10, 0, jan10, 12, 0, 1800),
      makeFlight(4, "AB104", "BOM", "DEL", jan10, 9, 0, jan10, 11, 0, 1000),
  };
}

}  // namespace

TEST(RoutePlannerTest, ExactBriefFixtureBlrToDel) {
  auto airports = makeIstAirports();
  auto flights = makeBriefSchedule();
  Timestamp clock_before = *Timestamp::fromLocalDateTime({2030, 1, 9}, 12, 0, 0, 330);

  SearchQuery q;
  q.origin = "BLR";
  q.destination = "DEL";
  q.departure_local_date = {2030, 1, 10};
  q.earliest_local_hour = 5;
  q.earliest_local_minute = 30;
  q.party_size = 1;
  q.max_stops = 1;
  q.ranking = SearchRanking::CHEAPEST;

  auto res = RoutePlanner::search(flights, airports, q, clock_before);
  ASSERT_TRUE(res.ok()) << res.message;
  ASSERT_TRUE(res.value->cheapest.has_value());
  ASSERT_TRUE(res.value->earliest_arrival.has_value());
  ASSERT_TRUE(res.value->fewest_stops.has_value());

  // Cheapest is AB102 + AB103 = INR 4,300 (AB104 at 09:00 rejected because 30m < 45m).
  EXPECT_EQ(res.value->cheapest->total_fare.paise, 430000);
  ASSERT_EQ(res.value->cheapest->segments.size(), 2U);
  EXPECT_EQ(res.value->cheapest->segments[0].flight.flight_number, "AB102");
  EXPECT_EQ(res.value->cheapest->segments[1].flight.flight_number, "AB103");
  EXPECT_EQ(res.value->cheapest->segments[1].connection_wait_minutes, 90);

  // Earliest arrival & fewest stops = AB101 direct = INR 5,000
  EXPECT_EQ(res.value->earliest_arrival->segments.size(), 1U);
  EXPECT_EQ(res.value->earliest_arrival->segments[0].flight.flight_number, "AB101");
  EXPECT_EQ(res.value->fewest_stops->segments[0].flight.flight_number, "AB101");

  // Budget of INR 4,000 yields no feasible trip
  q.max_total_fare = Money::fromRupees(4000);
  auto capped = RoutePlanner::search(flights, airports, q, clock_before);
  ASSERT_TRUE(capped.ok());
  EXPECT_TRUE(capped.value->options.empty());
}

TEST(RoutePlannerTest, ConnectionBoundariesAndOvernightTransfer) {
  auto airports = makeIstAirports();
  CivilDate jan10{2030, 1, 10};
  CivilDate jan11{2030, 1, 11};
  Timestamp clock_before = *Timestamp::fromLocalDateTime({2030, 1, 9}, 10, 0, 0, 330);

  std::vector<Flight> flights = {
      makeFlight(10, "L1", "BLR", "BOM", jan10, 8, 0, jan10, 9, 0, 2000),
      makeFlight(11, "C44", "BOM", "DEL", jan10, 9, 44, jan10, 11, 30, 1000),  // 44 min -> reject
      makeFlight(12, "C45", "BOM", "DEL", jan10, 9, 45, jan10, 12, 0, 1500),   // 45 min -> accept
      makeFlight(13, "C361", "BOM", "DEL", jan10, 15, 1, jan10, 17, 0, 900),   // 6h01m -> reject
      // Overnight transfer
      makeFlight(20, "N1", "BLR", "MAA", jan10, 22, 0, jan10, 23, 10, 2200),
      makeFlight(21, "N2", "MAA", "CCU", jan11, 0, 30, jan11, 2, 45, 2400),
  };

  SearchQuery q{"BLR", "DEL", jan10, 0, 0, 1, 1, std::nullopt, SearchRanking::CHEAPEST};
  auto res = RoutePlanner::search(flights, airports, q, clock_before);
  ASSERT_TRUE(res.ok());
  ASSERT_EQ(res.value->options.size(), 1U);
  EXPECT_EQ(res.value->options[0].segments[1].flight.flight_number, "C45");
  EXPECT_EQ(res.value->options[0].segments[1].connection_wait_minutes, 45);

  SearchQuery q_night{"BLR", "CCU", jan10, 0, 0, 1, 1, std::nullopt, SearchRanking::CHEAPEST};
  auto night_res = RoutePlanner::search(flights, airports, q_night, clock_before);
  ASSERT_TRUE(night_res.ok());
  ASSERT_EQ(night_res.value->options.size(), 1U);
  EXPECT_EQ(night_res.value->options[0].total_fare.paise, 460000);
  EXPECT_EQ(night_res.value->options[0].segments[1].connection_wait_minutes, 80);
}

TEST(RoutePlannerTest, FareCapDoesNotHideFeasibleAlternatives) {
  auto airports = makeIstAirports();
  CivilDate jan10{2030, 1, 10};
  Timestamp clock_before = *Timestamp::fromLocalDateTime({2030, 1, 9}, 10, 0, 0, 330);

  // Direct flight is INR 5,000 (arrives earliest, 0 stops).
  // Connecting 1-stop arrives later via cheaper legs (INR 4,300).
  // Also another connecting path arrives earlier at BOM (08:00) for INR 3,500 + INR 1,500 = INR 5,000,
  // while slightly later BOM leg (08:30) is INR 2,000 + INR 1,500 = INR 3,500.
  std::vector<Flight> flights = {
      makeFlight(1, "DIRECT", "BLR", "DEL", jan10, 6, 0, jan10, 8, 30, 5000),
      makeFlight(2, "FAST_EXP", "BLR", "BOM", jan10, 6, 0, jan10, 7, 30, 3500),
      makeFlight(3, "SLOW_CHP", "BLR", "BOM", jan10, 6, 30, jan10, 8, 0, 2000),
      makeFlight(4, "ONWARD", "BOM", "DEL", jan10, 9, 0, jan10, 11, 0, 1500),
  };

  for (auto ranking : {SearchRanking::EARLIEST_ARRIVAL, SearchRanking::FEWEST_STOPS, SearchRanking::CHEAPEST}) {
    SearchQuery q{"BLR", "DEL", jan10, 0, 0, 1, 1, Money::fromRupees(4500), ranking};
    auto res = RoutePlanner::search(flights, airports, q, clock_before);
    ASSERT_TRUE(res.ok());
    ASSERT_FALSE(res.value->options.empty()) << "Cap must not hide SLOW_CHP + ONWARD";
    EXPECT_EQ(res.value->options.front().total_fare.paise, 350000);
    EXPECT_EQ(res.value->options.front().segments[0].flight.flight_number, "SLOW_CHP");
  }
}

TEST(RoutePlannerTest, RejectsInvalidEndpointsPastDatesAndSoldOutFlights) {
  auto airports = makeIstAirports();
  auto flights = makeBriefSchedule();
  Timestamp clock = *Timestamp::fromLocalDateTime({2030, 1, 10}, 5, 30, 0, 330);

  auto same = RoutePlanner::search(flights, airports, {"BLR", "BLR", {2030, 1, 10}, 0, 0, 1, 1, std::nullopt, SearchRanking::CHEAPEST}, clock);
  EXPECT_FALSE(same.ok());
  EXPECT_EQ(same.code, ErrorCode::INVALID_INPUT);

  auto unknown = RoutePlanner::search(flights, airports, {"BLR", "XYZ", {2030, 1, 10}, 0, 0, 1, 1, std::nullopt, SearchRanking::CHEAPEST}, clock);
  EXPECT_FALSE(unknown.ok());

  auto past = RoutePlanner::search(flights, airports, {"BLR", "DEL", {2030, 1, 9}, 0, 0, 1, 1, std::nullopt, SearchRanking::CHEAPEST}, clock);
  EXPECT_FALSE(past.ok());

  // Sold-out / cancelled exclusion
  flights[0].status = FlightStatus::CANCELLED;
  flights[1].free_seats = 1;
  auto party2 = RoutePlanner::search(flights, airports, {"BLR", "DEL", {2030, 1, 10}, 5, 30, 2, 1, std::nullopt, SearchRanking::CHEAPEST}, clock);
  ASSERT_TRUE(party2.ok());
  EXPECT_TRUE(party2.value->options.empty());
}

TEST(RoutePlannerTest, MatchesExhaustiveSearchOn200FixedSeedRandomSchedules) {
  auto airports = makeIstAirports();
  const std::vector<std::string> codes = {"BLR", "BOM", "DEL", "MAA", "CCU", "HYD"};
  CivilDate jan10{2030, 1, 10};
  Timestamp clock_before = *Timestamp::fromLocalDateTime({2030, 1, 9}, 10, 0, 0, 330);
  std::mt19937 rng(20300110);

  for (int trial = 0; trial < 200; ++trial) {
    std::vector<Flight> flights;
    int num_flights = 10 + (trial % 12);
    for (int i = 0; i < num_flights; ++i) {
      size_t o = rng() % codes.size();
      size_t d = rng() % codes.size();
      if (o == d) d = (o + 1) % codes.size();
      int dep_min_from_midnight = static_cast<int>(rng() % (30 * 60));  // spans Jan 10 and Jan 11 overnight
      int dur_min = 45 + static_cast<int>(rng() % 180);
      Timestamp dep = Timestamp::fromLocalDateTime(jan10, 0, 0, 0, 330)->addSeconds(dep_min_from_midnight * 60LL);
      Timestamp arr = dep.addSeconds(dur_min * 60LL);

      Flight f;
      f.id = static_cast<uint64_t>(i + 1);
      f.flight_number = "R" + std::to_string(i + 1);
      f.aircraft_id = 1;
      f.origin = codes[o];
      f.destination = codes[d];
      f.departure_utc = dep;
      f.arrival_utc = arr;
      f.base_fare = Money::fromRupees(500 + static_cast<int64_t>((rng() % 50) * 100));
      f.status = (rng() % 10 == 0) ? FlightStatus::CANCELLED : FlightStatus::SCHEDULED;
      f.total_capacity = 10;
      f.booked_seats = static_cast<uint32_t>(rng() % 10);
      f.free_seats = 10 - f.booked_seats;
      flights.push_back(f);
    }

    uint32_t max_stops = static_cast<uint32_t>(trial % 3);  // 0, 1, 2
    uint32_t party = 1 + static_cast<uint32_t>(trial % 2);
    std::optional<Money> cap;
    if (trial % 2 == 1) {
      cap = Money::fromRupees(4000 + (trial % 5) * 2000);
    }
    SearchRanking ranking = static_cast<SearchRanking>(trial % 3);

    SearchQuery q{"BLR", "DEL", jan10, 0, 0, party, max_stops, cap, ranking};
    auto opt = RoutePlanner::search(flights, airports, q, clock_before);
    auto exh = RoutePlanner::searchExhaustiveForTest(flights, airports, q, clock_before);
    ASSERT_TRUE(opt.ok() && exh.ok());

    ASSERT_EQ(opt.value->options.empty(), exh.value->options.empty()) << "Trial " << trial;
    if (!opt.value->options.empty()) {
      EXPECT_EQ(opt.value->options[0].total_fare, exh.value->options[0].total_fare) << "Trial " << trial;
      EXPECT_EQ(opt.value->options[0].arrival_utc, exh.value->options[0].arrival_utc) << "Trial " << trial;
      EXPECT_EQ(opt.value->options[0].legCount(), exh.value->options[0].legCount()) << "Trial " << trial;
      ASSERT_EQ(opt.value->options[0].segments.size(), exh.value->options[0].segments.size());
      for (size_t k = 0; k < opt.value->options[0].segments.size(); ++k) {
        EXPECT_EQ(opt.value->options[0].segments[k].flight.id,
                  exh.value->options[0].segments[k].flight.id)
            << "Trial " << trial;
      }
      EXPECT_EQ(opt.value->cheapest->total_fare, exh.value->cheapest->total_fare);
      EXPECT_EQ(opt.value->earliest_arrival->arrival_utc, exh.value->earliest_arrival->arrival_utc);
      EXPECT_EQ(opt.value->fewest_stops->legCount(), exh.value->fewest_stops->legCount());
    }
  }
}
