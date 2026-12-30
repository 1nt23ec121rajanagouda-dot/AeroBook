# AeroBook Architecture & Data Model

## Layered Architecture

AeroBook separates pure C++17 domain logic and graph optimization (`aerobook_core`) from MySQL 8 InnoDB persistence (`aerobook_db`) and the console interface (`aerobook`).

```mermaid
flowchart TD
    CLI["Console Layer (src/cli)"] --> Services["Application Services (src/services)"]
    Services --> Domain["Domain & Policies (src/domain)"]
    Services --> Algorithms["Route Optimization (src/algorithms)"]
    Services --> Ports["ITransactionRunner / ITransactionContext (src/services/repositories.hpp)"]
    DbAdapter["MySQL Adapter (src/db)"] -. implements .-> Ports
    DbAdapter --> MySQL["MySQL 8.0 InnoDB (aerobook_dev / aerobook_test)"]
```

- **`src/domain/`**: Value types (`Money` in integer paise, `Timestamp` in UTC microseconds, civil calendar conversion without C++20 `tzdb`), `PricingPolicy`, `RefundPolicy`, and input validation/SHA-256 helpers (`libsodium`).
- **`src/algorithms/`**: Time-aware flight-instance graph search (`RoutePlanner`) over `(last_flight_id, legs_used)` states with 45-minute to 6-hour connection enforcement, overnight transfer support, and exhaustive test reference.
- **`src/services/`**: Authorization, Argon2id auth (`AuthService`), `EffectiveClock` guard, search orchestration, atomic multi-leg holds/confirmations/cancellations/expirations (`BookingService`), FIFO queue service (`WaitlistService`), and operational admin/reporting (`AdminService`).
- **`src/db/`**: RAII `DbConnection`, binary `PreparedStatement`, `TransactionGuard`, `MySqlTransactionRunner` with transient deadlock/timeout retries, `MigrationRunner`, idempotent `SeedRunner`, `HealthCheck` SQL invariant checker, and `RaceHarness`.

## Relational Schema (ER Diagram)

```mermaid
erDiagram
    users ||--o{ bookings : creates
    users ||--o{ requests : submits
    users ||--o{ waitlist : joins
    users ||--o{ audit_logs : triggers
    airports ||--o{ flights : origin_or_dest
    aircraft ||--o{ flights : operates
    flights ||--o{ seats : provisions
    flights ||--o{ booking_segments : booked_on
    flights ||--o{ waitlist : queues
    bookings ||--o{ booking_segments : contains
    bookings ||--o{ passengers : carries
    bookings ||--o{ seat_allocations : assigns
    bookings ||--o{ payments : settles
    bookings ||--o{ seats : holds_or_books
    booking_segments ||--o{ seat_allocations : leg_alloc
    passengers ||--o{ seat_allocations : pax_alloc
```

### Enforced Database Invariants

1. **Seat Ownership & State (`seats`)**: `CHECK` constraint enforces `FREE -> (booking_id IS NULL, expires_at IS NULL)`, `HELD -> (booking_id IS NOT NULL, expires_at IS NOT NULL)`, and `BOOKED -> (booking_id IS NOT NULL, expires_at IS NULL)`.
2. **Active Seat Uniqueness + Historical Preservation (`seat_allocations`)**: Stored generated column `active_seat_key` is `CONCAT(flight_id, ':', seat_no)` when `status='ACTIVE'` and `NULL` when `status='RELEASED'`. A `UNIQUE` index on `active_seat_key` blocks double-allocation while preserving all released historical rows.
3. **Single Charge & Single Refund (`payments`)**: Stored generated column `unique_success_key` (`CONCAT(booking_id, ':', tx_type)` when `outcome='SUCCESS'`) guarantees at most one successful charge and one successful refund per booking while preserving multiple `DECLINED` attempts.
4. **One Active Waitlist Membership per Flight (`waitlist`)**: Stored generated column `active_member_key` enforces at most one active (`WAITING` or `OFFERED`) entry per `(flight_id, user_id)`.

## Multi-Leg Booking Sequence

```mermaid
sequenceDiagram
    participant U as Passenger CLI
    participant BS as BookingService
    participant DB as MySQL 8 InnoDB

    U->>BS: Search(BLR, DEL, 2030-01-10, 05:30)
    BS->>DB: Expire stale holds + Load flights & seat counts
    DB-->>BS: AB101 (INR 5,000), AB102+AB103 (INR 4,300)
    BS-->>U: Cheapest, Earliest, Fewest-Stops options
    U->>BS: Hold(AB102:1A, AB103:1A, expected=4300, reqKey1)
    BS->>DB: START TRANSACTION
    BS->>DB: INSERT requests (Tier 1)
    BS->>DB: SELECT flights FOR UPDATE asc id (Tier 2)
    BS->>DB: Recheck status, connections, dynamic fare
    BS->>DB: SELECT seats FOR UPDATE asc (flight_id, seat_no) (Tier 4)
    BS->>DB: Check waitlist priority (Tier 5)
    BS->>DB: INSERT bookings(HELD), segments, passengers, allocations + UPDATE seats
    BS->>DB: COMMIT (locks released before payment prompt)
    BS-->>U: Hold ID + Locked Total + UTC Expiry
    U->>BS: Confirm(holdId, reqKey2)
    BS->>DB: START TRANSACTION -> Same Tier 1-5 Lock Order
    BS->>DB: Verify state=HELD, owner, UTC_TIMESTAMP(6) < expires_at
    BS->>DB: INSERT payments(SUCCESS), UPDATE bookings(CONFIRMED, PNR), seats(BOOKED)
    BS->>DB: COMMIT
    BS-->>U: Unique 6-char PNR Receipt
```
