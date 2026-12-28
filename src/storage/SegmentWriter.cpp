#include "storage/SegmentWriter.h"

#include <system_error>

#include "storage/NativeSegmentFile.h"
#include "util/log/Logger.h"
#include "util/time/TimeText.h"

namespace {

// a second file with the same start second gets a numbered name instead of replacing the first.
// with the interval the assignment uses this never happens; the bound keeps the search finite
constexpr int MAX_NAME_ATTEMPTS = 1000;

// logged when the guard stopped without a usage of its own to show
constexpr int UNKNOWN_PERCENT = -1;

}  // namespace

SegmentWriter::SegmentWriter(const segment_writer_config& config)
    : _config(config)
    , _file(config.makeFile ? config.makeFile() : std::make_unique<NativeSegmentFile>())
    , _isOpen(false)
    , _awaitingKeyframe(false)
    , _isGuardStopped(false)
    , _failureTotal(0)
    , _lostSinceFailure(0) {
}

SegmentWriter::~SegmentWriter() {
    try {
        if (_isOpen && _file) {
            _file->close();
        }
    } catch (...) {
        reportDestructorFailure("SegmentWriter");
    }
}

bool SegmentWriter::write(const encoded_packet& packet, std::vector<segment_record>& closed) {
    if (packet.data == nullptr || packet.data->empty() || _config.segmentTicks == 0 || _config.fps <= 0) {
        LOG_ERROR(store, prot, "write refused reason=bad_packet_or_config channel={} tick={}", _config.channel,
                  packet.tick);
        _failureTotal += 1;
        return false;
    }
    if (!_file || _isGuardStopped) {
        return dropPacket();
    }
    // after a failure the pictures up to the next keyframe cannot be decoded: they refer to
    // pictures that were lost. no file is opened for them
    if (_awaitingKeyframe && !packet.keyframe) {
        return dropPacket();
    }

    const uint64_t target = packet.tick / _config.segmentTicks;
    if (_isOpen && target > _current.segment) {
        // force_keyframe waits for the keyframe the encode stage places at the boundary
        if (_config.cutMode == segment_cut_mode::plain_cut || packet.keyframe) {
            closeSegment(closed);
        }
    }
    if (!_isOpen && _config.diskGuard && !_config.diskGuard->allowsNewFile()) {
        // design 4.23: the disk is at its limit. the storing does not come back by itself, so no
        // keyframe is waited for
        LOG_ERROR(store, sys, "storing stopped reason=disk_usage channel={} tick={} usage_percent={} limit_percent={}",
                  _config.channel, packet.tick, _config.diskGuard->get_last_usage_percent().value_or(UNKNOWN_PERCENT),
                  _config.diskGuard->get_stop_percent());
        _isGuardStopped = true;
        _awaitingKeyframe = false;
        return dropPacket();
    }
    if (!_isOpen && !openSegment(packet)) {
        if (!_awaitingKeyframe) {
            LOG_ERROR(store, sys, "storing stopped reason=open_failed channel={} tick={}", _config.channel,
                      packet.tick);
        }
        _awaitingKeyframe = true;
        return dropPacket();
    }

    if (!_file->write(*packet.data)) {
        if (!_awaitingKeyframe) {
            LOG_ERROR(store, sys, "storing stopped reason=write_failed channel={} tick={} file={}", _config.channel,
                      packet.tick, _current.fileName);
        }
        abandonSegment(closed);
        _awaitingKeyframe = true;
        return dropPacket();
    }
    if (_awaitingKeyframe) {
        LOG_INFO(store, life, "storing resumed channel={} tick={} file={} lost_packets={}", _config.channel,
                 packet.tick, _current.fileName, _lostSinceFailure);
        _awaitingKeyframe = false;
        _lostSinceFailure = 0;
    }
    if (packet.tick > _current.lastTick) {
        _current.lastTick = packet.tick;
    }
    _current.packetCount += 1;
    _current.byteCount += packet.data->size();
    return true;
}

