#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "domain/money.hpp"
#include "domain/time.hpp"
#include "domain/types.hpp"

namespace aerobook::services {

struct IdempotencyRecord {
  uint64_t id = 0;
  uint64_t actor_user_id = 0;
  std::string operation;
  std::string request_key;
  std::string payload_hash;
  std::string status;  // IN_PROGRESS, COMPLETED, FAILED
  std::optional<uint64_t> booking_id;
  std::string result_json;
};

struct BookingDetails {
  domain::Booking booking;
  std::vector<domain::BookingSegment> segments;
  std::vector<domain::Passenger> passengers;
  std::vector<domain::SeatAllocation> allocations;
  std::vector<domain::PaymentRecord> payments;
};

struct FlightOccupancyRow {
  uint64_t flight_id = 0;
  std::string flight_number;
  std::string origin;
  std::string destination;
  domain::Timestamp departure_utc;
  domain::FlightStatus status = domain::FlightStatus::SCHEDULED;
  uint32_t total_capacity = 0;
  uint32_t booked_seats = 0;
  uint32_t held_seats = 0;
  uint32_t free_seats = 0;
  domain::Money current_base_fare;
};

struct RouteRevenueRow {
  std::string origin;
  std::string destination;
  uint64_t confirmed_bookings = 0;
  uint64_t cancelled_bookings = 0;
  domain::Money gross_charges;
  domain::Money total_refunds;
  domain::Money net_revenue;
};

struct OperationalReport {
  std::vector<FlightOccupancyRow> flights;
  std::vector<RouteRevenueRow> routes;
  domain::Money total_charges;
  domain::Money total_refunds;
  domain::Money total_net_revenue;
  uint64_t total_confirmed_bookings = 0;
  uint64_t total_cancelled_bookings = 0;
};

struct ManifestEntry {
  std::string pnr;
  std::string passenger_name;
  std::string seat_no;
  std::string account_email;
};

// Pure virtual transactional persistence interface used by services without leaking MySQL types.
class ITransactionContext {
 public:
  virtual ~ITransactionContext() = default;

  virtual domain::Timestamp dbUtcNow() = 0;
  virtual bool isDemoClockAllowed() = 0;

  // Users
  virtual std::optional<domain::User> findUserByEmail(const std::string& normalized_email) = 0;
  virtual std::optional<domain::User> findUserById(uint64_t user_id) = 0;
  virtual uint64_t insertUser(const std::string& normalized_email,
                              const std::string& full_name,
                              const std::string& password_hash,
                              domain::UserRole role) = 0;

  // Catalog & flights
  virtual std::unordered_map<std::string, domain::Airport> listAirports() = 0;
  virtual std::optional<domain::Airport> findAirport(const std::string& code) = 0;
  virtual void upsertAirport(const domain::Airport& airport) = 0;

  virtual std::optional<domain::Aircraft> findAircraftByModel(const std::string& model_code) = 0;
  virtual uint64_t insertAircraft(const domain::Aircraft& aircraft) = 0;

  virtual std::vector<domain::Flight> listFlightsWithCounts() = 0;
  virtual std::optional<domain::Flight> findFlightById(uint64_t flight_id) = 0;
  virtual uint64_t insertFlightWithSeats(const domain::Flight& flight,
                                         const std::vector<std::string>& seat_numbers) = 0;
  virtual void updateFlightBaseFare(uint64_t flight_id, domain::Money new_base_fare) = 0;
  virtual void updateFlightStatus(uint64_t flight_id, domain::FlightStatus status) = 0;

  // Tier 1: Idempotency requests (FOR UPDATE)
  virtual std::optional<IdempotencyRecord> lockOrInsertRequest(
      uint64_t actor_user_id,
      const std::string& operation,
      const std::string& request_key,
      const std::string& payload_hash) = 0;
  virtual void updateRequestOutcome(uint64_t request_id,
                                    const std::string& status,
                                    std::optional<uint64_t> booking_id,
                                    const std::string& result_json) = 0;

  // Tier 2: Flights (ascending id FOR UPDATE)
  virtual std::vector<domain::Flight> lockFlightsByIds(const std::vector<uint64_t>& sorted_flight_ids) = 0;

