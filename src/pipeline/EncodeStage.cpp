#include "pipeline/EncodeStage.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "model/CaptureLimits.h"
#include "pipeline/DrainReporter.h"
#include "pipeline/EncoderGroup.h"
#include "pipeline/FrameSetAssembler.h"
#include "pipeline/SyncVerifier.h"
#include "util/log/Logger.h"

namespace {

// sets that may wait for a missing channel before the oldest is given up (P5)
constexpr size_t MAX_WAITING_SETS = 4;

// how long the encode stage sleeps at most before it looks again whether the wait for room in the
// packet queue is still worth it. chosen by the implementation, not measured
constexpr std::chrono::milliseconds ROOM_WAIT_SLICE(100);

}  // namespace

EncodeStage::EncodeStage(StageContext& context, encoder_factory_t encoderFactory)
    : _context(context)
    , _encoderFactory(std::move(encoderFactory)) {
}

void EncodeStage::run() {
    const pipeline_config& config = _context.get_config();
    if (!_context.waitForGate()) {
        // nothing will be encoded. the queue is emptied so that its counters stay consistent
        while (_context.get_frame_queue().popWait().has_value()) {
        }
        return;
    }

    const auto openEncoder = [this, &config](size_t channel) {
        encoder_config encoderConfig;
        const video_source_info info = _context.get_source_info(channel);
        encoderConfig.width = info.width;
        encoderConfig.height = info.height;
        encoderConfig.fps = config.fps;
        encoderConfig.preset = config.encoderPreset;
        encoderConfig.zeroLatency = config.encoderZeroLatency;
        encoderConfig.threads = config.encoderThreads;
        std::unique_ptr<IEncoder> encoder = _encoderFactory();
        if (encoder == nullptr || !encoder->open(encoderConfig)) {
            throw std::runtime_error("encoder open failed channel=" + std::to_string(channel));
        }
        return encoder;
    };
    // design 4.22: a place for every channel there is room for, an encoder for those the run has
    const size_t capacity = _context.get_channel_capacity();
    const ChannelPlan& plan = _context.get_plan();
    size_t activeChannels = std::min(_context.get_channel_count(), capacity);
    std::vector<std::unique_ptr<IEncoder>> encoders(capacity);
    for (size_t channel = 0; channel < activeChannels; ++channel) {
        encoders[channel] = openEncoder(channel);
    }
    // design 4.19: the channels of a set are encoded at the same time, each encoder on a thread of its own
    EncoderGroup group(std::move(encoders));
    std::vector<encode_job> jobs;
    std::vector<std::vector<encoded_packet>> outputs;

    const uint64_t segmentTicks = config.segmentSeconds * static_cast<uint64_t>(config.fps);
    // the assembly and the verdict ask the plan with the tick of the set: a set is whole with the
    // channels its own tick had, however long ago that tick was
    FrameSetAssembler assembler(plan, MAX_WAITING_SETS);
    SyncVerifier verifier(SYNC_TOLERANCE);
    DrainReporter drain("encode");
    std::vector<frame_set> ready;
    std::vector<encoded_packet> packets;
    bool lastLocked = true;
    // the segment of the last picture each channel had encoded. nothing before its first one
    std::vector<std::optional<uint64_t>> lastSegment(capacity);
    uint64_t discarded = 0;
    uint64_t unlockedStored = 0;

    const auto pushPackets = [this, &packets](size_t channel) {
        for (encoded_packet& packet : packets) {
            queued_packet item;
            item.channel = channel;
            item.packet = std::move(packet);
            // a full queue drops its oldest packet; the queue counts it
            _context.get_packet_queue().push(std::move(item));
        }
        packets.clear();
    };

    // the packets an encoder held back come out together when the run ends, more than the queue
    // may hold. no picture waits behind them, so the stage waits for the store stage instead of
    // dropping. the wait ends with the drain limit and when the store stage is gone; what is
    // pushed then is dropped and counted by the queue as before
    const auto pushPacketsAtEnd = [this, &packets](size_t channel) {
        for (encoded_packet& packet : packets) {
            while (!_context.get_packet_queue().waitForRoom(ROOM_WAIT_SLICE) && !_context.isDrainOver() &&
                   !_context.hasStoreEnded()) {
            }
            queued_packet item;
            item.channel = channel;
            item.packet = std::move(packet);
            _context.get_packet_queue().push(std::move(item));
        }
        packets.clear();
    };

    // whether a rejected set can be handed to the encoders at all (design 4.21). P3: the channel
    // of a frame came through a queue and is an index into the encoders
    const auto isStorable = [&plan, capacity](const frame_set& set, sync_verdict verdict) {
        if (verdict == sync_verdict::tick_mismatch || set.frames.empty()) {
            return false;
        }
        // the channels the tick of the set had: a picture of a channel that has left has no encoder
        std::vector<bool> seen(std::min(plan.get_count_at(set.tick), capacity), false);
        for (const video_frame& frame : set.frames) {
            if (frame.channel >= seen.size() || seen[frame.channel] || frame.tick != set.tick) {
                LOG_WARN(sync, prot, "rejected set not stored reason=bad_frame tick={} channel={}", set.tick,
                         frame.channel);
                return false;
            }
            seen[frame.channel] = true;
        }
        return true;
    };

    // design 4.22: the sets come in tick order. the first set of a tick with another channel count
    // is where the encoders change, whatever the verdict on that set is
    const auto followPlan = [&](uint64_t tick) {
        const size_t wanted = std::min(plan.get_count_at(tick), capacity);
        while (activeChannels > wanted) {
            const size_t channel = activeChannels - 1;
            // what the encoder held belongs to the ticks before this one. a failure is logged by
            // the group and the channel leaves all the same: the others must go on
            group.detach(channel, packets);
            pushPacketsAtEnd(channel);
            while (!_context.get_packet_queue().waitForRoom(ROOM_WAIT_SLICE) && !_context.isDrainOver() &&
                   !_context.hasStoreEnded()) {
            }
            queued_packet mark;
            mark.channel = channel;
            mark.endOfChannel = true;
            _context.get_packet_queue().push(std::move(mark));
            lastSegment[channel].reset();
            // a keyframe the store stage asked of the encoder that is gone
            _context.takeKeyframeRequest(channel);
            activeChannels -= 1;
            LOG_INFO(encode, life, "channel left channel={} from_tick={}", channel, tick);
        }
        while (activeChannels < wanted) {
            const size_t channel = activeChannels;
            if (!group.attach(channel, openEncoder(channel))) {
                throw std::runtime_error("encoder not attached channel=" + std::to_string(channel));
            }
            activeChannels += 1;
            LOG_INFO(encode, life, "channel joined channel={} from_tick={}", channel, tick);
        }
    };

    const auto processSet = [&](frame_set& set) {
        followPlan(set.tick);
        const sync_result verdict = verifier.verify(set, plan.get_count_at(set.tick));
        const bool locked = verdict.verdict == sync_verdict::locked;
        _context.recordVerdict(verifier.get_stats(), verdict.maxOffset);
        if (locked != lastLocked) {
            // one line per change, not per set: a dead channel would otherwise write 30 lines a second
            if (locked) {
                LOG_INFO(sync, stat, "sync locked tick={} offset_us={}", set.tick,
                         std::chrono::duration_cast<std::chrono::microseconds>(verdict.maxOffset).count());
            } else {
                LOG_WARN(sync, stat, "sync lost tick={} frames={} offset_us={}", set.tick, set.frames.size(),
                         std::chrono::duration_cast<std::chrono::microseconds>(verdict.maxOffset).count());
            }
            lastLocked = locked;
        }
        if (!locked && (config.rejectedSet != rejected_set_policy::store || !isStorable(set, verdict.verdict))) {
            return;  // assignment 3.3: only verified sets are encoded. the verifier counted the rejection
        }

        std::sort(set.frames.begin(), set.frames.end(), [](const video_frame& left, const video_frame& right) {
            return left.channel < right.channel;
        });
        if (!locked) {
            // design 4.21: stored all the same, and listed. the record goes before the packets of its set
            queued_packet item;
            unlocked_set_record record;
            record.tick = set.tick;
            record.verdict = verdict.verdict;
            record.maxOffset = verdict.maxOffset;
            record.storedChannels.reserve(set.frames.size());
            for (const video_frame& frame : set.frames) {
                record.storedChannels.push_back(frame.channel);
            }
            item.unlocked = std::move(record);
            // a full queue drops its oldest item; the queue counts it
            _context.get_packet_queue().push(std::move(item));
        }
        const uint64_t segment = set.tick / segmentTicks;
        jobs.clear();
        for (const video_frame& frame : set.frames) {
            encode_job job;
            job.channel = frame.channel;
            job.picture.width = frame.width;
            job.picture.height = frame.height;
            job.picture.pixels = frame.pixels;
            job.tick = set.tick;
            // the first picture a channel has in a segment starts its file. counted per channel:
            // a channel that missed the first tick of the segment gets its keyframe when it comes
            const bool startsSegment =
                config.cutMode == segment_cut_mode::force_keyframe &&
                (!lastSegment[frame.channel].has_value() || *lastSegment[frame.channel] != segment);
            // a keyframe the store stage asked for after a failed write (design 4.16)
            job.forceKeyframe = _context.takeKeyframeRequest(frame.channel) || startsSegment;
            lastSegment[frame.channel] = segment;
            jobs.push_back(std::move(job));
        }
        if (!group.encodeSet(jobs, outputs)) {
            throw std::runtime_error("encode failed tick=" + std::to_string(set.tick));
        }
        // in channel order, as before: the store stage sees the packets of a set in the same order
        for (const encode_job& job : jobs) {
            packets = std::move(outputs[job.channel]);
            pushPackets(job.channel);
        }
        _context.updateStatus([locked](pipeline_status& status) {
            if (locked) {
                status.encodedSetTotal += 1;
            } else {
                status.unlockedStoredTotal += 1;
            }
        });
        if (!locked) {
            unlockedStored += 1;
        }
    };

    for (;;) {
        std::optional<video_frame> frame = _context.get_frame_queue().popWait();
        if (!frame.has_value()) {
            break;
        }
        _context.removeQueuedFrame(frame->channel);
        if (_context.isStopRequested()) {
            if (_context.isDrainOver()) {
                discarded += 1;
                continue;
            }
            drain.report(_context.get_frame_queue().get_stats().size);
        }
        assembler.add(std::move(*frame), ready);
        for (frame_set& set : ready) {
            processSet(set);
        }
        ready.clear();
    }

    if (!_context.isDrainOver()) {
        assembler.flush(ready);
        for (frame_set& set : ready) {
            processSet(set);
        }
        // the threads end first: what the encoders still hold is taken on this thread
        group.stop();
        for (size_t channel = 0; channel < capacity; ++channel) {
            if (!group.hasEncoder(channel)) {
                continue;
            }
            if (!group.flush(channel, packets)) {
                throw std::runtime_error("encoder flush failed channel=" + std::to_string(channel));
            }
            pushPacketsAtEnd(channel);
        }
    }
    group.stop();
    group.closeAll();

    const frame_set_assembler_stats assembled = assembler.get_stats();
    LOG_INFO(encode, stat,
             "encode stage ended complete_sets={} incomplete_sets={} late_frames={} discarded={} unlocked_stored={}",
             assembled.completeTotal, assembled.incompleteTotal, assembled.lateTotal, discarded, unlockedStored);
    if (discarded > 0) {
        _context.updateStatus([discarded](pipeline_status& status) {
            status.discardedAtStopTotal += discarded;
        });
    }
}
