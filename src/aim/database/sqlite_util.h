#pragma once

#include <string>

#include "aim/common/log.h"
#include "sqlite3.h"

namespace aim {

// Opens (creating it if needed) a database in serialized threading mode, whatever the SQLite
// library's own default is: macOS's SQLite defaults to multi-thread mode.
static int OpenSqliteDb(const std::string& path, sqlite3** db) {
  return sqlite3_open_v2(
      path.c_str(), db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
}

static bool ExecuteSqliteQuery(sqlite3* db,
                               const char* sql,
                               std::string* error_message_out = nullptr) {
  char* err_msg = nullptr;
  int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err_msg);
  if (rc != SQLITE_OK) {
    Logger::get()->warn("SQL error: {}", err_msg);
    if (error_message_out != nullptr) {
      *error_message_out = std::format("SQL error: {}", err_msg);
    }
    sqlite3_free(err_msg);
    return false;
  }
  return true;
}

static void BindString(sqlite3_stmt* stmt, int index, const std::string& value) {
  sqlite3_bind_text(stmt, index, value.c_str(), value.size(), SQLITE_TRANSIENT);
}

static bool IsColumnNull(sqlite3_stmt* stmt, int index) {
  return sqlite3_column_type(stmt, index) == SQLITE_NULL;
}

}  // namespace aim
