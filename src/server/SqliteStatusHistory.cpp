#include "server/SqliteStatusHistory.h"

#include <algorithm>
#include <limits>
#include <utility>

#include <sqlite3.h>

#include "util/log/Logger.h"

namespace {

constexpr const char* CREATE_TABLE = "CREATE TABLE IF NOT EXISTS status_history ("
                                     "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                                     "received_at TEXT NOT NULL, "
                                     "collector_id TEXT NOT NULL, "
                                     "body TEXT NOT NULL)";
constexpr const char* INSERT_ROW = "INSERT INTO status_history (received_at, collector_id, body) VALUES (?1, ?2, ?3)";
// everything older than the newest ?1 rows. the ids rise by one and only the oldest rows are ever
// deleted (by this statement or by remove_before, which goes by time), so the newest ?1 rows are
// at most the ids above MAX(id) - ?1. counting the rows off with OFFSET
// instead walked the whole table on every insert: 5 ms an insert at 20,000 rows (docs/experiments 14)
constexpr const char* TRIM_ROWS = "DELETE FROM status_history WHERE id <= "
                                  "(SELECT MAX(id) FROM status_history) - ?1";
// received_at has a fixed width, so comparing the text compares the time. an empty bound is open
constexpr const char* SELECT_LATEST = "SELECT received_at, collector_id, body FROM status_history "
                                      "WHERE (?1 = '' OR received_at >= ?1) AND (?2 = '' OR received_at <= ?2) "
                                      "ORDER BY id DESC LIMIT ?3";
constexpr const char* REMOVE_BEFORE = "DELETE FROM status_history WHERE ?1 = '' OR received_at < ?1";
// how long a statement waits for a file that another process holds locked. implementation value
constexpr int BUSY_TIMEOUT_MS = 2000;

// values are bound, never pasted into the statement: a status may hold any text (P3)
bool bindText(sqlite3_stmt* statement, int index, const std::string& text) {
    if (text.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    return sqlite3_bind_text(statement, index, text.data(), static_cast<int>(text.size()), SQLITE_TRANSIENT) ==
           SQLITE_OK;
}

std::string columnText(sqlite3_stmt* statement, int index) {
    const unsigned char* text = sqlite3_column_text(statement, index);
    const int size = sqlite3_column_bytes(statement, index);
    if (text == nullptr || size <= 0) {
        return std::string();
    }
    return std::string(reinterpret_cast<const char*>(text), static_cast<size_t>(size));
}

int64_t clampToInt64(size_t value) {
    const uint64_t most = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
    return static_cast<int64_t>(std::min<uint64_t>(value, most));
}

}  // namespace

std::unique_ptr<SqliteStatusHistory> SqliteStatusHistory::open(const std::string& path, size_t maxRows) {
    sqlite3* database = nullptr;
    const int result = sqlite3_open_v2(path.c_str(), &database,
                                       SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (result != SQLITE_OK) {
        LOG_ERROR(server, cfg, "history open failed path={} reason={}", path,
                  database != nullptr ? sqlite3_errmsg(database) : "out of memory");
        sqlite3_close(database);
        return nullptr;
    }
    std::unique_ptr<SqliteStatusHistory> history(new SqliteStatusHistory(database, maxRows));
    if (!history->prepare()) {
        LOG_ERROR(server, cfg, "history open failed path={} reason={}", path, sqlite3_errmsg(database));
        return nullptr;
    }
    LOG_INFO(server, life, "history opened path={} max_rows={}", path, history->_maxRows);
    return history;
}

SqliteStatusHistory::SqliteStatusHistory(sqlite3* database, size_t maxRows)
    : _database(database)
    , _insert(nullptr)
    , _trim(nullptr)
    , _select(nullptr)
    , _remove(nullptr)
    , _maxRows(std::max<size_t>(maxRows, 1))
    , _trimmedTotal(0) {
}

SqliteStatusHistory::~SqliteStatusHistory() {
    sqlite3_finalize(_insert);
    sqlite3_finalize(_trim);
    sqlite3_finalize(_select);
    sqlite3_finalize(_remove);
    sqlite3_close(_database);
}

bool SqliteStatusHistory::prepare() {
    sqlite3_busy_timeout(_database, BUSY_TIMEOUT_MS);
    if (sqlite3_exec(_database, CREATE_TABLE, nullptr, nullptr, nullptr) != SQLITE_OK) {
        return false;
    }
    return sqlite3_prepare_v2(_database, INSERT_ROW, -1, &_insert, nullptr) == SQLITE_OK &&
           sqlite3_prepare_v2(_database, TRIM_ROWS, -1, &_trim, nullptr) == SQLITE_OK &&
           sqlite3_prepare_v2(_database, SELECT_LATEST, -1, &_select, nullptr) == SQLITE_OK &&
           sqlite3_prepare_v2(_database, REMOVE_BEFORE, -1, &_remove, nullptr) == SQLITE_OK;
}

bool SqliteStatusHistory::add(const history_record& record) {
    const std::lock_guard<std::mutex> lock(_mutex);
    sqlite3_reset(_insert);
    sqlite3_clear_bindings(_insert);
    const bool bound = bindText(_insert, 1, record.receivedAt) && bindText(_insert, 2, record.collectorId) &&
                       bindText(_insert, 3, record.body);
    if (!bound || sqlite3_step(_insert) != SQLITE_DONE) {
        LOG_ERROR(server, sys, "history write failed reason={}", sqlite3_errmsg(_database));
        sqlite3_reset(_insert);
        return false;
    }
    sqlite3_reset(_insert);

    // the bound of the table: what the insert pushed over it goes, oldest first
    sqlite3_reset(_trim);
    sqlite3_bind_int64(_trim, 1, clampToInt64(_maxRows));
    if (sqlite3_step(_trim) != SQLITE_DONE) {
        // the row itself is stored. the table is over its bound until a later insert trims it
        LOG_WARN(server, sys, "history trim failed reason={}", sqlite3_errmsg(_database));
        sqlite3_reset(_trim);
        return true;
    }
    const int trimmed = sqlite3_changes(_database);
    sqlite3_reset(_trim);
    if (trimmed > 0) {
        _trimmedTotal += static_cast<uint64_t>(trimmed);
    }
    return true;
}

std::optional<std::vector<history_record>> SqliteStatusHistory::get_latest(size_t limit) {
    return get_between(history_range(), limit);
}

std::optional<std::vector<history_record>> SqliteStatusHistory::get_between(const history_range& range,
                                                                            size_t limit) {
    const std::lock_guard<std::mutex> lock(_mutex);
    sqlite3_reset(_select);
    sqlite3_clear_bindings(_select);
    if (!bindText(_select, 1, range.from) || !bindText(_select, 2, range.to) ||
        sqlite3_bind_int64(_select, 3, clampToInt64(limit)) != SQLITE_OK) {
        LOG_ERROR(server, sys, "history read failed reason={}", sqlite3_errmsg(_database));
        return std::nullopt;
    }
    std::vector<history_record> records;
    int result = sqlite3_step(_select);
    while (result == SQLITE_ROW) {
        history_record record;
        record.receivedAt = columnText(_select, 0);
        record.collectorId = columnText(_select, 1);
        record.body = columnText(_select, 2);
        records.push_back(std::move(record));
        result = sqlite3_step(_select);
    }
    sqlite3_reset(_select);
    if (result != SQLITE_DONE) {
        LOG_ERROR(server, sys, "history read failed reason={}", sqlite3_errmsg(_database));
        return std::nullopt;
    }
    return records;
}

std::optional<uint64_t> SqliteStatusHistory::remove_before(const std::string& before) {
    const std::lock_guard<std::mutex> lock(_mutex);
    sqlite3_reset(_remove);
    sqlite3_clear_bindings(_remove);
    if (!bindText(_remove, 1, before) || sqlite3_step(_remove) != SQLITE_DONE) {
        LOG_ERROR(server, sys, "history delete failed reason={}", sqlite3_errmsg(_database));
        sqlite3_reset(_remove);
        return std::nullopt;
    }
    const int removed = sqlite3_changes(_database);
    sqlite3_reset(_remove);
    return removed > 0 ? static_cast<uint64_t>(removed) : 0;
}

uint64_t SqliteStatusHistory::get_trimmed_total() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _trimmedTotal;
}
