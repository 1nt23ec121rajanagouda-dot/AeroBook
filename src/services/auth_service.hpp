#pragma once

#include <string>

#include "domain/types.hpp"
#include "services/repositories.hpp"

namespace aerobook::services {

struct AuthSession {
  uint64_t user_id = 0;
  std::string email;
  std::string full_name;
  domain::UserRole role = domain::UserRole::PASSENGER;
};

class AuthService {
 public:
  AuthService(ITransactionRunner& tx_runner);

  domain::Result<AuthSession> registerPassenger(const std::string& email,
                                                const std::string& full_name,
                                                const std::string& password);

  domain::Result<AuthSession> signIn(const std::string& email,
                                     const std::string& password);

  static std::string hashPassword(const std::string& password);
  static bool verifyPassword(const std::string& stored_hash, const std::string& password);

 private:
  ITransactionRunner& tx_runner_;
};

}  // namespace aerobook::services
