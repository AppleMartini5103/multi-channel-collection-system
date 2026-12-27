#include <cstdint>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "pipeline/EncoderGroup.h"

namespace {

constexpr size_t CHANNELS = 4;
// a fake encoder that waits for the others gives up after this long, so that a group which
// encodes one channel after another fails the test instead of hanging it
constexpr std::chrono::seconds MEETING_LIMIT(5);

enum class fake_fault {
    none,
    returns_false,
    throws
};

// shared by the fake encoders of one test. they run on the threads of the group: guarded by a mutex
struct meeting {
    std::mutex mutex;
    std::condition_variable changed;
    size_t expected = 0;  // encoders that must be inside encode() at the same time. zero: no waiting
    size_t inside = 0;
    bool met = false;
    std::atomic<int> timedOut{0};
    // an encoder the group gave up is destroyed by it: what happened to it is noted here
    std::atomic<int> closedTotal{0};
    std::atomic<int> destroyedTotal{0};
};

class FakeEncoder final : public IEncoder {
public:
    FakeEncoder(std::shared_ptr<meeting> shared, size_t channel)
        : _meeting(std::move(shared))
        , _channel(channel) {
    }

    ~FakeEncoder() override {
        _meeting->destroyedTotal.fetch_add(1);
    }

    const char* get_name() const override {
        return "fake";
    }

    bool open(const encoder_config&) override {
        return true;
    }

    bool encode(const decoded_picture&, uint64_t tick, bool forceKeyframe,
                std::vector<encoded_packet>& output) override {
        threads.push_back(std::this_thread::get_id());
        ticks.push_back(tick);
        if (_meeting->expected > 0) {
            std::unique_lock<std::mutex> lock(_meeting->mutex);
            _meeting->inside += 1;
            if (_meeting->inside >= _meeting->expected) {
                _meeting->met = true;
                _meeting->changed.notify_all();
            } else if (!_meeting->changed.wait_for(lock, MEETING_LIMIT, [this]() {
                           return _meeting->met;
                       })) {
                _meeting->timedOut.fetch_add(1);
            }
        }
        if (fault == fake_fault::returns_false) {
            return false;
        }
        if (fault == fake_fault::throws) {
            throw std::runtime_error("fake encoder failure");
        }
        encoded_packet packet;
        packet.tick = tick;
        packet.keyframe = forceKeyframe;
        packet.data = std::make_shared<const std::vector<uint8_t>>(1, static_cast<uint8_t>(_channel));
        output.push_back(std::move(packet));
        return true;
    }

    bool flush(std::vector<encoded_packet>& output) override {
        flushThread = std::this_thread::get_id();
        encoded_packet packet;
        packet.tick = 9999;
        output.push_back(std::move(packet));
        return fault == fake_fault::none;
    }

    void close() override {
        closed = true;
        _meeting->closedTotal.fetch_add(1);
    }

    // written by the thread of the group, read by the test after encodeSet() returned or the group stopped
    std::vector<std::thread::id> threads;
    std::vector<uint64_t> ticks;
    std::thread::id flushThread;
    bool closed = false;
    fake_fault fault = fake_fault::none;

private:
    std::shared_ptr<meeting> _meeting;
    size_t _channel;
};

struct fixture {
    std::shared_ptr<meeting> shared = std::make_shared<meeting>();
    std::vector<FakeEncoder*> fakes;  // owned by the group
    std::unique_ptr<EncoderGroup> group;

    // emptySlots: channels after the encoders that the group has room for and no encoder
    explicit fixture(size_t channels = CHANNELS, size_t emptySlots = 0) {
        std::vector<std::unique_ptr<IEncoder>> encoders;
        for (size_t channel = 0; channel < channels; ++channel) {
            std::unique_ptr<FakeEncoder> fake = std::make_unique<FakeEncoder>(shared, channel);
            fakes.push_back(fake.get());
            encoders.push_back(std::move(fake));
        }
        encoders.resize(channels + emptySlots);
        group = std::make_unique<EncoderGroup>(std::move(encoders));
    }
};

std::vector<encode_job> makeJobs(uint64_t tick, size_t channels = CHANNELS) {
    std::vector<encode_job> jobs;
    for (size_t channel = 0; channel < channels; ++channel) {
        encode_job job;
        job.channel = channel;
        job.tick = tick;
        job.forceKeyframe = tick == 0;
        jobs.push_back(job);
    }
    return jobs;
}

}  // namespace

