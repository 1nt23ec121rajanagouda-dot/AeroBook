#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

namespace aerobook::services {

// Simple deterministic flat key-value JSON serializer/parser using C++17 stdlib only.
class SimpleJson {
 public:
  static std::string encode(const std::unordered_map<std::string, std::string>& fields);
  static std::unordered_map<std::string, std::string> decode(const std::string& json);
};

}  // namespace aerobook::services
