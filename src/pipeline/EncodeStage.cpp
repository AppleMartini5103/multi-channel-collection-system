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

    std::vector<std::unique_ptr<IEncoder>> encoders;
    encoders.reserve(_context.get_channel_count());
    for (size_t channel = 0; channel < _context.get_channel_count(); ++channel) {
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
        encoders.push_back(std::move(encoder));
    }
    // design 4.19: the channels of a set are encoded at the same time, each encoder on a thread of its own
    EncoderGroup group(std::move(encoders));
    std::vector<encode_job> jobs;
    std::vector<std::vector<encoded_packet>> outputs;

    const uint64_t segmentTicks = config.segmentSeconds * static_cast<uint64_t>(config.fps);
    FrameSetAssembler assembler(_context.get_channel_count(), MAX_WAITING_SETS);
    SyncVerifier verifier(SYNC_TOLERANCE);
    DrainReporter drain("encode");
    std::vector<frame_set> ready;
    std::vector<encoded_packet> packets;
    bool hasEncoded = false;
    bool lastLocked = true;
    uint64_t lastSegment = 0;
    uint64_t discarded = 0;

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

    const auto processSet = [&](frame_set& set) {
        const sync_result verdict = verifier.verify(set, _context.get_channel_count());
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
        if (!locked) {
            return;  // assignment 3.3: only verified sets are encoded. the verifier counted the rejection
        }

        std::sort(set.frames.begin(), set.frames.end(), [](const video_frame& left, const video_frame& right) {
            return left.channel < right.channel;
        });
        const uint64_t segment = set.tick / segmentTicks;
        const bool forceKeyframe =
            config.cutMode == segment_cut_mode::force_keyframe && (!hasEncoded || segment != lastSegment);
        jobs.clear();
        for (const video_frame& frame : set.frames) {
            encode_job job;
            job.channel = frame.channel;
            job.picture.width = frame.width;
            job.picture.height = frame.height;
            job.picture.pixels = frame.pixels;
            job.tick = set.tick;
            // a keyframe the store stage asked for after a failed write (design 4.16)
            job.forceKeyframe = _context.takeKeyframeRequest(frame.channel) || forceKeyframe;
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
        hasEncoded = true;
        lastSegment = segment;
        _context.updateStatus([](pipeline_status& status) {
            status.encodedSetTotal += 1;
        });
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
        for (size_t channel = 0; channel < _context.get_channel_count(); ++channel) {
            if (!group.flush(channel, packets)) {
                throw std::runtime_error("encoder flush failed channel=" + std::to_string(channel));
            }
            pushPacketsAtEnd(channel);
        }
    }
    group.stop();
    group.closeAll();

    const frame_set_assembler_stats assembled = assembler.get_stats();
    LOG_INFO(encode, stat, "encode stage ended complete_sets={} incomplete_sets={} late_frames={} discarded={}",
             assembled.completeTotal, assembled.incompleteTotal, assembled.lateTotal, discarded);
    if (discarded > 0) {
        _context.updateStatus([discarded](pipeline_status& status) {
            status.discardedAtStopTotal += discarded;
        });
    }
}
