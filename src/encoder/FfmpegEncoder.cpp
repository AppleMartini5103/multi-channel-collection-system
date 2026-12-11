#include "encoder/FfmpegEncoder.h"

#include <cstddef>
#include <cstdint>

#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/buffer.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libavutil/pixfmt.h>
}

#include "util/log/Logger.h"

namespace {

constexpr const char* ENCODER_NAME = "libx264";

using pixel_buffer_t = std::shared_ptr<const std::vector<uint8_t>>;

// the frame given to the encoder shares the pixels of the picture; this lets go of the share
void releasePixels(void* opaque, uint8_t*) {
    delete static_cast<pixel_buffer_t*>(opaque);  // NOLINT(cppcoreguidelines-owning-memory) C callback
}

}  // namespace

FfmpegEncoder::FfmpegEncoder()
    : _context(nullptr)
    , _frame(nullptr)
    , _packet(nullptr) {
}

FfmpegEncoder::~FfmpegEncoder() {
    close();
}

const char* FfmpegEncoder::get_name() const {
    return "ffmpeg_libx264";
}

bool FfmpegEncoder::open(const encoder_config& config) {
    close();
    if (config.width <= 0 || config.height <= 0 || config.width % 2 != 0 || config.height % 2 != 0 || config.fps <= 0) {
        LOG_ERROR(encode, cfg, "open failed reason=bad_config width={} height={} fps={}", config.width, config.height,
                  config.fps);
        return false;
    }
    const AVCodec* codec = avcodec_find_encoder_by_name(ENCODER_NAME);
    if (codec == nullptr) {
        LOG_ERROR(encode, cfg, "open failed reason=encoder_not_built encoder={}", ENCODER_NAME);
        return false;
    }
    _context = avcodec_alloc_context3(codec);
    _frame = av_frame_alloc();
    _packet = av_packet_alloc();
    if (_context == nullptr || _frame == nullptr || _packet == nullptr) {
        LOG_ERROR(encode, sys, "open failed reason=out_of_memory");
        close();
        return false;
    }
    _context->width = config.width;
    _context->height = config.height;
    _context->pix_fmt = AV_PIX_FMT_YUV420P;
    // the pts is the capture tick, one tick per picture
    _context->time_base = AVRational{1, config.fps};
    _context->framerate = AVRational{config.fps, 1};
    // 0 lets x264 decide, as in X264Encoder
    _context->thread_count = config.threads;
    // no global header: SPS and PPS stay in the stream, in front of every IDR picture, in Annex B form
    if (!config.preset.empty()) {
        av_opt_set(_context->priv_data, "preset", config.preset.c_str(), 0);
    }
    if (config.zeroLatency) {
        av_opt_set(_context->priv_data, "tune", "zerolatency", 0);
    }
    // a picture asked to be a keyframe becomes an IDR picture: a file may start there
    av_opt_set(_context->priv_data, "forced-idr", "1", 0);

    const int opened = avcodec_open2(_context, codec, nullptr);
    if (opened < 0) {
        char text[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(opened, text, sizeof(text));
        LOG_ERROR(encode, cfg, "open failed reason=encoder_open preset={} error={}", config.preset, text);
        close();
        return false;
    }
    _config = config;
    LOG_INFO(encode, life, "opened encoder={} width={} height={} fps={} preset={} zerolatency={} threads={}",
             get_name(), config.width, config.height, config.fps, config.preset.empty() ? "default" : config.preset,
             config.zeroLatency, config.threads);
    return true;
}

bool FfmpegEncoder::encode(const decoded_picture& picture, uint64_t tick, bool forceKeyframe,
                           std::vector<encoded_packet>& output) {
    if (_context == nullptr) {
        return false;
    }
    const size_t lumaSize = static_cast<size_t>(_config.width) * static_cast<size_t>(_config.height);
    // P3: the picture comes from a source; its size and buffer length are checked before use
    if (picture.width != _config.width || picture.height != _config.height || picture.pixels == nullptr ||
        picture.pixels->size() != lumaSize * 3 / 2) {
        LOG_ERROR(encode, prot, "encode refused reason=picture_mismatch tick={} width={} height={}", tick,
                  picture.width, picture.height);
        return false;
    }

    // the encoder only reads the planes. the frame holds a share of the pixels for as long as the
    // encoder keeps the frame, so nothing is copied here
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast) the C API takes a non-const pointer and only reads
    uint8_t* base = const_cast<uint8_t*>(picture.pixels->data());
    std::unique_ptr<pixel_buffer_t> share = std::make_unique<pixel_buffer_t>(picture.pixels);
    av_frame_unref(_frame);
    _frame->buf[0] =
        av_buffer_create(base, picture.pixels->size(), releasePixels, share.get(), AV_BUFFER_FLAG_READONLY);
    if (_frame->buf[0] == nullptr) {
        LOG_ERROR(encode, sys, "encode failed reason=out_of_memory tick={}", tick);
        return false;
    }
    share.release();  // NOLINT(bugprone-unused-return-value) owned by the buffer from here on
    _frame->format = AV_PIX_FMT_YUV420P;
    _frame->width = _config.width;
    _frame->height = _config.height;
    _frame->data[0] = base;
    _frame->data[1] = base + lumaSize;
    _frame->data[2] = base + lumaSize + lumaSize / 4;
    _frame->linesize[0] = _config.width;
    _frame->linesize[1] = _config.width / 2;
    _frame->linesize[2] = _config.width / 2;
    _frame->pts = static_cast<int64_t>(tick);
    _frame->pict_type = forceKeyframe ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;

    const int sent = avcodec_send_frame(_context, _frame);
    av_frame_unref(_frame);
    if (sent < 0) {
        LOG_ERROR(encode, sys, "encode failed tick={} code={}", tick, sent);
        return false;
    }
    return receivePackets(AVERROR(EAGAIN), output);
}

bool FfmpegEncoder::flush(std::vector<encoded_packet>& output) {
    if (_context == nullptr) {
        return false;
    }
    if (avcodec_send_frame(_context, nullptr) < 0) {
        LOG_ERROR(encode, sys, "flush failed");
        return false;
    }
    return receivePackets(AVERROR_EOF, output);
}

void FfmpegEncoder::close() {
    // each of the three takes a null pointer
    av_packet_free(&_packet);
    av_frame_free(&_frame);
    avcodec_free_context(&_context);
}

bool FfmpegEncoder::receivePackets(int endCode, std::vector<encoded_packet>& output) {
    for (;;) {
        const int received = avcodec_receive_packet(_context, _packet);
        if (received == endCode) {
            return true;
        }
        if (received < 0) {
            LOG_ERROR(encode, sys, "encode failed reason=receive_packet code={}", received);
            return false;
        }
        // P3: what the library hands out is checked before it is copied
        if (_packet->data != nullptr && _packet->size > 0 && _packet->pts >= 0) {
            encoded_packet packet;
            packet.tick = static_cast<uint64_t>(_packet->pts);
            packet.keyframe = (_packet->flags & AV_PKT_FLAG_KEY) != 0;
            packet.data = std::make_shared<const std::vector<uint8_t>>(_packet->data, _packet->data + _packet->size);
            output.push_back(std::move(packet));
        }
        av_packet_unref(_packet);
    }
}
