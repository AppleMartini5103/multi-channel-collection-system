#include <cstdint>

#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "pipeline/EncodeStage.h"
#include "pipeline/StageContext.h"

namespace {

constexpr size_t CHANNELS = 3;
constexpr int WIDTH = 320;
constexpr int HEIGHT = 240;
constexpr int FPS = 30;

// what the fake encoders of one test were asked to do. the encoders run on the threads of the
// stage, one per channel: the calls are guarded by the mutex
struct encoder_log {
    std::mutex mutex;
    struct call {
        size_t encoder = 0;  // in the order the stage made them: one per channel
        uint64_t tick = 0;
        bool forcedKeyframe = false;
    };
    std::vector<call> calls;
    size_t made = 0;
    size_t failOpenOf = SIZE_MAX;  // the encoder with this number refuses to open
    int flushCalls = 0;
    int closeCalls = 0;
};

// one packet per picture, at once
class FakeEncoder final : public IEncoder {
public:
    FakeEncoder(std::shared_ptr<encoder_log> log, size_t number)
        : _log(std::move(log))
        , _number(number) {
    }

    const char* get_name() const override {
        return "fake";
    }

    bool open(const encoder_config& config) override {
        return _number != _log->failOpenOf && config.width == WIDTH && config.height == HEIGHT && config.fps == FPS;
    }

    bool encode(const decoded_picture& picture, uint64_t tick, bool forceKeyframe,
                std::vector<encoded_packet>& output) override {
        {
            const std::lock_guard<std::mutex> lock(_log->mutex);
            _log->calls.push_back({_number, tick, forceKeyframe});
        }
        encoded_packet packet;
        packet.tick = tick;
        packet.keyframe = forceKeyframe;
        packet.data = picture.pixels;
        output.push_back(std::move(packet));
        return true;
    }

    bool flush(std::vector<encoded_packet>&) override {
        _log->flushCalls += 1;
        return true;
    }

    void close() override {
        _log->closeCalls += 1;
    }

private:
    std::shared_ptr<encoder_log> _log;
    size_t _number;
};

pipeline_config makeConfig() {
    pipeline_config config;
    config.collectorId = "test";
    config.fps = FPS;
    config.frameQueueCapacity = 64;
    config.packetQueueCapacity = 64;
    config.segmentSeconds = 180;
    // no keyframe of its own at the first set: what the stage forces is what the test asked for
    config.cutMode = segment_cut_mode::plain_cut;
    config.outputRoot = "unused";
    return config;
}

// a context whose start gate is open, as it is once every source has its first picture
std::unique_ptr<StageContext> makeOpenContext(const pipeline_config& config = makeConfig()) {
    std::unique_ptr<StageContext> context = std::make_unique<StageContext>(config, CHANNELS);
    context->prepare();
    video_source_info info;
    info.width = WIDTH;
    info.height = HEIGHT;
    for (size_t channel = 0; channel < CHANNELS; ++channel) {
        context->markChannelReady(channel, info);
    }
    return context;
}

encoder_factory_t makeFactory(const std::shared_ptr<encoder_log>& log) {
    return [log]() -> std::unique_ptr<IEncoder> {
        return std::make_unique<FakeEncoder>(log, log->made++);
    };
}

void pushFrame(StageContext& context, size_t channel, uint64_t tick, capture_clock_t::time_point stamp) {
    video_frame frame;
    frame.channel = channel;
    frame.tick = tick;
    frame.timestamp = stamp;
    frame.width = WIDTH;
    frame.height = HEIGHT;
    frame.pixels = std::make_shared<const std::vector<uint8_t>>(16, static_cast<uint8_t>(channel));
    context.addQueuedFrame(channel);
    context.get_frame_queue().push(std::move(frame));
}

// every channel at the tick, the stamps this far apart from one channel to the next
void pushSet(StageContext& context, uint64_t tick, std::chrono::microseconds spacing) {
    const capture_clock_t::time_point base = capture_clock_t::now();
    for (size_t channel = 0; channel < CHANNELS; ++channel) {
        pushFrame(context, channel, tick, base + spacing * static_cast<int>(channel));
    }
}

pipeline_config makeStoreConfig(segment_cut_mode cutMode = segment_cut_mode::plain_cut) {
    pipeline_config config = makeConfig();
    config.rejectedSet = rejected_set_policy::store;
    config.cutMode = cutMode;
    return config;
}

std::vector<queued_packet> takePackets(StageContext& context) {
    std::vector<queued_packet> packets;
    context.get_packet_queue().close();
    for (;;) {
        std::optional<queued_packet> item = context.get_packet_queue().popWait();
        if (!item.has_value()) {
            return packets;
        }
        packets.push_back(std::move(*item));
    }
}

}  // namespace

