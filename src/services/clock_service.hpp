#pragma once

#include <optional>
#include <string>

#include "domain/time.hpp"
#include "domain/types.hpp"
#include "services/repositories.hpp"

namespace aerobook::services {

struct RuntimeClockConfig {
  std::optional<domain::Timestamp> demo_clock_utc;
  std::string environment = "development";
};

class EffectiveClock {
 public:
  // Resolves current operational UTC timestamp for schedule checks and refunds.
  // Refuses demo clock overrides if the database is not explicitly flagged demo-capable or env is production.
  static domain::Result<domain::Timestamp> nowUtc(
      ITransactionContext& tx,
      const RuntimeClockConfig& cfg,
      const domain::IClock* test_clock = nullptr);
};

}  // namespace aerobook::services
