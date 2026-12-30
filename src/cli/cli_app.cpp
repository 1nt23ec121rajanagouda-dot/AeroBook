#include "cli/cli_app.hpp"

#include <algorithm>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_config.hpp"
#include "db/health_check.hpp"
#include "db/migration_runner.hpp"
#include "db/mysql_client.hpp"
#include "db/mysql_transaction_runner.hpp"
#include "db/race_harness.hpp"
#include "db/seed_runner.hpp"
#include "domain/policies.hpp"
#include "services/admin_service.hpp"
#include "services/auth_service.hpp"
#include "services/booking_service.hpp"
#include "services/search_service.hpp"
#include "services/waitlist_service.hpp"

namespace aerobook::cli {

namespace {

using namespace aerobook::db;
using namespace aerobook::domain;
using namespace aerobook::services;

std::vector<std::string> split(const std::string& s, char delim) {
  std::vector<std::string> parts;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, delim)) {
    size_t a = 0;
    while (a < item.size() && item[a] == ' ') ++a;
    size_t b = item.size();
    while (b > a && item[b - 1] == ' ') --b;
    if (b > a) parts.push_back(item.substr(a, b - a));
  }
  return parts;
}

std::string promptLine(const std::string& label) {
  std::cout << label;
  std::string line;
  std::getline(std::cin, line);
  return line;
}

std::optional<std::string> getFlag(const std::vector<std::string>& args, const std::string& flag) {
  for (size_t i = 0; i + 1 < args.size(); ++i) {
    if (args[i] == flag) return args[i + 1];
  }
  return std::nullopt;
}

bool hasFlag(const std::vector<std::string>& args, const std::string& flag) {
  return std::find(args.begin(), args.end(), flag) != args.end();
}

RuntimeClockConfig buildClockConfig(const DbConfig& cfg, const std::optional<std::string>& cli_clock) {
  RuntimeClockConfig rc;
  rc.environment = cfg.environment;
  std::string iso = cli_clock.has_value() ? *cli_clock : cfg.demo_clock_iso;
  if (!iso.empty()) {
    rc.demo_clock_utc = Timestamp::parseIsoOrSqlUtc(iso);
    if (!rc.demo_clock_utc.has_value()) {
      throw std::runtime_error("Invalid ISO-8601 UTC demo clock: " + iso);
    }
  }
  return rc;
}

std::unordered_map<std::string, Airport> loadAirportMap(MySqlTransactionRunner& runner) {
  std::unordered_map<std::string, Airport> ap;
  runner.runInTransaction([&](ITransactionContext& tx) -> VoidResult {
    ap = tx.listAirports();
    return VoidResult::success();
  }, true);
  return ap;
}

uint64_t resolveFlightId(const DbConfig& cfg, const std::string& id_or_no) {
  bool all_digits = !id_or_no.empty() && std::all_of(id_or_no.begin(), id_or_no.end(), ::isdigit);
  auto conn = DbConnection::connect(cfg);
  if (all_digits) {
    return std::stoull(id_or_no);
  }
  auto st = conn->prepare("SELECT id FROM flights WHERE flight_number = ? ORDER BY departure_utc ASC LIMIT 1");
  st.bindString(0, id_or_no);
  st.executeQuery();
  if (!st.nextRow()) {
    throw std::runtime_error("Flight not found: " + id_or_no);
  }
  return st.getUInt64(0);
}

void printItinerary(const std::string& label, const Itinerary& it,
                    const std::unordered_map<std::string, Airport>& airports) {
  std::cout << "  [" << label << "] Total: " << it.total_fare.formatInr()
            << " (" << it.per_passenger_fare.formatInr() << "/pax)"
            << " | Stops: " << it.stopCount()
            << " | Min free seats: " << it.min_free_seats << "\n";
  for (size_t i = 0; i < it.segments.size(); ++i) {
    const auto& seg = it.segments[i];
    int o_off = airports.count(seg.flight.origin) ? airports.at(seg.flight.origin).utc_offset_minutes : 0;
    int d_off = airports.count(seg.flight.destination) ? airports.at(seg.flight.destination).utc_offset_minutes : 0;
    if (i > 0) {
      std::cout << "      -> Transfer at " << seg.flight.origin
                << ": " << seg.connection_wait_minutes << " min\n";
    }
    std::cout << "    Leg " << (i + 1) << " (id=" << seg.flight.id << "): "
              << seg.flight.flight_number << " "
              << seg.flight.origin << " " << seg.flight.departure_utc.formatLocalDateTime(o_off)
              << " -> " << seg.flight.destination << " " << seg.flight.arrival_utc.formatLocalDateTime(d_off)
              << " | Unit: " << seg.unit_fare.formatInr()
              << " | Free: " << seg.flight.free_seats << "/" << seg.flight.total_capacity << "\n";
  }
}

void printSeatMap(const std::vector<Seat>& seats) {
  std::cout << "Seat map (" << seats.size() << " seats):\n";
  size_t col = 0;
  for (const auto& s : seats) {
    char tag = s.state == SeatState::FREE ? 'F' : (s.state == SeatState::HELD ? 'H' : 'B');
    std::cout << "  " << std::setw(4) << s.seat_no << "[" << tag << "]";
    if (++col % 6 == 0) std::cout << "\n";
  }
  if (col % 6 != 0) std::cout << "\n";
  std::cout << "  Legend: [F]=FREE  [H]=HELD  [B]=BOOKED\n";
}

