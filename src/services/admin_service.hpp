#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "domain/money.hpp"
#include "domain/time.hpp"
#include "domain/types.hpp"
#include "services/auth_service.hpp"
#include "services/clock_service.hpp"
#include "services/repositories.hpp"

namespace aerobook::services {

struct ScheduleFlightInput {
  std::string flight_number;
  std::string aircraft_model;
  std::string origin;
  std::string destination;
  domain::Timestamp departure_utc;
  domain::Timestamp arrival_utc;
  domain::Money base_fare;
};

struct FlightCancelSummary {
  uint64_t flight_id = 0;
  size_t cancelled_confirmed_bookings = 0;
  size_t released_held_bookings = 0;
  size_t cancelled_waitlist_entries = 0;
  domain::Money total_refunded;
};

class AdminService {
 public:
  AdminService(ITransactionRunner& tx_runner, RuntimeClockConfig clock_cfg,
               const domain::IClock* test_clock = nullptr);

  domain::VoidResult upsertAirport(const AuthSession& actor, const domain::Airport& airport);
  domain::Result<uint64_t> createAircraft(const AuthSession& actor, const domain::Aircraft& aircraft);
  domain::Result<uint64_t> scheduleFlight(const AuthSession& actor, const ScheduleFlightInput& input);

  domain::VoidResult changeFlightFare(const AuthSession& actor, uint64_t flight_id,
                                      domain::Money new_base_fare);

  domain::Result<FlightCancelSummary> cancelFlight(const AuthSession& actor, uint64_t flight_id);

  domain::Result<OperationalReport> getOperationalReport(
      const AuthSession& actor, const std::optional<domain::CivilDate>& date_filter = std::nullopt);

  domain::Result<std::vector<ManifestEntry>> getFlightManifest(const AuthSession& actor, uint64_t flight_id);

 private:
  ITransactionRunner& tx_runner_;
  RuntimeClockConfig clock_cfg_;
  const domain::IClock* test_clock_ = nullptr;
};

}  // namespace aerobook::services
