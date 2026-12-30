#include "algorithms/route_planner.hpp"

#include <algorithm>
#include <limits>
#include <queue>
#include <tuple>
#include <unordered_set>

#include "domain/policies.hpp"

namespace aerobook::algorithms {

namespace {

struct PreparedFlight {
  domain::Flight flight;
  domain::Money unit_fare;
  int64_t multiplier_bps = 10000;
};

int compareItinerariesByTieBreaker(const domain::Itinerary& a, const domain::Itinerary& b) {
  if (a.total_fare.paise != b.total_fare.paise) {
    return a.total_fare.paise < b.total_fare.paise ? -1 : 1;
  }
  if (a.arrival_utc != b.arrival_utc) {
    return a.arrival_utc < b.arrival_utc ? -1 : 1;
  }
  if (a.legCount() != b.legCount()) {
    return a.legCount() < b.legCount() ? -1 : 1;
  }
  size_t n = std::min(a.segments.size(), b.segments.size());
  for (size_t i = 0; i < n; ++i) {
    if (a.segments[i].flight.id != b.segments[i].flight.id) {
      return a.segments[i].flight.id < b.segments[i].flight.id ? -1 : 1;
    }
  }
  return 0;
}

bool betterByObjective(const domain::Itinerary& a, const domain::Itinerary& b, domain::SearchRanking ranking) {
  switch (ranking) {
    case domain::SearchRanking::CHEAPEST:
      return compareItinerariesByTieBreaker(a, b) < 0;
    case domain::SearchRanking::EARLIEST_ARRIVAL:
      if (a.arrival_utc != b.arrival_utc) return a.arrival_utc < b.arrival_utc;
      return compareItinerariesByTieBreaker(a, b) < 0;
    case domain::SearchRanking::FEWEST_STOPS:
      if (a.legCount() != b.legCount()) return a.legCount() < b.legCount();
      return compareItinerariesByTieBreaker(a, b) < 0;
  }
  return compareItinerariesByTieBreaker(a, b) < 0;
}

bool validateAndBuildGraph(
    const std::vector<domain::Flight>& flights,
    const std::unordered_map<std::string, domain::Airport>& airports,
    const domain::SearchQuery& query,
    domain::Timestamp effective_now_utc,
    std::string& origin_out,
    std::string& dest_out,
    domain::Timestamp& window_start_utc,
    domain::Timestamp& window_end_utc,
    std::vector<PreparedFlight>& eligible,
    std::unordered_map<std::string, std::vector<size_t>>& by_origin,
    domain::ErrorCode& err_code,
    std::string& err_msg) {
  origin_out = domain::Validation::normalizeAirportCode(query.origin);
  dest_out = domain::Validation::normalizeAirportCode(query.destination);
  if (!domain::Validation::isValidAirportCode(origin_out) ||
      !domain::Validation::isValidAirportCode(dest_out)) {
    err_code = domain::ErrorCode::INVALID_INPUT;
    err_msg = "Invalid 3-letter airport code";
    return false;
  }
  if (origin_out == dest_out) {
    err_code = domain::ErrorCode::INVALID_INPUT;
    err_msg = "Origin and destination airports cannot be identical";
    return false;
  }
  if (query.party_size == 0 || query.party_size > 20) {
    err_code = domain::ErrorCode::INVALID_INPUT;
    err_msg = "Party size must be between 1 and 20";
    return false;
  }
  if (query.max_stops > 5) {
    err_code = domain::ErrorCode::INVALID_INPUT;
    err_msg = "Max stops cannot exceed 5";
    return false;
  }
  if (query.earliest_local_hour < 0 || query.earliest_local_hour > 23 ||
      query.earliest_local_minute < 0 || query.earliest_local_minute > 59) {
    err_code = domain::ErrorCode::INVALID_INPUT;
    err_msg = "Invalid earliest local departure time";
    return false;
  }
  if (query.max_total_fare.has_value() && query.max_total_fare->paise < 0) {
    err_code = domain::ErrorCode::INVALID_INPUT;
    err_msg = "Maximum fare cap cannot be negative";
    return false;
  }

  auto orig_it = airports.find(origin_out);
  auto dest_it = airports.find(dest_out);
  if (orig_it == airports.end() || dest_it == airports.end()) {
    err_code = domain::ErrorCode::INVALID_INPUT;
    err_msg = "Unknown airport code";
    return false;
  }

  const int orig_offset = orig_it->second.utc_offset_minutes;
  const domain::CivilDate today_local = effective_now_utc.toLocalDate(orig_offset);
  if (query.departure_local_date < today_local) {
    err_code = domain::ErrorCode::INVALID_INPUT;
    err_msg = "Departure date cannot be in the past";
    return false;
  }

  auto day_start = domain::Timestamp::fromLocalDateTime(
      query.departure_local_date, query.earliest_local_hour, query.earliest_local_minute, 0, orig_offset);
  auto day_midnight = domain::Timestamp::fromLocalDateTime(
      query.departure_local_date, 0, 0, 0, orig_offset);
  if (!day_start.has_value() || !day_midnight.has_value()) {
    err_code = domain::ErrorCode::INVALID_INPUT;
    err_msg = "Invalid departure date";
    return false;
  }

  window_start_utc = (*day_start > effective_now_utc) ? *day_start : effective_now_utc;
  window_end_utc = day_midnight->addSeconds(86400);  // exclusive end of requested local calendar date

  eligible.reserve(flights.size());
  for (const auto& f : flights) {
    if (f.status != domain::FlightStatus::SCHEDULED) continue;
    if (f.total_capacity == 0 || f.booked_seats >= f.total_capacity) continue;
    if (f.free_seats < query.party_size) continue;
    if (f.arrival_utc <= f.departure_utc) continue;
    if (f.origin == f.destination) continue;

    auto bps_res = domain::PricingPolicy::multiplierBps(f.booked_seats, f.total_capacity);
    if (!bps_res.ok()) continue;
    auto fare_res = domain::PricingPolicy::segmentUnitFare(f.base_fare, f.booked_seats, f.total_capacity);
    if (!fare_res.ok()) continue;

    eligible.push_back(PreparedFlight{f, *fare_res.value, *bps_res.value});
  }

  for (size_t i = 0; i < eligible.size(); ++i) {
    by_origin[eligible[i].flight.origin].push_back(i);
  }
  for (auto& kv : by_origin) {
    std::sort(kv.second.begin(), kv.second.end(), [&](size_t a, size_t b) {
      if (eligible[a].flight.departure_utc != eligible[b].flight.departure_utc) {
        return eligible[a].flight.departure_utc < eligible[b].flight.departure_utc;
      }
      return eligible[a].flight.id < eligible[b].flight.id;
    });
  }
  return true;
}

domain::Itinerary buildItinerary(const std::vector<PreparedFlight>& eligible,
                                 const std::vector<size_t>& path_indices,
                                 uint32_t party_size) {
  domain::Itinerary itin;
  itin.segments.reserve(path_indices.size());
  domain::Money per_pax{0};
  uint32_t min_free = std::numeric_limits<uint32_t>::max();

  for (size_t k = 0; k < path_indices.size(); ++k) {
    const auto& pf = eligible[path_indices[k]];
    int64_t wait_min = 0;
    if (k > 0) {
      const auto& prev = eligible[path_indices[k - 1]];
      wait_min = pf.flight.departure_utc.diffSeconds(prev.flight.arrival_utc) / 60;
    }
    itin.segments.push_back(domain::SegmentQuote{
        pf.flight, pf.unit_fare, pf.multiplier_bps, wait_min});
    per_pax = per_pax + pf.unit_fare;
    if (pf.flight.free_seats < min_free) min_free = pf.flight.free_seats;
  }
  itin.per_passenger_fare = per_pax;
  itin.total_fare = per_pax * static_cast<int64_t>(party_size);
  itin.departure_utc = itin.segments.front().flight.departure_utc;
  itin.arrival_utc = itin.segments.back().flight.arrival_utc;
  itin.min_free_seats = min_free == std::numeric_limits<uint32_t>::max() ? 0 : min_free;
  return itin;
}

std::vector<size_t> reconstructPath(
    size_t flight_idx, size_t legs,
    const std::vector<std::vector<int64_t>>& parent_flight) {
  std::vector<size_t> path(legs);
  size_t cur_f = flight_idx;
  for (size_t l = legs; l >= 1; --l) {
    path[l - 1] = cur_f;
    int64_t p = parent_flight[cur_f][l];
    if (l > 1) cur_f = static_cast<size_t>(p);
  }
  return path;
}

bool lexFlightIdsLess(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b) {
  size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    if (a[i] != b[i]) return a[i] < b[i];
  }
  return a.size() < b.size();
}

void finalizeSearchResult(std::vector<domain::Itinerary>& candidates,
                          const domain::SearchQuery& query,
                          domain::SearchResult& out) {
  if (candidates.empty()) return;

  // Deduplicate identical flight-ID sequences just in case.
  std::sort(candidates.begin(), candidates.end(), [](const domain::Itinerary& a, const domain::Itinerary& b) {
    if (a.segments.size() != b.segments.size()) return a.segments.size() < b.segments.size();
    for (size_t i = 0; i < a.segments.size(); ++i) {
      if (a.segments[i].flight.id != b.segments[i].flight.id) {
        return a.segments[i].flight.id < b.segments[i].flight.id;
      }
    }
    return false;
  });
  candidates.erase(std::unique(candidates.begin(), candidates.end(),
                               [](const domain::Itinerary& a, const domain::Itinerary& b) {
                                 if (a.segments.size() != b.segments.size()) return false;
                                 for (size_t i = 0; i < a.segments.size(); ++i) {
                                   if (a.segments[i].flight.id != b.segments[i].flight.id) return false;
                                 }
                                 return true;
                               }),
                   candidates.end());

  out.cheapest = *std::min_element(candidates.begin(), candidates.end(),
                                   [](const domain::Itinerary& a, const domain::Itinerary& b) {
                                     return betterByObjective(a, b, domain::SearchRanking::CHEAPEST);
                                   });
  out.earliest_arrival = *std::min_element(candidates.begin(), candidates.end(),
                                           [](const domain::Itinerary& a, const domain::Itinerary& b) {
                                             return betterByObjective(a, b, domain::SearchRanking::EARLIEST_ARRIVAL);
                                           });
  out.fewest_stops = *std::min_element(candidates.begin(), candidates.end(),
                                       [](const domain::Itinerary& a, const domain::Itinerary& b) {
                                         return betterByObjective(a, b, domain::SearchRanking::FEWEST_STOPS);
                                       });

  std::sort(candidates.begin(), candidates.end(), [&](const domain::Itinerary& a, const domain::Itinerary& b) {
    return betterByObjective(a, b, query.ranking);
  });
  out.options = std::move(candidates);
}

}  // namespace