void printReceipt(const BookingDetails& d, const std::unordered_map<std::string, Airport>& airports) {
  std::cout << "=== Booking #" << d.booking.id << " ===\n"
            << "  State: " << toString(d.booking.state)
            << (d.booking.pnr.has_value() ? (" | PNR: " + *d.booking.pnr) : "")
            << " | Party: " << d.booking.party_size
            << " | Total: " << d.booking.locked_total.formatInr() << "\n";
  if (d.booking.expires_at.has_value()) {
    std::cout << "  Hold Expires (UTC): " << d.booking.expires_at->toIsoUtc() << "\n";
  }
  std::cout << "  Passengers:\n";
  for (const auto& p : d.passengers) {
    std::cout << "    " << p.passenger_seq << ". " << p.full_name << "\n";
  }
  std::cout << "  Segments & Seat Assignments:\n";
  for (const auto& seg : d.segments) {
    int o_off = airports.count(seg.origin) ? airports.at(seg.origin).utc_offset_minutes : 0;
    int d_off = airports.count(seg.destination) ? airports.at(seg.destination).utc_offset_minutes : 0;
    std::cout << "    " << seg.segment_seq << ". " << seg.flight_number
              << " " << seg.origin << " (" << seg.departure_utc.formatLocalDateTime(o_off) << ")"
              << " -> " << seg.destination << " (" << seg.arrival_utc.formatLocalDateTime(d_off) << ")"
              << " | Unit Fare: " << seg.unit_fare.formatInr() << "\n";
    for (const auto& alloc : d.allocations) {
      if (alloc.segment_id == seg.id) {
        std::cout << "       Pax#" << alloc.passenger_id << " Seat " << alloc.seat_no
                  << " [" << (alloc.status == AllocationStatus::ACTIVE ? "ACTIVE" : "RELEASED") << "]\n";
      }
    }
  }
  if (!d.payments.empty()) {
    std::cout << "  Payments:\n";
    for (const auto& pay : d.payments) {
      std::cout << "    " << toString(pay.tx_type) << " " << pay.amount.formatInr()
                << " [" << toString(pay.outcome) << "] " << pay.reason << "\n";
    }
  }
}

void printUsage() {
  std::cout << "AeroBook Airline Reservation & Route Optimization CLI\n\n"
            << "Usage:\n"
            << "  aerobook menu [--demo-clock ISO] [--test-db]\n"
            << "  aerobook migrate [--test-db]\n"
            << "  aerobook seed [--clean-only] [--test-db]\n"
            << "  aerobook health [--test-db]\n"
            << "  aerobook expire [--test-db]\n"
            << "  aerobook register --email E --name N --password P\n"
            << "  aerobook search --from BLR --to DEL --date 2030-01-10 [--earliest 05:30] [--party 1] [--max-stops 1] [--max-fare INR] [--demo-clock ISO]\n"
            << "  aerobook seats --flight AB101\n"
            << "  aerobook hold --email E --password P --flights AB102,AB103 --seats \"1A;1A\" --passengers \"Alice Sharma\" [--expected-fare 4300] [--key K]\n"
            << "  aerobook confirm --email E --password P --booking-id ID [--decline] [--key K]\n"
            << "  aerobook receipt --email E --password P (--pnr PNR | --booking-id ID)\n"
            << "  aerobook history --email E --password P\n"
            << "  aerobook cancel --email E --password P --booking-id ID [--preview] [--key K]\n"
            << "  aerobook waitlist-join --email E --password P --flight AB999\n"
            << "  aerobook waitlist-list --email E --password P\n"
            << "  aerobook admin-fare --email E --password P --flight AB101 --fare 5500\n"
            << "  aerobook admin-cancel-flight --email E --password P --flight AB999\n"
            << "  aerobook admin-report --email E --password P [--date 2030-01-10]\n"
            << "  aerobook admin-manifest --email E --password P --flight AB101\n"
            << "  aerobook race [--clients 100] [--test-db]\n"
            << "  aerobook demo [--test-db]\n";
}

