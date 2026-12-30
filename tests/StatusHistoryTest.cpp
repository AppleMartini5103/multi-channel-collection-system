#include <cstddef>
#include <cstdint>

#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "protocol/StatusJson.h"
#include "server/SqliteStatusHistory.h"
#include "server/StatusServer.h"

namespace {

constexpr const char* HISTORY_LOOPBACK = "127.0.0.1";
constexpr std::chrono::milliseconds HISTORY_TEST_TIMEOUT(3000);

// a database file of its own for one test, removed afterwards
class HistoryTempFile {
public:
    explicit HistoryTempFile(const std::string& name)
        : _path(std::filesystem::temp_directory_path() / name) {
        std::error_code ignored;
        std::filesystem::remove(_path, ignored);
    }

    ~HistoryTempFile() {
        std::error_code ignored;
        std::filesystem::remove(_path, ignored);
    }

    HistoryTempFile(const HistoryTempFile&) = delete;
    HistoryTempFile& operator=(const HistoryTempFile&) = delete;

    std::string get_path() const {
        return _path.string();
    }

private:
    std::filesystem::path _path;
};

history_record makeRecord(int number) {
    history_record record;
    record.receivedAt = "2026-12-06 03:00:0" + std::to_string(number) + ".000";
    record.collectorId = "collector01";
    record.body = "{\"n\":" + std::to_string(number) + "}";
    return record;
}

// a history without a file, whose failures a test can switch on
class FakeHistory final : public IStatusHistory {
public:
    bool add(const history_record& record) override {
        const std::lock_guard<std::mutex> lock(_mutex);
        if (_failing) {
            return false;
        }
        _records.push_back(record);
        return true;
    }

    std::optional<std::vector<history_record>> get_latest(size_t limit) override {
        const std::lock_guard<std::mutex> lock(_mutex);
        if (_failing) {
            return std::nullopt;
        }
        std::vector<history_record> newest;
        for (auto record = _records.rbegin(); record != _records.rend() && newest.size() < limit; ++record) {
            newest.push_back(*record);
        }
        return newest;
    }

    std::optional<std::vector<history_record>> get_between(const history_range& range, size_t limit) override {
        const std::lock_guard<std::mutex> lock(_mutex);
        if (_failing) {
            return std::nullopt;
        }
        std::vector<history_record> newest;
        for (auto record = _records.rbegin(); record != _records.rend() && newest.size() < limit; ++record) {
            const bool early = !range.from.empty() && record->receivedAt < range.from;
            const bool late = !range.to.empty() && record->receivedAt > range.to;
            if (!early && !late) {
                newest.push_back(*record);
            }
        }
        return newest;
    }

    std::optional<uint64_t> remove_before(const std::string& before) override {
        const std::lock_guard<std::mutex> lock(_mutex);
        if (_failing) {
            return std::nullopt;
        }
        std::vector<history_record> kept;
        for (const history_record& record : _records) {
            if (!before.empty() && record.receivedAt >= before) {
                kept.push_back(record);
            }
        }
        const uint64_t removed = _records.size() - kept.size();
        _records = kept;
        return removed;
    }

    void set_failing(bool failing) {
        const std::lock_guard<std::mutex> lock(_mutex);
        _failing = failing;
    }

    size_t get_count() const {
        const std::lock_guard<std::mutex> lock(_mutex);
        return _records.size();
    }

private:
    mutable std::mutex _mutex;
    bool _failing = false;                 // guarded by _mutex
    std::vector<history_record> _records;  // guarded by _mutex
};

status_server_config makeHistoryServerConfig() {
    status_server_config config;
    config.bindAddress = HISTORY_LOOPBACK;
    config.port = 0;
    return config;
}

httplib::Client makeHistoryClient(int port) {
    httplib::Client client(HISTORY_LOOPBACK, port);
    client.set_connection_timeout(HISTORY_TEST_TIMEOUT);
    client.set_read_timeout(HISTORY_TEST_TIMEOUT);
    return client;
}

std::string makeStatusBody(const std::string& timestamp) {
    collector_status status;
    status.collectorId = "collector01";
    status.timestamp = timestamp;
    status.state = collector_state::running;
    status.targetFps = 30;
    for (size_t id = 0; id < 3; ++id) {
        channel_report channel;
        channel.id = id;
        channel.fps = 30.0;
        status.channels.push_back(channel);
    }
    status.locked = true;
    return toStatusJson(status);
}

}  // namespace

