#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "config/AppConfig.h"
#include "source/WebcamVideoSource.h"
#include "util/log/Logger.h"

namespace {

constexpr int TEST_WIDTH = 64;
constexpr int TEST_HEIGHT = 48;

// what the test wants the fake camera to do, and what the source did to it
struct fake_camera_state {
    bool openable = true;
    int width = TEST_WIDTH;
    int height = TEST_HEIGHT;
    int deliveredWidth = TEST_WIDTH;  // the size of the pictures; differs from width to fake a broken device
    int deliveredHeight = TEST_HEIGHT;
    uint64_t pictureLimit = 0;  // 0: endless
    bool repeatLast = false;    // deliver the bytes of the previous picture once more
    uint8_t lastValue = 0;
    uint64_t readTotal = 0;
    int openTotal = 0;
    int closeTotal = 0;
    camera_request lastRequest;
};

class FakeCameraDevice : public ICameraDevice {
public:
    explicit FakeCameraDevice(std::shared_ptr<fake_camera_state> state)
        : _state(std::move(state)) {
    }

    bool open(const camera_request& request) override {
        _state->openTotal += 1;
        _state->lastRequest = request;
        return _state->openable;
    }

    video_source_info get_info() const override {
        video_source_info info;
        info.width = _state->width;
        info.height = _state->height;
        info.nominalFps = 30.0;
        return info;
    }

    bool read(decoded_picture& picture) override {
        if (_state->pictureLimit != 0 && _state->readTotal >= _state->pictureLimit) {
            return false;
        }
        _state->readTotal += 1;
        const size_t byteCount =
            static_cast<size_t>(_state->deliveredWidth) * static_cast<size_t>(_state->deliveredHeight) * 3 / 2;
        picture.width = _state->deliveredWidth;
        picture.height = _state->deliveredHeight;
        if (!_state->repeatLast) {
            _state->lastValue = static_cast<uint8_t>(_state->readTotal);
        }
        picture.pixels = std::make_shared<const std::vector<uint8_t>>(byteCount, _state->lastValue);
        return true;
    }

    void close() override {
        _state->closeTotal += 1;
    }

private:
    std::shared_ptr<fake_camera_state> _state;
};

camera_request makeRequest() {
    camera_request request;
    request.deviceIndex = 0;
    request.width = 1920;
    request.height = 1080;
    request.fps = 30;
    return request;
}

}  // namespace

TEST_CASE("WebcamVideoSource delivers the pictures of the device in the size the device reports") {
    const std::shared_ptr<fake_camera_state> state = std::make_shared<fake_camera_state>();
    WebcamVideoSource source(makeRequest(), std::make_unique<FakeCameraDevice>(state));
    REQUIRE_FALSE(source.get_info().has_value());
    REQUIRE(source.read().status == video_read_status::failed);

    REQUIRE(source.open());
    // what was asked for went to the device; what the device reports is what the source announces
    REQUIRE(state->lastRequest.width == 1920);
    REQUIRE(state->lastRequest.fps == 30);
    REQUIRE(source.get_info().has_value());
    REQUIRE(source.get_info()->width == TEST_WIDTH);
    REQUIRE(source.get_info()->height == TEST_HEIGHT);

    const capture_clock_t::time_point before = capture_clock_t::now();
    const video_read_result first = source.read();
    const capture_clock_t::time_point after = capture_clock_t::now();
    REQUIRE(first.status == video_read_status::ok);
    // stamped when the device gave the picture
    REQUIRE(first.arrival >= before);
    REQUIRE(first.arrival <= after);
    REQUIRE(first.picture.width == TEST_WIDTH);
    REQUIRE(first.picture.height == TEST_HEIGHT);
    REQUIRE(first.picture.pixels->size() == static_cast<size_t>(TEST_WIDTH) * TEST_HEIGHT * 3 / 2);
    REQUIRE(first.picture.pixels->front() == 1);
    REQUIRE(source.read().picture.pixels->front() == 2);

    source.close();
    REQUIRE(state->closeTotal == 1);
    REQUIRE_FALSE(source.get_info().has_value());
    REQUIRE(source.read().status == video_read_status::failed);
}

