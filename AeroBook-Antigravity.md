# AeroBook | Master build prompt for Antigravity

Act as my implementation partner and a senior C++ engineer. Build the working project described below in the current workspace. Write actual compilable code, migrations, fixtures, tests and documentation. Execute the build and tests where available. Continue through the stages in order in this session. The day ranges in the brief are a human study plan, not instructions to wait. Do not stop at a plan or generate placeholder implementations.

## Workspace rules

Inspect the workspace and existing project instructions first. If empty, use it as the project root. If it contains an unrelated project, create a separate AeroBook subdirectory. Preserve existing work. Do not modify other projects, push to a remote, provision paid resources, use real passenger data or connect to live airline or payment services. Use a dedicated local development database and a separate disposable test database. Never drop an existing user database. Keep secrets in ignored environment files and provide .env.example with dummy values. Do not copy this prompt into the finished repository.

## Execution contract

1. Detect OS, compiler, CMake, Docker, MySQL client headers and available dependencies. Choose and document a compatible dependency installation path for this machine. Prefer C++17, MySQL 8 InnoDB, classic SQL Connector/C++, Google Test and libsodium. Pin dependencies and document versions. Use parameterized queries and RAII, no plaintext passwords, no embedded credentials. Avoid extra frameworks and distributed services.
2. Create PLAN.md and STATUS.md. For each stage, implement a working increment, run relevant tests, repair failures, and record exact commands, actual outcomes, known issues and the next step. Keep wording beginner-friendly. Explain important algorithm and database decisions so I can defend them in an interview.
3. Separate a pure C++ core from the database adapter. Provide a core-only CMake option so unit tests can run if MySQL or Docker is unavailable. Keep the real MySQL implementation and integration tests. Never claim a mock proves concurrency. If blocked, record the exact missing prerequisite and continue independent work.
4. Keep builds reproducible. Provide a root CMakeLists.txt, CLI executable aerobook, CTest labels unit and integration, database health check, migrations, idempotent demo seeds, .gitignore, README, docs, benchmarks and CI workflow. Support cmake -S . -B build, cmake --build build and ctest --test-dir build --output-on-failure. Document platform-specific commands, database initialization, running the CLI, safe cleanup and troubleshooting. Do not use C++20 features.
5. For compatibility with the demo, provide a deterministic demo clock with a documented date before January 2030 for test schedules. Use database UTC time for operational holds. Do not allow demo time overrides against ordinary databases. Make tests deterministic without sleeping five minutes.
6. Provide a menu and repeatable noninteractive demo commands or scripts. Include a successful booking, rejected short transfer, conflict rollback, cancellation and queue promotion, request replay, and a parameterized last-seat race. Expose no real secrets or sensitive passenger information in logs.

## Implementation stages

A. Bootstrap the build and schema. Create a small core test, a database smoke test and one seed command. Prove the seed is repeatable.
B. Complete the single-flight path with authentication, authorization, seat inventory, holds, simulated payment and receipt retrieval. Include retries, timeout cleanup and tests from the start.
C. Implement routing, party bookings and transactional multi-leg inventory. Use the exact fixture in the brief and a separate sold-out fixture. Compare optimized search with exhaustive enumeration on tiny random schedules using fixed seeds. A fare cap must not hide feasible alternatives.
D. Validate real InnoDB concurrency and failure handling. Document a single consistent lock order covering requests, flights, seats, booking records and the queue. Serialize mutations for a flight, re-read after locking and handle stale reads. Expire an entire journey atomically. On queue promotion use a fresh offer record and prevent recursive promotion loops. Preserve historical assignments. Include SQL invariant checks.
E. Implement fare tiers, refunds, FIFO offers, passenger history, admin functions and reports. Include tests for rounding, date boundaries, missing data, unauthorized access and conflicting actions.
F. Run clean build, unit and integration tests, demo scripts and benchmark when possible. Provide a README with exact commands and sample output labelled as observed or illustrative. Include Mermaid architecture, ER and booking sequence diagrams, a five-minute demo script, complexity notes and ten interview questions with answers tied to actual files.

Finish with a concise handover listing what works, what was actually tested, failing or blocked checks, exact run commands and the first three code files I should study. Do not fabricate results, metrics or résumé claims. If interrupted, leave STATUS.md sufficient for resumption.

## Detailed engineering brief

### AeroBook

Airline reservation and flight route optimization

A passenger wants the cheapest flight from Bengaluru to Delhi. The lowest fare involves a change in Mumbai. Can the passenger make that connection, and can the system secure both seats before anyone else takes them?

#### Project abstract