TEST_CASE("SqliteStatusHistory hands the newest records out first", "[history]") {
    const HistoryTempFile file("collector_history_order.db");
    const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
    REQUIRE(history != nullptr);
    for (int number = 1; number <= 5; ++number) {
        REQUIRE(history->add(makeRecord(number)));
    }

    const std::optional<std::vector<history_record>> newest = history->get_latest(3);
    REQUIRE(newest.has_value());
    REQUIRE(newest->size() == 3);
    REQUIRE(newest->at(0).body == "{\"n\":5}");
    REQUIRE(newest->at(1).body == "{\"n\":4}");
    REQUIRE(newest->at(2).body == "{\"n\":3}");
    REQUIRE(newest->at(0).receivedAt == "2026-12-06 03:00:05.000");
    REQUIRE(newest->at(0).collectorId == "collector01");
    // a limit over what is there gives what is there
    REQUIRE(history->get_latest(50)->size() == 5);
}

TEST_CASE("SqliteStatusHistory hands out the records inside a time range, both ends included", "[history]") {
    const HistoryTempFile file("collector_history_range.db");
    const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
    REQUIRE(history != nullptr);
    for (int number = 1; number <= 5; ++number) {
        REQUIRE(history->add(makeRecord(number)));
    }

    history_range range;
    range.from = "2026-12-06 03:00:02.000";
    range.to = "2026-12-06 03:00:04.000";
    std::optional<std::vector<history_record>> found = history->get_between(range, 50);
    REQUIRE(found.has_value());
    REQUIRE(found->size() == 3);
    REQUIRE(found->at(0).body == "{\"n\":4}");
    REQUIRE(found->at(2).body == "{\"n\":2}");

    // the limit takes the newest of the range
    found = history->get_between(range, 1);
    REQUIRE(found->size() == 1);
    REQUIRE(found->at(0).body == "{\"n\":4}");

    // one millisecond inside each end leaves the ends out
    range.from = "2026-12-06 03:00:02.001";
    range.to = "2026-12-06 03:00:03.999";
    found = history->get_between(range, 50);
    REQUIRE(found->size() == 1);
    REQUIRE(found->at(0).body == "{\"n\":3}");

    // an open end
    history_range fromOnly;
    fromOnly.from = "2026-12-06 03:00:04.000";
    REQUIRE(history->get_between(fromOnly, 50)->size() == 2);
    history_range toOnly;
    toOnly.to = "2026-12-06 03:00:02.000";
    REQUIRE(history->get_between(toOnly, 50)->size() == 2);
    REQUIRE(history->get_between(history_range(), 50)->size() == 5);

    // a range that holds nothing is an empty list, not an error
    history_range later;
    later.from = "2027-01-01 00:00:00.000";
    found = history->get_between(later, 50);
    REQUIRE(found.has_value());
    REQUIRE(found->empty());
    // a reversed range as well: the server refuses it before it comes here
    history_range reversed;
    reversed.from = "2026-12-06 03:00:04.000";
    reversed.to = "2026-12-06 03:00:02.000";
    REQUIRE(history->get_between(reversed, 50)->empty());
}

TEST_CASE("SqliteStatusHistory deletes the records before a time and says how many", "[history]") {
    const HistoryTempFile file("collector_history_remove.db");
    const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
    REQUIRE(history != nullptr);
    for (int number = 1; number <= 5; ++number) {
        REQUIRE(history->add(makeRecord(number)));
    }

    // the record at exactly that time stays
    std::optional<uint64_t> removed = history->remove_before("2026-12-06 03:00:03.000");
    REQUIRE(removed.has_value());
    REQUIRE(*removed == 2);
    std::optional<std::vector<history_record>> left = history->get_latest(50);
    REQUIRE(left->size() == 3);
    REQUIRE(left->at(2).body == "{\"n\":3}");

    // nothing before the oldest record
    removed = history->remove_before("2026-12-06 03:00:03.000");
    REQUIRE(removed.has_value());
    REQUIRE(*removed == 0);
    // a request is not the bound of the table: nothing counts as trimmed
    REQUIRE(history->get_trimmed_total() == 0);
}

