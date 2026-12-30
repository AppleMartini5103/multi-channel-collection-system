#pragma once

#include <cstddef>
#include <cstdint>

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "server/IStatusHistory.h"

struct sqlite3;
struct sqlite3_stmt;

/**
 * @brief the status history in one SQLite file
 *
 * one table, one row for each status. the file survives a restart of the server. the table is
 * bounded (P5): once it holds more than maxRows rows, the oldest are deleted with the insert that
 * went over, and the number deleted is counted. remove_before() deletes on request; those rows
 * are not counted as trimmed.
 *
 * thread-safe: one connection, guarded by a mutex. the calls block on file I/O and belong to the
 * request threads of the server, never to a loop thread
 */
class SqliteStatusHistory final : public IStatusHistory {
public:
    /**
     * @param path file of the database. it is created when it is not there
     * @param maxRows the most rows kept. at least 1
     * @return null when the file could not be opened or prepared. the reason is logged
     */
    static std::unique_ptr<SqliteStatusHistory> open(const std::string& path, size_t maxRows);

    ~SqliteStatusHistory() override;

    SqliteStatusHistory(const SqliteStatusHistory&) = delete;
    SqliteStatusHistory& operator=(const SqliteStatusHistory&) = delete;

    bool add(const history_record& record) override;
    std::optional<std::vector<history_record>> get_latest(size_t limit) override;
    std::optional<std::vector<history_record>> get_between(const history_range& range, size_t limit) override;
    std::optional<uint64_t> remove_before(const std::string& before) override;

    /**
     * @return rows deleted since open() to keep the table within maxRows
     */
    uint64_t get_trimmed_total() const;

private:
    SqliteStatusHistory(sqlite3* database, size_t maxRows);
    bool prepare();

    mutable std::mutex _mutex;
    sqlite3* _database;     // guarded by _mutex
    sqlite3_stmt* _insert;  // guarded by _mutex
    sqlite3_stmt* _trim;    // guarded by _mutex
    sqlite3_stmt* _select;  // guarded by _mutex
    sqlite3_stmt* _remove;  // guarded by _mutex
    size_t _maxRows;
    uint64_t _trimmedTotal;  // guarded by _mutex
};