TEST_CASE("EncoderGroup gives the packets of every channel once all of them are done") {
    fixture setup;
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet(makeJobs(0), outputs));

    REQUIRE(outputs.size() == CHANNELS);
    for (size_t channel = 0; channel < CHANNELS; ++channel) {
        REQUIRE(outputs[channel].size() == 1);
        REQUIRE(outputs[channel][0].tick == 0);
        REQUIRE(outputs[channel][0].keyframe);
        REQUIRE((*outputs[channel][0].data)[0] == channel);
    }
}

TEST_CASE("EncoderGroup encodes the channels of one set at the same time") {
    fixture setup;
    setup.shared->expected = CHANNELS;  // every encoder waits inside encode() until all four are there
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet(makeJobs(0), outputs));
    REQUIRE(setup.shared->timedOut.load() == 0);
    REQUIRE(setup.shared->met);
}

TEST_CASE("EncoderGroup keeps every encoder on one thread of its own, apart from the caller") {
    fixture setup;
    std::vector<std::vector<encoded_packet>> outputs;
    for (uint64_t tick = 0; tick < 50; ++tick) {
        REQUIRE(setup.group->encodeSet(makeJobs(tick), outputs));
    }
    for (size_t channel = 0; channel < CHANNELS; ++channel) {
        const FakeEncoder& fake = *setup.fakes[channel];
        REQUIRE(fake.threads.size() == 50);
        for (size_t index = 0; index < fake.threads.size(); ++index) {
            REQUIRE(fake.threads[index] == fake.threads[0]);
            REQUIRE(fake.ticks[index] == index);  // the pictures of a channel stay in order
        }
        REQUIRE(fake.threads[0] != std::this_thread::get_id());
        for (size_t other = channel + 1; other < CHANNELS; ++other) {
            REQUIRE(fake.threads[0] != setup.fakes[other]->threads[0]);
        }
    }
}

TEST_CASE("EncoderGroup clears what the outputs held before") {
    fixture setup;
    std::vector<std::vector<encoded_packet>> outputs(CHANNELS + 2, std::vector<encoded_packet>(3));
    REQUIRE(setup.group->encodeSet(makeJobs(1), outputs));
    REQUIRE(outputs.size() == CHANNELS);
    REQUIRE(outputs[0].size() == 1);
    REQUIRE(outputs[0][0].tick == 1);
}

TEST_CASE("EncoderGroup encodes a set that has pictures of some channels only") {
    fixture setup;
    std::vector<encode_job> jobs = makeJobs(0);
    jobs.erase(jobs.begin() + 1);
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet(jobs, outputs));
    REQUIRE(outputs[0].size() == 1);
    REQUIRE(outputs[1].empty());
    REQUIRE(outputs[3].size() == 1);
    REQUIRE(setup.fakes[1]->threads.empty());

    REQUIRE(setup.group->encodeSet({}, outputs));
    REQUIRE(outputs[0].empty());
}

TEST_CASE("EncoderGroup reports a failed encoder and still waits for the others") {
    fixture setup;
    setup.fakes[2]->fault = fake_fault::returns_false;
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE_FALSE(setup.group->encodeSet(makeJobs(0), outputs));
    REQUIRE(outputs[0].size() == 1);
    REQUIRE(outputs[1].size() == 1);
    REQUIRE(outputs[3].size() == 1);

    // the failure belongs to that set: the next one is tried again
    setup.fakes[2]->fault = fake_fault::none;
    REQUIRE(setup.group->encodeSet(makeJobs(1), outputs));
    REQUIRE(outputs[2].size() == 1);
}

TEST_CASE("EncoderGroup turns an exception of an encoder into a failed set") {
    fixture setup;
    setup.fakes[0]->fault = fake_fault::throws;
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE_FALSE(setup.group->encodeSet(makeJobs(0), outputs));
    REQUIRE(outputs[1].size() == 1);
}

