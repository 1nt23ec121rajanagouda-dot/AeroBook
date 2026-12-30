# AeroBook

A C++17 console airline reservation and schedule-aware route optimization engine backed by MySQL 8 InnoDB.

## Features

- **Schedule-Aware Route Optimization (`src/algorithms/route_planner.cpp`)**: Models flight instances as `(last_flight_id, legs_used)` with binary-searched `[45 min, 6 hr]` connection windows, overnight transfers, fare-cap safety (a budget limit never hides feasible slower/connecting alternatives), and rankings for **Cheapest**, **Earliest Arrival**, and **Fewest Stops**.
- **Atomic Multi-Leg Reservations (`src/services/booking_service.cpp`)**: Locks `requests -> flights -> bookings -> seats -> waitlist` in one strict global order using `SELECT ... FOR UPDATE`, rolling back all legs on any conflict or quote change.
- **Idempotency & Recovery (`migrations/001_initial_schema.sql`)**: SHA-256 request payload hashing in `requests`, unique active seat allocation partial keys (`active_seat_key`) preserving `RELEASED` audit rows, single-charge/single-refund constraints (`unique_success_key`), and deterministic stale-hold expiration.
- **Dynamic Pricing, Refunds & FIFO Waitlist (`src/domain/policies.cpp`, `src/services/waitlist_service.cpp`)**: Integer paise & basis-point occupancy multipliers (`<30%`, `30%`, `60%`, `80%`, `90%`), time-tiered cancellation refunds (`90%`, `75%`, `50%`, `0%`), and non-recursive 5-minute FIFO waitlist offers.
- **Authentication & Admin Operations (`src/services/auth_service.cpp`, `src/services/admin_service.cpp`)**: Argon2id password hashing via `libsodium`, role checks, flight scheduling, fare updates preserving existing holds, departure cancellations with full single refunds, passenger manifests, and route-level net revenue reports.

## Architecture Overview

```mermaid
flowchart TD
    CLI["Console Layer (src/cli)"] --> Services["Application Services (src/services)"]
    Services --> Domain["Domain & Policies (src/domain)"]
    Services --> Algorithms["Route Optimization (src/algorithms)"]
    Services --> Ports["ITransactionRunner / ITransactionContext"]
    DbAdapter["MySQL Adapter (src/db)"] -. implements .-> Ports
    DbAdapter --> MySQL["MySQL 8.0 InnoDB (aerobook_dev / aerobook_test)"]
```

See [docs/architecture.md](docs/architecture.md) for full ER and sequence diagrams, [docs/concurrency_and_locks.md](docs/concurrency_and_locks.md) for locking proofs, [docs/benchmarks.md](docs/benchmarks.md) for `EXPLAIN` plans and latencies, and [docs/interview_guide.md](docs/interview_guide.md) for the 5-minute demo script and Q&As.

## Prerequisites & Pinned Dependencies

Tested on macOS 26.7.3 (`arm64`, AppleClang 21.0.0) and configured for Ubuntu Linux CI:

- **C++17 compiler** (`clang++` or `g++` supporting `-std=c++17`, no C++20 features)
- **CMake** `>= 3.20` (tested `4.3.2`)
- **libsodium** `1.0.22` (Argon2id password hashing & SHA-256)
- **GoogleTest** `1.18.0`
- **MySQL 8.0** (`mysql:8.0` via Docker Compose) + **MySQL C client (`libmysqlclient`)** (`26.7.0` headers/library in `/usr/local/mysql` on macOS or `libmysqlclient-dev` on Ubuntu)

> **Database Adapter Choice**: On macOS arm64, Homebrew's `mysql-connector-c++` omits the classic JDBC API by default (`WITH_JDBC=OFF`), whereas `libmysqlclient` (`mysql.h` + `MYSQL_STMT`) is present natively. Wrapping `libmysqlclient` in RAII C++17 classes (`DbConnection`, `PreparedStatement`, `TransactionGuard`) provides binary parameterized queries, InnoDB `FOR UPDATE` row locks, and exact error codes (`1213`, `1205`, `1062`).

## Quick Start

### 1. Core-Only Build & Unit Tests (No MySQL/Docker Required)

```bash
cmake -S . -B build-core -DAEROBOOK_CORE_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-core -j
ctest --test-dir build-core -L unit --output-on-failure
```

### 2. Full Build with Dedicated MySQL 8.0 Container

```bash
cp .env.example .env
docker compose up -d --wait
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/aerobook migrate
./build/aerobook seed
./build/aerobook health
```

