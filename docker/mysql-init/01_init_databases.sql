-- Create dedicated development and disposable test databases for AeroBook.
CREATE DATABASE IF NOT EXISTS aerobook_dev
  CHARACTER SET utf8mb4
  COLLATE utf8mb4_unicode_ci;

CREATE DATABASE IF NOT EXISTS aerobook_test
  CHARACTER SET utf8mb4
  COLLATE utf8mb4_unicode_ci;

GRANT ALL PRIVILEGES ON aerobook_dev.* TO 'aerobook'@'%';
GRANT ALL PRIVILEGES ON aerobook_test.* TO 'aerobook'@'%';
FLUSH PRIVILEGES;