TEST_CASE("EncoderGroup refuses a set that names a channel twice or one that does not exist") {
    fixture setup;
    std::vector<std::vector<encoded_packet>> outputs;

    std::vector<encode_job> twice = makeJobs(0);
    twice[3].channel = 0;
    REQUIRE_FALSE(setup.group->encodeSet(twice, outputs));

    std::vector<encode_job> outside = makeJobs(0);
    outside[3].channel = CHANNELS;
    REQUIRE_FALSE(setup.group->encodeSet(outside, outputs));

    // nothing was encoded for a refused set, not even the valid jobs
    for (const FakeEncoder* fake : setup.fakes) {
        REQUIRE(fake->threads.empty());
    }
    REQUIRE(setup.group->encodeSet(makeJobs(0), outputs));
}

TEST_CASE("EncoderGroup flushes and closes on the thread of the caller after it stopped") {
    fixture setup;
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet(makeJobs(0), outputs));

    std::vector<encoded_packet> flushed;
    REQUIRE_FALSE(setup.group->flush(0, flushed));  // refused while the threads may still use the encoder
    REQUIRE(flushed.empty());

    setup.group->stop();
    setup.group->stop();  // twice is harmless
    REQUIRE_FALSE(setup.group->encodeSet(makeJobs(1), outputs));
    REQUIRE(setup.group->flush(0, flushed));
    REQUIRE(flushed.size() == 1);
    REQUIRE(setup.fakes[0]->flushThread == std::this_thread::get_id());
    REQUIRE_FALSE(setup.group->flush(CHANNELS, flushed));
    setup.fakes[1]->fault = fake_fault::returns_false;
    REQUIRE_FALSE(setup.group->flush(1, flushed));

    setup.group->closeAll();
    for (const FakeEncoder* fake : setup.fakes) {
        REQUIRE(fake->closed);
    }
}

TEST_CASE("EncoderGroup with no encoder does nothing and ends cleanly") {
    fixture setup(0);
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet({}, outputs));
    REQUIRE(outputs.empty());
    REQUIRE_FALSE(setup.group->encodeSet(makeJobs(0, 1), outputs));
    REQUIRE(setup.group->get_channel_count() == 0);
}

TEST_CASE("EncoderGroup has room for a channel without an encoder and refuses a job for it") {
    fixture setup(3, 1);
    REQUIRE(setup.group->get_channel_count() == 4);
    REQUIRE(setup.group->hasEncoder(2));
    REQUIRE_FALSE(setup.group->hasEncoder(3));
    REQUIRE_FALSE(setup.group->hasEncoder(4));

    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet(makeJobs(0, 3), outputs));
    REQUIRE(outputs.size() == 4);
    REQUIRE(outputs[2].size() == 1);
    REQUIRE(outputs[3].empty());
    // P3: a job for the channel that has no encoder
    REQUIRE_FALSE(setup.group->encodeSet(makeJobs(1, 4), outputs));
    for (FakeEncoder* fake : setup.fakes) {
        REQUIRE(fake->ticks == std::vector<uint64_t>{0});
    }

    setup.group->stop();
    std::vector<encoded_packet> held;
    REQUIRE_FALSE(setup.group->flush(3, held));
    setup.group->closeAll();
    REQUIRE(setup.shared->closedTotal.load() == 3);
}

TEST_CASE("EncoderGroup takes an encoder for an empty channel and encodes with it on a thread of its own") {
    fixture setup(3, 1);
    std::vector<std::vector<encoded_packet>> outputs;
    // sets go by before the channel comes: the new thread must not take a job of theirs
    REQUIRE(setup.group->encodeSet(makeJobs(0, 3), outputs));
    REQUIRE(setup.group->encodeSet(makeJobs(1, 3), outputs));

    std::unique_ptr<FakeEncoder> added = std::make_unique<FakeEncoder>(setup.shared, 3);
    FakeEncoder* fourth = added.get();
    REQUIRE(setup.group->attach(3, std::move(added)));
    REQUIRE(setup.group->hasEncoder(3));

    // all four meet inside encode(): the new one runs at the same time as the others
    setup.shared->expected = 4;
    REQUIRE(setup.group->encodeSet(makeJobs(2, 4), outputs));
    REQUIRE(setup.shared->timedOut.load() == 0);
    REQUIRE(outputs[3].size() == 1);
    REQUIRE((*outputs[3][0].data)[0] == 3);
    REQUIRE(fourth->ticks == std::vector<uint64_t>{2});
    REQUIRE(fourth->threads.size() == 1);
    REQUIRE(fourth->threads[0] != std::this_thread::get_id());
    for (size_t channel = 0; channel < 3; ++channel) {
        REQUIRE(fourth->threads[0] != setup.fakes[channel]->threads[0]);
    }
}

