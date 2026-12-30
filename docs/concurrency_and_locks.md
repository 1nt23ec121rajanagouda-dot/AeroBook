# Concurrency, Lock Ordering, and Failure Recovery

## Global 5-Tier Lock Order

Every mutating transaction in AeroBook acquires InnoDB row locks in one strict global hierarchy (`src/services/booking_service.cpp`, `src/services/admin_service.cpp`, `src/db/mysql_transaction_runner.cpp`):

1. **Tier 1 — `requests`**: `(actor_user_id, operation, request_key)`
2. **Tier 2 — `flights`**: sorted ascending by `flight_id` (`ORDER BY f.id ASC FOR UPDATE OF f`)
3. **Tier 3 — `bookings`**: sorted ascending by `booking_id` (`ORDER BY id ASC FOR UPDATE`)
4. **Tier 4 — `seats`**: sorted ascending by `(flight_id, seat_no)` (`ORDER BY flight_id ASC, seat_no ASC FOR UPDATE`)
5. **Tier 5 — `waitlist`**: sorted ascending by `(flight_id, joined_at, id)` (`ORDER BY w.joined_at ASC, w.id ASC FOR UPDATE OF w`)

### Avoiding Lock-Order Inversion on `Confirm` / `Cancel` / `Expire`

`Hold` knows `flight_id`s upfront and locks `flights` before creating `bookings`. In contrast, `Confirm`, `Cancel`, and `ExpireStaleHolds` start with only `booking_id`. If they locked `bookings` before `flights`, they could deadlock against `AdminCancelFlight` (which locks `flights` then `bookings`).

Because `booking_segments` is immutable once created, `Confirm`, `Cancel`, and `ExpireStaleHolds` first perform an unlocked `SELECT DISTINCT flight_id FROM booking_segments WHERE booking_id = ? ORDER BY flight_id ASC`, and then acquire **Tier 2 (`flights`) before Tier 3 (`bookings`)**.

## Stale Reads, Expiry Races, and Retries

- **Re-reading under lock**: Dynamic occupancy pricing, flight status, seat state, booking state, and `UTC_TIMESTAMP(6) < expires_at` are always re-checked *after* acquiring `FOR UPDATE` locks.
- **Expiry vs Confirmation race**: Both `ConfirmBooking` and `ExpireStaleHolds` lock `flights -> booking -> seats`. Only the winner observes `state = 'HELD'` and performs the state transition (`CONFIRMED` or `EXPIRED`); the loser observes the already-transitioned state and never overwrites a confirmed seat.
- **Transient retries**: `MySqlTransactionRunner` wraps each transaction in `TransactionGuard` (RAII rollback on drop) and retries MySQL deadlock (`1213`) and lock-wait timeout (`1205`) up to 5 times with linear backoff.

## Real Bug Caught by the 100-Client Race Test

During Stage D testing (`LastSeatRace100ClientsRepeated`), the initial `lockOrInsertRequest` implementation executed `SELECT ... FOR UPDATE` on `requests` *before* `INSERT INTO requests`. Under InnoDB `REPEATABLE READ`, 100 concurrent clients inserting distinct keys simultaneously acquired shared gap locks on the empty index gap and then deadlocked waiting for insert-intention locks (`76/100` deadlocks).

Switching `lockOrInsertRequest` to **insert first** (taking only a record lock on the new unique key) and falling back to `SELECT ... FOR UPDATE` only on `ER_DUP_ENTRY` (`1062`) eliminated the gap-lock deadlock completely (`1/100` confirmed, `99/100` clean business conflicts, `0` transport/deadlock errors).

## Non-Recursive Waitlist Promotion

`BookingService::expireStaleHolds` fetches a fixed snapshot list of expired booking IDs up front. For each expired offer booking:
1. Marks the prior `OFFERED` waitlist row as `EXPIRED` before scanning for the next `WAITING` member.
2. Creates a **fresh** `HELD` offer booking with `expires_at = UTC_TIMESTAMP(6) + 300s` (strictly in the future).
3. Never scans or expires newly created offer rows inside the same sweep, making recursive promotion loops impossible.
