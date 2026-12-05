#include <cstddef>
#include <cstdlib>

#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>

#include "source/WebcamVideoSource.h"

namespace {

constexpr size_t BGR_BYTES_PER_PIXEL = 3;

#ifdef _WIN32
// with the hardware transforms of Media Foundation switched on, as OpenCV does by default, a USB
// camera took 42 s to open (measured, three times in a row); without them 0.5 s. nothing here needs
// them: the camera delivers its pictures and OpenCV converts them on the CPU. a value the user has
// set in the environment is left as it is
void preferSoftwareTransforms() {
    static const char* const NAME = "OPENCV_VIDEOIO_MSMF_ENABLE_HW_TRANSFORMS";
    size_t length = 0;
    if (getenv_s(&length, nullptr, 0, NAME) == 0 && length == 0) {
        _putenv_s(NAME, "0");
    }
}
#endif

class OpenCvCameraDevice final : public ICameraDevice {
public:
    bool open(const camera_request& request) override {
#ifdef _WIN32
        preferSoftwareTransforms();
#endif
        if (!_capture.open(request.deviceIndex)) {
            return false;
        }
#ifdef __linux__
        // V4L2 hands out uncompressed YUYV unless told otherwise, and a USB camera carries that only
        // at a small size or a low rate (seen: 1280x720 at 10 fps, 640x480). Motion-JPEG is the format
        // in which such a camera offers its full size and rate, so it is asked for first
        _capture.set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));
#endif
        // a device is free to ignore what is asked of it: what it reports afterwards is what counts
        if (request.width > 0 && request.height > 0) {
            _capture.set(cv::CAP_PROP_FRAME_WIDTH, request.width);
            _capture.set(cv::CAP_PROP_FRAME_HEIGHT, request.height);
        }
        if (request.fps > 0) {
            _capture.set(cv::CAP_PROP_FPS, request.fps);
        }
        return _capture.isOpened();
    }

    video_source_info get_info() const override {
        video_source_info info;
        info.width = static_cast<int>(_capture.get(cv::CAP_PROP_FRAME_WIDTH));
        info.height = static_cast<int>(_capture.get(cv::CAP_PROP_FRAME_HEIGHT));
        info.nominalFps = _capture.get(cv::CAP_PROP_FPS);
        return info;
    }

    bool read(decoded_picture& picture) override {
        if (!_capture.read(_frame) || _frame.empty() || _frame.type() != CV_8UC3) {
            return false;
        }
        if (!_frame.isContinuous()) {
            _frame = _frame.clone();
        }
        const size_t byteCount =
            static_cast<size_t>(_frame.cols) * static_cast<size_t>(_frame.rows) * BGR_BYTES_PER_PIXEL;
        picture.pixels = convertBgrToI420(_frame.data, byteCount, _frame.cols, _frame.rows);
        if (picture.pixels == nullptr) {
            return false;
        }
        picture.width = _frame.cols;
        picture.height = _frame.rows;
        return true;
    }

    void close() override {
        _capture.release();
    }

private:
    cv::VideoCapture _capture;
    cv::Mat _frame;
};

}  // namespace

std::unique_ptr<ICameraDevice> makeOpenCvCameraDevice() {
    return std::make_unique<OpenCvCameraDevice>();
}

std::shared_ptr<const std::vector<uint8_t>> convertBgrToI420(const uint8_t* bgr, size_t byteCount, int width,
                                                             int height) {
    if (bgr == nullptr || width <= 0 || height <= 0 || width % 2 != 0 || height % 2 != 0) {
        return nullptr;
    }
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (byteCount < pixelCount * BGR_BYTES_PER_PIXEL) {
        return nullptr;
    }
    // the input is only read; OpenCV wants a non-const pointer for a matrix over existing data
    const cv::Mat source(height, width, CV_8UC3,
                         const_cast<uint8_t*>(bgr));  // NOLINT(cppcoreguidelines-pro-type-const-cast) C API
    std::shared_ptr<std::vector<uint8_t>> pixels = std::make_shared<std::vector<uint8_t>>(pixelCount * 3 / 2);
    cv::Mat target(height * 3 / 2, width, CV_8UC1, pixels->data());
    cv::cvtColor(source, target, cv::COLOR_BGR2YUV_I420);
    // cvtColor writes into the given buffer when its size fits; anything else would be a silent copy elsewhere
    if (target.data != pixels->data()) {
        return nullptr;
    }
    return pixels;
}
