#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <numeric>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <sodium.h>

#include "algorithms/route_planner.hpp"
#include "domain/policies.hpp"
#include "domain/time.hpp"
#include "domain/types.hpp"

#ifdef AEROBOOK_HAS_MYSQL
#include "db/db_config.hpp"
#include "db/health_check.hpp"
#include "db/migration_runner.hpp"
#include "db/mysql_client.hpp"
#include "db/mysql_transaction_runner.hpp"
#include "db/race_harness.hpp"
#include "db/seed_runner.hpp"
#include "services/auth_service.hpp"
#include "services/booking_service.hpp"
#endif

namespace {

using namespace aerobook::domain;
using namespace aerobook::algorithms;

struct LatencyStats {
  size_t count = 0;
  double min_ms = 0.0;
  double median_ms = 0.0;
  double p95_ms = 0.0;
  double max_ms = 0.0;
  double mean_ms = 0.0;
};

LatencyStats computeStats(std::vector<double> samples) {
  LatencyStats s;
  if (samples.empty()) return s;
  std::sort(samples.begin(), samples.end());
  s.count = samples.size();
  s.min_ms = samples.front();
  s.max_ms = samples.back();
  s.mean_ms = std::accumulate(samples.begin(), samples.end(), 0.0) / static_cast<double>(samples.size());
  size_t mid = samples.size() / 2;
  if (samples.size() % 2 == 0) {
    s.median_ms = 0.5 * (samples[mid - 1] + samples[mid]);
  } else {
    s.median_ms = samples[mid];
  }
  size_t p95_idx = static_cast<size_t>(0.95 * static_cast<double>(samples.size() - 1));
  s.p95_ms = samples[p95_idx];
  return s;
}

std::vector<Airport> generateAirports(size_t count) {
  std::vector<Airport> out;
  out.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    std::string code = "X";
    code.push_back(static_cast<char>('A' + (i / 26)));
    code.push_back(static_cast<char>('A' + (i % 26)));
    out.push_back(Airport{code, "Benchmark Airport " + code, "City " + code, "Asia/Kolkata", 330});
  }
  return out;
}

std::vector<Flight> generateFlights(const std::vector<Airport>& airports, size_t count, uint32_t seed) {
  std::mt19937 rng(seed);
  std::vector<Flight> flights;
  flights.reserve(count);
  Timestamp base = *Timestamp::fromLocalDateTime({2030, 1, 10}, 0, 0, 0, 330);
  for (size_t i = 0; i < count; ++i) {
    size_t o = rng() % airports.size();
    size_t d = rng() % airports.size();
    if (o == d) d = (o + 1) % airports.size();
    int dep_offset_min = static_cast<int>(rng() % (48 * 60));
    int dur_min = 60 + static_cast<int>(rng() % 180);

    Flight f;
    f.id = static_cast<uint64_t>(i + 1);
    f.flight_number = "BM" + std::to_string(1000 + i);
    f.aircraft_id = 1;
    f.origin = airports[o].code;
    f.destination = airports[d].code;
    f.departure_utc = base.addSeconds(dep_offset_min * 60LL);
    f.arrival_utc = f.departure_utc.addSeconds(dur_min * 60LL);
    f.base_fare = Money::fromRupees(1500 + static_cast<int64_t>((rng() % 60) * 100));
    f.status = FlightStatus::SCHEDULED;
    f.total_capacity = 6;
    f.free_seats = 6;
    f.booked_seats = 0;
    flights.push_back(std::move(f));
  }
  return flights;
}

void printStats(const std::string& name, const LatencyStats& st) {
  std::cout << "  " << name << ": n=" << st.count
            << " min=" << std::fixed << std::setprecision(2) << st.min_ms << "ms"
            << " median=" << st.median_ms << "ms"
            << " p95=" << st.p95_ms << "ms"
            << " mean=" << st.mean_ms << "ms"
            << " max=" << st.max_ms << "ms\n";
}

}  // namespace