TEST_CASE("WebcamVideoSource fails to open a device that is not there or not allowed") {
    const std::shared_ptr<fake_camera_state> state = std::make_shared<fake_camera_state>();
    state->openable = false;
    WebcamVideoSource missing(makeRequest(), std::make_unique<FakeCameraDevice>(state));
    REQUIRE_FALSE(missing.open());
    REQUIRE_FALSE(missing.get_info().has_value());

    WebcamVideoSource withoutDevice(makeRequest(), nullptr);
    REQUIRE_FALSE(withoutDevice.open());

    // an index outside the accepted range never reaches the device
    const std::shared_ptr<fake_camera_state> untouched = std::make_shared<fake_camera_state>();
    camera_request negative = makeRequest();
    negative.deviceIndex = -1;
    WebcamVideoSource withNegativeIndex(negative, std::make_unique<FakeCameraDevice>(untouched));
    REQUIRE_FALSE(withNegativeIndex.open());
    camera_request huge = makeRequest();
    huge.deviceIndex = 64;
    WebcamVideoSource withHugeIndex(huge, std::make_unique<FakeCameraDevice>(untouched));
    REQUIRE_FALSE(withHugeIndex.open());
    REQUIRE(untouched->openTotal == 0);
}

TEST_CASE("WebcamVideoSource refuses a device that reports a size it cannot use") {
    const std::shared_ptr<fake_camera_state> odd = std::make_shared<fake_camera_state>();
    odd->width = 641;
    WebcamVideoSource withOddWidth(makeRequest(), std::make_unique<FakeCameraDevice>(odd));
    REQUIRE_FALSE(withOddWidth.open());
    // the device was opened to ask it, and closed again
    REQUIRE(odd->closeTotal == 1);

    const std::shared_ptr<fake_camera_state> zero = std::make_shared<fake_camera_state>();
    zero->height = 0;
    WebcamVideoSource withZeroHeight(makeRequest(), std::make_unique<FakeCameraDevice>(zero));
    REQUIRE_FALSE(withZeroHeight.open());

    const std::shared_ptr<fake_camera_state> huge = std::make_shared<fake_camera_state>();
    huge->width = 100000;
    WebcamVideoSource withHugeWidth(makeRequest(), std::make_unique<FakeCameraDevice>(huge));
    REQUIRE_FALSE(withHugeWidth.open());
}

TEST_CASE("WebcamVideoSource fails a read when the device stops or changes the picture size") {
    const std::shared_ptr<fake_camera_state> stops = std::make_shared<fake_camera_state>();
    stops->pictureLimit = 2;
    WebcamVideoSource stopping(makeRequest(), std::make_unique<FakeCameraDevice>(stops));
    REQUIRE(stopping.open());
    REQUIRE(stopping.read().status == video_read_status::ok);
    REQUIRE(stopping.read().status == video_read_status::ok);
    REQUIRE(stopping.read().status == video_read_status::failed);

    const std::shared_ptr<fake_camera_state> changes = std::make_shared<fake_camera_state>();
    WebcamVideoSource changing(makeRequest(), std::make_unique<FakeCameraDevice>(changes));
    REQUIRE(changing.open());
    REQUIRE(changing.read().status == video_read_status::ok);
    changes->deliveredWidth = 32;
    changes->deliveredHeight = 24;
    // the encoder was opened for 64x48: a 32x24 picture must not reach it
    REQUIRE(changing.read().status == video_read_status::failed);
}

TEST_CASE("WebcamVideoSource counts a picture that is byte for byte the previous one") {
    const std::shared_ptr<fake_camera_state> state = std::make_shared<fake_camera_state>();
    WebcamVideoSource source(makeRequest(), std::make_unique<FakeCameraDevice>(state));
    REQUIRE(source.get_repeated_total() == 0);
    REQUIRE(source.open());

    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(source.get_repeated_total() == 0);

    // the device hands out the same bytes twice more: both are delivered and both are counted
    state->repeatLast = true;
    const video_read_result repeated = source.read();
    REQUIRE(repeated.status == video_read_status::ok);
    REQUIRE(repeated.picture.pixels->front() == 2);
    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(source.get_repeated_total() == 2);

    state->repeatLast = false;
    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(source.get_repeated_total() == 2);
}