TEST_CASE("EncodeStage encodes a set whose stamps are close and passes one packet per channel on") {
    const std::unique_ptr<StageContext> context = makeOpenContext();
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    pushSet(*context, 0, std::chrono::microseconds(100));
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    stage.run();

    const std::vector<queued_packet> packets = takePackets(*context);
    REQUIRE(packets.size() == CHANNELS);
    for (size_t channel = 0; channel < CHANNELS; ++channel) {
        REQUIRE(packets[channel].channel == channel);
        REQUIRE(packets[channel].packet.tick == 0);
    }
    const pipeline_status status = context->get_status();
    REQUIRE(status.encodedSetTotal == 1);
    REQUIRE(status.sync.lockedTotal == 1);
    REQUIRE(status.channels[0].queueLength == 0);
    REQUIRE(log->flushCalls == static_cast<int>(CHANNELS));
    REQUIRE(log->closeCalls == static_cast<int>(CHANNELS));
    context->requestStop();
}

TEST_CASE("EncodeStage gives no packet for a set whose stamps are too far apart") {
    const std::unique_ptr<StageContext> context = makeOpenContext();
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    pushSet(*context, 0, std::chrono::microseconds(1500));  // 3 ms from the first to the last
    pushSet(*context, 1, std::chrono::microseconds(100));
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    stage.run();

    const std::vector<queued_packet> packets = takePackets(*context);
    REQUIRE(packets.size() == CHANNELS);
    REQUIRE(packets[0].packet.tick == 1);
    const pipeline_status status = context->get_status();
    REQUIRE(status.sync.rejectedTotal == 1);
    REQUIRE(status.encodedSetTotal == 1);
    REQUIRE(context->takePeriodWorstOffset() == std::chrono::microseconds(3000));
    REQUIRE(context->takePeriodWorstOffset() == std::chrono::nanoseconds(0));
    context->requestStop();
}

TEST_CASE("EncodeStage gives no packet for a set that lacks a channel") {
    const std::unique_ptr<StageContext> context = makeOpenContext();
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    const capture_clock_t::time_point now = capture_clock_t::now();
    pushFrame(*context, 0, 0, now);
    pushFrame(*context, 2, 0, now);
    pushSet(*context, 1, std::chrono::microseconds(100));
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    stage.run();

    const std::vector<queued_packet> packets = takePackets(*context);
    REQUIRE(packets.size() == CHANNELS);
    for (const queued_packet& item : packets) {
        REQUIRE(item.packet.tick == 1);
    }
    REQUIRE(context->get_status().sync.rejectedTotal == 1);
    context->requestStop();
}

TEST_CASE("EncodeStage hands a keyframe request to the encoder of that channel, once") {
    const std::unique_ptr<StageContext> context = makeOpenContext();
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    context->requestKeyframe(1);
    context->requestKeyframe(CHANNELS + 5);  // P3: a channel that does not exist is ignored
    pushSet(*context, 0, std::chrono::microseconds(100));
    pushSet(*context, 1, std::chrono::microseconds(100));
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    stage.run();

    REQUIRE(log->calls.size() == CHANNELS * 2);
    for (const encoder_log::call& call : log->calls) {
        INFO("encoder=" << call.encoder << " tick=" << call.tick);
        REQUIRE(call.forcedKeyframe == (call.encoder == 1 && call.tick == 0));
    }
    REQUIRE_FALSE(context->takeKeyframeRequest(1));
    context->requestStop();
}

TEST_CASE("EncodeStage ends with an error when an encoder does not open") {
    const std::unique_ptr<StageContext> context = makeOpenContext();
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    log->failOpenOf = 2;
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    REQUIRE_THROWS_AS(stage.run(), std::runtime_error);
    context->requestStop();
}

TEST_CASE("EncodeStage empties its queue and encodes nothing when the run never started") {
    StageContext context(makeConfig(), CHANNELS);
    context.prepare();
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    pushSet(context, 0, std::chrono::microseconds(100));
    context.get_frame_queue().close();
    context.failGate();  // a source did not open

    EncodeStage stage(context, makeFactory(log));
    stage.run();

    REQUIRE(log->made == 0);
    REQUIRE(context.get_frame_queue().get_stats().size == 0);
    REQUIRE(takePackets(context).empty());
}

