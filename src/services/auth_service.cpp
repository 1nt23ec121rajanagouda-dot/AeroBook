#include "services/auth_service.hpp"

#include <sodium.h>
#include <stdexcept>

#include "domain/policies.hpp"

namespace aerobook::services {

AuthService::AuthService(ITransactionRunner& tx_runner) : tx_runner_(tx_runner) {}

std::string AuthService::hashPassword(const std::string& password) {
  if (sodium_init() < 0) {
    throw std::runtime_error("libsodium init failed");
  }
  char out[crypto_pwhash_STRBYTES];
  if (crypto_pwhash_str(out, password.c_str(), password.size(),
                        crypto_pwhash_OPSLIMIT_INTERACTIVE,
                        crypto_pwhash_MEMLIMIT_INTERACTIVE) != 0) {
    throw std::runtime_error("Password hashing failed");
  }
  return std::string(out);
}

bool AuthService::verifyPassword(const std::string& stored_hash, const std::string& password) {
  if (sodium_init() < 0 || stored_hash.empty()) return false;
  return crypto_pwhash_str_verify(stored_hash.c_str(), password.c_str(), password.size()) == 0;
}

domain::Result<AuthSession> AuthService::registerPassenger(const std::string& email,
                                                           const std::string& full_name,
                                                           const std::string& password) {
  std::string norm_email = domain::Validation::normalizeEmail(email);
  if (!domain::Validation::isValidEmail(norm_email)) {
    return domain::Result<AuthSession>::error(domain::ErrorCode::INVALID_INPUT, "Invalid email format");
  }
  if (full_name.size() < 2 || full_name.size() > 120) {
    return domain::Result<AuthSession>::error(domain::ErrorCode::INVALID_INPUT, "Full name must be 2-120 characters");
  }
  if (password.size() < 8 || password.size() > 128) {
    return domain::Result<AuthSession>::error(domain::ErrorCode::INVALID_INPUT, "Password must be 8-128 characters");
  }

  std::string pw_hash = hashPassword(password);
  AuthSession session;

  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    if (tx.findUserByEmail(norm_email).has_value()) {
      return domain::VoidResult::error(domain::ErrorCode::CONFLICT, "An account with this email already exists");
    }
    uint64_t uid = tx.insertUser(norm_email, full_name, pw_hash, domain::UserRole::PASSENGER);
    tx.insertAuditLog(uid, "USER_REGISTER", "user", std::to_string(uid), "Registered passenger account");
    session = AuthSession{uid, norm_email, full_name, domain::UserRole::PASSENGER};
    return domain::VoidResult::success();
  });

  if (!tx_res.ok()) {
    return domain::Result<AuthSession>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<AuthSession>::success(std::move(session));
}

domain::Result<AuthSession> AuthService::signIn(const std::string& email, const std::string& password) {
  std::string norm_email = domain::Validation::normalizeEmail(email);
  if (!domain::Validation::isValidEmail(norm_email) || password.empty()) {
    return domain::Result<AuthSession>::error(domain::ErrorCode::INVALID_INPUT, "Invalid email or password");
  }

  AuthSession session;
  auto tx_res = tx_runner_.runInTransaction([&](ITransactionContext& tx) -> domain::VoidResult {
    auto user = tx.findUserByEmail(norm_email);
    if (!user.has_value() || !verifyPassword(user->password_hash, password)) {
      return domain::VoidResult::error(domain::ErrorCode::UNAUTHORIZED, "Invalid email or password");
    }
    tx.insertAuditLog(user->id, "USER_SIGN_IN", "user", std::to_string(user->id), "User signed in");
    session = AuthSession{user->id, user->email, user->full_name, user->role};
    return domain::VoidResult::success();
  });

  if (!tx_res.ok()) {
    return domain::Result<AuthSession>::error(tx_res.code, tx_res.message);
  }
  return domain::Result<AuthSession>::success(std::move(session));
}

}  // namespace aerobook::services