AeroBook is a proposed C++17 console application for searching scheduled flights, reserving seats and managing cancellations. It combines a time-aware graph search with MySQL transactions. Search produces a quote. A successful hold secures every leg at a fixed price for five minutes.

#### What the demonstration should prove

|Question|Observable evidence|
|---|---|
|Is the cheapest route feasible?|Show flight times, connection duration and total fare for each recommended journey.|
|Can the last seat sell twice?|Race independent clients, then inspect the final database rows and payment count.|
|Can a failure strand a passenger?|Force the second leg to fail. Verify that the first leg remains available.|

#### Scope and status

This report specifies a student engineering project. All schedules, fares and policies are fictional. There is no live airline inventory, real payment processing or affiliation with Amadeus. All results below are expected outcomes to test.

#### Reading guide

02  User journeys     /     03  Architecture     /     04  Data model     /     05  Routing

06  Booking integrity     /     07  Business rules     /     08  Verification     /     09  Delivery

### User journeys

The smallest useful version of the system

#### Passenger workflow

1. Register or sign in. Enter the departure and arrival airports, date, earliest departure, party size, maximum stops and optional fare limit. Reject unknown airports, identical endpoints, past dates and invalid counts.

2. Compare the cheapest, earliest-arriving and fewest-stop itineraries. Show the flight numbers, local times, transfer durations, seats available and total price for the party.

3. Select one seat per traveller on each leg. Show the seat map with available, held and booked states. On a conflict, refresh the affected leg and explain why no seats were retained.

4. Display the locked fare, expiry time and a simulated payment choice. On success, show a unique booking reference (PNR), passenger names, flight details and seat assignments. Allow lookup by the owner or an administrator.

5. View booking history, request a full cancellation and preview the refund. For a sold-out direct flight, join a first-in, first-out waiting list for one seat.

#### Administrator workflow

|Action|Constraint|
|---|---|
|Load flights and aircraft|Create inventory from the aircraft layout once per departure. Validate airport codes, times and fares.|
|Change a fare|Apply the revision to new quotes. Preserve the price of valid holds and confirmed tickets.|
|Cancel a departure|Stop new sales, release holds, cancel affected journeys and record a full simulated refund once.|
|Review operations|Show passenger manifests, occupancy, net revenue and cancellations by date and route.|

#### Delivery boundary

First deliver one passenger, one direct flight and one confirmed ticket. Add connections and group reservations once this path works. Keep mobile apps, live payment gateways and external airline integrations outside this build.

### Architecture

One application with four clear responsibilities

#### Technology choices

Use C++17 and the standard library for routing and orchestration. Use CMake for builds, Google Test for verification, MySQL 8 with InnoDB for persistence and Docker Compose for local database setup. Use MySQL Connector/C++ with its classic SQL interface and libsodium for password hashing.

#### Request flow

|Layer|Owns|Example|
|---|---|---|
|Console|Parsing, menus, formatting|Read a date and print the returned options in INR.|
|Services|Authorization and business rules|BookingService starts the transaction and validates the quote.|
|Domain|Algorithms and value types|RoutePlanner returns flight IDs. Money stores integer paise.|
|Persistence|Prepared SQL and row mapping|SeatRepository locks rows on the caller's connection.|

#### Key service contracts

Search(query) returns ranked itineraries and a quote breakdown. Hold(user, itinerary, seats, requestKey) returns a hold ID, price and expiry or a reason for rejection.

Confirm(user, holdId, requestKey) returns the original receipt on a valid retry. Cancel(user, bookingId, requestKey) returns a refund record. Each mutation checks the authenticated actor before it changes data.

#### Where the code belongs

Place menus in src/cli, core types in src/domain, routing in src/algorithms and workflows in src/services. Keep connectors and repositories in src/db. Separate database migrations, test fixtures, benchmarks and documentation.

#### Operational assumptions

Run one local CLI per user with a shared database. Give each active transaction its own connection. Use RAII to release handles and roll back uncommitted work. An application mutex alone cannot coordinate separate processes.

### Relational data model

Keep current inventory separate from booking history

#### Core tables and relationships

|Table|Important fields and constraints|
|---|---|
|users, airports|Unique normalized email, password hash and role. Airports have a unique three-letter code and a display time zone.|
|aircraft, flights|Layout and capacity. Each flight is a dated departure with aircraft, origin, destination, UTC times, fare in paise and status. Unique flight number plus departure timestamp.|
|seats|Primary key (flight_id, seat_no). State, owning booking ID and expiry. One row per physical seat on a departure.|
|bookings|User, state, unique nullable PNR, locked total, currency, expiry and creation time. A hold is a provisional booking.|
|passengers, booking_segments|Both reference the booking. Segments have a unique sequence per booking, flight ID and fare snapshot.|
|seat_allocations|Join traveller to segment and flight seat. Unique traveller per segment. Preserve released assignments for audit.|
|payments, requests|Payment or refund amount and outcome. Unique successful charge and refund per booking. Unique request key per actor and operation, payload hash and stored result.|
|waitlist, audit_logs|Queue by flight, joined time and ID. Record offer state and expiry. Log actor, action, object and UTC time.|