  // Tier 3: Bookings
  virtual std::vector<uint64_t> findFlightIdsForBookingUnlocked(uint64_t booking_id) = 0;
  virtual std::vector<uint64_t> findExpiredHeldBookingIdsUnlocked(size_t limit) = 0;
  virtual std::vector<uint64_t> findActiveBookingIdsForFlightUnlocked(uint64_t flight_id) = 0;
  virtual std::optional<domain::Booking> lockBookingById(uint64_t booking_id) = 0;
  virtual std::vector<domain::Booking> lockBookingsByIds(const std::vector<uint64_t>& sorted_booking_ids) = 0;
  virtual std::optional<BookingDetails> getBookingDetails(uint64_t booking_id) = 0;
  virtual std::optional<uint64_t> findBookingIdByPnr(const std::string& pnr) = 0;
  virtual std::vector<BookingDetails> listBookingsForUser(uint64_t user_id) = 0;

  virtual uint64_t insertHeldBooking(uint64_t user_id,
                                     uint32_t party_size,
                                     domain::Money locked_total,
                                     domain::Timestamp expires_at) = 0;
  virtual uint64_t insertSegment(uint64_t booking_id,
                                 uint32_t segment_seq,
                                 uint64_t flight_id,
                                 domain::Money unit_fare) = 0;
  virtual uint64_t insertPassenger(uint64_t booking_id,
                                   uint32_t passenger_seq,
                                   const std::string& full_name) = 0;
  virtual void markBookingConfirmed(uint64_t booking_id, const std::string& pnr) = 0;
  virtual bool tryMarkBookingConfirmedWithPnr(uint64_t booking_id, const std::string& pnr) = 0;
  virtual void markBookingState(uint64_t booking_id, domain::BookingState new_state) = 0;

  // Tier 4: Seats & allocations
  virtual std::vector<domain::Seat> listSeatsForFlight(uint64_t flight_id) = 0;
  virtual std::vector<domain::Seat> lockSpecificSeats(
      const std::vector<std::pair<uint64_t, std::string>>& sorted_flight_seats) = 0;
  virtual std::vector<domain::Seat> lockSeatsForFlight(uint64_t flight_id) = 0;
  virtual std::vector<domain::Seat> lockSeatsForBooking(uint64_t booking_id) = 0;

  virtual void setSeatHeld(uint64_t flight_id, const std::string& seat_no,
                           uint64_t booking_id, domain::Timestamp expires_at) = 0;
  virtual void setSeatBooked(uint64_t flight_id, const std::string& seat_no,
                             uint64_t booking_id) = 0;
  virtual void setSeatFree(uint64_t flight_id, const std::string& seat_no) = 0;

  virtual void insertSeatAllocation(uint64_t booking_id, uint64_t segment_id, uint64_t passenger_id,
                                    uint64_t flight_id, const std::string& seat_no) = 0;
  virtual void releaseAllocationsForBooking(uint64_t booking_id) = 0;

  // Payments
  virtual void insertPayment(uint64_t booking_id, domain::PaymentType tx_type, domain::Money amount,
                             domain::PaymentOutcome outcome, const std::string& reason) = 0;
  virtual std::optional<domain::PaymentRecord> findSuccessfulCharge(uint64_t booking_id) = 0;

  // Tier 5: Waitlist
  virtual std::vector<domain::WaitlistEntry> lockWaitlistForFlight(uint64_t flight_id) = 0;
  virtual std::vector<domain::WaitlistEntry> listWaitlistForUser(uint64_t user_id) = 0;
  virtual uint64_t insertWaitlistEntry(uint64_t flight_id, uint64_t user_id) = 0;
  virtual void markWaitlistOffered(uint64_t waitlist_id, uint64_t offer_booking_id,
                                   const std::string& seat_no, domain::Timestamp offer_expires_at) = 0;
  virtual void markWaitlistState(uint64_t waitlist_id, domain::WaitlistState new_state) = 0;
  virtual std::optional<domain::WaitlistEntry> lockWaitlistByOfferBookingId(uint64_t booking_id) = 0;

  // Audit & Reports
  virtual void insertAuditLog(std::optional<uint64_t> actor_user_id,
                              const std::string& action,
                              const std::string& object_type,
                              const std::string& object_id,
                              const std::string& details) = 0;
  virtual std::vector<domain::AuditLogEntry> listAuditLogsForObject(const std::string& object_type,
                                                                    const std::string& object_id) = 0;
  virtual OperationalReport buildOperationalReport(const std::optional<domain::CivilDate>& date_filter) = 0;
  virtual std::vector<ManifestEntry> getFlightManifest(uint64_t flight_id) = 0;
};

class ITransactionRunner {
 public:
  virtual ~ITransactionRunner() = default;

  // Executes callback inside an ACID transaction with bounded retries on transient lock deadlocks/timeouts.
  virtual domain::VoidResult runInTransaction(
      const std::function<domain::VoidResult(ITransactionContext&)>& fn,
      bool read_only = false) = 0;
};

}  // namespace aerobook::services
