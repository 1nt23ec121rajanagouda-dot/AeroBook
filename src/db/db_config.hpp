#pragma once

#include <cstdint>
#include <string>

namespace aerobook::db {

struct DbConfig {
  std::string host = "127.0.0.1";
  uint16_t port = 13306;
  std::string user = "aerobook";
  std::string password;
  std::string database = "aerobook_dev";
  std::string test_database = "aerobook_test";
  std::string environment = "development";
  std::string demo_clock_iso;  // Optional UTC ISO-8601 override

  static DbConfig fromEnv(const std::string& env_file_path = ".env", bool use_test_db = false);
  std::string describeSafe() const;
};

}  // namespace aerobook::db