int main(int argc, char** argv) {
  bool with_db = false;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--with-db") with_db = true;
  }
  (void)with_db;

  constexpr uint32_t kSeed = 20300110;
  constexpr size_t kAirports = 50;
  constexpr size_t kFlights = 5000;

  std::cout << "=== AeroBook Benchmark ===\n"
            << "Seed: " << kSeed << "\n"
            << "Dataset: " << kAirports << " airports, " << kFlights << " departures\n"
            << "Build Type: " << AEROBOOK_BUILD_TYPE << "\n"
            << "Compiler: " << __VERSION__ << "\n"
            << "Hardware Concurrency: " << std::thread::hardware_concurrency() << " threads\n"
            << "libsodium: " << sodium_version_string() << "\n";

  auto airports_vec = generateAirports(kAirports);
  std::unordered_map<std::string, Airport> airport_map;
  for (const auto& a : airports_vec) airport_map[a.code] = a;
  auto flights = generateFlights(airports_vec, kFlights, kSeed);
  Timestamp test_clock = *Timestamp::fromLocalDateTime({2030, 1, 9}, 12, 0, 0, 330);

  // 1. Core RoutePlanner Benchmark (warmup + 200 samples)
  std::mt19937 qrng(kSeed + 1);
  for (int w = 0; w < 20; ++w) {
    size_t o = qrng() % kAirports;
    size_t d = (o + 1 + (qrng() % (kAirports - 1))) % kAirports;
    RoutePlanner::search(flights, airport_map,
                         {airports_vec[o].code, airports_vec[d].code, {2030, 1, 10}, 0, 0, 1, 2, std::nullopt, SearchRanking::CHEAPEST},
                         test_clock);
  }
  std::vector<double> route_latencies;
  route_latencies.reserve(200);
  size_t route_found = 0;
  for (int s = 0; s < 200; ++s) {
    size_t o = qrng() % kAirports;
    size_t d = (o + 1 + (qrng() % (kAirports - 1))) % kAirports;
    auto t0 = std::chrono::steady_clock::now();
    auto r = RoutePlanner::search(flights, airport_map,
                                  {airports_vec[o].code, airports_vec[d].code, {2030, 1, 10}, 0, 0, 1, 2, std::nullopt, SearchRanking::CHEAPEST},
                                  test_clock);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    route_latencies.push_back(ms);
    if (r.ok() && !r.value->options.empty()) ++route_found;
  }
  auto route_stats = computeStats(route_latencies);
  std::cout << "\n[Core RoutePlanner (200 queries, max_stops=2, found=" << route_found << ")]\n";
  printStats("Route Search", route_stats);

