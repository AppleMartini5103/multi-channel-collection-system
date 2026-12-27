#include "source/WebcamVideoSource.h"

#include <cstddef>

#include <chrono>
#include <utility>
#include <vector>

#include "util/log/Logger.h"

namespace {

// the same limits the file source applies to what a file claims
constexpr int MIN_PICTURE_SIDE = 16;
constexpr int MAX_PICTURE_WIDTH = 7680;
constexpr int MAX_PICTURE_HEIGHT = 4320;
// largest device index accepted. a bound chosen by the implementation
constexpr int MAX_DEVICE_INDEX = 63;
// repeated pictures are logged at most this often (user decision 2026-12-13: like the jitter buffer)
constexpr std::chrono::seconds REPEAT_LOG_STEP(1);

bool isValidPictureSize(int width, int height) {
    return width >= MIN_PICTURE_SIDE && height >= MIN_PICTURE_SIDE && width <= MAX_PICTURE_WIDTH &&
           height <= MAX_PICTURE_HEIGHT && width % 2 == 0 && height % 2 == 0;
}

size_t i420ByteCount(int width, int height) {
    return static_cast<size_t>(width) * static_cast<size_t>(height) * 3 / 2;
}

}  // namespace

WebcamVideoSource::WebcamVideoSource(const camera_request& request, std::unique_ptr<ICameraDevice> device)
    : _request(request)
    , _device(std::move(device))
    , _repeatedTotal(0) {
}

WebcamVideoSource::~WebcamVideoSource() {
    if (_device != nullptr) {
        _device->close();
    }
}

const char* WebcamVideoSource::get_name() const {
    return "webcam_video";
}

bool WebcamVideoSource::isLive() const {
    // a camera delivers at its own pace
    return true;
}

bool WebcamVideoSource::open() {
    close();
    if (_device == nullptr || _request.deviceIndex < 0 || _request.deviceIndex > MAX_DEVICE_INDEX) {
        LOG_ERROR(capture, cfg, "open failed reason=bad_device device={}", _request.deviceIndex);
        return false;
    }
    if (!_device->open(_request)) {
        LOG_ERROR(capture, hw, "open failed reason=device_not_available device={}", _request.deviceIndex);
        return false;
    }
    const video_source_info info = _device->get_info();
    if (!isValidPictureSize(info.width, info.height)) {
        LOG_ERROR(capture, hw, "open failed reason=bad_picture_size device={} width={} height={}", _request.deviceIndex,
                  info.width, info.height);
        _device->close();
        return false;
    }
    _info = info;
    _lastPixels.reset();
    _repeatedTotal = 0;
    LOG_INFO(capture, life, "opened source={} device={} width={} height={} fps={:.3f} asked={}x{}@{}", get_name(),
             _request.deviceIndex, info.width, info.height, info.nominalFps, _request.width, _request.height,
             _request.fps);
    return true;
}

std::optional<video_source_info> WebcamVideoSource::get_info() const {
    return _info;
}

video_read_result WebcamVideoSource::read() {
    video_read_result result;
    if (!_info.has_value()) {
        return result;
    }
    decoded_picture picture;
    if (!_device->read(picture)) {
        LOG_ERROR(capture, hw, "read failed reason=no_picture device={}", _request.deviceIndex);
        return result;
    }
    // design 4.1: the earliest moment this program has the picture
    result.arrival = capture_clock_t::now();
    // the encoder was opened for the announced size: a picture of another size must not reach it
    const bool sizeMatches = picture.width == _info->width && picture.height == _info->height;
    if (!sizeMatches || picture.pixels == nullptr ||
        picture.pixels->size() != i420ByteCount(_info->width, _info->height)) {
        LOG_ERROR(capture, prot, "read failed reason=picture_size_changed device={} width={} height={}",
                  _request.deviceIndex, picture.width, picture.height);
        return result;
    }
    // the comparison ends at the first byte that differs, which a new picture has early on
    if (_lastPixels != nullptr && *_lastPixels == *picture.pixels) {
        _repeatedTotal += 1;
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        if (now - _lastRepeatLog >= REPEAT_LOG_STEP) {
            _lastRepeatLog = now;
            LOG_WARN(capture, stat, "repeated picture source={} device={} repeated_total={}", get_name(),
                     _request.deviceIndex, _repeatedTotal);
        }
    }
    _lastPixels = picture.pixels;
    result.status = video_read_status::ok;
    result.picture = std::move(picture);
    return result;
}

void WebcamVideoSource::close() {
    if (_info.has_value() && _device != nullptr) {
        _device->close();
        LOG_INFO(capture, life, "closed source={} device={} repeated_total={}", get_name(), _request.deviceIndex,
                 _repeatedTotal);
    }
    _info.reset();
}

uint64_t WebcamVideoSource::get_repeated_total() const {
    return _repeatedTotal;
}
