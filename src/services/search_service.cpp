#include "services/search_service.hpp"

#include "services/booking_service.hpp"

namespace aerobook::services {

SearchService::SearchService(ITransactionRunner& tx_runner, RuntimeClockConfig clock_cfg,
                             const domain::IClock* test_clock)
    : tx_runner_(tx_runner), clock_cfg_(std::move(clock_cfg)), test_clock_(test_clock) {}

domain::Result<domain::SearchResult> SearchService::search(const domain::SearchQuery& query) {
  // Clean up any expired holds before evaluating seat inventory.
  BookingService cleanup_svc(tx_runner_, clock_cfg_, test_clock_);
  cleanup_svc.expireStaleHolds();

  domain::Result<domain::SearchResult> result =
      domain::Result<domain::SearchResult>::error(domain::ErrorCode::INTERNAL_ERROR, "Search not executed");

  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    auto now_res = EffectiveClock::nowUtc(tx, clock_cfg_, test_clock_);
    if (!now_res.ok()) {
      result = domain::Result<domain::SearchResult>::error(now_res.code, now_res.message);
      return domain::VoidResult::error(now_res.code, now_res.message);
    }
    auto airports = tx.listAirports();
    auto flights = tx.listFlightsWithCounts();
    result = algorithms::RoutePlanner::search(flights, airports, query, *now_res.value);
    if (!result.ok()) {
      return domain::VoidResult::error(result.code, result.message);
    }
    return domain::VoidResult::success();
  }, true);

  if (!tx_res.ok() && result.ok()) {
    return domain::Result<domain::SearchResult>::error(tx_res.code, tx_res.message);
  }
  return result;
}

}  // namespace aerobook::services
