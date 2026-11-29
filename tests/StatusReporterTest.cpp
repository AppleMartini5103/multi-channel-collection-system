#include <cstdint>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "network/StatusReporter.h"

namespace {

using test_clock_t = std::chrono::steady_clock;

constexpr std::chrono::milliseconds TEST_PERIOD(200);
constexpr std::chrono::milliseconds TEST_RETRY_DELAY(50);
constexpr std::chrono::seconds WAIT_LIMIT(5);

struct sent_record {
    std::string body;
    test_clock_t::time_point time;
};

// what the fake sender saw. shared with the test, which outlives the reporter's ownership of the sender
struct sender_log {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<sent_record> sent;  // guarded by mutex
    std::vector<bool> outcomes;     // guarded by mutex. outcome of the n-th send; true once used up
    bool throwOnNextSend = false;   // guarded by mutex

    bool waitForSends(size_t count) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, WAIT_LIMIT, [this, count]() {
            return sent.size() >= count;
        });
    }

    std::vector<sent_record> get_sent() {
        const std::lock_guard<std::mutex> lock(mutex);
        return sent;
    }
};

class FakeSender : public IStatusSender {
public:
    explicit FakeSender(std::shared_ptr<sender_log> log)
        : _log(std::move(log)) {
    }

    const char* get_name() const override {
        return "fake_sender";
    }

    send_result send(const std::string& body) override {
        send_result result;
        {
            const std::lock_guard<std::mutex> lock(_log->mutex);
            if (_log->throwOnNextSend) {
                _log->throwOnNextSend = false;
                _log->sent.push_back(sent_record{body, test_clock_t::now()});
                _log->changed.notify_all();
                throw std::runtime_error("sender broke");
            }
            const size_t index = _log->sent.size();
            result.ok = index < _log->outcomes.size() ? static_cast<bool>(_log->outcomes[index]) : true;
            _log->sent.push_back(sent_record{body, test_clock_t::now()});
        }
        if (!result.ok) {
            result.error = "refused by the test";
        }
        _log->changed.notify_all();
        return result;
    }

private:
    std::shared_ptr<sender_log> _log;
};

std::vector<std::unique_ptr<IStatusSender>> oneSender(const std::shared_ptr<sender_log>& log) {
    std::vector<std::unique_ptr<IStatusSender>> senders;
    senders.push_back(std::make_unique<FakeSender>(log));
    return senders;
}

status_reporter_config makeConfig() {
    status_reporter_config config;
    config.period = TEST_PERIOD;
    config.retryDelay = TEST_RETRY_DELAY;
    return config;
}

// a provider that numbers the statuses it builds
status_provider_t makeProvider(std::shared_ptr<uint64_t> built) {
    return [built]() {
        return "status-" + std::to_string(++*built);
    };
}

}  // namespace

TEST_CASE("StatusReporter refuses a configuration it cannot run") {
    const std::shared_ptr<sender_log> log = std::make_shared<sender_log>();
    const std::shared_ptr<uint64_t> built = std::make_shared<uint64_t>(0);

    status_reporter_config noPeriod = makeConfig();
    noPeriod.period = std::chrono::milliseconds(0);
    StatusReporter withoutPeriod(noPeriod, makeProvider(built), oneSender(log));
    REQUIRE_FALSE(withoutPeriod.initialize());
    REQUIRE_FALSE(withoutPeriod.start());

    // the retry would not be over before the next period
    status_reporter_config lateRetry = makeConfig();
    lateRetry.retryDelay = TEST_PERIOD;
    StatusReporter withLateRetry(lateRetry, makeProvider(built), oneSender(log));
    REQUIRE_FALSE(withLateRetry.initialize());

    StatusReporter withoutSender(makeConfig(), makeProvider(built), std::vector<std::unique_ptr<IStatusSender>>());
    REQUIRE_FALSE(withoutSender.initialize());
    StatusReporter withoutProvider(makeConfig(), status_provider_t(), oneSender(log));
    REQUIRE_FALSE(withoutProvider.initialize());
}

TEST_CASE("StatusReporter sends one new status per period") {
    const std::shared_ptr<sender_log> log = std::make_shared<sender_log>();
    StatusReporter reporter(makeConfig(), makeProvider(std::make_shared<uint64_t>(0)), oneSender(log));
    REQUIRE(reporter.initialize());
    const test_clock_t::time_point started = test_clock_t::now();
    REQUIRE(reporter.start());
    REQUIRE(log->waitForSends(3));
    reporter.stop();

    const std::vector<sent_record> sent = log->get_sent();
    REQUIRE(sent[0].body == "status-1");
    REQUIRE(sent[1].body == "status-2");
    REQUIRE(sent[2].body == "status-3");
    // nothing is sent before the first period is over, and the periods do not drift together
    REQUIRE(sent[0].time - started >= TEST_PERIOD);
    REQUIRE(sent[2].time - sent[0].time >= TEST_PERIOD * 2 - std::chrono::milliseconds(50));
    REQUIRE(reporter.get_counters().sentTotal >= 3);
    REQUIRE(reporter.get_counters().failedTotal == 0);
    REQUIRE(reporter.get_counters().retryTotal == 0);
}