TEST_CASE("WebcamVideoSource does not compare the first picture after an open with one from before") {
    const std::shared_ptr<fake_camera_state> state = std::make_shared<fake_camera_state>();
    WebcamVideoSource source(makeRequest(), std::make_unique<FakeCameraDevice>(state));
    REQUIRE(source.open());
    REQUIRE(source.read().status == video_read_status::ok);
    state->repeatLast = true;
    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(source.get_repeated_total() == 1);

    // a new open starts a new count, and its first picture has nothing before it
    source.close();
    REQUIRE(source.open());
    REQUIRE(source.get_repeated_total() == 0);
    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(source.get_repeated_total() == 0);
    REQUIRE(source.read().status == video_read_status::ok);
    REQUIRE(source.get_repeated_total() == 1);
}

TEST_CASE("WebcamVideoSource does not count a picture that failed the size check") {
    const std::shared_ptr<fake_camera_state> state = std::make_shared<fake_camera_state>();
    WebcamVideoSource source(makeRequest(), std::make_unique<FakeCameraDevice>(state));
    REQUIRE(source.open());
    REQUIRE(source.read().status == video_read_status::ok);
    state->repeatLast = true;
    state->deliveredWidth = TEST_WIDTH / 2;
    REQUIRE(source.read().status == video_read_status::failed);
    REQUIRE(source.get_repeated_total() == 0);
}

namespace {

// the lines of a log file that hold the text
std::vector<std::string> readLinesWith(const std::filesystem::path& path, const std::string& text) {
    std::vector<std::string> lines;
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        if (line.find(text) != std::string::npos) {
            lines.push_back(line);
        }
    }
    return lines;
}

}  // namespace

TEST_CASE("WebcamVideoSource logs a run of repeated pictures once and the total when it is closed") {
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "collector_webcam_repeat_log";
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    const std::filesystem::path file = directory / "collector.log";
    Logger::shutdown();
    Logger::initialize(log_level::info, file);

    const std::shared_ptr<fake_camera_state> state = std::make_shared<fake_camera_state>();
    {
        WebcamVideoSource source(makeRequest(), std::make_unique<FakeCameraDevice>(state));
        REQUIRE(source.open());
        REQUIRE(source.read().status == video_read_status::ok);
        state->repeatLast = true;
        for (int index = 0; index < 5; ++index) {
            REQUIRE(source.read().status == video_read_status::ok);
        }
        source.close();
    }
    Logger::shutdown();

    // five repeats within a moment: one warning, and the line of the close carries the total
    const std::vector<std::string> warnings = readLinesWith(file, "repeated picture source=webcam_video");
    REQUIRE(warnings.size() == 1);
    REQUIRE(warnings[0].find("[W]") == 0);
    REQUIRE(warnings[0].find("device=0 repeated_total=1") != std::string::npos);
    const std::vector<std::string> closed = readLinesWith(file, "closed source=webcam_video");
    REQUIRE(closed.size() == 1);
    REQUIRE(closed[0].find("device=0 repeated_total=5") != std::string::npos);

    std::filesystem::remove_all(directory, ignored);
    Logger::initialize(log_level::info);
}

TEST_CASE("WebcamVideoSource logs no warning when no picture repeats") {
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "collector_webcam_no_repeat_log";
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    const std::filesystem::path file = directory / "collector.log";
    Logger::shutdown();
    Logger::initialize(log_level::info, file);

    const std::shared_ptr<fake_camera_state> state = std::make_shared<fake_camera_state>();
    {
        WebcamVideoSource source(makeRequest(), std::make_unique<FakeCameraDevice>(state));
        REQUIRE(source.open());
        for (int index = 0; index < 5; ++index) {
            REQUIRE(source.read().status == video_read_status::ok);
        }
        source.close();
    }
    Logger::shutdown();

    REQUIRE(readLinesWith(file, "repeated picture").empty());
    const std::vector<std::string> closed = readLinesWith(file, "closed source=webcam_video");
    REQUIRE(closed.size() == 1);
    REQUIRE(closed[0].find("repeated_total=0") != std::string::npos);

    std::filesystem::remove_all(directory, ignored);
    Logger::initialize(log_level::info);
}

