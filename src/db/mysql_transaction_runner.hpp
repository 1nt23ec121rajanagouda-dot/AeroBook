#pragma once

#include "db/db_config.hpp"
#include "services/repositories.hpp"

namespace aerobook::db {

class MySqlTransactionRunner final : public services::ITransactionRunner {
 public:
  explicit MySqlTransactionRunner(DbConfig cfg, int max_retries = 5);

  domain::VoidResult runInTransaction(
      const std::function<domain::VoidResult(services::ITransactionContext&)>& fn,
      bool read_only = false) override;

 private:
  DbConfig cfg_;
  int max_retries_ = 5;
};

}  // namespace aerobook::db
