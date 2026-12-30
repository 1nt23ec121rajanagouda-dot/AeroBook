#include "db/health_check.hpp"

#include <utility>

namespace aerobook::db {

InvariantReport HealthCheck::verifyInvariants(DbConnection& conn) {
  InvariantReport report;
  report.server_version = conn.serverVersion();

  auto tz_stmt = conn.prepare("SELECT @@session.time_zone");
  tz_stmt.executeQuery();
  if (tz_stmt.nextRow()) {
    report.session_timezone = tz_stmt.getString(0);
  }

  struct CheckQuery {
    const char* name;
    const char* sql;
  };

  const CheckQuery checks[] = {
      {"seat_state_invariant",
       "SELECT COUNT(*) FROM seats WHERE NOT ("
       "(state='FREE' AND booking_id IS NULL AND expires_at IS NULL) OR "
       "(state='HELD' AND booking_id IS NOT NULL AND expires_at IS NOT NULL) OR "
       "(state='BOOKED' AND booking_id IS NOT NULL AND expires_at IS NULL))"},
      {"duplicate_active_seat_allocation",
       "SELECT COUNT(*) FROM ("
       "SELECT flight_id, seat_no FROM seat_allocations WHERE status='ACTIVE' "
       "GROUP BY flight_id, seat_no HAVING COUNT(*) > 1) t"},
      {"confirmed_booking_seat_count_mismatch",
       "SELECT COUNT(*) FROM bookings b "
       "WHERE b.state='CONFIRMED' AND ("
       "b.pnr IS NULL OR "
       "(SELECT COUNT(*) FROM seats s WHERE s.booking_id=b.id AND s.state='BOOKED') <> "
       "b.party_size * (SELECT COUNT(*) FROM booking_segments bs WHERE bs.booking_id=b.id))"},
      {"confirmed_booking_allocation_mismatch",
       "SELECT COUNT(*) FROM bookings b "
       "WHERE b.state='CONFIRMED' AND ("
       "(SELECT COUNT(*) FROM seat_allocations sa WHERE sa.booking_id=b.id AND sa.status='ACTIVE') <> "
       "b.party_size * (SELECT COUNT(*) FROM booking_segments bs WHERE bs.booking_id=b.id))"},
      {"confirmed_booking_charge_count",
       "SELECT COUNT(*) FROM bookings b "
       "WHERE b.state='CONFIRMED' AND "
       "(SELECT COUNT(*) FROM payments p WHERE p.booking_id=b.id AND p.tx_type='CHARGE' AND p.outcome='SUCCESS') <> 1"},
      {"inactive_booking_holding_seats",
       "SELECT COUNT(*) FROM seats s JOIN bookings b ON s.booking_id = b.id "
       "WHERE b.state IN ('CANCELLED', 'EXPIRED', 'FAILED')"},
      {"inactive_booking_active_allocations",
       "SELECT COUNT(*) FROM seat_allocations sa JOIN bookings b ON sa.booking_id = b.id "
       "WHERE sa.status = 'ACTIVE' AND b.state IN ('CANCELLED', 'EXPIRED', 'FAILED')"},
      {"waitlist_offer_on_cancelled_flight",
       "SELECT COUNT(*) FROM waitlist w JOIN flights f ON w.flight_id = f.id "
       "WHERE f.status = 'CANCELLED' AND w.state IN ('WAITING', 'OFFERED')"},
  };

  for (const auto& q : checks) {
    auto st = conn.prepare(q.sql);
    st.executeQuery();
    st.nextRow();
    uint64_t bad = st.getUInt64(0);
    if (bad > 0) {
      report.violations.push_back(std::string(q.name) + ": " + std::to_string(bad) + " violation(s)");
    }
  }

  report.healthy = report.violations.empty();
  return report;
}

}  // namespace aerobook::db
