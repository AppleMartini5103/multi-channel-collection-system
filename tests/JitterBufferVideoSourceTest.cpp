#include <cstddef>
#include <cstdint>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "source/JitterBufferVideoSource.h"

namespace {

constexpr int JITTER_PICTURE_WIDTH = 4;
constexpr int JITTER_PICTURE_HEIGHT = 2;
constexpr size_t JITTER_PICTURE_BYTES = 12;  // 4 * 2 * 3 / 2
constexpr std::chrono::milliseconds JITTER_SETTLE_LIMIT(2000);
constexpr std::chrono::milliseconds JITTER_POLL_STEP(1);
// how long the fake waits for a picture before it answers "retry", like a stream with nothing to give
constexpr std::chrono::milliseconds JITTER_FAKE_WAIT(10);

// the part of a fake live source a test keeps after the source itself was handed over
struct live_control {
    std::mutex mutex;
    std::condition_variable changed;
    int allowed = 0;                        // pictures the source may deliver in all
    std::optional<video_read_status> last;  // answered once every allowed picture was delivered
    std::atomic<int> deliveredTotal{0};
    std::atomic<int> openTotal{0};
    std::atomic<int> closeTotal{0};

    void allow(int count) {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            allowed += count;
        }
        changed.notify_all();
    }

    void endWith(video_read_status status) {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            last = status;
        }
        changed.notify_all();
    }
};

// a live source under the control of the test: delivers a picture only when the test allowed one.
// the first byte of a picture is its number
class FakeLiveSource final : public IVideoSource {
public:
    FakeLiveSource(std::shared_ptr<live_control> control, bool opens)
        : _control(std::move(control))
        , _opens(opens)
        , _next(0) {
    }

    const char* get_name() const override {
        return "fake_live";
    }

    bool isLive() const override {
        return true;
    }

    bool open() override {
        _control->openTotal.fetch_add(1);
        return _opens;
    }

    std::optional<video_source_info> get_info() const override {
        video_source_info info;
        info.width = JITTER_PICTURE_WIDTH;
        info.height = JITTER_PICTURE_HEIGHT;
        return info;
    }

    video_read_result read() override {
        video_read_result result;
        std::unique_lock<std::mutex> lock(_control->mutex);
        _control->changed.wait_for(lock, JITTER_FAKE_WAIT, [this]() {
            return _next < _control->allowed || _control->last.has_value();
        });
        if (_next < _control->allowed) {
            result.status = video_read_status::ok;
            result.picture.width = JITTER_PICTURE_WIDTH;
            result.picture.height = JITTER_PICTURE_HEIGHT;
            result.picture.pixels =
                std::make_shared<const std::vector<uint8_t>>(JITTER_PICTURE_BYTES, static_cast<uint8_t>(_next));
            // a stamp the test can recognise: picture N arrived N + 1 milliseconds after the start of the clock
            result.arrival = capture_clock_t::time_point(std::chrono::milliseconds(_next + 1));
            _next += 1;
            _control->deliveredTotal.fetch_add(1);
            return result;
        }
        result.status = _control->last.has_value() ? *_control->last : video_read_status::retry;
        return result;
    }

    void close() override {
        _control->closeTotal.fetch_add(1);
    }

private:
    std::shared_ptr<live_control> _control;
    bool _opens;
    int _next;
};

std::unique_ptr<IVideoSource> makeLive(const std::shared_ptr<live_control>& control, bool opens = true) {
    return std::make_unique<FakeLiveSource>(control, opens);
}

// waits until the reading thread took this many pictures out of the fake, or gives up
bool waitForDelivered(const live_control& control, int expected) {
    const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + JITTER_SETTLE_LIMIT;
    while (control.deliveredTotal.load() < expected) {
        if (std::chrono::steady_clock::now() >= limit) {
            return false;
        }
        std::this_thread::sleep_for(JITTER_POLL_STEP);
    }
    // the picture is counted before it is queued: leave the reading thread the time to queue it
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return true;
}

// reads until the source answers something other than "retry", or gives up
video_read_result readSettled(JitterBufferVideoSource& source) {
    const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + JITTER_SETTLE_LIMIT;
    video_read_result result = source.read();
    while (result.status == video_read_status::retry && std::chrono::steady_clock::now() < limit) {
        result = source.read();
    }
    return result;
}

int numberOf(const video_read_result& result) {
    return result.picture.pixels->front();
}

}  // namespace

TEST_CASE("JitterBufferVideoSource hands nothing out before its depth is held", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control), 3);
    REQUIRE(source.open());

    control->allow(2);
    REQUIRE(waitForDelivered(*control, 2));
    REQUIRE(source.read().status == video_read_status::retry);

    control->allow(1);
    REQUIRE(waitForDelivered(*control, 3));
    // from here on the pictures come in the order of the source
    for (int expected = 0; expected < 3; ++expected) {
        const video_read_result result = source.read();
        REQUIRE(result.status == video_read_status::ok);
        REQUIRE(numberOf(result) == expected);
        // the time the source received the picture stays with it while the buffer holds it
        REQUIRE(result.arrival == capture_clock_t::time_point(std::chrono::milliseconds(expected + 1)));
    }
    REQUIRE(source.get_refill_total() == 0);
}