The Docker Compose configuration listens on `127.0.0.1:13306` (`aerobook_dev` and disposable `aerobook_test`) so it never touches a local MySQL instance on `3306` or other project containers.

### 3. Run All Unit & Integration Tests

```bash
ctest --test-dir build --output-on-failure
```

- Run unit tests only: `ctest --test-dir build -L unit --output-on-failure`
- Run MySQL integration tests only: `ctest --test-dir build -L integration --output-on-failure`

## CLI Usage & Repeatable Demo Commands

Launch the interactive menu:

```bash
./build/aerobook
```

Run the full automated 6-part demonstration against the disposable test database:

```bash
./scripts/run_demo.sh
```

Individual non-interactive commands (demo accounts seeded by `seed`: `alice@aerobook.local` / `AeroDemoPass#2030`, `bob@aerobook.local` / `AeroDemoPass#2030`, `admin@aerobook.local` / `AeroAdminPass#2030`):

```bash
# 1. Search deterministic 10 Jan 2030 IST schedule (uses demo clock on demo DB only)
./build/aerobook search --from BLR --to DEL --date 2030-01-10 --earliest 05:30 --max-stops 1 --demo-clock 2029-12-31T18:30:00Z

# 2. Budget cap of INR 4,000 returns no feasible itinerary
./build/aerobook search --from BLR --to DEL --date 2030-01-10 --earliest 05:30 --max-stops 1 --max-fare 4000 --demo-clock 2029-12-31T18:30:00Z

# 3. Inspect seat map
./build/aerobook seats --flight AB101

# 4. Run 100-client InnoDB last-seat race
./build/aerobook race --clients 100 --test-db
```

## Observed Sample Output

The output below was **observed** during `./scripts/run_demo.sh` on macOS arm64 + Docker MySQL `8.0.46`:

```text
[1] ROUTE SEARCH (10 Jan 2030 IST, BLR->DEL from 05:30, max 1 stop):
  [CHEAPEST (AB104 30m transfer rejected!)] Total: INR 4,300 (INR 4,300/pax) | Stops: 1 | Min free seats: 180
    Leg 1 (id=2): AB102 BLR 2030-01-10 07:00 -> BOM 2030-01-10 08:30 | Unit: INR 2,500 | Free: 180/180
      -> Transfer at BOM: 90 min
    Leg 2 (id=3): AB103 BOM 2030-01-10 10:00 -> DEL 2030-01-10 12:00 | Unit: INR 1,800 | Free: 180/180
  [EARLIEST / FEWEST STOPS] Total: INR 5,000 (INR 5,000/pax) | Stops: 0 | Min free seats: 180
    Leg 1 (id=1): AB101 BLR 2030-01-10 06:00 -> DEL 2030-01-10 08:45 | Unit: INR 5,000 | Free: 180/180

[2] MULTI-LEG HOLD + IDEMPOTENT CONFIRM REPLAY:
  Held booking_id=2 locked_total=INR 4,300
  Confirm #1 PNR=R9AFNN replayed=no
  Confirm #2 PNR=R9AFNN replayed=YES (identical receipt, 1 charge)

[3] CONFLICT ROLLBACK (Second leg conflict leaves first leg free):
  Multi-leg hold outcome: CONFLICT -> Seat 11B on flight AB103 is no longer available (HELD); no seats were retained
  Verified first leg (2) seat 11B state = FREE

[5] LAST-SEAT RACE (100 independent threads via std::condition_variable):
  Clients=100 Confirmed=1 Conflicts=99 TransportErrs=0 PNR=84MPEB Elapsed=526.6ms
  DB Check: booked_rows=1 active_allocations=1 successful_charges=1

[6] DB INVARIANTS HEALTHY: YES
```

## Safe Cleanup & Troubleshooting

- **Resetting only AeroBook's Docker environment** (keeps other containers/host MySQL untouched):
  ```bash
  docker compose down -v
  ```
- **Port conflict on `13306`**: Set `AEROBOOK_DB_PORT` in `.env` to another unused port and run `docker compose up -d --wait`.
- **Missing `libmysqlclient` / `mysql.h`**: Pass `-DMYSQL_DIR=/path/to/mysql` to CMake, or build core-only with `-DAEROBOOK_CORE_ONLY=ON`.
- **Demo clock error (`DEMO_CLOCK_FORBIDDEN`)**: Demo time overrides (`--demo-clock` / `AEROBOOK_DEMO_CLOCK`) are intentionally blocked unless `AEROBOOK_ENV != production` and `system_settings.demo_clock_allowed = 'true'` in the database.
