# AeroBook Interview & Demo Guide

## 5-Minute Interview Demonstration Script

Use `./scripts/run_demo.sh` or run each step individually with `./build/aerobook`:

1. **Minute 1 — Time-Aware Routing (`AB104` Rejected)**:
   - Run `./build/aerobook search --from BLR --to DEL --date 2030-01-10 --earliest 05:30 --max-stops 1 --demo-clock 2029-12-31T18:30:00Z`.
   - Point out why `AB102 + AB104` (`INR 3,500`) is rejected: `AB102` lands in `BOM` at `08:30`, `AB104` departs at `09:00` (30-minute transfer < 45-minute minimum). `AB102 + AB103` (`INR 4,300`, 90-minute transfer) wins `CHEAPEST`, while `AB101` (`INR 5,000`) wins `EARLIEST_ARRIVAL` and `FEWEST_STOPS`.
   - Verify `--max-fare 4000` returns no feasible itinerary.
2. **Minute 2 — Atomic Hold + Idempotent Replay**:
   - Hold `AB102` + `AB103`, show locked total (`INR 4,300`) and 5-minute DB UTC expiry.
   - Confirm twice with the same `--key`; show the second call returns `[REPLAYED]` with the exact same PNR and only one `CHARGE` row in `payments`.
3. **Minute 3 — 100-Client Last-Seat Race**:
   - Run `./build/aerobook race --clients 100 --test-db`.
   - Explain why an in-process mutex fails across separate CLI processes, whereas InnoDB row locks on `flights` (`Tier 2`) and `(flight_id, seat_no)` (`Tier 4`) plus `uq_alloc_active_seat` guarantee `confirmed=1`, `conflicts=99`, `errors=0`, `booked_rows=1`, `active_allocs=1`, and `success_charges=1`.
4. **Minute 4 — Cancellation Refund & FIFO Waitlist Offer**:
   - Show `./build/aerobook demo --test-db` step `[4]`: cancelling one confirmed seat refunds according to the time tier and promotes the oldest `WAITING` user into a fresh 5-minute `OFFERED` booking while keeping the seat `HELD` so newcomers cannot bypass the queue.
5. **Minute 5 — Lock Ordering Trade-off & Real Bug Story**:
   - Discuss flight-level serialization (`FOR UPDATE OF f` simplifies occupancy pricing and prevents seat/waitlist deadlocks at the cost of serializing concurrent bookings on the same popular flight).
   - Share the real `REPEATABLE READ` gap-lock deadlock exposed by the 100-client race test in `lockOrInsertRequest` and how insert-first + `1062` fallback solved it.

## Complexity Notes

- **Graph Construction**: Grouping scheduled flights by origin and sorting by `(departure_utc, id)` takes `O(F log F)` for `F` flights. Binary-searching the `[arrival + 45m, arrival + 6h]` transfer window avoids scanning all outgoing flights per vertex.
- **Route Search (`src/algorithms/route_planner.cpp`)**: With `V` reachable `(last_flight_id, legs_used)` states (`V <= F * (K + 1)`) and `E` feasible connection transitions, binary-heap Dijkstra runs in `O((V + E) log V)` excluding graph construction. When `FEWEST_STOPS` has no fare cap, layered BFS stops at the minimum feasible leg count.

## 10 Interview Questions & Answers Tied to AeroBook Files

1. **Why isn't an airport-only shortest path sufficient for airline routing?**
   - An airport graph ignores schedules and minimum connection times: `BLR->BOM->DEL` via `AB102+AB104` looks cheapest (`INR 3,500`) on airports alone, yet `08:30 -> 09:00` is an uncatchable 30-minute layover. `RoutePlanner::search` in `src/algorithms/route_planner.cpp` models scheduled flight instances `(last_flight_id, legs_used)` with binary-searched `[45m, 6h]` time windows.
