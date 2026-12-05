#include <cstddef>
#include <cstdint>

#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "source/FileVideoSource.h"

namespace {

// both samples: ffmpeg testsrc2, 320x240, 30 fps, 2 seconds (tools/make_test_video.sh settings, shortened)
constexpr int SAMPLE_WIDTH = 320;
constexpr int SAMPLE_HEIGHT = 240;
constexpr int SAMPLE_FRAME_COUNT = 60;

file_video_config makeConfig(const std::string& fileName) {
    file_video_config config;
    config.path = std::string(TEST_DATA_DIR) + "/video/" + fileName;
    return config;
}

int countPictures(FileVideoSource& source) {
    int count = 0;
    for (;;) {
        const video_read_result result = source.read();
        if (result.status != video_read_status::ok) {
            return count;
        }
        count += 1;
    }
}

}  // namespace

TEST_CASE("FileVideoSource gives no information before open") {
    FileVideoSource source(makeConfig("sample_320x240_30fps_2s.mp4"));
    REQUIRE_FALSE(source.get_info().has_value());
    REQUIRE(source.read().status == video_read_status::failed);
}

TEST_CASE("FileVideoSource fails to open a file that does not exist") {
    FileVideoSource source(makeConfig("no_such_file.mp4"));
    REQUIRE_FALSE(source.open());
}

TEST_CASE("FileVideoSource reads every picture of an MP4 file as I420") {
    FileVideoSource source(makeConfig("sample_320x240_30fps_2s.mp4"));
    REQUIRE(source.open());

    const std::optional<video_source_info> info = source.get_info();
    REQUIRE(info.has_value());
    REQUIRE(info->width == SAMPLE_WIDTH);
    REQUIRE(info->height == SAMPLE_HEIGHT);
    REQUIRE(info->nominalFps == 30.0);

    const video_read_result first = source.read();
    REQUIRE(first.status == video_read_status::ok);
    REQUIRE(first.picture.width == SAMPLE_WIDTH);
    REQUIRE(first.picture.height == SAMPLE_HEIGHT);
    REQUIRE(first.picture.pixels != nullptr);
    REQUIRE(first.picture.pixels->size() == static_cast<size_t>(SAMPLE_WIDTH) * SAMPLE_HEIGHT * 3 / 2);

    REQUIRE(countPictures(source) == SAMPLE_FRAME_COUNT - 1);
    REQUIRE(source.read().status == video_read_status::end_of_stream);
}

TEST_CASE("FileVideoSource reads every picture of an AVI file") {
    FileVideoSource source(makeConfig("sample_320x240_30fps_2s.avi"));
    REQUIRE(source.open());
    REQUIRE(countPictures(source) == SAMPLE_FRAME_COUNT);
}

TEST_CASE("FileVideoSource starts again from the first picture in loop mode") {
    file_video_config config = makeConfig("sample_320x240_30fps_2s.mp4");
    config.loop = true;
    FileVideoSource source(config);
    REQUIRE(source.open());

    const video_read_result first = source.read();
    REQUIRE(first.status == video_read_status::ok);
    for (int index = 1; index < SAMPLE_FRAME_COUNT; ++index) {
        REQUIRE(source.read().status == video_read_status::ok);
    }
    REQUIRE(source.get_loop_total() == 0);

    const video_read_result again = source.read();
    REQUIRE(again.status == video_read_status::ok);
    REQUIRE(source.get_loop_total() == 1);
    REQUIRE(*again.picture.pixels == *first.picture.pixels);
}

TEST_CASE("FileVideoSource can be opened again after close") {
    FileVideoSource source(makeConfig("sample_320x240_30fps_2s.mp4"));
    REQUIRE(source.open());
    REQUIRE(source.read().status == video_read_status::ok);
    source.close();
    REQUIRE_FALSE(source.get_info().has_value());
    REQUIRE(source.open());
    REQUIRE(countPictures(source) == SAMPLE_FRAME_COUNT);
}

TEST_CASE("FileVideoSource is not a live source: what is not read now is still there later") {
    FileVideoSource source(makeConfig("sample_320x240_30fps_2s.mp4"));
    REQUIRE_FALSE(source.is_live());
}
