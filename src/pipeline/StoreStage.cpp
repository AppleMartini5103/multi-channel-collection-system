#include "pipeline/StoreStage.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <vector>

#include "model/CollectorStatus.h"
#include "pipeline/DrainReporter.h"
#include "storage/IndexFile.h"
#include "storage/SegmentWriter.h"
#include "util/log/Logger.h"
#include "util/time/TimeText.h"

StoreStage::StoreStage(StageContext& context)
    : _context(context) {
}

void StoreStage::run() {
    const pipeline_config& config = _context.get_config();
    if (!_context.waitForGate()) {
        while (_context.get_packet_queue().popWait().has_value()) {
        }
        return;
    }

    const std::chrono::system_clock::time_point tickZeroWall = _context.get_tick_zero_wall();
    const std::filesystem::path directory =
        config.outputRoot / (config.collectorId + "_" + formatFileTime(tickZeroWall));
    std::error_code created;
    std::filesystem::create_directories(directory, created);
    if (created) {
        throw std::runtime_error("output directory could not be created: " + directory.string());
    }
    _context.updateStatus([&](pipeline_status& status) {
        status.sessionStart = tickZeroWall;
        status.sessionDirectory = directory;
    });

    IndexFile index;
    if (!index.open(directory / "index.csv")) {
        throw std::runtime_error("index file could not be opened in " + directory.string());
    }
    std::vector<std::unique_ptr<SegmentWriter>> writers;
    writers.reserve(_context.get_channel_count());
    for (size_t channel = 0; channel < _context.get_channel_count(); ++channel) {
        segment_writer_config writerConfig;
        writerConfig.directory = directory;
        writerConfig.channel = channel;
        writerConfig.fps = config.fps;
        writerConfig.segmentTicks = config.segmentSeconds * static_cast<uint64_t>(config.fps);
        writerConfig.cutMode = config.cutMode;
        writerConfig.tickZeroTime = tickZeroWall;
        writerConfig.makeFile = config.segmentFileFactory;
        writers.push_back(std::make_unique<SegmentWriter>(writerConfig));
    }
    // tick of the last keyframe request per channel, nothing while the channel stores
    std::vector<std::optional<uint64_t>> requestedAt(_context.get_channel_count());
    const uint64_t requestSpacing = static_cast<uint64_t>(config.fps);

    DrainReporter drain("store");
    std::vector<segment_record> closed;
    uint64_t discarded = 0;
    uint64_t failures = 0;
    const auto recordClosed = [&]() {
        for (const segment_record& record : closed) {
            if (!index.append(record)) {
                failures += 1;
            }
            // the status names the latest files only: the list must not grow with the run (P5)
            _context.updateStatus([&](pipeline_status& status) {
                if (status.closedFiles.size() >= MAX_REPORTED_FILES) {
                    status.closedFiles.erase(status.closedFiles.begin());
                }
                status.closedFiles.push_back(directory.filename().string() + "/" + record.fileName);
            });
        }
        closed.clear();
    };

    for (;;) {
        std::optional<queued_packet> item = _context.get_packet_queue().popWait();
        if (!item.has_value()) {
            break;
        }
        if (_context.isStopRequested()) {
            if (_context.isDrainOver()) {
                discarded += 1;
                continue;
            }
            drain.report(_context.get_packet_queue().get_stats().size);
        }
        // P3: the channel index travelled through a queue; it is checked before it is used
        if (item->channel >= writers.size()) {
            failures += 1;
            LOG_ERROR(store, prot, "packet refused reason=bad_channel channel={}", item->channel);
            continue;
        }
        const size_t channel = item->channel;
        SegmentWriter& writer = *writers[channel];
        const bool written = writer.write(item->packet, closed);
        recordClosed();
        if (!writer.needsKeyframe()) {
            requestedAt[channel].reset();
        } else if (!requestedAt[channel].has_value() || item->packet.tick >= *requestedAt[channel] + requestSpacing) {
            // once when the failure begins, then once a second while it lasts: every request costs
            // the encoder a large picture, and a disk that is still full would only waste it
            _context.requestKeyframe(channel);
            requestedAt[channel] = item->packet.tick;
        }
        _context.updateStatus([&](pipeline_status& status) {
            if (written) {
                status.storedPacketTotal += 1;
            } else {
                status.writeFailureTotal += 1;
            }
            status.channels[channel].storing = writer.isStoring();
            status.channels[channel].writeFailureTotal = writer.get_failure_total();
        });
    }

    for (const std::unique_ptr<SegmentWriter>& writer : writers) {
        writer->close(closed);
    }
    recordClosed();
    index.close();

    LOG_INFO(store, stat, "store stage ended segments={} discarded={} index_failures={} directory={}",
             index.get_row_total(), discarded, failures, directory.string());
    _context.updateStatus([&](pipeline_status& status) {
        status.discardedAtStopTotal += discarded;
        status.writeFailureTotal += failures;
    });
}