TEST_CASE("SqliteStatusHistory deletes everything without a time and goes on recording", "[history]") {
    const HistoryTempFile file("collector_history_remove_all.db");
    const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 3);
    REQUIRE(history != nullptr);
    for (int number = 1; number <= 3; ++number) {
        REQUIRE(history->add(makeRecord(number)));
    }
    const std::optional<uint64_t> removed = history->remove_before("");
    REQUIRE(removed.has_value());
    REQUIRE(*removed == 3);
    REQUIRE(history->get_latest(50)->empty());
    REQUIRE(*history->remove_before("") == 0);

    // the bound still holds for what comes after
    for (int number = 4; number <= 8; ++number) {
        REQUIRE(history->add(makeRecord(number)));
    }
    const std::optional<std::vector<history_record>> left = history->get_latest(50);
    REQUIRE(left->size() == 3);
    REQUIRE(left->at(0).body == "{\"n\":8}");
    REQUIRE(left->at(2).body == "{\"n\":6}");
    REQUIRE(history->get_trimmed_total() == 2);
}

TEST_CASE("SqliteStatusHistory keeps a deletion over a restart", "[history]") {
    const HistoryTempFile file("collector_history_remove_restart.db");
    {
        const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
        REQUIRE(history != nullptr);
        for (int number = 1; number <= 4; ++number) {
            REQUIRE(history->add(makeRecord(number)));
        }
        REQUIRE(*history->remove_before("2026-12-06 03:00:04.000") == 3);
    }
    const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
    REQUIRE(history != nullptr);
    const std::optional<std::vector<history_record>> left = history->get_latest(50);
    REQUIRE(left->size() == 1);
    REQUIRE(left->at(0).body == "{\"n\":4}");
}

TEST_CASE("SqliteStatusHistory is empty before the first record", "[history]") {
    const HistoryTempFile file("collector_history_empty.db");
    const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
    REQUIRE(history != nullptr);
    const std::optional<std::vector<history_record>> newest = history->get_latest(10);
    REQUIRE(newest.has_value());
    REQUIRE(newest->empty());
}

TEST_CASE("SqliteStatusHistory keeps its records over a restart", "[history]") {
    const HistoryTempFile file("collector_history_restart.db");
    {
        const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
        REQUIRE(history != nullptr);
        REQUIRE(history->add(makeRecord(1)));
        REQUIRE(history->add(makeRecord(2)));
    }
    const std::unique_ptr<SqliteStatusHistory> again = SqliteStatusHistory::open(file.get_path(), 100);
    REQUIRE(again != nullptr);
    REQUIRE(again->add(makeRecord(3)));
    const std::optional<std::vector<history_record>> newest = again->get_latest(10);
    REQUIRE(newest.has_value());
    REQUIRE(newest->size() == 3);
    REQUIRE(newest->front().body == "{\"n\":3}");
    REQUIRE(newest->back().body == "{\"n\":1}");
}

TEST_CASE("SqliteStatusHistory deletes the oldest records over its bound and counts them", "[history]") {
    const HistoryTempFile file("collector_history_bound.db");
    const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 3);
    REQUIRE(history != nullptr);
    for (int number = 1; number <= 5; ++number) {
        REQUIRE(history->add(makeRecord(number)));
    }
    const std::optional<std::vector<history_record>> newest = history->get_latest(10);
    REQUIRE(newest.has_value());
    REQUIRE(newest->size() == 3);
    REQUIRE(newest->front().body == "{\"n\":5}");
    REQUIRE(newest->back().body == "{\"n\":3}");
    REQUIRE(history->get_trimmed_total() == 2);
}

TEST_CASE("SqliteStatusHistory stores any text as it is", "[history]") {
    const HistoryTempFile file("collector_history_text.db");
    const std::unique_ptr<SqliteStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
    REQUIRE(history != nullptr);
    history_record record = makeRecord(1);
    // text that would end a statement if it were pasted into one
    record.collectorId = "x'); DROP TABLE status_history; --";
    record.body = "{\"text\":\"it's \\\"quoted\\\"\"}";
    REQUIRE(history->add(record));
    REQUIRE(history->add(makeRecord(2)));
    const std::optional<std::vector<history_record>> newest = history->get_latest(10);
    REQUIRE(newest.has_value());
    REQUIRE(newest->size() == 2);
    REQUIRE(newest->back().collectorId == record.collectorId);
    REQUIRE(newest->back().body == record.body);
}

TEST_CASE("SqliteStatusHistory reports a file it cannot open", "[history]") {
    const std::filesystem::path missing =
        std::filesystem::temp_directory_path() / "collector_no_such_directory" / "history.db";
    REQUIRE(SqliteStatusHistory::open(missing.string(), 100) == nullptr);
}

