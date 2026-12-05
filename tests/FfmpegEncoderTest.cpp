#include <cstddef>
#include <cstdint>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "encoder/FfmpegEncoder.h"
#include "encoder/X264Encoder.h"
#include "source/FfmpegReader.h"

namespace {

constexpr int TEST_WIDTH = 320;
constexpr int TEST_HEIGHT = 240;
constexpr int TEST_FPS = 30;
constexpr uint64_t TEST_PICTURE_COUNT = 45;
constexpr uint64_t FORCED_KEYFRAME_TICK = 20;

encoder_config makeConfig(bool zeroLatency) {
    encoder_config config;
    config.width = TEST_WIDTH;
    config.height = TEST_HEIGHT;
    config.fps = TEST_FPS;
    config.preset = "ultrafast";
    config.zeroLatency = zeroLatency;
    config.threads = 1;
    return config;
}

// a picture whose content moves with the tick, so the encoder has something to do
decoded_picture makePicture(uint64_t tick, int width = TEST_WIDTH, int height = TEST_HEIGHT) {
    const size_t lumaSize = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::shared_ptr<std::vector<uint8_t>> pixels =
        std::make_shared<std::vector<uint8_t>>(lumaSize * 3 / 2, uint8_t{128});
    for (int row = 0; row < height; ++row) {
        for (int column = 0; column < width; ++column) {
            (*pixels)[static_cast<size_t>(row) * width + column] =
                static_cast<uint8_t>((static_cast<uint64_t>(row) + column + tick * 4) & 0xFF);
        }
    }
    decoded_picture picture;
    picture.width = width;
    picture.height = height;
    picture.pixels = std::move(pixels);
    return picture;
}

bool startsWithStartCode(const std::vector<uint8_t>& data) {
    if (data.size() >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1) {
        return true;
    }
    return data.size() >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1;
}

std::vector<encoded_packet> encodeAll(FfmpegEncoder& encoder) {
    std::vector<encoded_packet> packets;
    for (uint64_t tick = 0; tick < TEST_PICTURE_COUNT; ++tick) {
        REQUIRE(encoder.encode(makePicture(tick), tick, tick == FORCED_KEYFRAME_TICK, packets));
    }
    REQUIRE(encoder.flush(packets));
    return packets;
}

}  // namespace

TEST_CASE("FfmpegEncoder refuses a configuration with an odd or empty picture size") {
    FfmpegEncoder encoder;
    encoder_config config = makeConfig(false);
    config.width = 321;
    REQUIRE_FALSE(encoder.open(config));
    config.width = 0;
    REQUIRE_FALSE(encoder.open(config));
}

TEST_CASE("FfmpegEncoder refuses an unknown preset") {
    FfmpegEncoder encoder;
    encoder_config config = makeConfig(false);
    config.preset = "no_such_preset";
    REQUIRE_FALSE(encoder.open(config));
}

TEST_CASE("FfmpegEncoder gives one packet per picture after flush and starts with a keyframe") {
    FfmpegEncoder encoder;
    REQUIRE(encoder.open(makeConfig(false)));
    const std::vector<encoded_packet> packets = encodeAll(encoder);

    REQUIRE(packets.size() == TEST_PICTURE_COUNT);
    REQUIRE(packets.front().keyframe);
    REQUIRE(packets.front().tick == 0);
    for (const encoded_packet& packet : packets) {
        REQUIRE(packet.data != nullptr);
        REQUIRE(startsWithStartCode(*packet.data));
    }
}

TEST_CASE("FfmpegEncoder returns every picture at once with zero latency") {
    FfmpegEncoder encoder;
    REQUIRE(encoder.open(makeConfig(true)));
    std::vector<encoded_packet> packets;
    for (uint64_t tick = 0; tick < TEST_PICTURE_COUNT; ++tick) {
        REQUIRE(encoder.encode(makePicture(tick), tick, false, packets));
        REQUIRE(packets.size() == tick + 1);
        REQUIRE(packets.back().tick == tick);
    }
}

TEST_CASE("FfmpegEncoder makes the picture a keyframe when asked") {
    FfmpegEncoder encoder;
    REQUIRE(encoder.open(makeConfig(true)));
    const std::vector<encoded_packet> packets = encodeAll(encoder);

    REQUIRE(packets.size() == TEST_PICTURE_COUNT);
    REQUIRE(packets[FORCED_KEYFRAME_TICK].tick == FORCED_KEYFRAME_TICK);
    REQUIRE(packets[FORCED_KEYFRAME_TICK].keyframe);
    REQUIRE_FALSE(packets[FORCED_KEYFRAME_TICK - 1].keyframe);
}

TEST_CASE("FfmpegEncoder refuses a picture whose size differs from the configuration") {
    FfmpegEncoder encoder;
    REQUIRE(encoder.open(makeConfig(true)));
    std::vector<encoded_packet> packets;
    REQUIRE_FALSE(encoder.encode(makePicture(0, TEST_WIDTH / 2, TEST_HEIGHT / 2), 0, false, packets));

    decoded_picture truncated = makePicture(0);
    truncated.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>(16));
    REQUIRE_FALSE(encoder.encode(truncated, 0, false, packets));
    REQUIRE(packets.empty());
}

