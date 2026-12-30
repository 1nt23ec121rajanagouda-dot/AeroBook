#include "services/clock_service.hpp"

namespace aerobook::services {

domain::Result<domain::Timestamp> EffectiveClock::nowUtc(
    ITransactionContext& tx,
    const RuntimeClockConfig& cfg,
    const domain::IClock* test_clock) {
  if (cfg.demo_clock_utc.has_value()) {
    if (cfg.environment == "production" || !tx.isDemoClockAllowed()) {
      return domain::Result<domain::Timestamp>::error(
          domain::ErrorCode::DEMO_CLOCK_FORBIDDEN,
          "Demo clock override is forbidden against ordinary or production databases");
    }
    return domain::Result<domain::Timestamp>::success(*cfg.demo_clock_utc);
  }
  if (test_clock != nullptr) {
    return domain::Result<domain::Timestamp>::success(test_clock->nowUtc());
  }
  return domain::Result<domain::Timestamp>::success(tx.dbUtcNow());
}

}  // namespace aerobook::services