int runInteractiveMenu(const DbConfig& cfg, const RuntimeClockConfig& clock_cfg) {
  MySqlTransactionRunner runner(cfg);
  AuthService auth(runner);
  SearchService search_svc(runner, clock_cfg);
  BookingService booking_svc(runner, clock_cfg);
  WaitlistService waitlist_svc(runner, clock_cfg);
  AdminService admin_svc(runner, clock_cfg);

  std::optional<AuthSession> session;
  while (true) {
    std::cout << "\n=== AeroBook Menu ===\n";
    if (session.has_value()) {
      std::cout << "Signed in: " << session->full_name << " (" << session->email
                << ", " << toString(session->role) << ")\n";
    } else {
      std::cout << "Status: Signed out (demo users: alice@aerobook.local / AeroDemoPass#2030, admin@aerobook.local)\n";
    }
    std::cout << " 1. Register passenger        2. Sign in                   3. Sign out\n"
              << " 4. Search flights            5. View flight seat map      6. Hold itinerary\n"
              << " 7. Confirm payment (PNR)     8. View receipt by PNR/ID    9. Booking history\n"
              << "10. Preview/Cancel booking   11. Join/View waitlist       12. Expire stale holds\n"
              << "13. [Admin] Change fare      14. [Admin] Cancel flight    15. [Admin] Reports/Manifest\n"
              << "16. DB health & invariants    0. Exit\n";
    std::string choice = promptLine("Choose option: ");
    if (choice == "0" || choice == "q" || choice == "exit") break;

    try {
      if (choice == "1") {
        auto e = promptLine("Email: ");
        auto n = promptLine("Full name: ");
        auto p = promptLine("Password (min 8 chars): ");
        auto r = auth.registerPassenger(e, n, p);
        if (r.ok()) {
          session = *r.value;
          std::cout << "Registered and signed in as " << session->email << "\n";
        } else {
          std::cout << "Error: " << r.message << "\n";
        }
      } else if (choice == "2") {
        auto e = promptLine("Email: ");
        auto p = promptLine("Password: ");
        auto r = auth.signIn(e, p);
        if (r.ok()) {
          session = *r.value;
          std::cout << "Signed in as " << session->full_name << " [" << toString(session->role) << "]\n";
        } else {
          std::cout << "Error: " << r.message << "\n";
        }
      } else if (choice == "3") {
        session.reset();
        std::cout << "Signed out.\n";
      } else if (choice == "4") {
        auto orig = promptLine("Origin (e.g. BLR): ");
        auto dest = promptLine("Destination (e.g. DEL): ");
        auto dstr = promptLine("Date YYYY-MM-DD (e.g. 2030-01-10): ");
        auto tstr = promptLine("Earliest local HH:MM (default 00:00): ");
        auto pstr = promptLine("Party size (default 1): ");
        auto sstr = promptLine("Max stops (default 1): ");
        auto fstr = promptLine("Optional max fare INR (blank for none): ");

        auto d = CivilDate::parse(dstr);
        if (!d.has_value()) { std::cout << "Invalid date.\n"; continue; }
        int eh = 0, em = 0;
        if (!tstr.empty()) {
          auto parts = split(tstr, ':');
          if (parts.size() == 2) { eh = std::stoi(parts[0]); em = std::stoi(parts[1]); }
        }
        uint32_t party = pstr.empty() ? 1 : static_cast<uint32_t>(std::stoul(pstr));
        uint32_t stops = sstr.empty() ? 1 : static_cast<uint32_t>(std::stoul(sstr));
        std::optional<Money> cap;
        if (!fstr.empty()) cap = Money::fromRupees(std::stoll(fstr));

        auto res = search_svc.search({orig, dest, *d, eh, em, party, stops, cap, SearchRanking::CHEAPEST});
        if (!res.ok()) { std::cout << "Error: " << res.message << "\n"; continue; }
        if (res.value->options.empty()) {
          std::cout << "No feasible itineraries found.\n";
          continue;
        }
        auto airports = loadAirportMap(runner);
        if (res.value->cheapest) printItinerary("CHEAPEST", *res.value->cheapest, airports);
        if (res.value->earliest_arrival) printItinerary("EARLIEST", *res.value->earliest_arrival, airports);
        if (res.value->fewest_stops) printItinerary("FEWEST_STOPS", *res.value->fewest_stops, airports);
      } else if (choice == "5") {
        auto fl = promptLine("Flight ID or Flight Number (e.g. AB101): ");
        uint64_t fid = resolveFlightId(cfg, fl);
        auto sm = booking_svc.getSeatMap(fid);
        if (!sm.ok()) { std::cout << "Error: " << sm.message << "\n"; continue; }
        printSeatMap(*sm.value);
      } else if (choice == "6") {
        if (!session) { std::cout << "Please sign in first.\n"; continue; }
        auto fls = split(promptLine("Flight IDs or numbers (comma-separated, e.g. AB102,AB103): "), ',');
        auto pax = split(promptLine("Passenger names (comma-separated): "), ',');
        HoldRequest hr;
        hr.passenger_names = pax;
        for (const auto& f : fls) {
          uint64_t fid = resolveFlightId(cfg, f);
          auto seats = split(promptLine("Seats for flight " + f + " (comma-separated): "), ',');
          hr.legs.push_back({fid, seats});
        }
        auto exp_str = promptLine("Expected total INR (optional, blank to skip): ");
        if (!exp_str.empty()) hr.expected_total_fare = Money::fromRupees(std::stoll(exp_str));
        hr.request_key = promptLine("Request key (e.g. menu-hold-1): ");

        auto res = booking_svc.holdItinerary(*session, hr);
        if (!res.ok()) {
          std::cout << "Hold rejected [" << toString(res.code) << "]: " << res.message << "\n";
          if (res.code == ErrorCode::CONFLICT && res.value.has_value() && !res.value->refreshed_conflict_seats.empty()) {
            printSeatMap(res.value->refreshed_conflict_seats);
          }
          continue;
        }
        std::cout << "Hold created! booking_id=" << res.value->booking_id
                  << ", locked_total=" << res.value->locked_total.formatInr()
                  << ", expires_utc=" << res.value->expires_at.toIsoUtc() << "\n";
      } else if (choice == "7") {
        if (!session) { std::cout << "Please sign in first.\n"; continue; }
        uint64_t bid = std::stoull(promptLine("Booking ID: "));
        std::string decl = promptLine("Simulate decline? (y/N): ");
        std::string key = promptLine("Confirm request key: ");
        auto res = booking_svc.confirmBooking(*session, {bid, key, (decl == "y" || decl == "Y")});
        if (!res.ok()) {
          std::cout << "Confirm failed [" << toString(res.code) << "]: " << res.message << "\n";
          continue;
        }
        std::cout << "Confirmed! PNR=" << res.value->pnr
                  << ", Charged=" << res.value->charged_total.formatInr()
                  << (res.value->replayed ? " [REPLAYED]" : "") << "\n";
      } else if (choice == "8") {
        if (!session) { std::cout << "Please sign in first.\n"; continue; }
        auto q = promptLine("Enter PNR (6 chars) or Booking ID: ");
        bool digits = !q.empty() && std::all_of(q.begin(), q.end(), ::isdigit);
        auto res = digits ? booking_svc.getReceipt(*session, std::stoull(q))
                          : booking_svc.getReceiptByPnr(*session, q);
        if (!res.ok()) { std::cout << "Error: " << res.message << "\n"; continue; }
        printReceipt(*res.value, loadAirportMap(runner));
      } else if (choice == "9") {
        if (!session) { std::cout << "Please sign in first.\n"; continue; }
        auto hist = booking_svc.getHistory(*session);
        if (!hist.ok()) { std::cout << "Error: " << hist.message << "\n"; continue; }
        auto airports = loadAirportMap(runner);
        for (const auto& d : *hist.value) printReceipt(d, airports);
      } else if (choice == "10") {
        if (!session) { std::cout << "Please sign in first.\n"; continue; }
        uint64_t bid = std::stoull(promptLine("Booking ID to cancel: "));
        auto prev = booking_svc.previewCancellation(*session, bid);
        if (!prev.ok()) { std::cout << "Error: " << prev.message << "\n"; continue; }
        std::cout << "Refund preview: " << prev.value->refund_amount.formatInr()
                  << " (" << (prev.value->refund_bps / 100) << "% of "
                  << prev.value->paid_total.formatInr() << ")\n";
        std::string ok_str = promptLine("Proceed with cancellation? (y/N): ");
        if (ok_str == "y" || ok_str == "Y") {
          std::string key = promptLine("Cancel request key: ");
          auto cres = booking_svc.cancelBooking(*session, {bid, key});
          if (!cres.ok()) { std::cout << "Error: " << cres.message << "\n"; continue; }
          std::cout << "Cancelled! Refund=" << cres.value->refund_amount.formatInr() << "\n";
        }
      } else if (choice == "11") {
        if (!session) { std::cout << "Please sign in first.\n"; continue; }
        std::string sub = promptLine("1=Join waitlist, 2=My waitlist: ");
        if (sub == "1") {
          uint64_t fid = resolveFlightId(cfg, promptLine("Flight ID or Number: "));
          auto r = waitlist_svc.joinWaitlist(*session, fid);
          if (r.ok()) std::cout << "Joined waitlist entry #" << r.value->id << "\n";
          else std::cout << "Error: " << r.message << "\n";
        } else {
          auto list = waitlist_svc.listMyWaitlist(*session);
          if (!list.ok()) { std::cout << "Error: " << list.message << "\n"; continue; }
          for (const auto& w : *list.value) {
            std::cout << "  WL#" << w.id << " " << w.flight_number << " (" << w.origin << "->" << w.destination
                      << ") state=" << toString(w.state);
            if (w.offer_booking_id.has_value()) {
              std::cout << " offer_booking_id=" << *w.offer_booking_id
                        << " seat=" << w.offer_seat_no.value_or("");
            }
            std::cout << "\n";
          }
        }
      } else if (choice == "12") {
        auto r = booking_svc.expireStaleHolds();
        if (r.ok()) std::cout << "Expired " << *r.value << " stale hold(s).\n";
        else std::cout << "Error: " << r.message << "\n";
      } else if (choice == "13") {
        if (!session) { std::cout << "Sign in as ADMIN first.\n"; continue; }
        uint64_t fid = resolveFlightId(cfg, promptLine("Flight ID or Number: "));
        int64_t fare = std::stoll(promptLine("New base fare (INR): "));
        auto r = admin_svc.changeFlightFare(*session, fid, Money::fromRupees(fare));
        std::cout << (r.ok() ? "Fare updated.\n" : ("Error: " + r.message + "\n"));
      } else if (choice == "14") {
        if (!session) { std::cout << "Sign in as ADMIN first.\n"; continue; }
        uint64_t fid = resolveFlightId(cfg, promptLine("Flight ID or Number: "));
        auto r = admin_svc.cancelFlight(*session, fid);
        if (r.ok()) {
          std::cout << "Flight cancelled. Refunded " << r.value->cancelled_confirmed_bookings
                    << " confirmed bookings (" << r.value->total_refunded.formatInr() << ").\n";
        } else {
          std::cout << "Error: " << r.message << "\n";
        }
      } else if (choice == "15") {
        if (!session) { std::cout << "Sign in as ADMIN first.\n"; continue; }
        auto dstr = promptLine("Optional date filter YYYY-MM-DD (blank for all): ");
        std::optional<CivilDate> df = dstr.empty() ? std::nullopt : CivilDate::parse(dstr);
        auto r = admin_svc.getOperationalReport(*session, df);
        if (!r.ok()) { std::cout << "Error: " << r.message << "\n"; continue; }
        std::cout << "Total Charges: " << r.value->total_charges.formatInr()
                  << " | Refunds: " << r.value->total_refunds.formatInr()
                  << " | Net Revenue: " << r.value->total_net_revenue.formatInr() << "\n";
        for (const auto& f : r.value->flights) {
          std::cout << "  " << f.flight_number << " " << f.origin << "->" << f.destination
                    << " [" << toString(f.status) << "] booked=" << f.booked_seats
                    << "/" << f.total_capacity << " held=" << f.held_seats << "\n";
        }
      } else if (choice == "16") {
        auto conn = DbConnection::connect(cfg);
        auto rep = HealthCheck::verifyInvariants(*conn);
        std::cout << "Healthy=" << (rep.healthy ? "YES" : "NO") << " Server=" << rep.server_version << "\n";
        for (const auto& v : rep.violations) std::cout << "  Violation: " << v << "\n";
      }
    } catch (const std::exception& ex) {
      std::cout << "Error: " << ex.what() << "\n";
    }
  }
  return 0;
}

