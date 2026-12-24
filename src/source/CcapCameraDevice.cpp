#include <cstddef>
#include <cstdint>
#include <cstring>

#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <ccap.h>

#include "source/WebcamVideoSource.h"

namespace {

constexpr size_t BGR_BYTES_PER_PIXEL = 3;
// how long open() waits for the first picture of a camera that has just been started, and how
// long read() waits for the next one. chosen by the implementation, not measured: a camera that
// delivers 30 pictures a second and stays silent for a second has stopped
constexpr uint32_t FIRST_PICTURE_TIMEOUT_MS = 5000;
constexpr uint32_t NEXT_PICTURE_TIMEOUT_MS = 1000;
// largest camera number that has a device file here: the bound of the webcam source
constexpr int MAX_LINUX_CAMERA_INDEX = 63;

class CcapCameraDevice final : public ICameraDevice {
public:
    bool open(const camera_request& request) override {
        // ccap writes its own lines to stderr; a failure is reported by the return values here
        ccap::setLogLevel(ccap::LogLevel::None);
#ifdef __linux__
        // camera N is /dev/videoN, as it is for OpenCV. ccap would turn the number into the name of
        // the camera and open the first device file with that name, which may be the one that
        // delivers no pictures (user decision 2026-12-22)
        const std::optional<std::string> path = linuxCameraPath(request.deviceIndex);
        if (!path.has_value()) {
            return false;
        }
#else
        // ccap opens the last camera for an index past the end and the default one for a negative
        // index: the index is checked here (P3)
        const std::vector<std::string> names = _provider.findDeviceNames();
        if (request.deviceIndex < 0 || static_cast<size_t>(request.deviceIndex) >= names.size()) {
            return false;
        }
#endif
        // a device is free to ignore what is asked of it: what it delivers afterwards is what counts
        if (request.width > 0 && request.height > 0) {
            _provider.set(ccap::PropertyName::Width, static_cast<double>(request.width));
            _provider.set(ccap::PropertyName::Height, static_cast<double>(request.height));
        }
        if (request.fps > 0) {
            _provider.set(ccap::PropertyName::FrameRate, static_cast<double>(request.fps));
        }
        _provider.set(ccap::PropertyName::PixelFormatOutput, ccap::PixelFormat::BGR24);
        _provider.set(ccap::PropertyName::FrameOrientation, ccap::FrameOrientation::TopToBottom);
#ifdef __linux__
        const bool opened = _provider.open(std::string_view(*path), true);
#else
        const bool opened = _provider.open(request.deviceIndex, true);
#endif
        if (!opened || !_provider.isStarted()) {
            _provider.close();
            return false;
        }
        // ccap says the size it reports may differ from the pictures: the first picture is the size
        decoded_picture first;
        if (!readPicture(first, FIRST_PICTURE_TIMEOUT_MS)) {
            _provider.close();
            return false;
        }
        _info.width = first.width;
        _info.height = first.height;
        _info.nominalFps = _provider.get(ccap::PropertyName::FrameRate);
        return true;
    }

    video_source_info get_info() const override {
        return _info;
    }

    bool read(decoded_picture& picture) override {
        return readPicture(picture, NEXT_PICTURE_TIMEOUT_MS);
    }

    void close() override {
        _provider.close();
    }

private:
    bool readPicture(decoded_picture& picture, uint32_t timeoutMs) {
        const std::shared_ptr<ccap::VideoFrame> frame = _provider.grab(timeoutMs);
        if (frame == nullptr || frame->pixelFormat != ccap::PixelFormat::BGR24 || frame->data[0] == nullptr) {
            return false;
        }
        const uint64_t most = static_cast<uint64_t>(std::numeric_limits<int>::max());
        if (frame->width == 0 || frame->height == 0 || static_cast<uint64_t>(frame->width) > most ||
            static_cast<uint64_t>(frame->height) > most) {
            return false;
        }
        const int width = static_cast<int>(frame->width);
        const int height = static_cast<int>(frame->height);
        const std::optional<std::vector<uint8_t>> packed =
            packBgrRows(frame->data[0], static_cast<size_t>(frame->sizeInBytes), static_cast<size_t>(frame->stride[0]),
                        width, height, frame->orientation == ccap::FrameOrientation::BottomToTop);
        if (!packed.has_value()) {
            return false;
        }
        picture.pixels = convertBgrToI420(packed->data(), packed->size(), width, height);
        if (picture.pixels == nullptr) {
            return false;
        }
        picture.width = width;
        picture.height = height;
        return true;
    }

    ccap::Provider _provider;
    video_source_info _info;
};

}  // namespace

std::unique_ptr<ICameraDevice> makeCcapCameraDevice() {
    return std::make_unique<CcapCameraDevice>();
}

std::optional<std::vector<uint8_t>> packBgrRows(const uint8_t* data, size_t byteCount, size_t stride, int width,
                                                int height, bool bottomUp) {
    if (data == nullptr || width <= 0 || height <= 0) {
        return std::nullopt;
    }
    const size_t rowBytes = static_cast<size_t>(width) * BGR_BYTES_PER_PIXEL;
    const size_t rowCount = static_cast<size_t>(height);
    if (stride < rowBytes) {
        return std::nullopt;
    }
    // the last row ends with its last pixel: stride * (rows - 1) + rowBytes, without overflow
    if (rowCount > 1 && stride > (std::numeric_limits<size_t>::max() - rowBytes) / (rowCount - 1)) {
        return std::nullopt;
    }
    if (byteCount < stride * (rowCount - 1) + rowBytes) {
        return std::nullopt;
    }
    // rowBytes * rowCount is not more than byteCount, which the caller holds in memory
    std::vector<uint8_t> packed(rowBytes * rowCount);
    for (size_t row = 0; row < rowCount; ++row) {
        const size_t sourceRow = bottomUp ? rowCount - 1 - row : row;
        std::memcpy(packed.data() + row * rowBytes, data + sourceRow * stride, rowBytes);
    }
    return packed;
}

std::optional<std::string> linuxCameraPath(int index) {
    if (index < 0 || index > MAX_LINUX_CAMERA_INDEX) {
        return std::nullopt;
    }
    return "/dev/video" + std::to_string(index);
}
