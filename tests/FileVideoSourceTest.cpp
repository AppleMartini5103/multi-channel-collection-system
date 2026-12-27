#include <cstddef>
#include <cstdint>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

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

    const capture_clock_t::time_point before = capture_clock_t::now();
    const video_read_result first = source.read();
    const capture_clock_t::time_point after = capture_clock_t::now();
    REQUIRE(first.status == video_read_status::ok);
    // stamped when the decoder gave the picture
    REQUIRE(first.arrival >= before);
    REQUIRE(first.arrival <= after);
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
    REQUIRE_FALSE(source.isLive());
}

TEST_CASE("FileVideoSource reads the next picture into the buffer of a released one") {
    file_video_config config = makeConfig("sample_320x240_30fps_2s.mp4");
    config.idleBufferLimit = 2;
    FileVideoSource source(config);
    REQUIRE(source.open());

    video_read_result first = source.read();
    REQUIRE(first.status == video_read_status::ok);
    const uint8_t* const address = first.picture.pixels->data();
    first = video_read_result{};  // the last owner lets go

    const video_read_result second = source.read();
    REQUIRE(second.status == video_read_status::ok);
    REQUIRE(second.picture.pixels->data() == address);
    const buffer_pool_stats stats = source.get_buffer_stats();
    REQUIRE(stats.allocatedTotal == 1);
    REQUIRE(stats.reusedTotal == 1);
    REQUIRE(second.picture.pixels->size() == static_cast<size_t>(SAMPLE_WIDTH) * SAMPLE_HEIGHT * 3 / 2);
}

TEST_CASE("FileVideoSource leaves a picture that is still held untouched while it reads on") {
    file_video_config config = makeConfig("sample_320x240_30fps_2s.mp4");
    config.idleBufferLimit = 2;
    FileVideoSource source(config);
    REQUIRE(source.open());

    // held as a queued frame holds it: more pictures at once than the pool keeps
    std::vector<video_read_result> held;
    std::vector<std::vector<uint8_t>> copies;
    for (int index = 0; index < 6; ++index) {
        video_read_result result = source.read();
        REQUIRE(result.status == video_read_status::ok);
        copies.push_back(*result.picture.pixels);
        held.push_back(std::move(result));
        // some come back and are used again in between
        if (index % 2 == 1) {
            REQUIRE(source.read().status == video_read_status::ok);
        }
    }
    for (size_t index = 0; index < held.size(); ++index) {
        INFO("picture=" << index);
        REQUIRE(*held[index].picture.pixels == copies[index]);
        for (size_t other = index + 1; other < held.size(); ++other) {
            REQUIRE(held[index].picture.pixels->data() != held[other].picture.pixels->data());
        }
    }
    // the moving test picture: two pictures in a row are not the same bytes
    REQUIRE(copies[0] != copies[1]);
    // nine reads: two of them were answered with a buffer that had come back
    const buffer_pool_stats stats = source.get_buffer_stats();
    REQUIRE(stats.allocatedTotal + stats.reusedTotal == 9);
    REQUIRE(stats.reusedTotal == 2);
}

TEST_CASE("FileVideoSource lets a picture outlive the source that read it") {
    file_video_config config = makeConfig("sample_320x240_30fps_2s.mp4");
    config.idleBufferLimit = 2;
    video_read_result kept;
    {
        FileVideoSource source(config);
        REQUIRE(source.open());
        kept = source.read();
        REQUIRE(kept.status == video_read_status::ok);
        source.close();
    }
    const std::vector<uint8_t> copy = *kept.picture.pixels;
    REQUIRE(copy.size() == static_cast<size_t>(SAMPLE_WIDTH) * SAMPLE_HEIGHT * 3 / 2);
    kept = video_read_result{};
    SUCCEED();
}
