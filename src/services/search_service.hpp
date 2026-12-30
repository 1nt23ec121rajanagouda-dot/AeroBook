#pragma once

#include "algorithms/route_planner.hpp"
#include "services/clock_service.hpp"
#include "services/repositories.hpp"

namespace aerobook::services {

class SearchService {
 public:
  SearchService(ITransactionRunner& tx_runner, RuntimeClockConfig clock_cfg,
                const domain::IClock* test_clock = nullptr);

  domain::Result<domain::SearchResult> search(const domain::SearchQuery& query);

 private:
  ITransactionRunner& tx_runner_;
  RuntimeClockConfig clock_cfg_;
  const domain::IClock* test_clock_ = nullptr;
};

}  // namespace aerobook::services
