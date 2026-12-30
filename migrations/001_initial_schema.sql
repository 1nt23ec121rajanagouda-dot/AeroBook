CREATE TABLE IF NOT EXISTS schema_migrations (
  version VARCHAR(64) NOT NULL PRIMARY KEY,
  applied_at DATETIME(6) NOT NULL,
  checksum VARCHAR(64) NOT NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS system_settings (
  setting_key VARCHAR(64) NOT NULL PRIMARY KEY,
  setting_value VARCHAR(255) NOT NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS users (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  email VARCHAR(255) NOT NULL,
  full_name VARCHAR(120) NOT NULL,
  password_hash VARCHAR(255) NOT NULL,
  role ENUM('PASSENGER', 'ADMIN') NOT NULL DEFAULT 'PASSENGER',
  created_at DATETIME(6) NOT NULL,
  UNIQUE KEY uq_users_email (email),
  CONSTRAINT chk_users_email_norm CHECK (email = LOWER(TRIM(email)))
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS airports (
  code CHAR(3) NOT NULL PRIMARY KEY,
  name VARCHAR(120) NOT NULL,
  city VARCHAR(80) NOT NULL,
  timezone VARCHAR(64) NOT NULL,
  utc_offset_minutes SMALLINT NOT NULL,
  CONSTRAINT chk_airport_code CHECK (REGEXP_LIKE(code, '^[A-Z]{3}$', 'c'))
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS aircraft (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  model_code VARCHAR(32) NOT NULL,
  description VARCHAR(120) NOT NULL,
  rows_count SMALLINT UNSIGNED NOT NULL,
  seat_letters VARCHAR(16) NOT NULL,
  total_capacity INT UNSIGNED NOT NULL,
  UNIQUE KEY uq_aircraft_model (model_code),
  CONSTRAINT chk_aircraft_rows CHECK (rows_count > 0),
  CONSTRAINT chk_aircraft_cap CHECK (total_capacity > 0),
  CONSTRAINT chk_aircraft_layout CHECK (CHAR_LENGTH(seat_letters) > 0 AND rows_count * CHAR_LENGTH(seat_letters) = total_capacity)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS flights (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  flight_number VARCHAR(16) NOT NULL,
  aircraft_id BIGINT UNSIGNED NOT NULL,
  origin CHAR(3) NOT NULL,
  destination CHAR(3) NOT NULL,
  departure_utc DATETIME(6) NOT NULL,
  arrival_utc DATETIME(6) NOT NULL,
  base_fare_paise BIGINT NOT NULL,
  status ENUM('SCHEDULED', 'CANCELLED') NOT NULL DEFAULT 'SCHEDULED',
  created_at DATETIME(6) NOT NULL,
  updated_at DATETIME(6) NOT NULL,
  UNIQUE KEY uq_flight_num_dep (flight_number, departure_utc),
  INDEX idx_flights_origin_dep (origin, departure_utc),
  INDEX idx_flights_dep (departure_utc),
  CONSTRAINT chk_flight_endpoints CHECK (origin <> destination),
  CONSTRAINT chk_flight_times CHECK (arrival_utc > departure_utc),
  CONSTRAINT chk_flight_fare CHECK (base_fare_paise >= 0),
  CONSTRAINT fk_flights_aircraft FOREIGN KEY (aircraft_id) REFERENCES aircraft(id) ON DELETE RESTRICT,
  CONSTRAINT fk_flights_origin FOREIGN KEY (origin) REFERENCES airports(code) ON DELETE RESTRICT,
  CONSTRAINT fk_flights_dest FOREIGN KEY (destination) REFERENCES airports(code) ON DELETE RESTRICT
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS bookings (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  user_id BIGINT UNSIGNED NOT NULL,
  pnr CHAR(6) NULL,
  state ENUM('HELD', 'CONFIRMED', 'CANCELLED', 'EXPIRED', 'FAILED') NOT NULL,
  party_size INT UNSIGNED NOT NULL,
  locked_total_paise BIGINT NOT NULL,
  currency CHAR(3) NOT NULL DEFAULT 'INR',
  expires_at DATETIME(6) NULL,
  confirmed_at DATETIME(6) NULL,
  cancelled_at DATETIME(6) NULL,
  created_at DATETIME(6) NOT NULL,
  updated_at DATETIME(6) NOT NULL,
  UNIQUE KEY uq_bookings_pnr (pnr),
  INDEX idx_bookings_user_created (user_id, created_at),
  INDEX idx_bookings_state_expiry (state, expires_at),
  CONSTRAINT chk_bookings_party CHECK (party_size > 0),
  CONSTRAINT chk_bookings_total CHECK (locked_total_paise >= 0),
  CONSTRAINT chk_bookings_pnr_state CHECK (state <> 'CONFIRMED' OR pnr IS NOT NULL),
  CONSTRAINT fk_bookings_user FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE RESTRICT
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS seats (
  flight_id BIGINT UNSIGNED NOT NULL,
  seat_no VARCHAR(8) NOT NULL,
  state ENUM('FREE', 'HELD', 'BOOKED') NOT NULL DEFAULT 'FREE',
  booking_id BIGINT UNSIGNED NULL,
  expires_at DATETIME(6) NULL,
  PRIMARY KEY (flight_id, seat_no),
  INDEX idx_seats_flight_state (flight_id, state),
  INDEX idx_seats_booking (booking_id),
  CONSTRAINT chk_seat_state_invariant CHECK (
    (state = 'FREE' AND booking_id IS NULL AND expires_at IS NULL) OR
    (state = 'HELD' AND booking_id IS NOT NULL AND expires_at IS NOT NULL) OR
    (state = 'BOOKED' AND booking_id IS NOT NULL AND expires_at IS NULL)
  ),
  CONSTRAINT fk_seats_flight FOREIGN KEY (flight_id) REFERENCES flights(id) ON DELETE RESTRICT,
  CONSTRAINT fk_seats_booking FOREIGN KEY (booking_id) REFERENCES bookings(id) ON DELETE RESTRICT
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS passengers (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  booking_id BIGINT UNSIGNED NOT NULL,
  passenger_seq INT UNSIGNED NOT NULL,
  full_name VARCHAR(120) NOT NULL,
  UNIQUE KEY uq_passengers_booking_seq (booking_id, passenger_seq),
  CONSTRAINT chk_passengers_seq CHECK (passenger_seq > 0),
  CONSTRAINT fk_passengers_booking FOREIGN KEY (booking_id) REFERENCES bookings(id) ON DELETE RESTRICT
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS booking_segments (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  booking_id BIGINT UNSIGNED NOT NULL,
  segment_seq INT UNSIGNED NOT NULL,
  flight_id BIGINT UNSIGNED NOT NULL,
  unit_fare_paise BIGINT NOT NULL,
  UNIQUE KEY uq_segments_booking_seq (booking_id, segment_seq),
  UNIQUE KEY uq_segments_booking_flight (booking_id, flight_id),
  INDEX idx_segments_flight (flight_id),
  CONSTRAINT chk_segments_seq CHECK (segment_seq > 0),
  CONSTRAINT chk_segments_fare CHECK (unit_fare_paise >= 0),
  CONSTRAINT fk_segments_booking FOREIGN KEY (booking_id) REFERENCES bookings(id) ON DELETE RESTRICT,
  CONSTRAINT fk_segments_flight FOREIGN KEY (flight_id) REFERENCES flights(id) ON DELETE RESTRICT
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS seat_allocations (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  booking_id BIGINT UNSIGNED NOT NULL,
  segment_id BIGINT UNSIGNED NOT NULL,
  passenger_id BIGINT UNSIGNED NOT NULL,
  flight_id BIGINT UNSIGNED NOT NULL,
  seat_no VARCHAR(8) NOT NULL,
  status ENUM('ACTIVE', 'RELEASED') NOT NULL DEFAULT 'ACTIVE',
  active_seat_key VARCHAR(64) GENERATED ALWAYS AS (
    CASE WHEN status = 'ACTIVE' THEN CONCAT(flight_id, ':', seat_no) ELSE NULL END
  ) STORED,
  active_traveller_key VARCHAR(64) GENERATED ALWAYS AS (
    CASE WHEN status = 'ACTIVE' THEN CONCAT(segment_id, ':', passenger_id) ELSE NULL END
  ) STORED,
  assigned_at DATETIME(6) NOT NULL,
  released_at DATETIME(6) NULL,
  UNIQUE KEY uq_alloc_active_seat (active_seat_key),
  UNIQUE KEY uq_alloc_active_traveller (active_traveller_key),
  UNIQUE KEY uq_alloc_seg_passenger (segment_id, passenger_id),
  INDEX idx_alloc_booking (booking_id),
  INDEX idx_alloc_flight_seat (flight_id, seat_no),
  CONSTRAINT fk_alloc_booking FOREIGN KEY (booking_id) REFERENCES bookings(id) ON DELETE RESTRICT,
  CONSTRAINT fk_alloc_segment FOREIGN KEY (segment_id) REFERENCES booking_segments(id) ON DELETE RESTRICT,
  CONSTRAINT fk_alloc_passenger FOREIGN KEY (passenger_id) REFERENCES passengers(id) ON DELETE RESTRICT,
  CONSTRAINT fk_alloc_seat FOREIGN KEY (flight_id, seat_no) REFERENCES seats(flight_id, seat_no) ON DELETE RESTRICT
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS payments (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  booking_id BIGINT UNSIGNED NOT NULL,
  tx_type ENUM('CHARGE', 'REFUND') NOT NULL,
  amount_paise BIGINT NOT NULL,
  outcome ENUM('SUCCESS', 'DECLINED', 'FAILED') NOT NULL,
  reason VARCHAR(255) NULL,
  unique_success_key VARCHAR(64) GENERATED ALWAYS AS (
    CASE WHEN outcome = 'SUCCESS' THEN CONCAT(booking_id, ':', tx_type) ELSE NULL END
  ) STORED,
  created_at DATETIME(6) NOT NULL,
  UNIQUE KEY uq_payments_success_once (unique_success_key),
  INDEX idx_payments_booking (booking_id),
  CONSTRAINT chk_payments_amount CHECK (amount_paise >= 0),
  CONSTRAINT fk_payments_booking FOREIGN KEY (booking_id) REFERENCES bookings(id) ON DELETE RESTRICT
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS requests (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  actor_user_id BIGINT UNSIGNED NOT NULL,
  operation VARCHAR(40) NOT NULL,
  request_key VARCHAR(128) NOT NULL,
  payload_hash CHAR(64) NOT NULL,
  status ENUM('IN_PROGRESS', 'COMPLETED', 'FAILED') NOT NULL,
  booking_id BIGINT UNSIGNED NULL,
  result_json TEXT NULL,
  created_at DATETIME(6) NOT NULL,
  updated_at DATETIME(6) NOT NULL,
  UNIQUE KEY uq_requests_actor_op_key (actor_user_id, operation, request_key),
  CONSTRAINT fk_requests_actor FOREIGN KEY (actor_user_id) REFERENCES users(id) ON DELETE RESTRICT,
  CONSTRAINT fk_requests_booking FOREIGN KEY (booking_id) REFERENCES bookings(id) ON DELETE SET NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS waitlist (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  flight_id BIGINT UNSIGNED NOT NULL,
  user_id BIGINT UNSIGNED NOT NULL,
  state ENUM('WAITING', 'OFFERED', 'ACCEPTED', 'EXPIRED', 'CANCELLED') NOT NULL,
  joined_at DATETIME(6) NOT NULL,
  offer_booking_id BIGINT UNSIGNED NULL,
  offer_seat_no VARCHAR(8) NULL,
  offer_expires_at DATETIME(6) NULL,
  active_member_key VARCHAR(64) GENERATED ALWAYS AS (
    CASE WHEN state IN ('WAITING', 'OFFERED') THEN CONCAT(flight_id, ':', user_id) ELSE NULL END
  ) STORED,
  created_at DATETIME(6) NOT NULL,
  updated_at DATETIME(6) NOT NULL,
  UNIQUE KEY uq_waitlist_active_member (active_member_key),
  INDEX idx_waitlist_queue (flight_id, state, joined_at, id),
  INDEX idx_waitlist_offer_booking (offer_booking_id),
  CONSTRAINT fk_waitlist_flight FOREIGN KEY (flight_id) REFERENCES flights(id) ON DELETE RESTRICT,
  CONSTRAINT fk_waitlist_user FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE RESTRICT,
  CONSTRAINT fk_waitlist_offer_booking FOREIGN KEY (offer_booking_id) REFERENCES bookings(id) ON DELETE SET NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS audit_logs (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  actor_user_id BIGINT UNSIGNED NULL,
  action VARCHAR(64) NOT NULL,
  object_type VARCHAR(48) NOT NULL,
  object_id VARCHAR(64) NOT NULL,
  details TEXT NULL,
  created_at DATETIME(6) NOT NULL,
  INDEX idx_audit_object (object_type, object_id, created_at),
  INDEX idx_audit_actor (actor_user_id, created_at),
  CONSTRAINT fk_audit_actor FOREIGN KEY (actor_user_id) REFERENCES users(id) ON DELETE SET NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
