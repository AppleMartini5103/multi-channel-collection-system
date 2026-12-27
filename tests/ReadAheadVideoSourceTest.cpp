#include <cstddef>
#include <cstdint>

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "source/ReadAheadVideoSource.h"

namespace {

constexpr int PICTURE_WIDTH = 4;
constexpr int PICTURE_HEIGHT = 2;
constexpr size_t PICTURE_BYTES = 12;  // 4 * 2 * 3 / 2
constexpr std::chrono::milliseconds SETTLE_LIMIT(2000);
constexpr std::chrono::milliseconds POLL_STEP(1);

// what the test can see of a fake source after the source itself was handed over
struct fake_counters {
    std::atomic<int> readTotal{0};
    std::atomic<int> openTotal{0};
    std::atomic<int> closeTotal{0};
};

// delivers pictureCount pictures whose first byte is their number, then the given last status
class FakeVideoSource final : public IVideoSource {
public:
    FakeVideoSource(std::shared_ptr<fake_counters> counters, int pictureCount, video_read_status lastStatus, bool opens)
        : _counters(std::move(counters))
        , _pictureCount(pictureCount)
        , _lastStatus(lastStatus)
        , _opens(opens)
        , _next(0) {
    }

    const char* get_name() const override {
        return "fake_video";
    }

    bool open() override {
        _counters->openTotal.fetch_add(1);
        _next = 0;
        return _opens;
    }

    std::optional<video_source_info> get_info() const override {
        video_source_info info;
        info.width = PICTURE_WIDTH;
        info.height = PICTURE_HEIGHT;
        return info;
    }

    video_read_result read() override {
        _counters->readTotal.fetch_add(1);
        video_read_result result;
        if (_next >= _pictureCount) {
            result.status = _lastStatus;
            return result;
        }
        result.status = video_read_status::ok;
        result.picture.width = PICTURE_WIDTH;
        result.picture.height = PICTURE_HEIGHT;
        result.picture.pixels =
            std::make_shared<const std::vector<uint8_t>>(PICTURE_BYTES, static_cast<uint8_t>(_next));
        // a stamp the test can recognise: picture N arrived N + 1 milliseconds after the start of the clock
        result.arrival = capture_clock_t::time_point(std::chrono::milliseconds(_next + 1));
        _next += 1;
        return result;
    }

    void close() override {
        _counters->closeTotal.fetch_add(1);
    }

private:
    std::shared_ptr<fake_counters> _counters;
    int _pictureCount;
    video_read_status _lastStatus;
    bool _opens;
    int _next;
};

std::unique_ptr<IVideoSource> makeFake(const std::shared_ptr<fake_counters>& counters, int pictureCount,
                                       video_read_status lastStatus = video_read_status::end_of_stream,
                                       bool opens = true) {
    return std::make_unique<FakeVideoSource>(counters, pictureCount, lastStatus, opens);
}

// waits until the reading thread has read this often, or gives up
bool waitForReads(const fake_counters& counters, int expected) {
    const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + SETTLE_LIMIT;
    while (counters.readTotal.load() < expected) {
        if (std::chrono::steady_clock::now() >= limit) {
            return false;
        }
        std::this_thread::sleep_for(POLL_STEP);
    }
    return true;
}

}  // namespace

TEST_CASE("a read ahead source delivers the pictures of its inner source in order", "[source]") {
    const std::shared_ptr<fake_counters> counters = std::make_shared<fake_counters>();
    ReadAheadVideoSource source(makeFake(counters, 20), 4);
    REQUIRE(source.open());
    REQUIRE(source.get_info().has_value());
    REQUIRE(source.get_info()->width == PICTURE_WIDTH);

    for (int index = 0; index < 20; ++index) {
        const video_read_result result = source.read();
        REQUIRE(result.status == video_read_status::ok);
        REQUIRE(result.picture.pixels != nullptr);
        REQUIRE(result.picture.pixels->front() == static_cast<uint8_t>(index));
        // the time the inner source received the picture stays with it while it waits here
        REQUIRE(result.arrival == capture_clock_t::time_point(std::chrono::milliseconds(index + 1)));
    }
    REQUIRE(source.read().status == video_read_status::end_of_stream);
    // the end stays the answer
    REQUIRE(source.read().status == video_read_status::end_of_stream);
    source.close();
    REQUIRE(counters->closeTotal.load() == 1);
}

