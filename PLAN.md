# AeroBook Build Plan

## Overview

AeroBook is a C++17 console airline reservation and route optimization engine backed by MySQL 8 (InnoDB). It pairs a schedule-aware graph search (`RoutePlanner`) with multi-leg database transactions so passengers can find catchable connections and reserve every leg atomically without double-selling seats.

## Detected Machine Environment & Dependency Path

Inspected on macOS 26.7.3 (`arm64`, Apple Silicon):

- **Compiler**: AppleClang 21.0.0 (`/usr/bin/clang++`), C++17 strict (`-std=c++17`, no C++20 features)
- **Build System**: CMake 4.3.2 (`/opt/homebrew/bin/cmake`)
- **Database Runtime**: Docker 29.6.2 with cached `mysql:8.0` image (`aerobook-mysql` container on host port `13306`, keeping host MySQL on `3306` and existing containers on `3307` untouched)
- **MySQL Client Library**: `/usr/local/mysql` (MySQL 26.7.0 headers `mysql.h` and `libmysqlclient.24.dylib`)
- **Password Hashing**: `libsodium` 1.0.22 (`/opt/homebrew`, Argon2id via `crypto_pwhash_str`)
- **Unit & Integration Testing**: Google Test 1.18.0 (`/opt/homebrew`)

### Why `libmysqlclient` (RAII C++17 Wrapper) over Homebrew `mysql-connector-c++`

Homebrew's `mysql-connector-c++` (26.10.0) omits the classic JDBC API (`-DWITH_JDBC=ON`) by default and builds only X DevAPI without pulling `mysql-client`. By wrapping the already-installed `libmysqlclient` C API (`MYSQL*`, `MYSQL_STMT*`) inside strict RAII C++17 classes (`DbConnection`, `PreparedStatement`, `TransactionGuard`) in `src/db/`, AeroBook gets:
1. Classic SQL binary prepared statements (`?` parameter binding, zero SQL string interpolation).
2. Direct access to InnoDB row locks (`SELECT ... FOR UPDATE`), UTC session timezone enforcement, and exact MySQL errno codes (`1213` deadlock, `1205` lock wait timeout, `1062` duplicate key).
3. Zero external Connector/C++ ABI friction on AppleClang 21 or Linux CI (`libmysqlclient-dev`).

A `-DAEROBOOK_CORE_ONLY=ON` CMake flag cleanly separates `aerobook_core` (`src/domain`, `src/algorithms`, `src/services`) from `aerobook_db` (`src/db`) so pure unit tests compile and run even when MySQL is unavailable.

## Core Design & Interview Defense Summary

1. **Time-Aware Graph Routing (`src/algorithms`)**:
   - Airports alone cannot validate connections: a flight arriving at 08:30 cannot connect to an 09:00 departure when minimum transfer time is 45 minutes.
   - Graph nodes/states use `(last_flight_id, legs_used)` with directed transitions only when `next.origin == prev.destination` and `45m <= next.departure_utc - prev.arrival_utc <= 6h`.
   - Retaining the minimum accumulated fare per `(last_flight_id, legs_used)` ensures a fare cap never hides a feasible slower/multi-stop alternative, while still ranking destinations by cheapest, earliest arrival, or fewest stops.
2. **Consistent 5-Tier InnoDB Lock Ordering (`src/db`)**:
   - All mutating workflows acquire locks in one strict order:
     1. `requests` (`actor_user_id, operation, request_key`)
     2. `flights` (ascending `id`)
     3. `bookings` (ascending `id`)
     4. `seats` (ascending `flight_id, seat_no`)
     5. `waitlist` (ascending `flight_id, joined_at, id`)
   - Because `booking_segments` is immutable after creation, `Confirm` and `Cancel` first read `flight_id`s unlocked, then lock `flights` before `bookings`, preventing lock-order inversion deadlocks with `Hold` or `AdminCancelFlight`.
3. **Database-Enforced Invariants (`migrations/`)**:
   - `seats` uses a `CHECK` constraint linking `state` (`FREE` / `HELD` / `BOOKED`) to `booking_id` and `expires_at`.
   - `seat_allocations` keeps historical `RELEASED` rows while enforcing uniqueness on `ACTIVE` seats via a nullable stored generated column (`active_seat_key`).
   - `payments` prevents double charges or double refunds via `unique_success_key` (`booking_id:tx_type` when `outcome='SUCCESS'`).
   - `waitlist` prevents duplicate active queue memberships via `active_member_key`.

## Implementation Stages

- **Stage A**: Bootstrap build (`CMakeLists.txt`), Docker MySQL 8.0, schema migrations, idempotent demo seed, core & DB smoke tests.
- **Stage B**: Authentication (`libsodium`), single-flight seat map, hold, simulated payment, receipt PNR lookup, bounded deadlock retry, stale-hold cleanup.
- **Stage C**: Time-aware `RoutePlanner`, multi-leg/party transactional booking, exact fixture + sold-out fixture, exhaustive randomized routing cross-check.
- **Stage D**: 100-client InnoDB last-seat race, partial-failure rollback, atomic expiry, expiry-vs-confirm race, FIFO queue promotion without recursion loops, SQL invariant checker.
- **Stage E**: Dynamic occupancy fare tiers (30/60/80/90% integer ratios + half-up paise rounding), cancellation refund tiers, waitlist offer lifecycle, passenger history, admin workflows and reports.
- **Stage F**: Clean full build, unit + integration suites, repeatable demo scripts, 50-airport / 5,000-departure benchmark, `EXPLAIN` plan verification, README, Mermaid diagrams, and interview prep docs.