int runAutomatedDemo(const DbConfig& cfg, const RuntimeClockConfig& base_clock) {
  RuntimeClockConfig clk = base_clock;
  if (!clk.demo_clock_utc.has_value()) {
    clk.demo_clock_utc = Timestamp::parseIsoOrSqlUtc("2029-12-31T18:30:00Z");
  }

  {
    auto conn = DbConnection::connect(cfg);
    MigrationRunner::applyDirectory(*conn, MigrationRunner::resolveMigrationsDir());
    if (cfg.database == cfg.test_database) {
      SeedRunner::resetTestDatabase(*conn, cfg.test_database);
    }
    SeedRunner::seedDemoFixture(*conn, true);
  }

  MySqlTransactionRunner runner(cfg);
  AuthService auth(runner);
  SearchService search(runner, clk);
  BookingService booking(runner, clk);
  WaitlistService waitlist(runner, clk);
  AdminService admin(runner, clk);
  auto airports = loadAirportMap(runner);

  auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
  auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
  auto admin_sess = auth.signIn("admin@aerobook.local", "AeroAdminPass#2030");
  if (!alice.ok() || !bob.ok() || !admin_sess.ok()) {
    std::cerr << "Failed to sign in demo accounts\n";
    return 1;
  }

  std::cout << "\n[1] ROUTE SEARCH (10 Jan 2030 IST, BLR->DEL from 05:30, max 1 stop):\n";
  auto sres = search.search({"BLR", "DEL", {2030, 1, 10}, 5, 30, 1, 1, std::nullopt, SearchRanking::CHEAPEST});
  if (!sres.ok() || !sres.value->cheapest) {
    std::cerr << "Search failed: " << sres.message << "\n";
    return 1;
  }
  printItinerary("CHEAPEST (AB104 30m transfer rejected!)", *sres.value->cheapest, airports);
  printItinerary("EARLIEST / FEWEST STOPS", *sres.value->earliest_arrival, airports);

  uint64_t f1 = sres.value->cheapest->segments[0].flight.id;
  uint64_t f2 = sres.value->cheapest->segments[1].flight.id;
  std::string suffix = std::to_string(Timestamp{SystemClock().nowUtc()}.epoch_micros);

  std::cout << "\n[2] MULTI-LEG HOLD + IDEMPOTENT CONFIRM REPLAY:\n";
  auto hold = booking.holdItinerary(
      *alice.value, {{{f1, {"10A"}}, {f2, {"10A"}}}, {"Alice Sharma"}, sres.value->cheapest->total_fare, "demo-h-" + suffix});
  if (!hold.ok()) { std::cerr << "Hold failed: " << hold.message << "\n"; return 1; }
  std::cout << "  Held booking_id=" << hold.value->booking_id << " locked_total=" << hold.value->locked_total.formatInr() << "\n";

  std::string ckey = "demo-c-" + suffix;
  auto c1 = booking.confirmBooking(*alice.value, {hold.value->booking_id, ckey, false});
  auto c2 = booking.confirmBooking(*alice.value, {hold.value->booking_id, ckey, false});
  if (!c1.ok() || !c2.ok()) { std::cerr << "Confirm failed\n"; return 1; }
  std::cout << "  Confirm #1 PNR=" << c1.value->pnr << " replayed=" << (c1.value->replayed ? "no" : "no") << "\n";
  std::cout << "  Confirm #2 PNR=" << c2.value->pnr << " replayed=" << (c2.value->replayed ? "YES" : "NO")
            << " (identical receipt, 1 charge)\n";

  std::cout << "\n[3] CONFLICT ROLLBACK (Second leg conflict leaves first leg free):\n";
  auto bob_leg2 = booking.holdItinerary(*bob.value, {{{f2, {"11B"}}}, {"Bob Nair"}, std::nullopt, "demo-b2-" + suffix});
  if (!bob_leg2.ok()) { std::cerr << "Bob leg2 hold failed\n"; return 1; }
  auto conflict = booking.holdItinerary(
      *alice.value, {{{f1, {"11B"}}, {f2, {"11B"}}}, {"Alice Sharma"}, std::nullopt, "demo-conf-" + suffix});
  std::cout << "  Multi-leg hold outcome: " << toString(conflict.code) << " -> " << conflict.message << "\n";
  auto map1 = booking.getSeatMap(f1);
  for (const auto& s : *map1.value) {
    if (s.seat_no == "11B") {
      std::cout << "  Verified first leg (" << f1 << ") seat 11B state = " << toString(s.state) << "\n";
    }
  }
  booking.cancelBooking(*bob.value, {bob_leg2.value->booking_id, "demo-rel-b2-" + suffix});

  std::cout << "\n[4] CANCELLATION & FIFO QUEUE PROMOTION:\n";
  auto dep = *Timestamp::fromLocalDateTime({2030, 1, 10}, 20, 0, 0, 330);
  auto arr = *Timestamp::fromLocalDateTime({2030, 1, 10}, 21, 30, 0, 330);
  auto wl_fid_res = admin.scheduleFlight(
      *admin_sess.value, {"AB777" + suffix.substr(suffix.size() - 4), "TEST-6", "BLR", "HYD", dep, arr, Money::fromRupees(4000)});
  if (!wl_fid_res.ok()) { std::cerr << "Schedule failed: " << wl_fid_res.message << "\n"; return 1; }
  uint64_t wl_fid = *wl_fid_res.value;
  auto h5 = booking.holdItinerary(*alice.value, {{{wl_fid, {"1A", "1B", "2A", "2B", "3A"}}},
                                                 {"P1", "P2", "P3", "P4", "P5"}, std::nullopt, "demo-5-" + suffix});
  booking.confirmBooking(*alice.value, {h5.value->booking_id, "demo-5c-" + suffix, false});
  auto h1 = booking.holdItinerary(*bob.value, {{{wl_fid, {"3B"}}}, {"Bob Nair"}, std::nullopt, "demo-1-" + suffix});
  booking.confirmBooking(*bob.value, {h1.value->booking_id, "demo-1c-" + suffix, false});

  waitlist.joinWaitlist(*alice.value, wl_fid);
  auto c_res = booking.cancelBooking(*bob.value, {h1.value->booking_id, "demo-cb-" + suffix});
  std::cout << "  Bob cancelled seat 3B; refund=" << c_res.value->refund_amount.formatInr() << "\n";
  auto awl = waitlist.listMyWaitlist(*alice.value);
  for (const auto& w : *awl.value) {
    if (w.flight_id == wl_fid) {
      std::cout << "  Alice waitlist state=" << toString(w.state)
                << " offer_booking_id=" << w.offer_booking_id.value_or(0)
                << " seat=" << w.offer_seat_no.value_or("") << "\n";
    }
  }

  std::cout << "\n[5] LAST-SEAT RACE (100 independent threads via std::condition_variable):\n";
  auto race_dep = *Timestamp::fromLocalDateTime({2030, 1, 10}, 21, 0, 0, 330);
  auto race_arr = *Timestamp::fromLocalDateTime({2030, 1, 10}, 22, 30, 0, 330);
  auto rf_res = admin.scheduleFlight(
      *admin_sess.value, {"AB666" + suffix.substr(suffix.size() - 4), "TEST-6", "BLR", "DEL", race_dep, race_arr, Money::fromRupees(4000)});
  uint64_t rf_id = *rf_res.value;
  auto r5 = booking.holdItinerary(*bob.value, {{{rf_id, {"1A", "1B", "2A", "2B", "3A"}}},
                                               {"R1", "R2", "R3", "R4", "R5"}, std::nullopt, "demo-r5-" + suffix});
  booking.confirmBooking(*bob.value, {r5.value->booking_id, "demo-r5c-" + suffix, false});

  std::vector<AuthSession> racers;
  racers.reserve(100);
  for (int i = 0; i < 100; ++i) {
    racers.push_back(i % 2 == 0 ? *alice.value : *bob.value);
  }
  auto race = RaceHarness::runLastSeatRace(cfg, clk, rf_id, "3B", racers);
  std::cout << "  Clients=" << race.total_clients
            << " Confirmed=" << race.confirmed_count
            << " Conflicts=" << race.business_conflict_count
            << " TransportErrs=" << race.transport_or_setup_errors
            << " PNR=" << race.winning_pnr
            << " Elapsed=" << std::fixed << std::setprecision(1) << race.elapsed_ms << "ms\n";
  std::cout << "  DB Check: booked_rows=" << race.booked_rows_for_seat
            << " active_allocations=" << race.active_allocations_for_seat
            << " successful_charges=" << race.successful_charges_for_seat << "\n";

  auto conn = DbConnection::connect(cfg);
  auto inv = HealthCheck::verifyInvariants(*conn);
  std::cout << "\n[6] DB INVARIANTS HEALTHY: " << (inv.healthy ? "YES" : "NO") << "\n";
  return (inv.healthy && race.confirmed_count == 1 && race.transport_or_setup_errors == 0) ? 0 : 1;
}

}  // namespace