TEST_CASE("EncoderGroup refuses an encoder for a channel that has one, that does not exist, or that is none") {
    fixture setup(3, 1);
    REQUIRE_FALSE(setup.group->attach(2, std::make_unique<FakeEncoder>(setup.shared, 2)));
    REQUIRE_FALSE(setup.group->attach(4, std::make_unique<FakeEncoder>(setup.shared, 4)));
    REQUIRE_FALSE(setup.group->attach(3, nullptr));
    REQUIRE_FALSE(setup.group->hasEncoder(3));
    // the refused encoders were not kept
    REQUIRE(setup.shared->destroyedTotal.load() == 2);
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet(makeJobs(0, 3), outputs));
}

TEST_CASE("EncoderGroup gives up a channel: its thread ends, what its encoder held comes out, the encoder is closed") {
    fixture setup;
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet(makeJobs(0), outputs));

    std::vector<encoded_packet> held;
    REQUIRE(setup.group->detach(3, held));
    // the fake hands back one packet with this tick when it is flushed
    REQUIRE(held.size() == 1);
    REQUIRE(held[0].tick == 9999);
    REQUIRE(setup.shared->closedTotal.load() == 1);
    REQUIRE(setup.shared->destroyedTotal.load() == 1);
    REQUIRE_FALSE(setup.group->hasEncoder(3));

    // the others go on, and a job for the channel that left is refused
    REQUIRE_FALSE(setup.group->encodeSet(makeJobs(1), outputs));
    REQUIRE(setup.group->encodeSet(makeJobs(1, 3), outputs));
    REQUIRE(outputs[0].size() == 1);
    REQUIRE(outputs[3].empty());

    // nothing to give up twice, and nothing outside the group
    REQUIRE_FALSE(setup.group->detach(3, held));
    REQUIRE_FALSE(setup.group->detach(7, held));
    REQUIRE(held.size() == 1);
}

TEST_CASE("EncoderGroup takes a channel back after it gave it up") {
    fixture setup;
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet(makeJobs(0), outputs));
    std::vector<encoded_packet> held;
    REQUIRE(setup.group->detach(3, held));
    REQUIRE(setup.group->encodeSet(makeJobs(1, 3), outputs));

    std::unique_ptr<FakeEncoder> again = std::make_unique<FakeEncoder>(setup.shared, 3);
    FakeEncoder* fourth = again.get();
    REQUIRE(setup.group->attach(3, std::move(again)));
    REQUIRE(setup.group->encodeSet(makeJobs(2), outputs));
    REQUIRE(setup.group->encodeSet(makeJobs(3), outputs));
    // only the sets after it came back, each once
    REQUIRE(fourth->ticks == std::vector<uint64_t>{2, 3});
    REQUIRE(outputs[3].size() == 1);

    setup.group->stop();
    held.clear();
    REQUIRE(setup.group->flush(3, held));
    REQUIRE(held.size() == 1);
    setup.group->closeAll();
    // the one that left, and the four at the end
    REQUIRE(setup.shared->closedTotal.load() == 5);
}

TEST_CASE("EncoderGroup reports a channel whose encoder fails to hand back what it held, and still gives it up") {
    fixture setup;
    setup.fakes[3]->fault = fake_fault::returns_false;
    std::vector<encoded_packet> held;
    REQUIRE_FALSE(setup.group->detach(3, held));
    REQUIRE_FALSE(setup.group->hasEncoder(3));
    REQUIRE(setup.shared->closedTotal.load() == 1);
    std::vector<std::vector<encoded_packet>> outputs;
    REQUIRE(setup.group->encodeSet(makeJobs(0, 3), outputs));
}
