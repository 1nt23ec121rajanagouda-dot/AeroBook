#pragma once

#include <string>
#include <vector>

#include "db/mysql_client.hpp"

namespace aerobook::db {

struct InvariantReport {
  bool healthy = false;
  std::string server_version;
  std::string session_timezone;
  std::vector<std::string> violations;
};

class HealthCheck {
 public:
  static InvariantReport verifyInvariants(DbConnection& conn);
};

}  // namespace aerobook::db
