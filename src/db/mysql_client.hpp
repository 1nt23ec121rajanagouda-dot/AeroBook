#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include <mysql.h>

#include "db/db_config.hpp"
#include "domain/time.hpp"

namespace aerobook::db {

class DbException : public std::runtime_error {
 public:
  DbException(unsigned int mysql_errno, std::string sqlstate, const std::string& message)
      : std::runtime_error(message), errno_(mysql_errno), sqlstate_(std::move(sqlstate)) {}

  unsigned int mysqlErrno() const noexcept { return errno_; }
  const std::string& sqlstate() const noexcept { return sqlstate_; }

  bool isDeadlock() const noexcept { return errno_ == 1213; }
  bool isLockWaitTimeout() const noexcept { return errno_ == 1205; }
  bool isRetryable() const noexcept { return isDeadlock() || isLockWaitTimeout(); }
  bool isDuplicateKey() const noexcept { return errno_ == 1062; }

 private:
  unsigned int errno_ = 0;
  std::string sqlstate_;
};

class PreparedStatement {
 public:
  PreparedStatement(MYSQL* conn, const std::string& sql);
  ~PreparedStatement();

  PreparedStatement(const PreparedStatement&) = delete;
  PreparedStatement& operator=(const PreparedStatement&) = delete;
  PreparedStatement(PreparedStatement&& other) noexcept;
  PreparedStatement& operator=(PreparedStatement&& other) noexcept;

  void bindInt64(size_t index, int64_t val);
  void bindUInt64(size_t index, uint64_t val);
  void bindInt32(size_t index, int32_t val);
  void bindUInt32(size_t index, uint32_t val);
  void bindString(size_t index, const std::string& val);
  void bindTimestamp(size_t index, const domain::Timestamp& ts);
  void bindNull(size_t index);

  void bindOptionalString(size_t index, const std::optional<std::string>& val);
  void bindOptionalUInt64(size_t index, const std::optional<uint64_t>& val);
  void bindOptionalTimestamp(size_t index, const std::optional<domain::Timestamp>& val);

  uint64_t execute();
  uint64_t lastInsertId() const;

  void executeQuery();
  bool nextRow();

  bool isNull(size_t col) const;
  std::string getString(size_t col) const;
  int64_t getInt64(size_t col) const;
  uint64_t getUInt64(size_t col) const;
  uint32_t getUInt32(size_t col) const;
  int32_t getInt32(size_t col) const;
  domain::Timestamp getTimestamp(size_t col) const;

  std::optional<std::string> getOptionalString(size_t col) const;
  std::optional<int64_t> getOptionalInt64(size_t col) const;
  std::optional<uint64_t> getOptionalUInt64(size_t col) const;
  std::optional<domain::Timestamp> getOptionalTimestamp(size_t col) const;

 private:
  void ensureParamIndex(size_t index);
  void ensureResultMeta();

  using MysqlBindBool = std::remove_pointer_t<decltype(MYSQL_BIND::is_null)>;

  struct ParamSlot {
    enum class Kind { UNSET, NULL_VAL, INT64, UINT64, STRING } kind = Kind::UNSET;
    int64_t i64 = 0;
    uint64_t u64 = 0;
    std::string str;
    unsigned long len = 0;
    MysqlBindBool is_null = 0;
  };

  struct ColSlot {
    std::vector<char> buf;
    unsigned long length = 0;
    MysqlBindBool is_null = 0;
    MysqlBindBool error = 0;
  };

  MYSQL* conn_ = nullptr;
  MYSQL_STMT* stmt_ = nullptr;
  unsigned long param_count_ = 0;
  std::vector<ParamSlot> params_;
  std::vector<MYSQL_BIND> param_binds_;

  unsigned int result_col_count_ = 0;
  std::vector<ColSlot> cols_;
  std::vector<MYSQL_BIND> result_binds_;
  bool result_stored_ = false;
};

class DbConnection {
 public:
  explicit DbConnection(const DbConfig& cfg);
  ~DbConnection();

  DbConnection(const DbConnection&) = delete;
  DbConnection& operator=(const DbConnection&) = delete;
  DbConnection(DbConnection&& other) noexcept;
  DbConnection& operator=(DbConnection&& other) noexcept;

  static std::unique_ptr<DbConnection> connect(const DbConfig& cfg);

  bool ping();
  std::string serverVersion() const;
  domain::Timestamp queryUtcNow();

  void executeSql(const std::string& sql);
  PreparedStatement prepare(const std::string& sql);

  void beginTransaction();
  void commit();
  void rollback() noexcept;

  MYSQL* rawHandle() const noexcept { return conn_; }

 private:
  MYSQL* conn_ = nullptr;
};

class TransactionGuard {
 public:
  explicit TransactionGuard(DbConnection& conn);
  ~TransactionGuard();

  TransactionGuard(const TransactionGuard&) = delete;
  TransactionGuard& operator=(const TransactionGuard&) = delete;

  void commit();
  void rollback() noexcept;

 private:
  DbConnection& conn_;
  bool active_ = false;
};

}  // namespace aerobook::db