#### Integrity rules

Use foreign keys, positive capacities, nonnegative fares and arrival after departure. A free seat has no owner. A held seat has an owner and expiry. A booked seat has an owner and no expiry. Enforce unique active assignment with a nullable generated active-seat key or an equivalent constraint.

#### Indexes to justify

Index flights by (origin, departure_utc), seats by (flight_id, state), bookings by (user_id, created_at) and waitlist by (flight_id, state, joined_at, id). Compare EXPLAIN plans against realistic seed data before claiming a speedup.

### Route optimization

A cheaper connection must still be catchable

#### Deterministic demonstration schedule

Use 10 January 2030, India Standard Time, with a fixed test clock before departure. All fares below are per person at low occupancy. Search BLR to DEL from 05:30 with at most one stop and a 45-minute minimum connection.

|Flight|Route|Local time|INR|
|---|---|---|---|
|AB101|BLR to DEL|06:00 to 08:45|5,000|
|AB102|BLR to BOM|07:00 to 08:30|2,500|
|AB103|BOM to DEL|10:00 to 12:00|1,800|
|AB104|BOM to DEL|09:00 to 11:00|1,000|

#### Expected answers

AB102 plus AB103 costs INR 4,300 and saves INR 700 against the direct flight. AB104 looks cheaper but gives only 30 minutes to transfer. AB101 arrives earliest and wins with zero stops. A budget of INR 4,000 yields no feasible trip.

#### Algorithm

Build a directed graph of scheduled flight instances. Link the virtual source to eligible departures on the requested date. Link two flights only if airports match and the next departure falls between 45 minutes and 6 hours after arrival. Allow overnight transfers. Exclude cancelled flights and insufficient inventory.

Use a state of (last flight ID, legs used). For minimum fare, run Dijkstra with a min-heap, adding the next fare. Save predecessors to reconstruct the itinerary. K stops allow K + 1 flights. For a graph with V expanded states and E transitions, a binary heap gives O((V + E) log V) with decrease-key, excluding graph construction.

#### Other rankings and limits

Use BFS for fewest legs without a fare cap. For constrained queries retain the lowest cost reaching each state, then rank eligible destinations by the requested objective. Break ties by fare, arrival, leg count and flight IDs. Bound transfers and index departures by airport and time to limit graph growth.

### Booking integrity

One transaction secures the entire itinerary

#### 1   Hold the inventory

Begin a short transaction. Reserve the idempotency key. Lock the relevant flight rows in ascending ID order, then seat rows in (flight ID, seat number) order with SELECT FOR UPDATE. Recheck flight status, passenger count, connection rules, availability and quoted fare under lock. Flight-level serialization simplifies pricing but limits throughput on popular departures.

Insert the provisional booking, segments and travellers. Claim every requested seat, record assignments and set one database-clock expiry five minutes ahead. Commit only if all seats succeed. Roll back the entire transaction on conflict. Release all database locks before displaying the payment prompt.

#### 2   Confirm exactly once

Lock the relevant records using the same ordering in every workflow. Verify ownership, held status and expiry against the database clock. Treat equality with expiry as expired. A simulated success records one charge, converts all seats to booked and issues a unique PNR in the same commit. Retry a PNR collision safely.

Persist the result alongside the request key. Repeating the same input returns the prior receipt. Reusing a key for different input fails. A second key must never charge an already confirmed booking again.

#### 3   Recover from failure

|Event|Required behaviour|
|---|---|
|Payment declined|Release every seat, mark the hold failed and record the outcome.|
|Process exits during checkout|A cleanup command expires stale holds across all legs. Run it on startup and before availability checks.|
|Expiry races confirmation|Recheck the locked state. Only one transition can win. Never release a confirmed seat.|
|Deadlock or connection loss|Retry transient failures a bounded number of times. Resolve uncertain commits by request key before replaying.|

#### Invariant

For each flight and seat, at most one active assignment may exist. Every confirmed journey has exactly one booked seat per traveller per segment and exactly one successful charge.

### Fares, refunds and waiting lists

Explicit rules make edge cases testable

#### Pricing policy

Use confirmed seats divided by total capacity for each flight. Compare integer ratios to avoid boundary errors. Calculate each passenger's fare in paise using basis points and round half up once per segment. Sum the segments and multiply by party size.