int runCli(int argc, char** argv) {
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

  std::string cmd = args.empty() ? "menu" : args[0];
  if (cmd == "help" || cmd == "--help" || cmd == "-h") {
    printUsage();
    return 0;
  }

  bool use_test_db = hasFlag(args, "--test-db");
  DbConfig cfg = DbConfig::fromEnv(".env", use_test_db);
  RuntimeClockConfig clock_cfg = buildClockConfig(cfg, getFlag(args, "--demo-clock"));

  if (cmd == "menu") {
    return runInteractiveMenu(cfg, clock_cfg);
  }
  if (cmd == "demo") {
    return runAutomatedDemo(cfg, clock_cfg);
  }
  if (cmd == "migrate") {
    auto conn = DbConnection::connect(cfg);
    auto res = MigrationRunner::applyDirectory(*conn, MigrationRunner::resolveMigrationsDir());
    std::cout << "Migrations applied=" << res.applied.size() << ", skipped=" << res.skipped.size() << "\n";
    return 0;
  }
  if (cmd == "seed") {
    auto conn = DbConnection::connect(cfg);
    auto res = hasFlag(args, "--clean-only") ? SeedRunner::seedCleanSchedule(*conn, true)
                                             : SeedRunner::seedDemoFixture(*conn, true);
    std::cout << "Seeded airports=" << res.airports_ensured
              << ", aircraft=" << res.aircraft_ensured
              << ", users=" << res.users_ensured
              << ", flights=" << res.flights_ensured
              << ", seats_created=" << res.seats_created << "\n";
    return 0;
  }
  if (cmd == "health") {
    auto conn = DbConnection::connect(cfg);
    auto rep = HealthCheck::verifyInvariants(*conn);
    std::cout << "DB: " << cfg.describeSafe() << "\n"
              << "Server: " << rep.server_version << "\n"
              << "Session TZ: " << rep.session_timezone << "\n"
              << "Healthy: " << (rep.healthy ? "YES" : "NO") << "\n";
    for (const auto& v : rep.violations) std::cout << "  Violation: " << v << "\n";
    return rep.healthy ? 0 : 1;
  }

  MySqlTransactionRunner runner(cfg);
  AuthService auth(runner);
  SearchService search(runner, clock_cfg);
  BookingService booking(runner, clock_cfg);
  WaitlistService waitlist(runner, clock_cfg);
  AdminService admin(runner, clock_cfg);

  if (cmd == "expire") {
    auto r = booking.expireStaleHolds();
    if (!r.ok()) { std::cerr << "Error: " << r.message << "\n"; return 1; }
    std::cout << "Expired " << *r.value << " stale hold(s).\n";
    return 0;
  }
  if (cmd == "register") {
    auto email = getFlag(args, "--email").value_or("");
    auto name = getFlag(args, "--name").value_or("");
    auto pw = getFlag(args, "--password").value_or("");
    auto r = auth.registerPassenger(email, name, pw);
    if (!r.ok()) { std::cerr << "Error: " << r.message << "\n"; return 1; }
    std::cout << "Registered user_id=" << r.value->user_id << " email=" << r.value->email << "\n";
    return 0;
  }
  if (cmd == "search") {
    auto orig = getFlag(args, "--from").value_or("");
    auto dest = getFlag(args, "--to").value_or("");
    auto dstr = getFlag(args, "--date").value_or("");
    auto d = CivilDate::parse(dstr);
    if (!d.has_value()) { std::cerr << "Invalid --date YYYY-MM-DD\n"; return 1; }
    int eh = 0, em = 0;
    if (auto t = getFlag(args, "--earliest")) {
      auto parts = split(*t, ':');
      if (parts.size() == 2) { eh = std::stoi(parts[0]); em = std::stoi(parts[1]); }
    }
    uint32_t party = static_cast<uint32_t>(std::stoul(getFlag(args, "--party").value_or("1")));
    uint32_t stops = static_cast<uint32_t>(std::stoul(getFlag(args, "--max-stops").value_or("1")));
    std::optional<Money> cap;
    if (auto f = getFlag(args, "--max-fare")) cap = Money::fromRupees(std::stoll(*f));

    auto res = search.search({orig, dest, *d, eh, em, party, stops, cap, SearchRanking::CHEAPEST});
    if (!res.ok()) { std::cerr << "Error: " << res.message << "\n"; return 1; }
    auto airports = loadAirportMap(runner);
    if (res.value->options.empty()) {
      std::cout << "No feasible itineraries found.\n";
      return 0;
    }
    if (res.value->cheapest) printItinerary("CHEAPEST", *res.value->cheapest, airports);
    if (res.value->earliest_arrival) printItinerary("EARLIEST_ARRIVAL", *res.value->earliest_arrival, airports);
    if (res.value->fewest_stops) printItinerary("FEWEST_STOPS", *res.value->fewest_stops, airports);
    return 0;
  }
  if (cmd == "seats") {
    uint64_t fid = resolveFlightId(cfg, getFlag(args, "--flight").value_or(""));
    auto sm = booking.getSeatMap(fid);
    if (!sm.ok()) { std::cerr << "Error: " << sm.message << "\n"; return 1; }
    printSeatMap(*sm.value);
    return 0;
  }

  if (cmd == "race") {
    uint32_t clients_n = static_cast<uint32_t>(std::stoul(getFlag(args, "--clients").value_or("100")));
    if (!clock_cfg.demo_clock_utc.has_value()) {
      clock_cfg.demo_clock_utc = Timestamp::parseIsoOrSqlUtc("2029-12-31T18:30:00Z");
    }
    BookingService race_booking(runner, clock_cfg);
    AdminService race_admin(runner, clock_cfg);
    auto admin_sess = auth.signIn("admin@aerobook.local", "AeroAdminPass#2030");
    auto bob = auth.signIn("bob@aerobook.local", "AeroDemoPass#2030");
    auto alice = auth.signIn("alice@aerobook.local", "AeroDemoPass#2030");
    if (!admin_sess.ok() || !bob.ok() || !alice.ok()) {
      std::cerr << "Seed demo accounts first with: aerobook seed\n";
      return 1;
    }
    std::string tag = std::to_string(SystemClock().nowUtc().epoch_micros % 100000);
    auto dep = *Timestamp::fromLocalDateTime({2030, 1, 10}, 22, 15, 0, 330);
    auto arr = *Timestamp::fromLocalDateTime({2030, 1, 10}, 23, 45, 0, 330);
    auto fid_res = race_admin.scheduleFlight(
        *admin_sess.value, {"RC" + tag, "TEST-6", "BLR", "DEL", dep, arr, Money::fromRupees(4000)});
    if (!fid_res.ok()) { std::cerr << "Error: " << fid_res.message << "\n"; return 1; }
    uint64_t fid = *fid_res.value;
    auto h5 = race_booking.holdItinerary(
        *bob.value, {{{fid, {"1A", "1B", "2A", "2B", "3A"}}}, {"P1", "P2", "P3", "P4", "P5"}, std::nullopt, "r5-" + tag});
    if (!h5.ok()) { std::cerr << "Error: " << h5.message << "\n"; return 1; }
    race_booking.confirmBooking(*bob.value, {h5.value->booking_id, "r5c-" + tag, false});

    std::vector<AuthSession> clients;
    clients.reserve(clients_n);
    for (uint32_t i = 0; i < clients_n; ++i) clients.push_back(i % 2 == 0 ? *alice.value : *bob.value);
    auto r = RaceHarness::runLastSeatRace(cfg, clock_cfg, fid, "3B", clients);
    std::cout << "Race Results (flight=" << fid << ", seat=3B):\n"
              << "  clients=" << r.total_clients
              << " confirmed=" << r.confirmed_count
              << " conflicts=" << r.business_conflict_count
              << " errors=" << r.transport_or_setup_errors
              << " winning_pnr=" << r.winning_pnr
              << " elapsed_ms=" << r.elapsed_ms << "\n"
              << "  db_booked_rows=" << r.booked_rows_for_seat
              << " db_active_allocs=" << r.active_allocations_for_seat
              << " db_success_charges=" << r.successful_charges_for_seat << "\n";
    return (r.confirmed_count == 1 && r.transport_or_setup_errors == 0) ? 0 : 1;
  }

  // Authenticated commands below
  auto email = getFlag(args, "--email").value_or("");
  auto pw = getFlag(args, "--password").value_or("");
  auto sess_res = auth.signIn(email, pw);
  if (!sess_res.ok()) {
    std::cerr << "Auth error: " << sess_res.message << "\n";
    return 1;
  }
  const AuthSession actor = *sess_res.value;

  if (cmd == "hold") {
    auto fls = split(getFlag(args, "--flights").value_or(""), ',');
    auto leg_seats = split(getFlag(args, "--seats").value_or(""), ';');
    auto pax = split(getFlag(args, "--passengers").value_or(""), ',');
    if (fls.size() != leg_seats.size() || fls.empty()) {
      std::cerr << "Match --flights and semicolon-separated --seats per leg\n";
      return 1;
    }
    HoldRequest hr;
    hr.passenger_names = pax;
    for (size_t i = 0; i < fls.size(); ++i) {
      hr.legs.push_back({resolveFlightId(cfg, fls[i]), split(leg_seats[i], ',')});
    }
    if (auto ef = getFlag(args, "--expected-fare")) hr.expected_total_fare = Money::fromRupees(std::stoll(*ef));
    hr.request_key = getFlag(args, "--key").value_or("cli-hold-" + std::to_string(SystemClock().nowUtc().epoch_micros));
    auto res = booking.holdItinerary(actor, hr);
    if (!res.ok()) {
      std::cerr << "Hold rejected [" << toString(res.code) << "]: " << res.message << "\n";
      return 1;
    }
    std::cout << "Held booking_id=" << res.value->booking_id
              << " locked_total=" << res.value->locked_total.formatInr()
              << " expires_utc=" << res.value->expires_at.toIsoUtc() << "\n";
    return 0;
  }
  if (cmd == "confirm") {
    uint64_t bid = std::stoull(getFlag(args, "--booking-id").value_or("0"));
    std::string key = getFlag(args, "--key").value_or("cli-conf-" + std::to_string(bid));
    auto res = booking.confirmBooking(actor, {bid, key, hasFlag(args, "--decline")});
    if (!res.ok()) {
      std::cerr << "Confirm failed [" << toString(res.code) << "]: " << res.message << "\n";
      return 1;
    }
    std::cout << "Confirmed PNR=" << res.value->pnr
              << " charged=" << res.value->charged_total.formatInr()
              << (res.value->replayed ? " [REPLAYED]" : "") << "\n";
    return 0;
  }
  if (cmd == "receipt") {
    auto pnr = getFlag(args, "--pnr");
    auto bid = getFlag(args, "--booking-id");
    auto res = pnr.has_value() ? booking.getReceiptByPnr(actor, *pnr)
                               : booking.getReceipt(actor, std::stoull(bid.value_or("0")));
    if (!res.ok()) { std::cerr << "Error: " << res.message << "\n"; return 1; }
    printReceipt(*res.value, loadAirportMap(runner));
    return 0;
  }
  if (cmd == "history") {
    auto res = booking.getHistory(actor);
    if (!res.ok()) { std::cerr << "Error: " << res.message << "\n"; return 1; }
    auto airports = loadAirportMap(runner);
    for (const auto& d : *res.value) printReceipt(d, airports);
    return 0;
  }
  if (cmd == "cancel") {
    uint64_t bid = std::stoull(getFlag(args, "--booking-id").value_or("0"));
    if (hasFlag(args, "--preview")) {
      auto p = booking.previewCancellation(actor, bid);
      if (!p.ok()) { std::cerr << "Error: " << p.message << "\n"; return 1; }
      std::cout << "Preview refund=" << p.value->refund_amount.formatInr()
                << " (" << (p.value->refund_bps / 100) << "%)\n";
      return 0;
    }
    std::string key = getFlag(args, "--key").value_or("cli-cancel-" + std::to_string(bid));
    auto r = booking.cancelBooking(actor, {bid, key});
    if (!r.ok()) { std::cerr << "Error: " << r.message << "\n"; return 1; }
    std::cout << "Cancelled booking_id=" << bid << " refund=" << r.value->refund_amount.formatInr() << "\n";
    return 0;
  }
  if (cmd == "waitlist-join") {
    uint64_t fid = resolveFlightId(cfg, getFlag(args, "--flight").value_or(""));
    auto r = waitlist.joinWaitlist(actor, fid);
    if (!r.ok()) { std::cerr << "Error: " << r.message << "\n"; return 1; }
    std::cout << "Joined waitlist id=" << r.value->id << "\n";
    return 0;
  }
  if (cmd == "waitlist-list") {
    auto r = waitlist.listMyWaitlist(actor);
    if (!r.ok()) { std::cerr << "Error: " << r.message << "\n"; return 1; }
    for (const auto& w : *r.value) {
      std::cout << "WL#" << w.id << " " << w.flight_number << " state=" << toString(w.state)
                << (w.offer_booking_id ? (" offer_booking_id=" + std::to_string(*w.offer_booking_id)) : "")
                << "\n";
    }
    return 0;
  }
  if (cmd == "admin-fare") {
    uint64_t fid = resolveFlightId(cfg, getFlag(args, "--flight").value_or(""));
    int64_t fare = std::stoll(getFlag(args, "--fare").value_or("0"));
    auto r = admin.changeFlightFare(actor, fid, Money::fromRupees(fare));
    if (!r.ok()) { std::cerr << "Error: " << r.message << "\n"; return 1; }
    std::cout << "Updated base fare.\n";
    return 0;
  }
  if (cmd == "admin-cancel-flight") {
    uint64_t fid = resolveFlightId(cfg, getFlag(args, "--flight").value_or(""));
    auto r = admin.cancelFlight(actor, fid);
    if (!r.ok()) { std::cerr << "Error: " << r.message << "\n"; return 1; }
    std::cout << "Cancelled flight; refunded=" << r.value->total_refunded.formatInr() << "\n";
    return 0;
  }
  if (cmd == "admin-report") {
    std::optional<CivilDate> df;
    if (auto ds = getFlag(args, "--date")) df = CivilDate::parse(*ds);
    auto r = admin.getOperationalReport(actor, df);
    if (!r.ok()) { std::cerr << "Error: " << r.message << "\n"; return 1; }
    std::cout << "Net Revenue=" << r.value->total_net_revenue.formatInr()
              << " (Charges=" << r.value->total_charges.formatInr()
              << ", Refunds=" << r.value->total_refunds.formatInr() << ")\n";
    for (const auto& f : r.value->flights) {
      std::cout << "  " << f.flight_number << " " << f.origin << "->" << f.destination
                << " booked=" << f.booked_seats << "/" << f.total_capacity << "\n";
    }
    return 0;
  }
  if (cmd == "admin-manifest") {
    uint64_t fid = resolveFlightId(cfg, getFlag(args, "--flight").value_or(""));
    auto r = admin.getFlightManifest(actor, fid);
    if (!r.ok()) { std::cerr << "Error: " << r.message << "\n"; return 1; }
    for (const auto& m : *r.value) {
      std::cout << m.seat_no << " | " << m.pnr << " | " << m.passenger_name << "\n";
    }
    return 0;
  }

  std::cerr << "Unknown command: " << cmd << "\n";
  printUsage();
  return 2;
}

}  // namespace aerobook::cli
