#pragma once

#include <cstdint>
#include <vector>

#include "domain/types.hpp"
#include "services/auth_service.hpp"
#include "services/clock_service.hpp"
#include "services/repositories.hpp"

namespace aerobook::services {

class WaitlistService {
 public:
  WaitlistService(ITransactionRunner& tx_runner, RuntimeClockConfig clock_cfg,
                  const domain::IClock* test_clock = nullptr);

  domain::Result<domain::WaitlistEntry> joinWaitlist(const AuthSession& actor, uint64_t flight_id);
  domain::Result<std::vector<domain::WaitlistEntry>> listMyWaitlist(const AuthSession& actor);
  domain::Result<std::vector<domain::WaitlistEntry>> listFlightWaitlist(const AuthSession& actor, uint64_t flight_id);

 private:
  ITransactionRunner& tx_runner_;
  RuntimeClockConfig clock_cfg_;
  const domain::IClock* test_clock_ = nullptr;
};

}  // namespace aerobook::services
