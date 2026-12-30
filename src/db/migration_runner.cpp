#include "db/migration_runner.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include "domain/policies.hpp"

namespace aerobook::db {

namespace {
std::vector<std::string> splitSqlStatements(const std::string& sql) {
  std::vector<std::string> stmts;
  std::string current;
  bool in_single_quote = false;
  bool in_double_quote = false;
  bool in_line_comment = false;

  for (size_t i = 0; i < sql.size(); ++i) {
    char c = sql[i];
    char next = (i + 1 < sql.size()) ? sql[i + 1] : '\0';

    if (in_line_comment) {
      if (c == '\n') in_line_comment = false;
      continue;
    }
    if (!in_single_quote && !in_double_quote && c == '-' && next == '-') {
      in_line_comment = true;
      ++i;
      continue;
    }
    if (c == '\'' && !in_double_quote) {
      if (i > 0 && sql[i - 1] == '\\') {
        current.push_back(c);
        continue;
      }
      in_single_quote = !in_single_quote;
      current.push_back(c);
      continue;
    }
    if (c == '"' && !in_single_quote) {
      if (i > 0 && sql[i - 1] == '\\') {
        current.push_back(c);
        continue;
      }
      in_double_quote = !in_double_quote;
      current.push_back(c);
      continue;
    }
    if (!in_single_quote && !in_double_quote && c == ';') {
      auto start = current.find_first_not_of(" \t\r\n");
      if (start != std::string::npos) {
        auto end = current.find_last_not_of(" \t\r\n");
        stmts.push_back(current.substr(start, end - start + 1));
      }
      current.clear();
      continue;
    }
    current.push_back(c);
  }
  auto start = current.find_first_not_of(" \t\r\n");
  if (start != std::string::npos) {
    auto end = current.find_last_not_of(" \t\r\n");
    stmts.push_back(current.substr(start, end - start + 1));
  }
  return stmts;
}
}  // namespace

std::string MigrationRunner::resolveMigrationsDir() {
  namespace fs = std::filesystem;
  if (fs::exists("migrations") && fs::is_directory("migrations")) return "migrations";
  if (fs::exists("../migrations") && fs::is_directory("../migrations")) return "../migrations";
  if (fs::exists("../../migrations") && fs::is_directory("../../migrations")) return "../../migrations";
  return "migrations";
}

MigrationResult MigrationRunner::applyDirectory(DbConnection& conn, const std::string& migrations_dir) {
  namespace fs = std::filesystem;
  if (!fs::exists(migrations_dir)) {
    throw std::runtime_error("Migrations directory not found: " + migrations_dir);
  }

  conn.executeSql(
      "CREATE TABLE IF NOT EXISTS schema_migrations ("
      "version VARCHAR(64) NOT NULL PRIMARY KEY,"
      "applied_at DATETIME(6) NOT NULL,"
      "checksum VARCHAR(64) NOT NULL"
      ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci");

  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(migrations_dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".sql") {
      files.push_back(entry.path());
    }
  }
  std::sort(files.begin(), files.end());

  MigrationResult res;
  for (const auto& file : files) {
    std::string version = file.filename().string();
    std::ifstream in(file);
    std::ostringstream oss;
    oss << in.rdbuf();
    std::string content = oss.str();
    std::string checksum = domain::Validation::sha256Hex(content);

    auto check = conn.prepare("SELECT checksum FROM schema_migrations WHERE version = ?");
    check.bindString(0, version);
    check.executeQuery();
    if (check.nextRow()) {
      std::string existing = check.getString(0);
      if (existing != checksum) {
        throw std::runtime_error("Migration checksum mismatch for already-applied file: " + version);
      }
      res.skipped.push_back(version);
      continue;
    }

    for (const auto& stmt_sql : splitSqlStatements(content)) {
      conn.executeSql(stmt_sql);
    }

    auto insert = conn.prepare(
        "INSERT INTO schema_migrations (version, applied_at, checksum) VALUES (?, UTC_TIMESTAMP(6), ?)");
    insert.bindString(0, version);
    insert.bindString(1, checksum);
    insert.execute();
    res.applied.push_back(version);
  }
  return res;
}

}  // namespace aerobook::db
