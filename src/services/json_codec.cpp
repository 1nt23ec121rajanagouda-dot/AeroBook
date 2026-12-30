#include "services/json_codec.hpp"

#include <algorithm>
#include <vector>

namespace aerobook::services {

namespace {
std::string escapeJson(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

std::string parseJsonString(const std::string& s, size_t& pos) {
  if (pos >= s.size() || s[pos] != '"') return "";
  ++pos;
  std::string out;
  while (pos < s.size()) {
    char c = s[pos++];
    if (c == '"') return out;
    if (c == '\\' && pos < s.size()) {
      char e = s[pos++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        default: out.push_back(e); break;
      }
    } else {
      out.push_back(c);
    }
  }
  return out;
}

void skipWs(const std::string& s, size_t& pos) {
  while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r')) {
    ++pos;
  }
}
}  // namespace

std::string SimpleJson::encode(const std::unordered_map<std::string, std::string>& fields) {
  std::vector<std::string> keys;
  keys.reserve(fields.size());
  for (const auto& kv : fields) keys.push_back(kv.first);
  std::sort(keys.begin(), keys.end());

  std::string out = "{";
  for (size_t i = 0; i < keys.size(); ++i) {
    if (i > 0) out.push_back(',');
    out += "\"" + escapeJson(keys[i]) + "\":\"" + escapeJson(fields.at(keys[i])) + "\"";
  }
  out.push_back('}');
  return out;
}

std::unordered_map<std::string, std::string> SimpleJson::decode(const std::string& json) {
  std::unordered_map<std::string, std::string> out;
  size_t pos = 0;
  skipWs(json, pos);
  if (pos >= json.size() || json[pos] != '{') return out;
  ++pos;
  while (pos < json.size()) {
    skipWs(json, pos);
    if (pos < json.size() && json[pos] == '}') break;
    if (pos < json.size() && json[pos] == ',') {
      ++pos;
      continue;
    }
    std::string k = parseJsonString(json, pos);
    skipWs(json, pos);
    if (pos < json.size() && json[pos] == ':') ++pos;
    skipWs(json, pos);
    std::string v = parseJsonString(json, pos);
    if (!k.empty()) out[k] = v;
  }
  return out;
}

}  // namespace aerobook::services