TEST_CASE("StatusServer answers 503 to a history request when it keeps no history", "[history]") {
    StatusServer server(makeHistoryServerConfig(), nullptr);
    REQUIRE(server.start());
    httplib::Client client = makeHistoryClient(server.get_port());
    const httplib::Result result = client.Get("/status/history");
    REQUIRE(result);
    REQUIRE(result->status == 503);
    REQUIRE(nlohmann::json::parse(result->body).at("error") == "history is not enabled");
}

TEST_CASE("StatusServer records every status and hands the history out newest first", "[history]") {
    const std::shared_ptr<FakeHistory> history = std::make_shared<FakeHistory>();
    StatusServer server(makeHistoryServerConfig(), nullptr, history);
    REQUIRE(server.start());
    httplib::Client client = makeHistoryClient(server.get_port());

    // nothing yet: an empty list, not an error
    httplib::Result result = client.Get("/status/history");
    REQUIRE(result);
    REQUIRE(result->status == 200);
    REQUIRE(nlohmann::json::parse(result->body).at("count") == 0);

    for (int second = 1; second <= 3; ++second) {
        const std::string timestamp = "2026-12-06 03:00:0" + std::to_string(second) + ".000";
        result = client.Post("/status", makeStatusBody(timestamp), "application/json");
        REQUIRE(result);
        REQUIRE(result->status == 200);
    }
    REQUIRE(history->get_count() == 3);

    result = client.Get("/status/history?limit=2");
    REQUIRE(result);
    REQUIRE(result->status == 200);
    const nlohmann::json document = nlohmann::json::parse(result->body);
    REQUIRE(document.at("count") == 2);
    REQUIRE(document.at("statuses").size() == 2);
    REQUIRE(document.at("statuses").at(0).at("timestamp") == "2026-12-06 03:00:03.000");
    REQUIRE(document.at("statuses").at(1).at("timestamp") == "2026-12-06 03:00:02.000");
    // each entry is a status as GET /status gives it, with the time the server received it
    REQUIRE(document.at("statuses").at(0).contains("received_at"));
    REQUIRE(document.at("statuses").at(0).at("collector_id") == "collector01");

    // a status the server refuses is not recorded
    result = client.Post("/status", "not json", "application/json");
    REQUIRE(result);
    REQUIRE(result->status == 400);
    REQUIRE(history->get_count() == 3);
}

TEST_CASE("StatusServer checks the limit of a history request", "[history]") {
    const std::shared_ptr<FakeHistory> history = std::make_shared<FakeHistory>();
    StatusServer server(makeHistoryServerConfig(), nullptr, history);
    REQUIRE(server.start());
    httplib::Client client = makeHistoryClient(server.get_port());

    for (const char* path : {"/status/history?limit=0", "/status/history?limit=-1", "/status/history?limit=abc",
                             "/status/history?limit=1001", "/status/history?limit=", "/status/history?limit=5x",
                             "/status/history?limit=99999999999999999999"}) {
        const httplib::Result result = client.Get(path);
        REQUIRE(result);
        REQUIRE(result->status == 400);
    }
    for (const char* path : {"/status/history", "/status/history?limit=1", "/status/history?limit=1000"}) {
        const httplib::Result result = client.Get(path);
        REQUIRE(result);
        REQUIRE(result->status == 200);
    }
}

TEST_CASE("StatusServer says so when the history fails", "[history]") {
    const std::shared_ptr<FakeHistory> history = std::make_shared<FakeHistory>();
    StatusServer server(makeHistoryServerConfig(), nullptr, history);
    REQUIRE(server.start());
    httplib::Client client = makeHistoryClient(server.get_port());
    history->set_failing(true);

    // the status could not be recorded: the sender is told, and will send the next one as usual.
    // the latest status is kept all the same
    httplib::Result result = client.Post("/status", makeStatusBody("2026-12-06 03:00:01.000"), "application/json");
    REQUIRE(result);
    REQUIRE(result->status == 500);
    REQUIRE(nlohmann::json::parse(result->body).at("error") == "history write failed");
    result = client.Get("/status");
    REQUIRE(result);
    REQUIRE(result->status == 200);

    result = client.Get("/status/history");
    REQUIRE(result);
    REQUIRE(result->status == 500);
    REQUIRE(nlohmann::json::parse(result->body).at("error") == "history read failed");
}

