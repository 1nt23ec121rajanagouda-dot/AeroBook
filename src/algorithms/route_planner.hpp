#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "domain/time.hpp"
#include "domain/types.hpp"

namespace aerobook::algorithms {

class RoutePlanner {
 public:
  static constexpr int64_t kMinConnectionSeconds = 45 * 60;
  static constexpr int64_t kMaxConnectionSeconds = 6 * 3600;

  static domain::Result<domain::SearchResult> search(
      const std::vector<domain::Flight>& flights,
      const std::unordered_map<std::string, domain::Airport>& airports,
      const domain::SearchQuery& query,
      domain::Timestamp effective_now_utc);

  // Brute-force DFS reference enumerator for verifying RoutePlanner on tiny random schedules.
  static domain::Result<domain::SearchResult> searchExhaustiveForTest(
      const std::vector<domain::Flight>& flights,
      const std::unordered_map<std::string, domain::Airport>& airports,
      const domain::SearchQuery& query,
      domain::Timestamp effective_now_utc);
};

}  // namespace aerobook::algorithms