TEST_CASE("EncodeStage in store mode encodes a set whose stamps are too far apart and records it first") {
    const std::unique_ptr<StageContext> context = makeOpenContext(makeStoreConfig());
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    pushSet(*context, 0, std::chrono::microseconds(1500));  // 3 ms from the first to the last
    pushSet(*context, 1, std::chrono::microseconds(100));
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    stage.run();

    const std::vector<queued_packet> items = takePackets(*context);
    REQUIRE(items.size() == 1 + CHANNELS * 2);
    // the record comes before the packets of its set, and only the rejected set has one
    REQUIRE(items[0].unlocked.has_value());
    REQUIRE(items[0].unlocked->tick == 0);
    REQUIRE(items[0].unlocked->verdict == sync_verdict::offset_exceeded);
    REQUIRE(items[0].unlocked->maxOffset == std::chrono::microseconds(3000));
    REQUIRE(items[0].unlocked->storedChannels == std::vector<size_t>{0, 1, 2});
    for (size_t index = 1; index < items.size(); ++index) {
        REQUIRE_FALSE(items[index].unlocked.has_value());
        REQUIRE(items[index].channel == (index - 1) % CHANNELS);
        REQUIRE(items[index].packet.tick == (index - 1) / CHANNELS);
    }
    // the verdict counts as before: storing a set does not make it locked
    const pipeline_status status = context->get_status();
    REQUIRE(status.sync.rejectedTotal == 1);
    REQUIRE(status.sync.lockedTotal == 1);
    REQUIRE(status.encodedSetTotal == 1);
    REQUIRE(status.unlockedStoredTotal == 1);
    context->requestStop();
}

TEST_CASE("EncodeStage in store mode encodes the channels a set has and names them in the record") {
    const std::unique_ptr<StageContext> context = makeOpenContext(makeStoreConfig());
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    const capture_clock_t::time_point now = capture_clock_t::now();
    pushFrame(*context, 2, 0, now);
    pushFrame(*context, 0, 0, now);
    pushSet(*context, 1, std::chrono::microseconds(100));
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    stage.run();

    const std::vector<queued_packet> items = takePackets(*context);
    REQUIRE(items.size() == 1 + 2 + CHANNELS);
    REQUIRE(items[0].unlocked.has_value());
    REQUIRE(items[0].unlocked->verdict == sync_verdict::incomplete_set);
    REQUIRE(items[0].unlocked->storedChannels == std::vector<size_t>{0, 2});
    REQUIRE(items[1].channel == 0);
    REQUIRE(items[1].packet.tick == 0);
    REQUIRE(items[2].channel == 2);
    REQUIRE(items[2].packet.tick == 0);
    // the encoder of the missing channel was not called for that tick
    for (const encoder_log::call& call : log->calls) {
        REQUIRE_FALSE((call.encoder == 1 && call.tick == 0));
    }
    REQUIRE(context->get_status().unlockedStoredTotal == 1);
    REQUIRE(context->get_status().encodedSetTotal == 1);
    context->requestStop();
}

TEST_CASE("EncodeStage gives a channel that missed the first tick of a segment its keyframe at its first picture") {
    const std::unique_ptr<StageContext> context = makeOpenContext(makeStoreConfig(segment_cut_mode::force_keyframe));
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    const capture_clock_t::time_point now = capture_clock_t::now();
    pushFrame(*context, 0, 0, now);
    pushFrame(*context, 2, 0, now);
    pushSet(*context, 1, std::chrono::microseconds(100));
    pushSet(*context, 2, std::chrono::microseconds(100));
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    stage.run();

    REQUIRE(log->calls.size() == 2 + CHANNELS * 2);
    for (const encoder_log::call& call : log->calls) {
        INFO("encoder=" << call.encoder << " tick=" << call.tick);
        // channels 0 and 2 start the segment at tick 0, channel 1 at tick 1. nobody at tick 2
        const bool first = call.encoder == 1 ? call.tick == 1 : call.tick == 0;
        REQUIRE(call.forcedKeyframe == first);
    }
    context->requestStop();
}

TEST_CASE("EncodeStage in drop mode puts no record into the queue") {
    const std::unique_ptr<StageContext> context = makeOpenContext();
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    pushSet(*context, 0, std::chrono::microseconds(1500));
    pushFrame(*context, 0, 1, capture_clock_t::now());
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    stage.run();

    REQUIRE(takePackets(*context).empty());
    REQUIRE(log->calls.empty());
    REQUIRE(context->get_status().unlockedStoredTotal == 0);
    REQUIRE(context->get_status().sync.rejectedTotal == 2);
    context->requestStop();
}

TEST_CASE("EncodeStage in store mode stores nothing of a set that names a channel that does not exist") {
    const std::unique_ptr<StageContext> context = makeOpenContext(makeStoreConfig());
    const std::shared_ptr<encoder_log> log = std::make_shared<encoder_log>();
    const capture_clock_t::time_point now = capture_clock_t::now();
    // P3: the channel of a frame came through a queue
    pushFrame(*context, 0, 0, now);
    video_frame stray;
    stray.channel = CHANNELS + 3;
    stray.tick = 0;
    stray.timestamp = now;
    stray.width = WIDTH;
    stray.height = HEIGHT;
    stray.pixels = std::make_shared<const std::vector<uint8_t>>(16, uint8_t{9});
    context->get_frame_queue().push(std::move(stray));
    context->get_frame_queue().close();

    EncodeStage stage(*context, makeFactory(log));
    stage.run();

    REQUIRE(takePackets(*context).empty());
    REQUIRE(log->calls.empty());
    REQUIRE(context->get_status().unlockedStoredTotal == 0);
    context->requestStop();
}