TEST_CASE("JitterBufferVideoSource covers pictures that come late", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control), 3);
    REQUIRE(source.open());
    control->allow(3);
    REQUIRE(waitForDelivered(*control, 3));

    // the source delivers nothing more for now: two reads are still served at once
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(50));

    // the late pictures arrive together: the buffer is as full as before and nothing was lost
    control->allow(2);
    REQUIRE(waitForDelivered(*control, 5));
    for (int expected = 2; expected < 5; ++expected) {
        const video_read_result result = source.read();
        REQUIRE(result.status == video_read_status::ok);
        REQUIRE(numberOf(result) == expected);
    }
    REQUIRE(source.get_refill_total() == 0);
}

TEST_CASE("JitterBufferVideoSource leaves its source unread while it is full", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control), 3);
    REQUIRE(source.open());

    // nobody reads: depth + 1 pictures are taken and no more. a stream delivers in bursts, and what
    // does not fit stays with the source instead of being thrown away
    control->allow(10);
    REQUIRE(waitForDelivered(*control, 4));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE(control->deliveredTotal.load() == 4);

    // read at a pace the reading thread can follow, every picture of the burst comes out, in order
    for (int expected = 0; expected < 10; ++expected) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const video_read_result result = source.read();
        REQUIRE(result.status == video_read_status::ok);
        REQUIRE(numberOf(result) == expected);
    }
    REQUIRE(source.get_refill_total() == 0);
}

TEST_CASE("JitterBufferVideoSource fills again after it ran empty", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control), 3);
    REQUIRE(source.open());
    control->allow(3);
    REQUIRE(waitForDelivered(*control, 3));
    for (int taken = 0; taken < 3; ++taken) {
        REQUIRE(source.read().status == video_read_status::ok);
    }

    // empty: one picture is not enough to go on, the depth has to be held again
    REQUIRE(source.read().status == video_read_status::retry);
    REQUIRE(source.get_refill_total() == 1);
    control->allow(2);
    REQUIRE(waitForDelivered(*control, 5));
    REQUIRE(source.read().status == video_read_status::retry);

    control->allow(1);
    REQUIRE(waitForDelivered(*control, 6));
    const video_read_result result = source.read();
    REQUIRE(result.status == video_read_status::ok);
    REQUIRE(numberOf(result) == 3);
    // one stretch without pictures is one refill, however often read() was called in it
    REQUIRE(source.get_refill_total() == 1);
}

TEST_CASE("JitterBufferVideoSource answers the failure of its source after the pictures before it", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control), 3);
    REQUIRE(source.open());

    // fewer pictures than the depth, then the failure: they are handed out all the same
    control->allow(2);
    REQUIRE(waitForDelivered(*control, 2));
    control->endWith(video_read_status::failed);
    video_read_result result = readSettled(source);
    REQUIRE(result.status == video_read_status::ok);
    REQUIRE(numberOf(result) == 0);
    result = readSettled(source);
    REQUIRE(result.status == video_read_status::ok);
    REQUIRE(numberOf(result) == 1);
    REQUIRE(readSettled(source).status == video_read_status::failed);
    REQUIRE(readSettled(source).status == video_read_status::failed);
}

TEST_CASE("JitterBufferVideoSource waits through a source that asks to be called again", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control), 2);
    REQUIRE(source.open());

    // the fake answers "retry" while it has nothing, as a stream does while it connects again
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    REQUIRE(source.read().status == video_read_status::retry);
    control->allow(2);
    const video_read_result result = readSettled(source);
    REQUIRE(result.status == video_read_status::ok);
    REQUIRE(numberOf(result) == 0);
}

TEST_CASE("JitterBufferVideoSource is as live as its source", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control), 3);
    // the caller reads it on while a run waits for its start, as it would the source itself
    REQUIRE(source.isLive());
    REQUIRE(std::string(source.get_name()) == "fake_live");
}

TEST_CASE("JitterBufferVideoSource reports a source that does not open", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control, false), 3);
    REQUIRE_FALSE(source.open());
    REQUIRE_FALSE(source.get_info().has_value());
    // not open: a failure at once, not a wait
    REQUIRE(source.read().status == video_read_status::failed);
}

TEST_CASE("JitterBufferVideoSource closes its source once and can be opened again", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control), 2);
    REQUIRE(source.open());
    REQUIRE(source.get_info().has_value());
    REQUIRE(source.get_info()->width == JITTER_PICTURE_WIDTH);
    control->allow(2);
    REQUIRE(readSettled(source).status == video_read_status::ok);

    source.close();
    source.close();
    REQUIRE(control->closeTotal.load() == 1);
    REQUIRE(source.read().status == video_read_status::failed);

    // what was held at the close is gone: the buffer fills anew
    REQUIRE(source.open());
    REQUIRE(source.get_refill_total() == 0);
    REQUIRE(source.read().status == video_read_status::retry);
    control->allow(2);
    REQUIRE(readSettled(source).status == video_read_status::ok);
}

TEST_CASE("JitterBufferVideoSource treats a depth of zero as one", "[jitter]") {
    const std::shared_ptr<live_control> control = std::make_shared<live_control>();
    JitterBufferVideoSource source(makeLive(control), 0);
    REQUIRE(source.open());
    control->allow(1);
    REQUIRE(readSettled(source).status == video_read_status::ok);
}
