#pragma once

#include <string>
#include <vector>

#include "db/mysql_client.hpp"

namespace aerobook::db {

struct MigrationResult {
  std::vector<std::string> applied;
  std::vector<std::string> skipped;
};

class MigrationRunner {
 public:
  static MigrationResult applyDirectory(DbConnection& conn, const std::string& migrations_dir);
  static std::string resolveMigrationsDir();
};

}  // namespace aerobook::db