TEST_CASE("StatusServer hands out the history of a time range", "[history]") {
    const std::shared_ptr<FakeHistory> history = std::make_shared<FakeHistory>();
    for (int number = 1; number <= 5; ++number) {
        REQUIRE(history->add(makeRecord(number)));
    }
    StatusServer server(makeHistoryServerConfig(), nullptr, history);
    REQUIRE(server.start());
    httplib::Client client = makeHistoryClient(server.get_port());

    // both ends are included. the space of the time is sent as %20
    httplib::Result result = client.Get("/status/history?from=2026-12-06%2003:00:02.000&to=2026-12-06%2003:00:04.000");
    REQUIRE(result);
    REQUIRE(result->status == 200);
    nlohmann::json document = nlohmann::json::parse(result->body);
    REQUIRE(document.at("count") == 3);
    REQUIRE(document.at("statuses").at(0).at("n") == 4);
    REQUIRE(document.at("statuses").at(2).at("n") == 2);

    // one end only, and the limit takes the newest of the range
    result = client.Get("/status/history?from=2026-12-06%2003:00:04.000");
    REQUIRE(result);
    REQUIRE(nlohmann::json::parse(result->body).at("count") == 2);
    result = client.Get("/status/history?to=2026-12-06%2003:00:03.000&limit=2");
    REQUIRE(result);
    document = nlohmann::json::parse(result->body);
    REQUIRE(document.at("count") == 2);
    REQUIRE(document.at("statuses").at(0).at("n") == 3);

    // a range that holds nothing: an empty list, not an error
    result = client.Get("/status/history?from=2027-01-01%2000:00:00.000");
    REQUIRE(result);
    REQUIRE(result->status == 200);
    REQUIRE(nlohmann::json::parse(result->body).at("count") == 0);
    // the same instant at both ends is a range of one instant
    result = client.Get("/status/history?from=2026-12-06%2003:00:05.000&to=2026-12-06%2003:00:05.000");
    REQUIRE(result);
    REQUIRE(nlohmann::json::parse(result->body).at("count") == 1);
}

TEST_CASE("StatusServer refuses a time of a history request that is not a time", "[history]") {
    const std::shared_ptr<FakeHistory> history = std::make_shared<FakeHistory>();
    REQUIRE(history->add(makeRecord(1)));
    StatusServer server(makeHistoryServerConfig(), nullptr, history);
    REQUIRE(server.start());
    httplib::Client client = makeHistoryClient(server.get_port());

    const std::vector<std::string> wrong = {
        "",                                // empty
        "2026-12-06",                      // the date alone
        "2026-12-06%2003:00:00",           // no milliseconds
        "2026-12-06T03:00:00.000",         // another separator
        "2026-12-06%2003:00:00.0000",      // one digit too many
        "2026-13-06%2003:00:00.000",       // month 13
        "2026-00-06%2003:00:00.000",       // month 0
        "2026-12-32%2003:00:00.000",       // day 32
        "2026-12-00%2003:00:00.000",       // day 0
        "2026-12-06%2024:00:00.000",       // hour 24
        "2026-12-06%2003:60:00.000",       // minute 60
        "2026-12-06%2003:00:60.000",       // second 60
        "2026-12-06%2003:00:0a.000",       // a letter
        "%27%20OR%201=1%20--%20aaaaaaaa",  // 23 characters that are no time
        "1765000000",                      // seconds since 1970
    };
    for (const std::string& text : wrong) {
        httplib::Result result = client.Get("/status/history?from=" + text);
        REQUIRE(result);
        REQUIRE(result->status == 400);
        REQUIRE(nlohmann::json::parse(result->body).at("error") == "from must be YYYY-MM-DD HH:MM:SS.mmm");
        result = client.Get("/status/history?to=" + text);
        REQUIRE(result);
        REQUIRE(result->status == 400);
        REQUIRE(nlohmann::json::parse(result->body).at("error") == "to must be YYYY-MM-DD HH:MM:SS.mmm");
        result = client.Delete("/status/history?before=" + text);
        REQUIRE(result);
        REQUIRE(result->status == 400);
        REQUIRE(nlohmann::json::parse(result->body).at("error") == "before must be YYYY-MM-DD HH:MM:SS.mmm");
    }
    // nothing was deleted by a refused request
    REQUIRE(history->get_count() == 1);

    const httplib::Result reversed =
        client.Get("/status/history?from=2026-12-06%2003:00:04.000&to=2026-12-06%2003:00:02.000");
    REQUIRE(reversed);
    REQUIRE(reversed->status == 400);
    REQUIRE(nlohmann::json::parse(reversed->body).at("error") == "from must not be later than to");
}

