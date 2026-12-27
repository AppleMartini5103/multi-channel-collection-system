#include "source/NetworkStreamVideoSource.h"

#include <cstddef>

#include <thread>

#include "util/log/Logger.h"

namespace {

// while the connection is down read() comes back after this long, so that the capture thread
// can notice a stop request instead of sleeping through the whole reconnect delay
constexpr std::chrono::milliseconds RETRY_POLL(20);

bool startsWith(const std::string& text, const char* prefix) {
    return text.rfind(prefix, 0) == 0;
}

ffmpeg_reader_config makeReaderConfig(const network_stream_config& config) {
    ffmpeg_reader_config reader;
    reader.url = config.url;
    reader.decoderThreads = config.decoderThreads;
    reader.openTimeout = config.openTimeout;
    reader.readTimeout = config.readTimeout;
    reader.idleBufferLimit = config.idleBufferLimit;
    if (startsWith(config.url, "rtsp://")) {
        // TCP: a camera stream over UDP loses packets and with them whole pictures
        reader.options["rtsp_transport"] = "tcp";
    }
    return reader;
}

}  // namespace

NetworkStreamVideoSource::NetworkStreamVideoSource(const network_stream_config& config)
    : _config(config)
    , _reader(makeReaderConfig(config))
    , _connected(false)
    , _reconnectTotal(0)
    , _lostTotal(0) {
}

const char* NetworkStreamVideoSource::get_name() const {
    return "network_stream_video";
}

bool NetworkStreamVideoSource::isLive() const {
    // a stream delivers at its own pace
    return true;
}

bool NetworkStreamVideoSource::open() {
    close();
    if (!isValidStreamUrl(_config.url)) {
        LOG_ERROR(capture, cfg, "open failed reason=bad_stream_url length={}", _config.url.size());
        return false;
    }
    if (!_reader.open()) {
        return false;
    }
    _info = _reader.get_info();
    if (!_info.has_value()) {
        _reader.close();
        return false;
    }
    _connected = true;
    return true;
}

std::optional<video_source_info> NetworkStreamVideoSource::get_info() const {
    return _info;
}

video_read_result NetworkStreamVideoSource::read() {
    video_read_result result;
    if (!_info.has_value()) {
        return result;  // never opened: a failure
    }
    if (!_connected) {
        result.status = video_read_status::retry;
        if (std::chrono::steady_clock::now() < _retryTime) {
            std::this_thread::sleep_for(RETRY_POLL);
            return result;
        }
        _reconnectTotal += 1;
        if (!_reader.open()) {
            dropConnection("reconnect_failed");
            return result;
        }
        const std::optional<video_source_info> info = _reader.get_info();
        if (!info.has_value() || info->width != _info->width || info->height != _info->height) {
            dropConnection("picture_size_changed");
            return result;
        }
        _connected = true;
        LOG_INFO(capture, net, "stream connected again url={} reconnect_total={}", _config.url, _reconnectTotal);
    }

    result = _reader.read();
    if (result.status == video_read_status::ok) {
        if (result.picture.width != _info->width || result.picture.height != _info->height) {
            dropConnection("picture_size_changed");
            result = video_read_result();
            result.status = video_read_status::retry;
        }
        return result;
    }
    // a live stream does not end: the end of the stream and a failed read both mean a lost connection
    dropConnection(result.status == video_read_status::end_of_stream ? "stream_ended" : "read_failed");
    result = video_read_result();
    result.status = video_read_status::retry;
    return result;
}

void NetworkStreamVideoSource::close() {
    _reader.close();
    _connected = false;
    _info.reset();
}

uint64_t NetworkStreamVideoSource::get_reconnect_total() const {
    return _reconnectTotal;
}

uint64_t NetworkStreamVideoSource::get_lost_total() const {
    return _lostTotal;
}

void NetworkStreamVideoSource::dropConnection(const char* reason) {
    _reader.close();
    if (_connected) {
        _lostTotal += 1;
    }
    _connected = false;
    _retryTime = std::chrono::steady_clock::now() + _config.reconnectDelay;
    LOG_WARN(capture, net, "stream lost url={} reason={} retry_in_ms={} lost_total={}", _config.url, reason,
             _config.reconnectDelay.count(), _lostTotal);
}