domain::Result<domain::SearchResult> RoutePlanner::search(
    const std::vector<domain::Flight>& flights,
    const std::unordered_map<std::string, domain::Airport>& airports,
    const domain::SearchQuery& query,
    domain::Timestamp effective_now_utc) {
  std::string origin_code, dest_code;
  domain::Timestamp window_start, window_end;
  std::vector<PreparedFlight> eligible;
  std::unordered_map<std::string, std::vector<size_t>> by_origin;
  domain::ErrorCode err_code = domain::ErrorCode::OK;
  std::string err_msg;

  if (!validateAndBuildGraph(flights, airports, query, effective_now_utc,
                             origin_code, dest_code, window_start, window_end,
                             eligible, by_origin, err_code, err_msg)) {
    return domain::Result<domain::SearchResult>::error(err_code, err_msg);
  }

  const size_t n = eligible.size();
  const size_t max_legs = static_cast<size_t>(query.max_stops) + 1;
  const int64_t kInf = std::numeric_limits<int64_t>::max();
  const int64_t party = static_cast<int64_t>(query.party_size);

  // Helper to iterate outgoing feasible flights from `flight_idx`.
  auto forEachTransition = [&](size_t flight_idx, auto&& callback) {
    const auto& prev = eligible[flight_idx].flight;
    auto it = by_origin.find(prev.destination);
    if (it == by_origin.end()) return;
    const auto& list = it->second;
    const domain::Timestamp min_dep = prev.arrival_utc.addSeconds(kMinConnectionSeconds);
    const domain::Timestamp max_dep = prev.arrival_utc.addSeconds(kMaxConnectionSeconds);

    auto lb = std::lower_bound(list.begin(), list.end(), min_dep,
                               [&](size_t idx, const domain::Timestamp& t) {
                                 return eligible[idx].flight.departure_utc < t;
                               });
    for (auto cur = lb; cur != list.end(); ++cur) {
      size_t next_idx = *cur;
      const auto& nf = eligible[next_idx].flight;
      if (nf.departure_utc > max_dep) break;
      if (nf.destination == origin_code) continue;
      callback(next_idx);
    }
  };

  auto orig_it = by_origin.find(origin_code);
  if (orig_it == by_origin.end()) {
    return domain::Result<domain::SearchResult>::success(domain::SearchResult{});
  }

  // Min-heap Dijkstra on state (last_flight_idx, legs_used) minimizing accumulated party fare.
  std::vector<std::vector<int64_t>> best_fare(n, std::vector<int64_t>(max_legs + 1, kInf));
  std::vector<std::vector<int64_t>> parent(n, std::vector<int64_t>(max_legs + 1, -1));
  std::vector<std::vector<std::vector<uint64_t>>> best_ids(
      n, std::vector<std::vector<uint64_t>>(max_legs + 1));

  struct HeapNode {
    int64_t fare;
    size_t flight_idx;
    size_t legs;
    std::vector<uint64_t> ids;

    bool operator>(const HeapNode& other) const {
      if (fare != other.fare) return fare > other.fare;
      return lexFlightIdsLess(other.ids, ids);
    }
  };

  std::priority_queue<HeapNode, std::vector<HeapNode>, std::greater<HeapNode>> pq;

  const auto& start_list = orig_it->second;
  auto start_lb = std::lower_bound(start_list.begin(), start_list.end(), window_start,
                                   [&](size_t idx, const domain::Timestamp& t) {
                                     return eligible[idx].flight.departure_utc < t;
                                   });
  for (auto it = start_lb; it != start_list.end(); ++it) {
    size_t idx = *it;
    const auto& f = eligible[idx].flight;
    if (f.departure_utc >= window_end) break;
    int64_t leg_cost = eligible[idx].unit_fare.paise * party;
    if (query.max_total_fare.has_value() && leg_cost > query.max_total_fare->paise) continue;

    best_fare[idx][1] = leg_cost;
    parent[idx][1] = -1;
    best_ids[idx][1] = {f.id};
    pq.push(HeapNode{leg_cost, idx, 1, best_ids[idx][1]});
  }

  while (!pq.empty()) {
    HeapNode top = std::move(const_cast<HeapNode&>(pq.top()));
    pq.pop();

    if (top.fare > best_fare[top.flight_idx][top.legs]) continue;
    if (top.fare == best_fare[top.flight_idx][top.legs] &&
        lexFlightIdsLess(best_ids[top.flight_idx][top.legs], top.ids)) {
      continue;
    }
    if (eligible[top.flight_idx].flight.destination == dest_code) {
      // Destination reached; do not fly onward past destination.
      continue;
    }
    if (top.legs >= max_legs) continue;

    forEachTransition(top.flight_idx, [&](size_t next_idx) {
      int64_t next_cost = top.fare + eligible[next_idx].unit_fare.paise * party;
      if (query.max_total_fare.has_value() && next_cost > query.max_total_fare->paise) {
        return;
      }
      size_t next_legs = top.legs + 1;
      auto next_ids = top.ids;
      next_ids.push_back(eligible[next_idx].flight.id);

      bool strictly_better = false;
      if (next_cost < best_fare[next_idx][next_legs]) {
        strictly_better = true;
      } else if (next_cost == best_fare[next_idx][next_legs] &&
                 (best_ids[next_idx][next_legs].empty() ||
                  lexFlightIdsLess(next_ids, best_ids[next_idx][next_legs]))) {
        strictly_better = true;
      }

      if (strictly_better) {
        best_fare[next_idx][next_legs] = next_cost;
        parent[next_idx][next_legs] = static_cast<int64_t>(top.flight_idx);
        best_ids[next_idx][next_legs] = std::move(next_ids);
        pq.push(HeapNode{next_cost, next_idx, next_legs, best_ids[next_idx][next_legs]});
      }
    });
  }

  std::vector<domain::Itinerary> candidates;
  for (size_t i = 0; i < n; ++i) {
    if (eligible[i].flight.destination != dest_code) continue;
    for (size_t legs = 1; legs <= max_legs; ++legs) {
      if (best_fare[i][legs] == kInf) continue;
      auto path = reconstructPath(i, legs, parent);
      candidates.push_back(buildItinerary(eligible, path, query.party_size));
    }
  }

  // When ranking is FEWEST_STOPS without a fare cap, also verify with dedicated BFS by leg layer.
  if (query.ranking == domain::SearchRanking::FEWEST_STOPS && !query.max_total_fare.has_value()) {
    std::vector<std::vector<int64_t>> bfs_fare(n, std::vector<int64_t>(max_legs + 1, kInf));
    std::vector<std::vector<int64_t>> bfs_parent(n, std::vector<int64_t>(max_legs + 1, -1));
    std::vector<std::vector<std::vector<uint64_t>>> bfs_ids(
        n, std::vector<std::vector<uint64_t>>(max_legs + 1));

    std::vector<std::pair<size_t, size_t>> current_layer;
    for (auto it = start_lb; it != start_list.end(); ++it) {
      size_t idx = *it;
      const auto& f = eligible[idx].flight;
      if (f.departure_utc >= window_end) break;
      bfs_fare[idx][1] = eligible[idx].unit_fare.paise * party;
      bfs_ids[idx][1] = {f.id};
      current_layer.emplace_back(idx, 1);
    }

    bool found_dest_layer = false;
    for (size_t layer = 1; layer <= max_legs && !current_layer.empty(); ++layer) {
      for (const auto& st : current_layer) {
        if (eligible[st.first].flight.destination == dest_code) {
          found_dest_layer = true;
          auto path = reconstructPath(st.first, st.second, bfs_parent);
          candidates.push_back(buildItinerary(eligible, path, query.party_size));
        }
      }
      if (found_dest_layer || layer == max_legs) break;

      std::vector<std::pair<size_t, size_t>> next_layer;
      std::vector<char> queued(n, 0);
      for (const auto& st : current_layer) {
        size_t u = st.first;
        if (eligible[u].flight.destination == dest_code) continue;
        forEachTransition(u, [&](size_t v) {
          int64_t cand_fare = bfs_fare[u][layer] + eligible[v].unit_fare.paise * party;
          auto cand_ids = bfs_ids[u][layer];
          cand_ids.push_back(eligible[v].flight.id);
          size_t nl = layer + 1;
          if (cand_fare < bfs_fare[v][nl] ||
              (cand_fare == bfs_fare[v][nl] &&
               (bfs_ids[v][nl].empty() || lexFlightIdsLess(cand_ids, bfs_ids[v][nl])))) {
            bfs_fare[v][nl] = cand_fare;
            bfs_parent[v][nl] = static_cast<int64_t>(u);
            bfs_ids[v][nl] = std::move(cand_ids);
          }
          if (!queued[v]) {
            queued[v] = 1;
            next_layer.emplace_back(v, nl);
          }
        });
      }
      current_layer = std::move(next_layer);
    }
  }

  domain::SearchResult result;
  finalizeSearchResult(candidates, query, result);
  return domain::Result<domain::SearchResult>::success(std::move(result));
}