TEST_CASE("WebcamVideoSource converts BGR to I420 through OpenCV") {
    constexpr int WIDTH = 4;
    constexpr int HEIGHT = 2;
    // pure white: Y is at the top of the video range, both chroma planes are neutral
    const std::vector<uint8_t> white(static_cast<size_t>(WIDTH) * HEIGHT * 3, 255);
    const std::shared_ptr<const std::vector<uint8_t>> converted =
        convertBgrToI420(white.data(), white.size(), WIDTH, HEIGHT);
    REQUIRE(converted != nullptr);
    REQUIRE(converted->size() == static_cast<size_t>(WIDTH) * HEIGHT * 3 / 2);
    REQUIRE((*converted)[0] == 235);
    REQUIRE((*converted)[7] == 235);
    REQUIRE((*converted)[8] == 128);   // U
    REQUIRE((*converted)[10] == 128);  // V

    // pure black: Y at the bottom of the video range
    const std::vector<uint8_t> black(static_cast<size_t>(WIDTH) * HEIGHT * 3, 0);
    const std::shared_ptr<const std::vector<uint8_t>> dark =
        convertBgrToI420(black.data(), black.size(), WIDTH, HEIGHT);
    REQUIRE(dark != nullptr);
    REQUIRE((*dark)[0] == 16);

    // sizes and buffers that cannot be converted
    REQUIRE(convertBgrToI420(white.data(), white.size(), 3, 2) == nullptr);
    REQUIRE(convertBgrToI420(white.data(), white.size(), 4, 0) == nullptr);
    REQUIRE(convertBgrToI420(white.data(), white.size() - 1, WIDTH, HEIGHT) == nullptr);
    REQUIRE(convertBgrToI420(nullptr, white.size(), WIDTH, HEIGHT) == nullptr);
}

TEST_CASE("WebcamVideoSource reports a camera that does not exist through the real device") {
    camera_request request = makeRequest();
    request.deviceIndex = 63;  // no computer this runs on has 64 cameras
    WebcamVideoSource source(request, makeOpenCvCameraDevice());
    REQUIRE_FALSE(source.open());
    REQUIRE(source.read().status == video_read_status::failed);
}

TEST_CASE("WebcamVideoSource is a live source") {
    const std::shared_ptr<fake_camera_state> state = std::make_shared<fake_camera_state>();
    WebcamVideoSource source(makeRequest(), std::make_unique<FakeCameraDevice>(state));
    REQUIRE(source.isLive());
}

TEST_CASE("packBgrRows drops the padding of the rows", "[ccap]") {
    // 2 x 2 pixels, every row padded from 6 to 8 bytes
    const std::vector<uint8_t> padded = {1, 2, 3, 4, 5, 6, 0xEE, 0xEE, 7, 8, 9, 10, 11, 12, 0xEE, 0xEE};
    const std::optional<std::vector<uint8_t>> packed = packBgrRows(padded.data(), padded.size(), 8, 2, 2, false);
    REQUIRE(packed.has_value());
    REQUIRE(*packed == std::vector<uint8_t>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});

    // the last row may end with its last pixel: the padding after it need not be there
    const std::optional<std::vector<uint8_t>> shortTail = packBgrRows(padded.data(), padded.size() - 2, 8, 2, 2, false);
    REQUIRE(shortTail.has_value());
    REQUIRE(*shortTail == *packed);
}