bool SegmentWriter::isStoring() const {
    return !_awaitingKeyframe && !_isGuardStopped;
}

bool SegmentWriter::needsKeyframe() const {
    return _awaitingKeyframe;
}

uint64_t SegmentWriter::get_failure_total() const {
    return _failureTotal;
}

void SegmentWriter::close(std::vector<segment_record>& closed) {
    if (_isOpen) {
        closeSegment(closed);
    }
}

bool SegmentWriter::openSegment(const encoded_packet& packet) {
    const auto offset =
        std::chrono::milliseconds(static_cast<int64_t>(packet.tick) * 1000 / static_cast<int64_t>(_config.fps));
    const std::string stem =
        "ch" + std::to_string(_config.channel) + "_" + formatFileTime(_config.tickZeroTime + offset);

    std::string fileName = stem + ".h264";
    std::error_code ignored;
    for (int attempt = 2; std::filesystem::exists(_config.directory / fileName, ignored); ++attempt) {
        if (attempt > MAX_NAME_ATTEMPTS) {
            LOG_ERROR(store, sys, "open failed reason=no_free_name channel={} stem={}", _config.channel, stem);
            return false;
        }
        fileName = stem + "_" + std::to_string(attempt) + ".h264";
    }

    if (!_file->open(_config.directory / fileName)) {
        // while a failure lasts this repeats at every keyframe: only the first one is an error line
        if (!_awaitingKeyframe) {
            LOG_ERROR(store, sys, "open failed channel={} file={}", _config.channel, fileName);
        }
        return false;
    }
    _current = segment_record{};
    _current.segment = packet.tick / _config.segmentTicks;
    _current.channel = _config.channel;
    _current.fileName = fileName;
    _current.firstTick = packet.tick;
    _current.lastTick = packet.tick;
    _current.cutMode = _config.cutMode;
    _current.startsWithKeyframe = packet.keyframe;
    _isOpen = true;
    LOG_INFO(store, life, "segment opened channel={} segment={} file={} keyframe={}", _config.channel, _current.segment,
             fileName, packet.keyframe);
    return true;
}

// ends the file a write failed on. the failed write may have left a part of the packet behind, so
// the file is cut back to the end of the last whole packet. a file without any packet is removed
void SegmentWriter::abandonSegment(std::vector<segment_record>& closed) {
    if (_current.packetCount > 0) {
        if (!_file->truncate(_current.byteCount)) {
            LOG_WARN(store, sys, "truncate failed channel={} file={} length={}", _config.channel, _current.fileName,
                     _current.byteCount);
        }
        closeSegment(closed);
        return;
    }
    _file->close();
    _isOpen = false;
    std::error_code ignored;
    std::filesystem::remove(_config.directory / _current.fileName, ignored);
    LOG_WARN(store, life, "segment removed reason=no_packet_written channel={} file={}", _config.channel,
             _current.fileName);
}

bool SegmentWriter::dropPacket() {
    _failureTotal += 1;
    _lostSinceFailure += 1;
    return false;
}

void SegmentWriter::closeSegment(std::vector<segment_record>& closed) {
    // design 4.17: a closed file is on the disk, not only in the cache of the operating system.
    // the record goes to the index after this, so the index never names a file that may vanish
    const std::chrono::steady_clock::time_point syncStart = std::chrono::steady_clock::now();
    if (!_file->sync()) {
        LOG_ERROR(store, sys, "sync failed channel={} file={}", _config.channel, _current.fileName);
    }
    const int64_t syncMicros =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - syncStart).count();
    _file->close();
    _isOpen = false;
    LOG_INFO(store, life, "segment closed channel={} segment={} file={} packets={} bytes={} sync_us={}",
             _config.channel, _current.segment, _current.fileName, _current.packetCount, _current.byteCount,
             syncMicros);
    closed.push_back(_current);
}