TEST_CASE("FfmpegEncoder output is a stream the decoder reads back picture for picture") {
    FfmpegEncoder encoder;
    REQUIRE(encoder.open(makeConfig(false)));
    const std::vector<encoded_packet> packets = encodeAll(encoder);

    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "collector_ffmpeg_encoder_roundtrip.h264";
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        for (const encoded_packet& packet : packets) {
            file.write(reinterpret_cast<const char*>(packet.data->data()),
                       static_cast<std::streamsize>(packet.data->size()));
        }
    }

    ffmpeg_reader_config readerConfig;
    readerConfig.url = path.string();
    FfmpegReader reader(readerConfig);
    REQUIRE(reader.open());
    uint64_t decoded = 0;
    for (;;) {
        const video_read_result result = reader.read();
        if (result.status != video_read_status::ok) {
            break;
        }
        REQUIRE(result.picture.width == TEST_WIDTH);
        REQUIRE(result.picture.height == TEST_HEIGHT);
        decoded += 1;
    }
    reader.close();
    std::error_code ignored;
    std::filesystem::remove(path, ignored);

    REQUIRE(decoded == TEST_PICTURE_COUNT);
}

TEST_CASE("FfmpegEncoder and X264Encoder give the same packets in the same order") {
    for (const bool zeroLatency : {false, true}) {
        FfmpegEncoder throughFfmpeg;
        X264Encoder direct;
        REQUIRE(throughFfmpeg.open(makeConfig(zeroLatency)));
        REQUIRE(direct.open(makeConfig(zeroLatency)));
        std::vector<encoded_packet> ffmpegPackets;
        std::vector<encoded_packet> directPackets;
        for (uint64_t tick = 0; tick < TEST_PICTURE_COUNT; ++tick) {
            // every third tick is left out: the ticks of a run have gaps where a set was rejected
            if (tick % 3 == 1) {
                continue;
            }
            const bool forced = tick == FORCED_KEYFRAME_TICK;
            REQUIRE(throughFfmpeg.encode(makePicture(tick), tick, forced, ffmpegPackets));
            REQUIRE(direct.encode(makePicture(tick), tick, forced, directPackets));
        }
        REQUIRE(throughFfmpeg.flush(ffmpegPackets));
        REQUIRE(direct.flush(directPackets));

        REQUIRE(ffmpegPackets.size() == directPackets.size());
        for (size_t index = 0; index < directPackets.size(); ++index) {
            REQUIRE(ffmpegPackets[index].tick == directPackets[index].tick);
            REQUIRE(ffmpegPackets[index].keyframe == directPackets[index].keyframe);
        }
    }
}

TEST_CASE("FfmpegEncoder refuses to encode before it is opened and after it is closed") {
    FfmpegEncoder encoder;
    std::vector<encoded_packet> packets;
    REQUIRE_FALSE(encoder.encode(makePicture(0), 0, false, packets));
    REQUIRE_FALSE(encoder.flush(packets));
    REQUIRE(encoder.open(makeConfig(true)));
    REQUIRE(encoder.encode(makePicture(0), 0, false, packets));
    encoder.close();
    encoder.close();
    REQUIRE_FALSE(encoder.encode(makePicture(1), 1, false, packets));
    REQUIRE(packets.size() == 1);
}

// not a check: prints the time and the size of the same pictures through each encoder.
// run with "[experiment]"
TEST_CASE("the two encoders, time and size of the same pictures", "[.][experiment][encoder]") {
    constexpr int WIDTH = 1920;
    constexpr int HEIGHT = 1080;
    constexpr uint64_t PICTURES = 300;
    std::vector<decoded_picture> pictures;
    for (uint64_t tick = 0; tick < 30; ++tick) {
        pictures.push_back(makePicture(tick, WIDTH, HEIGHT));
    }
    encoder_config config;
    config.width = WIDTH;
    config.height = HEIGHT;
    config.fps = TEST_FPS;
    config.preset = "veryfast";
    for (int round = 0; round < 4; ++round) {
        FfmpegEncoder throughFfmpeg;
        X264Encoder direct;
        IEncoder* encoder = round % 2 == 0 ? static_cast<IEncoder*>(&direct) : static_cast<IEncoder*>(&throughFfmpeg);
        REQUIRE(encoder->open(config));
        std::vector<encoded_packet> packets;
        const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        for (uint64_t tick = 0; tick < PICTURES; ++tick) {
            REQUIRE(encoder->encode(pictures[tick % pictures.size()], tick, false, packets));
        }
        REQUIRE(encoder->flush(packets));
        const std::chrono::nanoseconds took = std::chrono::steady_clock::now() - started;
        size_t byteCount = 0;
        for (const encoded_packet& packet : packets) {
            byteCount += packet.data->size();
        }
        std::cout << "[experiment] encoder=" << encoder->get_name() << " pictures=" << packets.size()
                  << " ms_per_picture="
                  << static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(took).count()) / 1000.0 /
                         static_cast<double>(PICTURES)
                  << " bytes=" << byteCount << std::endl;
        encoder->close();
    }
}