TEST_CASE("packBgrRows turns a picture that comes bottom row first", "[ccap]") {
    const std::vector<uint8_t> bottomUp = {7, 8, 9, 10, 11, 12, 1, 2, 3, 4, 5, 6};
    const std::optional<std::vector<uint8_t>> packed = packBgrRows(bottomUp.data(), bottomUp.size(), 6, 2, 2, true);
    REQUIRE(packed.has_value());
    REQUIRE(*packed == std::vector<uint8_t>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
}

TEST_CASE("packBgrRows refuses what does not fit together", "[ccap]") {
    const std::vector<uint8_t> data(12, 0);
    REQUIRE_FALSE(packBgrRows(nullptr, data.size(), 6, 2, 2, false).has_value());
    REQUIRE_FALSE(packBgrRows(data.data(), data.size(), 6, 0, 2, false).has_value());
    REQUIRE_FALSE(packBgrRows(data.data(), data.size(), 6, 2, -1, false).has_value());
    // a stride shorter than a row
    REQUIRE_FALSE(packBgrRows(data.data(), data.size(), 5, 2, 2, false).has_value());
    // one byte short
    REQUIRE_FALSE(packBgrRows(data.data(), data.size() - 1, 6, 2, 2, false).has_value());
    // a size whose byte count would not fit the address space
    REQUIRE_FALSE(packBgrRows(data.data(), data.size(), static_cast<size_t>(-1) / 2, 2, 2, false).has_value());
    REQUIRE_FALSE(packBgrRows(data.data(), data.size(), 6, 2000000000, 2000000000, false).has_value());
}

TEST_CASE("WebcamVideoSource reports a camera that does not exist through the ccap device", "[ccap]") {
    camera_request request = makeRequest();
    request.deviceIndex = 63;  // no computer this runs on has 64 cameras
    WebcamVideoSource source(request, makeCcapCameraDevice());
    REQUIRE_FALSE(source.open());
    REQUIRE(source.read().status == video_read_status::failed);
}

TEST_CASE("linuxCameraPath names the device file of a camera number", "[ccap]") {
    REQUIRE(linuxCameraPath(0) == std::optional<std::string>("/dev/video0"));
    REQUIRE(linuxCameraPath(63) == std::optional<std::string>("/dev/video63"));
    REQUIRE_FALSE(linuxCameraPath(-1).has_value());
    REQUIRE_FALSE(linuxCameraPath(64).has_value());
}

// not a check: prints how fast the camera of this computer delivers through each library, and how
// many of the pictures are the previous picture again, byte for byte: a library that fills the
// gaps of a slow camera with repeats shows a rate the camera does not have.
// run with "[experiment]"; it needs a camera at index 0
namespace {

// hands out prepared pictures in turn, so that a read costs nothing but what the source adds
class CycleCameraDevice : public ICameraDevice {
public:
    CycleCameraDevice(int width, int height, std::vector<std::shared_ptr<const std::vector<uint8_t>>> pictures)
        : _width(width)
        , _height(height)
        , _pictures(std::move(pictures))
        , _next(0) {
    }

    bool open(const camera_request&) override {
        return true;
    }

    video_source_info get_info() const override {
        video_source_info info;
        info.width = _width;
        info.height = _height;
        info.nominalFps = 30.0;
        return info;
    }

    bool read(decoded_picture& picture) override {
        picture.width = _width;
        picture.height = _height;
        picture.pixels = _pictures[_next % _pictures.size()];
        _next += 1;
        return true;
    }

    void close() override {
    }

private:
    int _width;
    int _height;
    std::vector<std::shared_ptr<const std::vector<uint8_t>>> _pictures;
    size_t _next;
};

}  // namespace

// what the comparison with the previous picture costs for one 1920x1080 picture. run by hand:
//   collector_tests "[experiment][repeat]"
TEST_CASE("the cost of comparing a picture with the one before", "[.][experiment][repeat]") {
    constexpr int WIDTH = 1920;
    constexpr int HEIGHT = 1080;
    constexpr int READS = 600;
    const size_t byteCount = static_cast<size_t>(WIDTH) * HEIGHT * 3 / 2;
    std::vector<uint8_t> base(byteCount);
    for (size_t index = 0; index < byteCount; ++index) {
        base[index] = static_cast<uint8_t>(index * 31 + index / 251);
    }
    std::vector<uint8_t> firstByteDiffers = base;
    firstByteDiffers.front() = static_cast<uint8_t>(base.front() + 1);
    std::vector<uint8_t> lastByteDiffers = base;
    lastByteDiffers.back() = static_cast<uint8_t>(base.back() + 1);

    struct experiment_case {
        const char* name;
        std::vector<uint8_t> other;
    };
    const std::vector<experiment_case> cases = {
        {"first_byte_differs", firstByteDiffers}, {"last_byte_differs", lastByteDiffers}, {"identical", base}};
    for (const experiment_case& item : cases) {
        std::vector<std::shared_ptr<const std::vector<uint8_t>>> pictures;
        pictures.push_back(std::make_shared<const std::vector<uint8_t>>(base));
        pictures.push_back(std::make_shared<const std::vector<uint8_t>>(item.other));
        WebcamVideoSource source(makeRequest(),
                                 std::make_unique<CycleCameraDevice>(WIDTH, HEIGHT, std::move(pictures)));
        REQUIRE(source.open());
        std::vector<int64_t> tookNs;
        for (int index = 0; index < READS; ++index) {
            const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
            const video_read_result result = source.read();
            const std::chrono::nanoseconds took = std::chrono::steady_clock::now() - before;
            REQUIRE(result.status == video_read_status::ok);
            tookNs.push_back(took.count());
        }
        std::sort(tookNs.begin(), tookNs.end());
        int64_t sumNs = 0;
        for (const int64_t value : tookNs) {
            sumNs += value;
        }
        std::cout << "[experiment] repeat case=" << item.name << " reads=" << READS << " mean_ns=" << sumNs / READS
                  << " median_ns=" << tookNs[tookNs.size() / 2] << " worst_ns=" << tookNs.back()
                  << " repeated=" << source.get_repeated_total() << "\n";
    }
}

namespace {

// the camera an experiment reads with one library: the number in the named environment variable,
// camera 0 without it. the two libraries number the cameras of a computer in their own ways, so
// each has its own variable. -1 for a value that is not a camera number: the open then fails
int experimentCameraIndex(const char* variable) {
#ifdef _WIN32
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, variable) != 0 || value == nullptr) {
        return 0;
    }
    const std::string text(value);
    std::free(value);  // NOLINT(cppcoreguidelines-no-malloc) _dupenv_s hands out memory to free
#else
    const char* value = std::getenv(variable);  // NOLINT(concurrency-mt-unsafe) read once, before any thread
    if (value == nullptr) {
        return 0;
    }
    const std::string text(value);
#endif
    return parseWebcamIndex(text).value_or(-1);
}

}  // namespace