2. **How do you prevent a fare cap from hiding feasible itineraries?**
   - In `src/algorithms/route_planner.cpp`, Dijkstra retains the lowest accumulated fare reaching every `(flight_idx, legs_used)` state (`best_fare[idx][legs]`), pruning only transitions exceeding `max_total_fare`. Because `flight_idx` fixes arrival time and airport, cheaper slower legs into a hub are never discarded by earlier costlier legs before reaching the destination.
3. **Why use integer paise and cross-multiplied ratios instead of `double`?**
   - IEEE-754 floating-point cannot represent decimal paise or exact boundaries like `0.30` (`3/10`) without rounding drift. `PricingPolicy::multiplierBps` (`src/domain/policies.cpp`) uses `booked * 100 < capacity * threshold` and `Money::multiplyBpsHalfUp` (`src/domain/money.cpp`) rounds half up once per segment using 128-bit integer arithmetic.
4. **Why doesn't a C++ `std::mutex` stop double-booking in AeroBook?**
   - Each CLI invocation runs in its own OS process (`Operational assumptions`), so an in-memory mutex only protects threads within one process. Cross-process exclusion is enforced in MySQL InnoDB via `SELECT ... FOR UPDATE` (`src/db/mysql_transaction_runner.cpp`) and unique active-seat constraints (`migrations/001_initial_schema.sql`).
5. **How do you guarantee deadlock-free locking across workflows?**
   - Every mutation follows the 5-tier order `requests -> flights (asc id) -> bookings (asc id) -> seats (asc flight_id, seat_no) -> waitlist` (`src/services/booking_service.cpp`, `src/services/admin_service.cpp`). Workflows starting from `booking_id` read immutable `booking_segments` first so they still lock `flights` before `bookings`.
6. **What real concurrency bug did your tests uncover?**
   - `StageDConcurrencyTest.LastSeatRace100ClientsRepeated` (`tests/integration/stage_d_concurrency_test.cpp`) caught an InnoDB `REPEATABLE READ` gap-lock deadlock when 100 threads ran `SELECT ... FOR UPDATE` before `INSERT` on `requests`. Changing `lockOrInsertRequest` (`src/db/mysql_transaction_runner.cpp`) to `INSERT` first and `SELECT ... FOR UPDATE` only on `ER_DUP_ENTRY (1062)` dropped deadlocks to zero.
7. **How do you preserve released seat history while blocking duplicate active seat assignments?**
   - `seat_allocations` in `migrations/001_initial_schema.sql` uses a stored generated column `active_seat_key` (`CONCAT(flight_id, ':', seat_no)` when `ACTIVE`, `NULL` when `RELEASED`) with a `UNIQUE` index. Multiple `RELEASED` audit rows coexist cleanly, while two concurrent `ACTIVE` rows on one seat are rejected by the storage engine.
8. **How do you guarantee idempotent confirmation without double-charging?**
   - `BookingService::confirmBooking` (`src/services/booking_service.cpp`) hashes the canonical payload with SHA-256 (`Validation::sha256Hex`), stores outcomes in `requests(actor_user_id, operation, request_key)` (`COMPLETED` returns the cached PNR JSON; mismatched payload returns `IDEMPOTENCY_MISMATCH`), and `payments.unique_success_key` enforces at most one successful `CHARGE` per booking at the SQL level.
9. **How do you prevent recursive waitlist promotion loops when offers expire?**
   - `BookingService::expireStaleHolds` (`src/services/booking_service.cpp`) queries expired `HELD` IDs once up front, marks each expired offer's waitlist row `EXPIRED` before selecting the next `WAITING` member, and creates a fresh `HELD` booking with a future `UTC_TIMESTAMP(6) + 300s` expiry outside the current sweep's snapshot.
10. **How do operational reports avoid duplicating revenue on multi-leg journeys?**
    - `MySqlTransactionContext::buildOperationalReport` (`src/db/mysql_transaction_runner.cpp`) aggregates payments once per `booking_id`, joins the booking's `MIN(segment_seq)` origin airport and `MAX(segment_seq)` destination airport, and computes `net_revenue = charges - refunds` by itinerary endpoints rather than per segment.
