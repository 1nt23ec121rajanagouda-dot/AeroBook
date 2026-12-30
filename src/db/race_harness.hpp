#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "db/db_config.hpp"
#include "services/auth_service.hpp"
#include "services/clock_service.hpp"

namespace aerobook::db {

struct LastSeatRaceReport {
  uint32_t total_clients = 0;
  uint32_t confirmed_count = 0;
  uint32_t business_conflict_count = 0;
  uint32_t transport_or_setup_errors = 0;
  std::string winning_pnr;
  uint64_t winning_user_id = 0;
  uint64_t active_allocations_for_seat = 0;
  uint64_t booked_rows_for_seat = 0;
  uint64_t successful_charges_for_seat = 0;
  double elapsed_ms = 0.0;
  std::vector<double> success_latencies_ms;
  std::vector<double> conflict_latencies_ms;
  std::vector<std::string> error_samples;
};

class RaceHarness {
 public:
  // Races `num_clients` independent threads (with separate DB sessions) behind a std::condition_variable
  // start gate for a single unheld seat on `flight_id`.
  static LastSeatRaceReport runLastSeatRace(
      const DbConfig& cfg,
      const services::RuntimeClockConfig& clock_cfg,
      uint64_t flight_id,
      const std::string& target_seat_no,
      const std::vector<services::AuthSession>& clients);
};

}  // namespace aerobook::db