TEST_CASE("a read ahead source never holds more pictures than its capacity", "[source]") {
    const std::shared_ptr<fake_counters> counters = std::make_shared<fake_counters>();
    ReadAheadVideoSource source(makeFake(counters, 100), 4);
    REQUIRE(source.open());

    // nothing is taken: the reading thread fills the queue and then waits
    REQUIRE(waitForReads(*counters, 4));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE(counters->readTotal.load() == 4);
    REQUIRE(source.get_high_water() == 4);

    // one taken, one more read
    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(waitForReads(*counters, 5));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE(counters->readTotal.load() == 5);
    REQUIRE(source.get_high_water() == 4);
    source.close();
}

TEST_CASE("closing a read ahead source ends a reading thread that waits for room", "[source]") {
    const std::shared_ptr<fake_counters> counters = std::make_shared<fake_counters>();
    ReadAheadVideoSource source(makeFake(counters, 100), 2);
    REQUIRE(source.open());
    REQUIRE(waitForReads(*counters, 2));

    source.close();
    REQUIRE(counters->closeTotal.load() == 1);
    REQUIRE_FALSE(source.get_info().has_value());
    // closed: no picture, and no wait
    REQUIRE(source.read().status == video_read_status::failed);
}

TEST_CASE("a read ahead source passes on a failure after the pictures before it", "[source]") {
    const std::shared_ptr<fake_counters> counters = std::make_shared<fake_counters>();
    ReadAheadVideoSource source(makeFake(counters, 3, video_read_status::failed), 4);
    REQUIRE(source.open());

    for (int index = 0; index < 3; ++index) {
        REQUIRE(source.read().status == video_read_status::ok);
    }
    REQUIRE(source.read().status == video_read_status::failed);
    REQUIRE(source.read().status == video_read_status::failed);
}

TEST_CASE("a read ahead source does not start when its inner source does not open", "[source]") {
    const std::shared_ptr<fake_counters> counters = std::make_shared<fake_counters>();
    ReadAheadVideoSource source(makeFake(counters, 3, video_read_status::end_of_stream, false), 4);
    REQUIRE_FALSE(source.open());
    REQUIRE_FALSE(source.get_info().has_value());
    REQUIRE(counters->readTotal.load() == 0);
    REQUIRE(source.read().status == video_read_status::failed);
}

TEST_CASE("a read ahead source can be opened again after it was closed", "[source]") {
    const std::shared_ptr<fake_counters> counters = std::make_shared<fake_counters>();
    ReadAheadVideoSource source(makeFake(counters, 5), 4);
    REQUIRE(source.open());
    REQUIRE(source.read().status == video_read_status::ok);
    source.close();

    REQUIRE(source.open());
    const video_read_result first = source.read();
    REQUIRE(first.status == video_read_status::ok);
    REQUIRE(first.picture.pixels->front() == 0);
    REQUIRE(counters->openTotal.load() == 2);
}

TEST_CASE("a read ahead source with a capacity of zero holds one picture", "[source]") {
    const std::shared_ptr<fake_counters> counters = std::make_shared<fake_counters>();
    ReadAheadVideoSource source(makeFake(counters, 10), 0);
    REQUIRE(source.open());
    REQUIRE(waitForReads(*counters, 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE(counters->readTotal.load() == 1);
    REQUIRE(source.read().status == video_read_status::ok);
}

TEST_CASE("a read ahead source is as live as the source it reads", "[source]") {
    const std::shared_ptr<fake_counters> counters = std::make_shared<fake_counters>();
    ReadAheadVideoSource source(makeFake(counters, 3), 4);
    // the fake is not live, like a file
    REQUIRE_FALSE(source.isLive());
}
