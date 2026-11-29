#include "storage/SegmentWriter.h"

#include <system_error>

#include "util/log/Logger.h"
#include "util/time/TimeText.h"

namespace {

// a second file with the same start second gets a numbered name instead of replacing the first.
// with the interval the assignment uses this never happens; the bound keeps the search finite
constexpr int MAX_NAME_ATTEMPTS = 1000;

}  // namespace

const char* toText(segment_cut_mode mode) {
    switch (mode) {
        case segment_cut_mode::force_keyframe:
            return "force_keyframe";
        case segment_cut_mode::plain_cut:
            return "plain_cut";
    }
    return "unknown";
}

SegmentWriter::SegmentWriter(const segment_writer_config& config)
    : _config(config)
    , _isOpen(false) {
}

SegmentWriter::~SegmentWriter() {
    try {
        if (_isOpen) {
            _file.close();
        }
    } catch (...) {
        reportDestructorFailure("SegmentWriter");
    }
}

bool SegmentWriter::write(const encoded_packet& packet, std::vector<segment_record>& closed) {
    if (packet.data == nullptr || packet.data->empty() || _config.segmentTicks == 0 || _config.fps <= 0) {
        LOG_ERROR(store, prot, "write refused reason=bad_packet_or_config channel={} tick={}", _config.channel,
                  packet.tick);
        return false;
    }

    const uint64_t target = packet.tick / _config.segmentTicks;
    if (_isOpen && target > _current.segment) {
        // force_keyframe waits for the keyframe the encode stage places at the boundary
        if (_config.cutMode == segment_cut_mode::plain_cut || packet.keyframe) {
            closeSegment(closed);
        }
    }
    if (!_isOpen && !openSegment(packet)) {
        return false;
    }

    _file.write(reinterpret_cast<const char*>(packet.data->data()), static_cast<std::streamsize>(packet.data->size()));
    if (!_file) {
        LOG_ERROR(store, sys, "write failed channel={} tick={} file={}", _config.channel, packet.tick,
                  _current.fileName);
        return false;
    }
    if (packet.tick > _current.lastTick) {
        _current.lastTick = packet.tick;
    }
    _current.packetCount += 1;
    _current.byteCount += packet.data->size();
    return true;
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

    _file.open(_config.directory / fileName, std::ios::binary | std::ios::trunc);
    if (!_file) {
        LOG_ERROR(store, sys, "open failed channel={} file={}", _config.channel, fileName);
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

void SegmentWriter::closeSegment(std::vector<segment_record>& closed) {
    _file.close();
    _isOpen = false;
    LOG_INFO(store, life, "segment closed channel={} segment={} file={} packets={} bytes={}", _config.channel,
             _current.segment, _current.fileName, _current.packetCount, _current.byteCount);
    closed.push_back(_current);
}
