#include "db/mysql_client.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>

namespace aerobook::db {

namespace {
std::once_flag g_mysql_init_once;

void ensureMysqlLibraryInit() {
  std::call_once(g_mysql_init_once, []() {
    mysql_library_init(0, nullptr, nullptr);
  });
}

[[noreturn]] void throwStmtError(MYSQL_STMT* stmt, const std::string& ctx) {
  unsigned int err = mysql_stmt_errno(stmt);
  std::string state = mysql_stmt_sqlstate(stmt) ? mysql_stmt_sqlstate(stmt) : "";
  std::string msg = mysql_stmt_error(stmt) ? mysql_stmt_error(stmt) : "unknown statement error";
  throw DbException(err, state, ctx + ": " + msg);
}

[[noreturn]] void throwConnError(MYSQL* conn, const std::string& ctx) {
  unsigned int err = mysql_errno(conn);
  std::string state = mysql_sqlstate(conn) ? mysql_sqlstate(conn) : "";
  std::string msg = mysql_error(conn) ? mysql_error(conn) : "unknown connection error";
  throw DbException(err, state, ctx + ": " + msg);
}
}  // namespace

PreparedStatement::PreparedStatement(MYSQL* conn, const std::string& sql) : conn_(conn) {
  stmt_ = mysql_stmt_init(conn_);
  if (!stmt_) {
    throw DbException(0, "HY000", "mysql_stmt_init failed");
  }
  if (mysql_stmt_prepare(stmt_, sql.data(), static_cast<unsigned long>(sql.size())) != 0) {
    unsigned int err = mysql_stmt_errno(stmt_);
    std::string state = mysql_stmt_sqlstate(stmt_) ? mysql_stmt_sqlstate(stmt_) : "";
    std::string msg = mysql_stmt_error(stmt_) ? mysql_stmt_error(stmt_) : "";
    mysql_stmt_close(stmt_);
    stmt_ = nullptr;
    throw DbException(err, state, "mysql_stmt_prepare failed: " + msg);
  }
  param_count_ = mysql_stmt_param_count(stmt_);
  params_.resize(param_count_);
  param_binds_.resize(param_count_);
}

PreparedStatement::~PreparedStatement() {
  if (stmt_) {
    if (result_stored_) {
      mysql_stmt_free_result(stmt_);
    }
    mysql_stmt_close(stmt_);
    stmt_ = nullptr;
  }
}

PreparedStatement::PreparedStatement(PreparedStatement&& other) noexcept
    : conn_(other.conn_),
      stmt_(other.stmt_),
      param_count_(other.param_count_),
      params_(std::move(other.params_)),
      param_binds_(std::move(other.param_binds_)),
      result_col_count_(other.result_col_count_),
      cols_(std::move(other.cols_)),
      result_binds_(std::move(other.result_binds_)),
      result_stored_(other.result_stored_) {
  other.conn_ = nullptr;
  other.stmt_ = nullptr;
  other.result_stored_ = false;
}

PreparedStatement& PreparedStatement::operator=(PreparedStatement&& other) noexcept {
  if (this != &other) {
    if (stmt_) {
      if (result_stored_) mysql_stmt_free_result(stmt_);
      mysql_stmt_close(stmt_);
    }
    conn_ = other.conn_;
    stmt_ = other.stmt_;
    param_count_ = other.param_count_;
    params_ = std::move(other.params_);
    param_binds_ = std::move(other.param_binds_);
    result_col_count_ = other.result_col_count_;
    cols_ = std::move(other.cols_);
    result_binds_ = std::move(other.result_binds_);
    result_stored_ = other.result_stored_;
    other.conn_ = nullptr;
    other.stmt_ = nullptr;
    other.result_stored_ = false;
  }
  return *this;
}

void PreparedStatement::ensureParamIndex(size_t index) {
  if (index >= param_count_) {
    throw DbException(0, "HY000", "Parameter index out of range");
  }
}

void PreparedStatement::bindInt64(size_t index, int64_t val) {
  ensureParamIndex(index);
  params_[index].kind = ParamSlot::Kind::INT64;
  params_[index].i64 = val;
  params_[index].is_null = 0;
}

void PreparedStatement::bindUInt64(size_t index, uint64_t val) {
  ensureParamIndex(index);
  params_[index].kind = ParamSlot::Kind::UINT64;
  params_[index].u64 = val;
  params_[index].is_null = 0;
}

void PreparedStatement::bindInt32(size_t index, int32_t val) {
  bindInt64(index, static_cast<int64_t>(val));
}

void PreparedStatement::bindUInt32(size_t index, uint32_t val) {
  bindUInt64(index, static_cast<uint64_t>(val));
}

void PreparedStatement::bindString(size_t index, const std::string& val) {
  ensureParamIndex(index);
  params_[index].kind = ParamSlot::Kind::STRING;
  params_[index].str = val;
  params_[index].len = static_cast<unsigned long>(params_[index].str.size());
  params_[index].is_null = 0;
}

void PreparedStatement::bindTimestamp(size_t index, const domain::Timestamp& ts) {
  bindString(index, ts.toSqlUtc());
}

void PreparedStatement::bindNull(size_t index) {
  ensureParamIndex(index);
  params_[index].kind = ParamSlot::Kind::NULL_VAL;
  params_[index].is_null = 1;
}

void PreparedStatement::bindOptionalString(size_t index, const std::optional<std::string>& val) {
  if (val.has_value()) bindString(index, *val);
  else bindNull(index);
}

void PreparedStatement::bindOptionalUInt64(size_t index, const std::optional<uint64_t>& val) {
  if (val.has_value()) bindUInt64(index, *val);
  else bindNull(index);
}

void PreparedStatement::bindOptionalTimestamp(size_t index, const std::optional<domain::Timestamp>& val) {
  if (val.has_value()) bindTimestamp(index, *val);
  else bindNull(index);
}

uint64_t PreparedStatement::execute() {
  if (result_stored_) {
    mysql_stmt_free_result(stmt_);
    result_stored_ = false;
  }
  if (param_count_ > 0) {
    std::memset(param_binds_.data(), 0, sizeof(MYSQL_BIND) * param_count_);
    for (unsigned long i = 0; i < param_count_; ++i) {
      auto& p = params_[i];
      auto& b = param_binds_[i];
      switch (p.kind) {
        case ParamSlot::Kind::INT64:
          b.buffer_type = MYSQL_TYPE_LONGLONG;
          b.buffer = &p.i64;
          b.is_unsigned = 0;
          b.is_null = &p.is_null;
          break;
        case ParamSlot::Kind::UINT64:
          b.buffer_type = MYSQL_TYPE_LONGLONG;
          b.buffer = &p.u64;
          b.is_unsigned = 1;
          b.is_null = &p.is_null;
          break;
        case ParamSlot::Kind::STRING:
          b.buffer_type = MYSQL_TYPE_STRING;
          b.buffer = p.str.empty() ? const_cast<char*>("") : const_cast<char*>(p.str.data());
          b.buffer_length = p.len;
          b.length = &p.len;
          b.is_null = &p.is_null;
          break;
        case ParamSlot::Kind::NULL_VAL:
          b.buffer_type = MYSQL_TYPE_NULL;
          b.is_null = &p.is_null;
          break;
        case ParamSlot::Kind::UNSET:
          throw DbException(0, "HY000", "Unbound SQL parameter at index " + std::to_string(i));
      }
    }
    if (mysql_stmt_bind_param(stmt_, param_binds_.data()) != 0) {
      throwStmtError(stmt_, "mysql_stmt_bind_param");
    }
  }
  if (mysql_stmt_execute(stmt_) != 0) {
    throwStmtError(stmt_, "mysql_stmt_execute");
  }
  return static_cast<uint64_t>(mysql_stmt_affected_rows(stmt_));
}

uint64_t PreparedStatement::lastInsertId() const {
  return static_cast<uint64_t>(mysql_stmt_insert_id(stmt_));
}

void PreparedStatement::ensureResultMeta() {
  MYSQL_RES* meta = mysql_stmt_result_metadata(stmt_);
  if (!meta) {
    result_col_count_ = 0;
    return;
  }
  result_col_count_ = mysql_num_fields(meta);
  mysql_free_result(meta);

  cols_.resize(result_col_count_);
  result_binds_.resize(result_col_count_);
  std::memset(result_binds_.data(), 0, sizeof(MYSQL_BIND) * result_col_count_);
  for (unsigned int i = 0; i < result_col_count_; ++i) {
    cols_[i].buf.resize(256);
    cols_[i].length = 0;
    cols_[i].is_null = 0;
    cols_[i].error = 0;
    result_binds_[i].buffer_type = MYSQL_TYPE_STRING;
    result_binds_[i].buffer = cols_[i].buf.data();
    result_binds_[i].buffer_length = static_cast<unsigned long>(cols_[i].buf.size());
    result_binds_[i].length = &cols_[i].length;
    result_binds_[i].is_null = &cols_[i].is_null;
    result_binds_[i].error = &cols_[i].error;
  }
  if (result_col_count_ > 0 && mysql_stmt_bind_result(stmt_, result_binds_.data()) != 0) {
    throwStmtError(stmt_, "mysql_stmt_bind_result");
  }
}

void PreparedStatement::executeQuery() {
  execute();
  ensureResultMeta();
  if (mysql_stmt_store_result(stmt_) != 0) {
    throwStmtError(stmt_, "mysql_stmt_store_result");
  }
  result_stored_ = true;
}

bool PreparedStatement::nextRow() {
  if (!result_stored_) return false;
  int rc = mysql_stmt_fetch(stmt_);
  if (rc == MYSQL_NO_DATA) {
    return false;
  }
  if (rc == 1) {
    throwStmtError(stmt_, "mysql_stmt_fetch");
  }
  if (rc == MYSQL_DATA_TRUNCATED) {
    for (unsigned int i = 0; i < result_col_count_; ++i) {
      if (!cols_[i].is_null && cols_[i].length >= cols_[i].buf.size()) {
        cols_[i].buf.resize(cols_[i].length + 1);
        MYSQL_BIND single{};
        single.buffer_type = MYSQL_TYPE_STRING;
        single.buffer = cols_[i].buf.data();
        single.buffer_length = static_cast<unsigned long>(cols_[i].buf.size());
        single.length = &cols_[i].length;
        single.is_null = &cols_[i].is_null;
        single.error = &cols_[i].error;
        if (mysql_stmt_fetch_column(stmt_, &single, i, 0) != 0) {
          throwStmtError(stmt_, "mysql_stmt_fetch_column");
        }
        result_binds_[i].buffer = cols_[i].buf.data();
        result_binds_[i].buffer_length = static_cast<unsigned long>(cols_[i].buf.size());
      }
    }
    mysql_stmt_bind_result(stmt_, result_binds_.data());
  }
  return true;
}

bool PreparedStatement::isNull(size_t col) const {
  if (col >= result_col_count_) throw DbException(0, "HY000", "Result column index out of range");
  return cols_[col].is_null != 0;
}

std::string PreparedStatement::getString(size_t col) const {
  if (isNull(col)) return "";
  return std::string(cols_[col].buf.data(), cols_[col].length);
}

int64_t PreparedStatement::getInt64(size_t col) const {
  if (isNull(col)) return 0;
  return std::stoll(getString(col));
}

uint64_t PreparedStatement::getUInt64(size_t col) const {
  if (isNull(col)) return 0;
  return std::stoull(getString(col));
}

uint32_t PreparedStatement::getUInt32(size_t col) const {
  return static_cast<uint32_t>(getUInt64(col));
}

int32_t PreparedStatement::getInt32(size_t col) const {
  return static_cast<int32_t>(getInt64(col));
}

domain::Timestamp PreparedStatement::getTimestamp(size_t col) const {
  auto parsed = domain::Timestamp::parseIsoOrSqlUtc(getString(col));
  if (!parsed.has_value()) {
    throw DbException(0, "HY000", "Invalid SQL timestamp string: " + getString(col));
  }
  return *parsed;
}

std::optional<std::string> PreparedStatement::getOptionalString(size_t col) const {
  if (isNull(col)) return std::nullopt;
  return getString(col);
}

std::optional<int64_t> PreparedStatement::getOptionalInt64(size_t col) const {
  if (isNull(col)) return std::nullopt;
  return getInt64(col);
}

std::optional<uint64_t> PreparedStatement::getOptionalUInt64(size_t col) const {
  if (isNull(col)) return std::nullopt;
  return getUInt64(col);
}

std::optional<domain::Timestamp> PreparedStatement::getOptionalTimestamp(size_t col) const {
  if (isNull(col)) return std::nullopt;
  return getTimestamp(col);
}

DbConnection::DbConnection(const DbConfig& cfg) {
  ensureMysqlLibraryInit();
  conn_ = mysql_init(nullptr);
  if (!conn_) {
    throw DbException(0, "HY000", "mysql_init failed");
  }
  unsigned int timeout_sec = 5;
  mysql_options(conn_, MYSQL_OPT_CONNECT_TIMEOUT, &timeout_sec);
  bool get_pubkey = true;
  mysql_options(conn_, MYSQL_OPT_GET_SERVER_PUBLIC_KEY, &get_pubkey);
  mysql_options(conn_, MYSQL_SET_CHARSET_NAME, "utf8mb4");

  if (!mysql_real_connect(conn_, cfg.host.c_str(), cfg.user.c_str(), cfg.password.c_str(),
                          cfg.database.c_str(), cfg.port, nullptr, 0)) {
    unsigned int err = mysql_errno(conn_);
    std::string state = mysql_sqlstate(conn_) ? mysql_sqlstate(conn_) : "";
    std::string msg = mysql_error(conn_) ? mysql_error(conn_) : "connect failed";
    mysql_close(conn_);
    conn_ = nullptr;
    throw DbException(err, state, "MySQL connect failed (" + cfg.describeSafe() + "): " + msg);
  }
  executeSql("SET time_zone = '+00:00'");
  executeSql("SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ");
}

DbConnection::~DbConnection() {
  if (conn_) {
    mysql_close(conn_);
    conn_ = nullptr;
  }
}

DbConnection::DbConnection(DbConnection&& other) noexcept : conn_(other.conn_) {
  other.conn_ = nullptr;
}

DbConnection& DbConnection::operator=(DbConnection&& other) noexcept {
  if (this != &other) {
    if (conn_) mysql_close(conn_);
    conn_ = other.conn_;
    other.conn_ = nullptr;
  }
  return *this;
}

std::unique_ptr<DbConnection> DbConnection::connect(const DbConfig& cfg) {
  return std::make_unique<DbConnection>(cfg);
}

bool DbConnection::ping() {
  return conn_ && mysql_ping(conn_) == 0;
}

std::string DbConnection::serverVersion() const {
  if (!conn_) return "";
  const char* info = mysql_get_server_info(conn_);
  return info ? std::string(info) : "";
}

domain::Timestamp DbConnection::queryUtcNow() {
  auto stmt = prepare("SELECT DATE_FORMAT(UTC_TIMESTAMP(6), '%Y-%m-%d %H:%i:%s.%f')");
  stmt.executeQuery();
  if (!stmt.nextRow()) {
    throw DbException(0, "HY000", "Failed to read UTC_TIMESTAMP(6)");
  }
  return stmt.getTimestamp(0);
}

void DbConnection::executeSql(const std::string& sql) {
  if (mysql_real_query(conn_, sql.data(), static_cast<unsigned long>(sql.size())) != 0) {
    throwConnError(conn_, "SQL execution failed");
  }
}

PreparedStatement DbConnection::prepare(const std::string& sql) {
  return PreparedStatement(conn_, sql);
}

void DbConnection::beginTransaction() {
  executeSql("START TRANSACTION");
}

void DbConnection::commit() {
  executeSql("COMMIT");
}

void DbConnection::rollback() noexcept {
  if (conn_) {
    mysql_real_query(conn_, "ROLLBACK", 8);
  }
}

TransactionGuard::TransactionGuard(DbConnection& conn) : conn_(conn) {
  conn_.beginTransaction();
  active_ = true;
}

TransactionGuard::~TransactionGuard() {
  if (active_) {
    conn_.rollback();
    active_ = false;
  }
}

void TransactionGuard::commit() {
  if (active_) {
    conn_.commit();
    active_ = false;
  }
}

void TransactionGuard::rollback() noexcept {
  if (active_) {
    conn_.rollback();
    active_ = false;
  }
}

}  // namespace aerobook::db