TEST_CASE("StatusServer deletes the history before a time, or all of it", "[history]") {
    const std::shared_ptr<FakeHistory> history = std::make_shared<FakeHistory>();
    for (int number = 1; number <= 5; ++number) {
        REQUIRE(history->add(makeRecord(number)));
    }
    StatusServer server(makeHistoryServerConfig(), nullptr, history);
    REQUIRE(server.start());
    httplib::Client client = makeHistoryClient(server.get_port());
    // a status arrived as well: the latest one must survive the deletion of the history
    REQUIRE(client.Post("/status", makeStatusBody("2026-12-06 03:00:09.000"), "application/json")->status == 200);
    REQUIRE(history->get_count() == 6);

    // the record at exactly that time stays
    httplib::Result result = client.Delete("/status/history?before=2026-12-06%2003:00:03.000");
    REQUIRE(result);
    REQUIRE(result->status == 200);
    REQUIRE(nlohmann::json::parse(result->body).at("deleted") == 2);
    REQUIRE(history->get_count() == 4);

    // nothing matches: 200 with 0, not an error
    result = client.Delete("/status/history?before=2026-12-06%2003:00:03.000");
    REQUIRE(result);
    REQUIRE(result->status == 200);
    REQUIRE(nlohmann::json::parse(result->body).at("deleted") == 0);

    // without a time: everything
    result = client.Delete("/status/history");
    REQUIRE(result);
    REQUIRE(result->status == 200);
    REQUIRE(nlohmann::json::parse(result->body).at("deleted") == 4);
    REQUIRE(history->get_count() == 0);
    result = client.Get("/status/history");
    REQUIRE(result);
    REQUIRE(nlohmann::json::parse(result->body).at("count") == 0);

    // the latest status is not part of the history
    result = client.Get("/status");
    REQUIRE(result);
    REQUIRE(result->status == 200);
}

TEST_CASE("StatusServer says so when the history cannot be deleted", "[history]") {
    {
        StatusServer server(makeHistoryServerConfig(), nullptr);
        REQUIRE(server.start());
        httplib::Client client = makeHistoryClient(server.get_port());
        const httplib::Result result = client.Delete("/status/history");
        REQUIRE(result);
        REQUIRE(result->status == 503);
        REQUIRE(nlohmann::json::parse(result->body).at("error") == "history is not enabled");
    }
    const std::shared_ptr<FakeHistory> history = std::make_shared<FakeHistory>();
    REQUIRE(history->add(makeRecord(1)));
    StatusServer server(makeHistoryServerConfig(), nullptr, history);
    REQUIRE(server.start());
    httplib::Client client = makeHistoryClient(server.get_port());
    history->set_failing(true);
    httplib::Result result = client.Delete("/status/history");
    REQUIRE(result);
    REQUIRE(result->status == 500);
    REQUIRE(nlohmann::json::parse(result->body).at("error") == "history delete failed");
    result = client.Get("/status/history?from=2026-12-06%2003:00:00.000");
    REQUIRE(result);
    REQUIRE(result->status == 500);
    history->set_failing(false);
    REQUIRE(history->get_count() == 1);
}

TEST_CASE("StatusServer keeps its history in a database file", "[history]") {
    const HistoryTempFile file("collector_history_server.db");
    {
        const std::shared_ptr<IStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
        REQUIRE(history != nullptr);
        StatusServer server(makeHistoryServerConfig(), nullptr, history);
        REQUIRE(server.start());
        httplib::Client client = makeHistoryClient(server.get_port());
        const httplib::Result result =
            client.Post("/status", makeStatusBody("2026-12-06 03:00:01.000"), "application/json");
        REQUIRE(result);
        REQUIRE(result->status == 200);
    }
    // another server on the same file still has it
    const std::shared_ptr<IStatusHistory> history = SqliteStatusHistory::open(file.get_path(), 100);
    REQUIRE(history != nullptr);
    StatusServer server(makeHistoryServerConfig(), nullptr, history);
    REQUIRE(server.start());
    httplib::Client client = makeHistoryClient(server.get_port());
    const httplib::Result result = client.Get("/status/history");
    REQUIRE(result);
    REQUIRE(result->status == 200);
    const nlohmann::json document = nlohmann::json::parse(result->body);
    REQUIRE(document.at("count") == 1);
    REQUIRE(document.at("statuses").at(0).at("timestamp") == "2026-12-06 03:00:01.000");
}