|Occupancy|Multiplier|Example on INR 5,000|
|---|---|---|
|Below 30%|1.00|5,000|
|30% to below 60%|1.10|5,500|
|60% to below 80%|1.25|6,250|
|80% to below 90%|1.50|7,500|
|90% or above|1.80|9,000|

A full flight cannot be sold. When prices change between search and hold, return the new quote for explicit acceptance. Never silently charge the changed fare.

#### Passenger cancellation

Allow whole-booking cancellations before the first departure. More than 48 hours earns 90% back. From 24 through 48 hours earns 75%. From 6 to under 24 hours earns 50%. Under 6 hours earns zero. Compute from the original paid total. A booking of INR 4,300 cancelled exactly 24 hours before departure returns INR 3,225.

#### Fair seat allocation

For a full direct flight, allow one active queue entry per member. On release, offer the oldest eligible member a five-minute hold before making the seat public. Tie-break equal join times by entry ID. Expiry advances the queue. Prevent a newcomer from bypassing a pending offer. Never promote on cancelled flights.

#### Reporting definitions

Occupancy counts booked seats only. Net revenue is successful charges less refunds. To report per route, group by the full itinerary's origin and final destination. Avoid duplicating one payment across multiple segments.

### Verification plan

Evidence to collect before using résumé claims

#### Automated acceptance tests

|Scenario|Expected observation|
|---|---|
|Route selection|The fixture yields INR 4,300 via BOM. Reject 44 minutes, accept 45 and allow a valid overnight transfer.|
|Boundary prices|Test immediately below and at 30%, 60%, 80% and 90%. Reject zero capacity and overbooking.|
|Last-seat race|Start 100 independent clients for one unheld seat. Exactly one confirms. Verify one owner, one active allocation and one successful charge.|
|Partial failure|Reserve the second leg elsewhere. The rejected journey must leave no active first-leg hold or charge.|
|Replay and recovery|Repeat confirmation after losing its response. Return the same PNR. Reusing the key with changed input fails.|
|Authorization|Another user cannot view or cancel the booking. A passenger cannot add a flight or change a fare.|
|Expiry and cancellation|Test payment at expiry, a repeated refund, queue advancement and a cancelled flight with waiting passengers.|
|Durability|Restart the CLI. Reopen the same booking and compare seats, payment totals and audit events.|

#### How to run the race

Use a C++17 condition variable as a start gate, separate database sessions and a dedicated test schema. Ensure the connection limit supports the test. Count business conflicts separately from setup or transport errors. A run with missing clients is inconclusive. Repeat and check database invariants after every run.

#### Benchmark record

Generate a reproducible larger dataset with 50 airports and 5,000 departures. Record seed, hardware, build type, dependency versions, dataset size, concurrency and sample count. Warm up first. Report median and p95 latency for successful requests separately from conflicts. Retain raw measurements and commit ID.

#### Current results

No implementation or benchmark was run for this report. Replace expectations with measured evidence only after executing the test suite.

### Build sequence and interview demo

Deliver a working booking flow before extra features

#### Suggested part-time schedule

|Days|Milestone and exit check|
|---|---|
|1 to 4|Build a CLI, start local MySQL, migrate an empty database and load the schedule twice without duplicates.|
|5 to 9|Register a passenger, find AB101, hold a seat, confirm a ticket and retrieve the PNR after restarting.|
|10 to 14|Add time-aware search and multi-leg transactions. Reproduce the Mumbai example and rollback test.|
|15 to 19|Exercise concurrency, expiry, request replay, simulated failures and access checks under real MySQL.|
|20 to 24|Add occupancy pricing, refunds, waiting lists, administration and reports. Verify boundary values.|
|25 to 30|Run repeatable benchmarks, document trade-offs and rehearse the demo. Adjust the schedule to your assessment date.|

#### Five-minute interview demonstration

First minute. Search BLR to DEL. Explain why the INR 3,500 option fails and why an airport-only shortest path can return an impossible connection.

Second minute. Hold seats on both legs. Show the price and expiry. Confirm twice with the same request key and compare the receipts.

Third minute. Run the last-seat race. Show the database counts and explain why row locks work across application processes.

Fourth minute. Cancel a direct booking with a queue. Show the refund and the first waiting passenger's offer.

Final minute. Discuss the trade-off between simple flight-level locking and higher concurrency. Show one test that exposed a real bug, if available.

#### Résumé wording after verification

Built a C++17 and MySQL airline reservation engine with schedule-aware route search, atomic multi-leg seat reservations and automated concurrency tests.

Add measured figures only when reproducible. Keep synthetic workloads clearly labelled. An optional later extension can export anonymized timing and failure events to the separate incident detection project.

