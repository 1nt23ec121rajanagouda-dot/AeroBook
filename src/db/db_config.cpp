#include "db/db_config.hpp"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace aerobook::db {

namespace {
std::string trim(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
  size_t b = s.size();
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
  return s.substr(a, b - a);
}

std::unordered_map<std::string, std::string> parseEnvFile(const std::string& path) {
  std::unordered_map<std::string, std::string> map;
  std::ifstream in(path);
  if (!in.is_open()) return map;
  std::string line;
  while (std::getline(in, line)) {
    std::string t = trim(line);
    if (t.empty() || t[0] == '#') continue;
    auto eq = t.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trim(t.substr(0, eq));
    std::string v = trim(t.substr(eq + 1));
    if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\''))) {
      v = v.substr(1, v.size() - 2);
    }
    if (!k.empty()) map[k] = v;
  }
  return map;
}

std::string getSetting(const char* name,
                       const std::unordered_map<std::string, std::string>& file_map,
                       const std::string& fallback = "") {
  if (const char* env_val = std::getenv(name)) {
    return std::string(env_val);
  }
  auto it = file_map.find(name);
  if (it != file_map.end()) return it->second;
  return fallback;
}
}  // namespace

DbConfig DbConfig::fromEnv(const std::string& env_file_path, bool use_test_db) {
  auto file_map = parseEnvFile(env_file_path);
  if (file_map.empty() && env_file_path == ".env") {
    // Fallback when running from build/ subdirectory
    file_map = parseEnvFile("../.env");
  }
  DbConfig cfg;
  cfg.host = getSetting("AEROBOOK_DB_HOST", file_map, "127.0.0.1");
  std::string port_str = getSetting("AEROBOOK_DB_PORT", file_map, "13306");
  try {
    int p = std::stoi(port_str);
    if (p > 0 && p <= 65535) cfg.port = static_cast<uint16_t>(p);
  } catch (...) {
    cfg.port = 13306;
  }
  cfg.user = getSetting("AEROBOOK_DB_USER", file_map, "aerobook");
  cfg.password = getSetting("AEROBOOK_DB_PASSWORD", file_map, "");
  cfg.database = getSetting("AEROBOOK_DB_NAME", file_map, "aerobook_dev");
  cfg.test_database = getSetting("AEROBOOK_TEST_DB_NAME", file_map, "aerobook_test");
  if (use_test_db) {
    cfg.database = cfg.test_database;
  }
  cfg.environment = getSetting("AEROBOOK_ENV", file_map, "development");
  cfg.demo_clock_iso = getSetting("AEROBOOK_DEMO_CLOCK", file_map, "");
  return cfg;
}

std::string DbConfig::describeSafe() const {
  std::ostringstream oss;
  oss << user << "@" << host << ":" << port << "/" << database << " (env=" << environment << ")";
  return oss.str();
}

}  // namespace aerobook::db
