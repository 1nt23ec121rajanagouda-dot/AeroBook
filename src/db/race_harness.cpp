#include "db/race_harness.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "db/mysql_client.hpp"
#include "db/mysql_transaction_runner.hpp"
#include "services/booking_service.hpp"

namespace aerobook::db {

LastSeatRaceReport RaceHarness::runLastSeatRace(
    const DbConfig& cfg,
    const services::RuntimeClockConfig& clock_cfg,
    uint64_t flight_id,
    const std::string& target_seat_no,
    const std::vector<services::AuthSession>& clients) {
  LastSeatRaceReport report;
  report.total_clients = static_cast<uint32_t>(clients.size());
  if (clients.empty()) return report;

  std::mutex gate_mu;
  std::condition_variable gate_cv;
  uint32_t ready_count = 0;
  bool go = false;

  std::mutex stats_mu;
  std::vector<std::thread> threads;
  threads.reserve(clients.size());

  auto t_start = std::chrono::steady_clock::now();

  for (size_t i = 0; i < clients.size(); ++i) {
    threads.emplace_back([&, i]() {
      const auto& actor = clients[i];
      MySqlTransactionRunner runner(cfg, 5);
      services::BookingService booking(runner, clock_cfg);

      {
        std::unique_lock<std::mutex> lk(gate_mu);
        ++ready_count;
        if (ready_count == clients.size()) {
          gate_cv.notify_all();
        }
        gate_cv.wait(lk, [&]() { return go; });
      }

      auto op_t0 = std::chrono::steady_clock::now();
      services::HoldRequest hreq;
      hreq.legs = {{flight_id, {target_seat_no}}};
      hreq.passenger_names = {actor.full_name};
      hreq.request_key = "race-hold-" + std::to_string(flight_id) + "-" +
                         std::to_string(i) + "-" + std::to_string(actor.user_id);

      auto hold = booking.holdItinerary(actor, hreq);
      if (!hold.ok()) {
        double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - op_t0)
                        .count();
        std::lock_guard<std::mutex> slk(stats_mu);
        if (hold.code == domain::ErrorCode::CONFLICT) {
          ++report.business_conflict_count;
          report.conflict_latencies_ms.push_back(ms);
        } else {
          ++report.transport_or_setup_errors;
          if (report.error_samples.size() < 10) {
            report.error_samples.push_back("Hold err[" + domain::toString(hold.code) + "]: " + hold.message);
          }
        }
        return;
      }

      services::ConfirmRequest creq{
          hold.value->booking_id,
          "race-conf-" + std::to_string(flight_id) + "-" + std::to_string(i) + "-" + std::to_string(actor.user_id),
          false};
      auto conf = booking.confirmBooking(actor, creq);
      double ms = std::chrono::duration<double, std::milli>(
                      std::chrono::steady_clock::now() - op_t0)
                      .count();

      std::lock_guard<std::mutex> slk(stats_mu);
      if (conf.ok()) {
        ++report.confirmed_count;
        report.winning_pnr = conf.value->pnr;
        report.winning_user_id = actor.user_id;
        report.success_latencies_ms.push_back(ms);
      } else if (conf.code == domain::ErrorCode::CONFLICT || conf.code == domain::ErrorCode::EXPIRED) {
        ++report.business_conflict_count;
        report.conflict_latencies_ms.push_back(ms);
      } else {
        ++report.transport_or_setup_errors;
        if (report.error_samples.size() < 10) {
          report.error_samples.push_back("Confirm err[" + domain::toString(conf.code) + "]: " + conf.message);
        }
      }
    });
  }

  {
    std::unique_lock<std::mutex> lk(gate_mu);
    gate_cv.wait(lk, [&]() { return ready_count == clients.size(); });
    t_start = std::chrono::steady_clock::now();
    go = true;
    gate_cv.notify_all();
  }

  for (auto& t : threads) t.join();
  report.elapsed_ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t_start)
                          .count();

  // Verify final persisted database row counts for the raced seat
  auto conn = DbConnection::connect(cfg);
  {
    auto st = conn->prepare(
        "SELECT COUNT(*) FROM seats WHERE flight_id = ? AND seat_no = ? AND state = 'BOOKED'");
    st.bindUInt64(0, flight_id);
    st.bindString(1, target_seat_no);
    st.executeQuery();
    if (st.nextRow()) report.booked_rows_for_seat = st.getUInt64(0);
  }
  {
    auto st = conn->prepare(
        "SELECT COUNT(*) FROM seat_allocations WHERE flight_id = ? AND seat_no = ? AND status = 'ACTIVE'");
    st.bindUInt64(0, flight_id);
    st.bindString(1, target_seat_no);
    st.executeQuery();
    if (st.nextRow()) report.active_allocations_for_seat = st.getUInt64(0);
  }
  {
    auto st = conn->prepare(
        "SELECT COUNT(*) FROM payments p "
        "JOIN seat_allocations sa ON sa.booking_id = p.booking_id "
        "WHERE sa.flight_id = ? AND sa.seat_no = ? AND sa.status = 'ACTIVE' "
        "AND p.tx_type = 'CHARGE' AND p.outcome = 'SUCCESS'");
    st.bindUInt64(0, flight_id);
    st.bindString(1, target_seat_no);
    st.executeQuery();
    if (st.nextRow()) report.successful_charges_for_seat = st.getUInt64(0);
  }
  return report;
}

}  // namespace aerobook::db