TEST_CASE("the two camera libraries, time between pictures", "[.][experiment][ccap]") {
    constexpr int PICTURES = 150;
    camera_request request;
    request.width = 1920;
    request.height = 1080;
    request.fps = 30;
    for (int round = 0; round < 2; ++round) {
        std::unique_ptr<ICameraDevice> device = round == 0 ? makeCcapCameraDevice() : makeOpenCvCameraDevice();
        request.deviceIndex = experimentCameraIndex(round == 0 ? "REPEAT_CAMERA_CCAP" : "REPEAT_CAMERA_OPENCV");
        const std::chrono::steady_clock::time_point beforeOpen = std::chrono::steady_clock::now();
        REQUIRE(device->open(request));
        const std::chrono::nanoseconds openTook = std::chrono::steady_clock::now() - beforeOpen;
        const video_source_info info = device->get_info();
        std::vector<int64_t> gapsUs;
        int repeated = 0;
        decoded_picture last;
        const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point previous = started;
        for (int index = 0; index < PICTURES; ++index) {
            decoded_picture picture;
            REQUIRE(device->read(picture));
            const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
            gapsUs.push_back(std::chrono::duration_cast<std::chrono::microseconds>(now - previous).count());
            previous = now;
            if (last.pixels != nullptr && picture.pixels != nullptr && *last.pixels == *picture.pixels) {
                repeated += 1;
            }
            last = picture;
        }
        const std::chrono::nanoseconds total = previous - started;
        device->close();
        std::sort(gapsUs.begin(), gapsUs.end());
        std::cout << "[experiment] library=" << (round == 0 ? "ccap" : "opencv") << " size=" << info.width << "x"
                  << info.height << " reported_fps=" << info.nominalFps
                  << " open_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(openTook).count()
                  << " pictures_per_s="
                  << PICTURES * 1000000.0 /
                         static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(total).count())
                  << " repeated=" << repeated << " gap_us_median=" << gapsUs[gapsUs.size() / 2]
                  << " gap_us_worst=" << gapsUs.back() << std::endl;
    }
}