TEST_CASE("StatusReporter retries once after the retry delay, with the latest status") {
    const std::shared_ptr<sender_log> log = std::make_shared<sender_log>();
    log->outcomes = {false, true};
    StatusReporter reporter(makeConfig(), makeProvider(std::make_shared<uint64_t>(0)), oneSender(log));
    REQUIRE(reporter.initialize());
    REQUIRE(reporter.start());
    REQUIRE(log->waitForSends(3));
    reporter.stop();

    const std::vector<sent_record> sent = log->get_sent();
    // the retry carries a newly built status, and comes after the retry delay but within the period
    REQUIRE(sent[1].body == "status-2");
    REQUIRE(sent[1].time - sent[0].time >= TEST_RETRY_DELAY);
    REQUIRE(sent[1].time - sent[0].time < TEST_PERIOD);
    // then the normal period goes on from where it was
    REQUIRE(sent[2].time - sent[0].time >= TEST_PERIOD - std::chrono::milliseconds(50));
    const status_reporter_counters counters = reporter.get_counters();
    REQUIRE(counters.failedTotal == 1);
    REQUIRE(counters.retryTotal == 1);
}

TEST_CASE("StatusReporter does not retry a second time when the retry fails too") {
    const std::shared_ptr<sender_log> log = std::make_shared<sender_log>();
    log->outcomes = {false, false, true};
    StatusReporter reporter(makeConfig(), makeProvider(std::make_shared<uint64_t>(0)), oneSender(log));
    REQUIRE(reporter.initialize());
    REQUIRE(reporter.start());
    REQUIRE(log->waitForSends(3));
    reporter.stop();

    const std::vector<sent_record> sent = log->get_sent();
    // first send, its one retry, then nothing until the next period
    REQUIRE(sent[1].time - sent[0].time < TEST_PERIOD);
    REQUIRE(sent[2].time - sent[1].time >= TEST_PERIOD - TEST_RETRY_DELAY - std::chrono::milliseconds(50));
    const status_reporter_counters counters = reporter.get_counters();
    REQUIRE(counters.failedTotal == 2);
    REQUIRE(counters.retryTotal == 1);
}

TEST_CASE("StatusReporter goes on after the sender throws") {
    const std::shared_ptr<sender_log> log = std::make_shared<sender_log>();
    log->throwOnNextSend = true;
    StatusReporter reporter(makeConfig(), makeProvider(std::make_shared<uint64_t>(0)), oneSender(log));
    REQUIRE(reporter.initialize());
    REQUIRE(reporter.start());
    REQUIRE(log->waitForSends(2));
    reporter.stop();
    REQUIRE(reporter.get_counters().failedTotal == 1);
    REQUIRE(reporter.get_counters().sentTotal >= 1);
}

TEST_CASE("StatusReporter stops without waiting for the period to end") {
    const std::shared_ptr<sender_log> log = std::make_shared<sender_log>();
    status_reporter_config config;
    config.period = std::chrono::seconds(30);
    config.retryDelay = std::chrono::seconds(10);
    StatusReporter reporter(config, makeProvider(std::make_shared<uint64_t>(0)), oneSender(log));
    REQUIRE(reporter.initialize());
    REQUIRE(reporter.start());

    const test_clock_t::time_point before = test_clock_t::now();
    reporter.stop();
    REQUIRE(test_clock_t::now() - before < std::chrono::seconds(2));
    REQUIRE(log->get_sent().empty());
    // a second stop has nothing left to do
    reporter.stop();
}

TEST_CASE("StatusReporter sends the same status to every sender and retries only the one that failed") {
    const std::shared_ptr<sender_log> good = std::make_shared<sender_log>();
    const std::shared_ptr<sender_log> bad = std::make_shared<sender_log>();
    bad->outcomes = {false, true};
    std::vector<std::unique_ptr<IStatusSender>> senders;
    senders.push_back(std::make_unique<FakeSender>(good));
    senders.push_back(std::make_unique<FakeSender>(bad));
    StatusReporter reporter(makeConfig(), makeProvider(std::make_shared<uint64_t>(0)), std::move(senders));
    REQUIRE(reporter.initialize());
    REQUIRE(reporter.start());
    REQUIRE(bad->waitForSends(3));
    REQUIRE(good->waitForSends(2));
    reporter.stop();

    const std::vector<sent_record> toGood = good->get_sent();
    const std::vector<sent_record> toBad = bad->get_sent();
    // first period: both get status-1. the retry builds status-2 and goes to the failed sender only
    REQUIRE(toGood[0].body == "status-1");
    REQUIRE(toBad[0].body == "status-1");
    REQUIRE(toBad[1].body == "status-2");
    // next period: one new status for both
    REQUIRE(toGood[1].body == "status-3");
    REQUIRE(toBad[2].body == "status-3");
    REQUIRE(reporter.get_counters().retryTotal == 1);
    REQUIRE(reporter.get_counters().failedTotal == 1);
}