#ifdef AEROBOOK_HAS_MYSQL
  if (with_db) {
    using namespace aerobook::db;
    using namespace aerobook::services;

    DbConfig cfg = DbConfig::fromEnv(".env", true);
    auto conn = DbConnection::connect(cfg);
    std::cout << "MySQL Server: " << conn->serverVersion() << "\n";

    MigrationRunner::applyDirectory(*conn, MigrationRunner::resolveMigrationsDir());
    SeedRunner::resetTestDatabase(*conn, cfg.test_database);
    SeedRunner::seedCleanSchedule(*conn, true);

    // Seed 50 airports + 5,000 departures + 30,000 seats in disposable test DB
    std::vector<uint64_t> db_flight_ids;
    db_flight_ids.reserve(kFlights);
    {
      TransactionGuard tx(*conn);
      for (const auto& ap : airports_vec) {
        auto st = conn->prepare(
            "INSERT IGNORE INTO airports (code, name, city, timezone, utc_offset_minutes) VALUES (?, ?, ?, ?, ?)");
        st.bindString(0, ap.code);
        st.bindString(1, ap.name);
        st.bindString(2, ap.city);
        st.bindString(3, ap.timezone);
        st.bindInt32(4, ap.utc_offset_minutes);
        st.execute();
      }
      auto ac_st = conn->prepare("SELECT id FROM aircraft WHERE model_code = 'TEST-6'");
      ac_st.executeQuery();
      ac_st.nextRow();
      uint64_t test6_id = ac_st.getUInt64(0);

      for (const auto& f : flights) {
        auto fst = conn->prepare(
            "INSERT INTO flights (flight_number, aircraft_id, origin, destination, departure_utc, arrival_utc, base_fare_paise, status, created_at, updated_at) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, 'SCHEDULED', UTC_TIMESTAMP(6), UTC_TIMESTAMP(6))");
        fst.bindString(0, f.flight_number);
        fst.bindUInt64(1, test6_id);
        fst.bindString(2, f.origin);
        fst.bindString(3, f.destination);
        fst.bindTimestamp(4, f.departure_utc);
        fst.bindTimestamp(5, f.arrival_utc);
        fst.bindInt64(6, f.base_fare.paise);
        fst.execute();
        db_flight_ids.push_back(fst.lastInsertId());
      }

      // Batch insert 6 seats per flight in chunks of 100 flights (600 seat rows per statement)
      const std::vector<std::string> seats6 = {"1A", "1B", "2A", "2B", "3A", "3B"};
      for (size_t offset = 0; offset < db_flight_ids.size(); offset += 100) {
        size_t chunk = std::min<size_t>(100, db_flight_ids.size() - offset);
        std::string sql = "INSERT INTO seats (flight_id, seat_no, state, booking_id, expires_at) VALUES ";
        for (size_t i = 0; i < chunk; ++i) {
          for (size_t s = 0; s < 6; ++s) {
            if (i > 0 || s > 0) sql += ",";
            sql += "(?, ?, 'FREE', NULL, NULL)";
          }
        }
        auto sst = conn->prepare(sql);
        size_t idx = 0;
        for (size_t i = 0; i < chunk; ++i) {
          for (const auto& sn : seats6) {
            sst.bindUInt64(idx++, db_flight_ids[offset + i]);
            sst.bindString(idx++, sn);
          }
        }
        sst.execute();
      }
      tx.commit();
    }

    // Print EXPLAIN plans against the 5,000-flight dataset
    std::cout << "\n[EXPLAIN Plans on 5,000-Departure Dataset]\n";
    auto runExplain = [&](const std::string& label, const std::string& sql) {
      auto st = conn->prepare("EXPLAIN " + sql);
      st.executeQuery();
      if (st.nextRow()) {
        std::cout << "  " << label << " -> type=" << st.getString(4)
                  << " key=" << (st.isNull(6) ? "NULL" : st.getString(6))
                  << " rows=" << st.getString(9)
                  << " Extra=" << (st.isNull(11) ? "" : st.getString(11)) << "\n";
      }
    };
    runExplain("flights(origin,dep) WITH INDEX",
               "SELECT id FROM flights WHERE origin='XAA' AND departure_utc >= '2030-01-10 00:00:00'");
    runExplain("flights(origin,dep) IGNORE INDEX",
               "SELECT id FROM flights IGNORE INDEX (idx_flights_origin_dep) WHERE origin='XAA' AND departure_utc >= '2030-01-10 00:00:00'");
    runExplain("seats(flight_id,state) WITH INDEX",
               "SELECT seat_no FROM seats WHERE flight_id=" + std::to_string(db_flight_ids[0]) + " AND state='FREE'");
    runExplain("bookings(user_id,created_at) WITH INDEX",
               "SELECT id FROM bookings WHERE user_id=1 ORDER BY created_at DESC");
    runExplain("waitlist(flight_id,state,joined_at,id) WITH INDEX",
               "SELECT id FROM waitlist WHERE flight_id=" + std::to_string(db_flight_ids[0]) + " AND state='WAITING' ORDER BY joined_at ASC, id ASC");

    RuntimeClockConfig clk{Timestamp::parseIsoOrSqlUtc("2029-12-31T18:30:00Z"), "development"};
    MySqlTransactionRunner runner(cfg);
    AuthService auth(runner);
    BookingService booking(runner, clk);
    auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
    auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");

    // Warmup 10 bookings
    for (int w = 0; w < 10; ++w) {
      auto h = booking.holdItinerary(*alice.value, {{{db_flight_ids[w], {"1A"}}}, {"Warmup"}, std::nullopt, "wu-h-" + std::to_string(w)});
      if (h.ok()) booking.confirmBooking(*alice.value, {h.value->booking_id, "wu-c-" + std::to_string(w), false});
    }

    // Disjoint concurrent bookings: 16 threads, 80 distinct flights -> 80 successful Hold+Confirms
    std::vector<double> success_lat;
    std::mutex mu;
    std::vector<std::thread> workers;
    constexpr int kWorkers = 16;
    constexpr int kTasksPerWorker = 5;
    for (int t = 0; t < kWorkers; ++t) {
      workers.emplace_back([&, t]() {
        MySqlTransactionRunner r(cfg);
        BookingService b(r, clk);
        for (int k = 0; k < kTasksPerWorker; ++k) {
          size_t fidx = 20 + static_cast<size_t>(t * kTasksPerWorker + k);
          std::string key = "bench-ok-" + std::to_string(fidx);
          auto t0 = std::chrono::steady_clock::now();
          auto h = b.holdItinerary(*alice.value, {{{db_flight_ids[fidx], {"1A"}}}, {"Bench Pax"}, std::nullopt, key + "-h"});
          bool ok = h.ok();
          if (ok) {
            auto c = b.confirmBooking(*alice.value, {h.value->booking_id, key + "-c", false});
            ok = c.ok();
          }
          double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
          if (ok) {
            std::lock_guard<std::mutex> lk(mu);
            success_lat.push_back(ms);
          }
        }
      });
    }
    for (auto& w : workers) w.join();

    // Conflict benchmark: 100 threads racing for 1 seat on db_flight_ids[200]
    std::vector<AuthSession> racers;
    racers.reserve(100);
    for (int i = 0; i < 100; ++i) racers.push_back(i % 2 == 0 ? *alice.value : *bob.value);
    auto race = RaceHarness::runLastSeatRace(cfg, clk, db_flight_ids[200], "1A", racers);

    std::vector<double> all_success = success_lat;
    all_success.insert(all_success.end(), race.success_latencies_ms.begin(), race.success_latencies_ms.end());
    auto ok_stats = computeStats(all_success);
    auto conf_stats = computeStats(race.conflict_latencies_ms);

    std::cout << "\n[MySQL Concurrent Booking Latencies (16-thread disjoint + 100-thread race)]\n";
    printStats("Successful Hold+Confirm", ok_stats);
    printStats("Conflict Rejection", conf_stats);
    std::cout << "  Race check: confirmed=" << race.confirmed_count
              << " conflicts=" << race.business_conflict_count
              << " transport_errors=" << race.transport_or_setup_errors << "\n";

    auto inv = HealthCheck::verifyInvariants(*conn);
    std::cout << "  DB Invariants Healthy: " << (inv.healthy ? "YES" : "NO") << "\n";

    // Retain raw measurements JSON
    std::ofstream out("benchmarks/results/latest_benchmark.json");
    if (out.is_open()) {
      out << "{\n"
          << "  \"seed\": " << kSeed << ",\n"
          << "  \"airports\": " << kAirports << ",\n"
          << "  \"flights\": " << kFlights << ",\n"
          << "  \"build_type\": \"" << AEROBOOK_BUILD_TYPE << "\",\n"
          << "  \"mysql_version\": \"" << conn->serverVersion() << "\",\n"
          << "  \"route_search_median_ms\": " << route_stats.median_ms << ",\n"
          << "  \"route_search_p95_ms\": " << route_stats.p95_ms << ",\n"
          << "  \"booking_success_n\": " << ok_stats.count << ",\n"
          << "  \"booking_success_median_ms\": " << ok_stats.median_ms << ",\n"
          << "  \"booking_success_p95_ms\": " << ok_stats.p95_ms << ",\n"
          << "  \"booking_conflict_n\": " << conf_stats.count << ",\n"
          << "  \"booking_conflict_median_ms\": " << conf_stats.median_ms << ",\n"
          << "  \"booking_conflict_p95_ms\": " << conf_stats.p95_ms << ",\n"
          << "  \"race_transport_errors\": " << race.transport_or_setup_errors << "\n"
          << "}\n";
    }
  }
#endif

  return 0;
}