domain::Result<domain::SearchResult> RoutePlanner::searchExhaustiveForTest(
    const std::vector<domain::Flight>& flights,
    const std::unordered_map<std::string, domain::Airport>& airports,
    const domain::SearchQuery& query,
    domain::Timestamp effective_now_utc) {
  std::string origin_code, dest_code;
  domain::Timestamp window_start, window_end;
  std::vector<PreparedFlight> eligible;
  std::unordered_map<std::string, std::vector<size_t>> by_origin;
  domain::ErrorCode err_code = domain::ErrorCode::OK;
  std::string err_msg;

  if (!validateAndBuildGraph(flights, airports, query, effective_now_utc,
                             origin_code, dest_code, window_start, window_end,
                             eligible, by_origin, err_code, err_msg)) {
    return domain::Result<domain::SearchResult>::error(err_code, err_msg);
  }

  const size_t max_legs = static_cast<size_t>(query.max_stops) + 1;
  const int64_t party = static_cast<int64_t>(query.party_size);
  std::vector<domain::Itinerary> all_feasible;
  std::vector<size_t> current_path;

  auto dfs = [&](auto& self, size_t cur_idx, int64_t cur_fare) -> void {
    const auto& cur_flight = eligible[cur_idx].flight;
    if (cur_flight.destination == dest_code) {
      all_feasible.push_back(buildItinerary(eligible, current_path, query.party_size));
      return;
    }
    if (current_path.size() >= max_legs) return;
    auto it = by_origin.find(cur_flight.destination);
    if (it == by_origin.end()) return;
    for (size_t next_idx : it->second) {
      const auto& nf = eligible[next_idx].flight;
      if (nf.destination == origin_code) continue;
      int64_t wait_sec = nf.departure_utc.diffSeconds(cur_flight.arrival_utc);
      if (wait_sec < kMinConnectionSeconds || wait_sec > kMaxConnectionSeconds) continue;
      int64_t next_fare = cur_fare + eligible[next_idx].unit_fare.paise * party;
      if (query.max_total_fare.has_value() && next_fare > query.max_total_fare->paise) continue;

      current_path.push_back(next_idx);
      self(self, next_idx, next_fare);
      current_path.pop_back();
    }
  };

  auto orig_it = by_origin.find(origin_code);
  if (orig_it != by_origin.end()) {
    for (size_t idx : orig_it->second) {
      const auto& f = eligible[idx].flight;
      if (f.departure_utc < window_start || f.departure_utc >= window_end) continue;
      int64_t fare = eligible[idx].unit_fare.paise * party;
      if (query.max_total_fare.has_value() && fare > query.max_total_fare->paise) continue;
      current_path.push_back(idx);
      dfs(dfs, idx, fare);
      current_path.pop_back();
    }
  }

  domain::SearchResult result;
  finalizeSearchResult(all_feasible, query, result);
  return domain::Result<domain::SearchResult>::success(std::move(result));
}

}  // namespace aerobook::algorithms
