#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "storage/DiskGuard.h"

namespace {

// a probe that answers what the test last set and counts how often it was asked
struct scripted_usage {
    std::optional<int> percent;
    int calls = 0;
};

disk_usage_probe_t makeProbe(const std::shared_ptr<scripted_usage>& usage) {
    return [usage]() -> std::optional<int> {
        usage->calls += 1;
        return usage->percent;
    };
}

}  // namespace

TEST_CASE("DiskGuard allows a new file while the usage is below the limit") {
    const std::shared_ptr<scripted_usage> usage = std::make_shared<scripted_usage>();
    usage->percent = 89;
    DiskGuard guard(90, makeProbe(usage));

    CHECK(guard.allowsNewFile());
    CHECK(guard.allowsNewFile());
    CHECK_FALSE(guard.isStopped());
    CHECK(usage->calls == 2);
    CHECK(guard.get_last_usage_percent() == 89);
    CHECK(guard.get_stop_percent() == 90);
}

TEST_CASE("DiskGuard refuses a new file from the limit on") {
    const std::shared_ptr<scripted_usage> usage = std::make_shared<scripted_usage>();
    usage->percent = 90;
    DiskGuard guard(90, makeProbe(usage));

    CHECK_FALSE(guard.allowsNewFile());
    CHECK(guard.isStopped());
    CHECK(guard.get_last_usage_percent() == 90);
}

TEST_CASE("DiskGuard stays stopped when the usage falls again and no longer asks the disk") {
    const std::shared_ptr<scripted_usage> usage = std::make_shared<scripted_usage>();
    usage->percent = 50;
    DiskGuard guard(90, makeProbe(usage));
    CHECK(guard.allowsNewFile());

    usage->percent = 97;
    CHECK_FALSE(guard.allowsNewFile());
    usage->percent = 10;
    CHECK_FALSE(guard.allowsNewFile());
    CHECK_FALSE(guard.allowsNewFile());

    CHECK(guard.isStopped());
    CHECK(usage->calls == 2);
    // the usage it stopped at, not the later one
    CHECK(guard.get_last_usage_percent() == 97);
}

TEST_CASE("DiskGuard with the limit 0 allows everything and never asks the disk") {
    const std::shared_ptr<scripted_usage> usage = std::make_shared<scripted_usage>();
    usage->percent = 100;
    DiskGuard guard(0, makeProbe(usage));

    CHECK(guard.allowsNewFile());
    CHECK_FALSE(guard.isStopped());
    CHECK(usage->calls == 0);
    CHECK_FALSE(guard.get_last_usage_percent().has_value());
}

TEST_CASE("DiskGuard allows a new file when the usage cannot be read") {
    const std::shared_ptr<scripted_usage> usage = std::make_shared<scripted_usage>();
    DiskGuard guard(90, makeProbe(usage));

    CHECK(guard.allowsNewFile());
    CHECK(guard.allowsNewFile());
    CHECK_FALSE(guard.isStopped());
    CHECK_FALSE(guard.get_last_usage_percent().has_value());

    // the disk answers again: the limit holds from then on
    usage->percent = 95;
    CHECK_FALSE(guard.allowsNewFile());
}

TEST_CASE("DiskGuard without a probe allows everything") {
    DiskGuard guard(90, disk_usage_probe_t());
    CHECK(guard.allowsNewFile());
    CHECK_FALSE(guard.isStopped());
}

TEST_CASE("DiskGuard treats a limit of 100 as a full disk only and a usage out of range as read wrongly") {
    const std::shared_ptr<scripted_usage> usage = std::make_shared<scripted_usage>();
    usage->percent = 99;
    DiskGuard guard(100, makeProbe(usage));
    CHECK(guard.allowsNewFile());

    // a probe must answer 0 to 100: anything else is not believed and does not stop the storing
    usage->percent = 250;
    CHECK(guard.allowsNewFile());
    usage->percent = -3;
    CHECK(guard.allowsNewFile());
    CHECK(guard.get_last_usage_percent() == 99);

    usage->percent = 100;
    CHECK_FALSE(guard.allowsNewFile());
}

TEST_CASE("DiskGuard gives every thread the same answer once it stopped") {
    const std::shared_ptr<std::atomic<int>> percent = std::make_shared<std::atomic<int>>(10);
    DiskGuard guard(90, [percent]() -> std::optional<int> {
        return percent->load();
    });
    std::atomic<int> allowedAfterStop{0};
    std::atomic<bool> isOver{false};
    std::vector<std::thread> askers;
    for (int index = 0; index < 4; index++) {
        askers.emplace_back([&guard, &allowedAfterStop, &isOver]() {
            while (!isOver.load()) {
                const bool wasStopped = guard.isStopped();
                if (guard.allowsNewFile() && wasStopped) {
                    allowedAfterStop += 1;
                }
            }
        });
    }
    percent->store(95);
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!guard.isStopped() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    if (!guard.isStopped()) {
        isOver.store(true);
        for (std::thread& asker : askers) {
            asker.join();
        }
        FAIL("the guard did not stop within five seconds");
    }
    percent->store(10);
    for (int round = 0; round < 1000; round++) {
        CHECK_FALSE(guard.allowsNewFile());
    }
    isOver.store(true);
    for (std::thread& asker : askers) {
        asker.join();
    }
    CHECK(allowedAfterStop.load() == 0);
}

TEST_CASE("readDiskUsagePercent reads the usage of the disk a folder is on") {
    const std::optional<int> usage = readDiskUsagePercent(std::filesystem::temp_directory_path());
    REQUIRE(usage.has_value());
    CHECK(*usage >= 0);
    CHECK(*usage <= 100);
}

TEST_CASE("readDiskUsagePercent answers nothing for a folder that does not exist") {
    CHECK_FALSE(
        readDiskUsagePercent(std::filesystem::temp_directory_path() / "no_such_folder_disk_guard" / "x").has_value());
}
