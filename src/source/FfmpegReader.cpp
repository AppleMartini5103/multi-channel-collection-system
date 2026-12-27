#include "source/FfmpegReader.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include "util/log/Logger.h"

namespace {

// P3: sizes come from the stream. anything outside this range is refused before a buffer is sized.
// the upper bound is 8K UHD; the assignment itself uses 1920x1080
constexpr int MIN_PICTURE_SIDE = 16;
constexpr int MAX_PICTURE_WIDTH = 7680;
constexpr int MAX_PICTURE_HEIGHT = 4320;

std::string describeError(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof(text));
    return std::string(text);
}

bool isValidPictureSize(int width, int height) {
    return width >= MIN_PICTURE_SIDE && height >= MIN_PICTURE_SIDE && width <= MAX_PICTURE_WIDTH &&
           height <= MAX_PICTURE_HEIGHT && width % 2 == 0 && height % 2 == 0;
}

}  // namespace

struct FfmpegReader::state {
    AVFormatContext* format = nullptr;
    AVCodecContext* codec = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    SwsContext* scaler = nullptr;
    int scalerFormat = AV_PIX_FMT_NONE;
    int streamIndex = -1;
    bool draining = false;
    video_source_info info;
    // deadline of the blocking call in progress; checked by FFmpeg through the interrupt callback
    std::chrono::steady_clock::time_point deadline;
    bool hasDeadline = false;

    static int onInterrupt(void* opaque) {
        const state* self = static_cast<const state*>(opaque);
        if (!self->hasDeadline) {
            return 0;
        }
        return std::chrono::steady_clock::now() >= self->deadline ? 1 : 0;
    }

    void armDeadline(std::chrono::milliseconds timeout) {
        hasDeadline = timeout.count() > 0;
        if (hasDeadline) {
            deadline = std::chrono::steady_clock::now() + timeout;
        }
    }

    void release() {
        if (scaler != nullptr) {
            sws_freeContext(scaler);
            scaler = nullptr;
        }
        av_packet_free(&packet);
        av_frame_free(&frame);
        avcodec_free_context(&codec);
        if (format != nullptr) {
            avformat_close_input(&format);
        }
        streamIndex = -1;
        draining = false;
        scalerFormat = AV_PIX_FMT_NONE;
    }
};

FfmpegReader::FfmpegReader(const ffmpeg_reader_config& config)
    : _config(config)
    , _pool(config.idleBufferLimit)
    , _state(nullptr) {
}

buffer_pool_stats FfmpegReader::get_buffer_stats() const {
    return _pool.get_stats();
}

FfmpegReader::~FfmpegReader() {
    close();
}

bool FfmpegReader::open() {
    close();
    std::unique_ptr<state> next = std::make_unique<state>();

    next->format = avformat_alloc_context();
    if (next->format == nullptr) {
        LOG_ERROR(capture, sys, "open failed reason=no_memory url={}", _config.url);
        return false;
    }
    next->format->interrupt_callback.callback = &state::onInterrupt;
    next->format->interrupt_callback.opaque = next.get();

    AVDictionary* options = nullptr;
    for (const auto& [key, value] : _config.options) {
        av_dict_set(&options, key.c_str(), value.c_str(), 0);
    }
    next->armDeadline(_config.openTimeout);
    // on failure avformat_open_input frees the context and sets the pointer to null
    int result = avformat_open_input(&next->format, _config.url.c_str(), nullptr, &options);
    av_dict_free(&options);
    if (result < 0) {
        LOG_ERROR(capture, net, "open failed reason={} url={}", describeError(result), _config.url);
        next->release();
        return false;
    }
    result = avformat_find_stream_info(next->format, nullptr);
    if (result < 0) {
        LOG_ERROR(capture, prot, "open failed reason=no_stream_info detail={} url={}", describeError(result),
                  _config.url);
        next->release();
        return false;
    }

    const AVCodec* decoder = nullptr;
    next->streamIndex = av_find_best_stream(next->format, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
    if (next->streamIndex < 0 || decoder == nullptr) {
        LOG_ERROR(capture, prot, "open failed reason=no_video_stream url={}", _config.url);
        next->release();
        return false;
    }
    const AVStream* stream = next->format->streams[next->streamIndex];

    next->codec = avcodec_alloc_context3(decoder);
    next->frame = av_frame_alloc();
    next->packet = av_packet_alloc();
    if (next->codec == nullptr || next->frame == nullptr || next->packet == nullptr) {
        LOG_ERROR(capture, sys, "open failed reason=no_memory url={}", _config.url);
        next->release();
        return false;
    }
    result = avcodec_parameters_to_context(next->codec, stream->codecpar);
    if (result < 0) {
        LOG_ERROR(capture, prot, "open failed reason=bad_codec_parameters detail={} url={}", describeError(result),
                  _config.url);
        next->release();
        return false;
    }
    next->codec->thread_count = _config.decoderThreads > 0 ? _config.decoderThreads : 1;
    result = avcodec_open2(next->codec, decoder, nullptr);
    if (result < 0) {
        LOG_ERROR(capture, prot, "open failed reason=decoder_open detail={} url={}", describeError(result),
                  _config.url);
        next->release();
        return false;
    }
    if (!isValidPictureSize(next->codec->width, next->codec->height)) {
        LOG_ERROR(capture, prot, "open failed reason=picture_size width={} height={} url={}", next->codec->width,
                  next->codec->height, _config.url);
        next->release();
        return false;
    }

    next->info.width = next->codec->width;
    next->info.height = next->codec->height;
    const AVRational rate = stream->avg_frame_rate;
    next->info.nominalFps = rate.den > 0 ? static_cast<double>(rate.num) / rate.den : 0.0;
    next->hasDeadline = false;

    LOG_INFO(capture, life, "opened url={} codec={} width={} height={} fps={:.3f} threads={}", _config.url,
             decoder->name, next->info.width, next->info.height, next->info.nominalFps, next->codec->thread_count);
    _state = std::move(next);
    return true;
}

std::optional<video_source_info> FfmpegReader::get_info() const {
    if (_state == nullptr) {
        return std::nullopt;
    }
    return _state->info;
}

video_read_result FfmpegReader::read() {
    video_read_result output;
    if (_state == nullptr) {
        return output;
    }
    state& self = *_state;

    for (;;) {
        int result = avcodec_receive_frame(self.codec, self.frame);
        if (result == 0) {
            break;
        }
        if (result == AVERROR_EOF) {
            output.status = video_read_status::end_of_stream;
            return output;
        }
        if (result != AVERROR(EAGAIN)) {
            LOG_ERROR(capture, prot, "decode failed detail={} url={}", describeError(result), _config.url);
            return output;
        }

        // the decoder wants more input
        self.armDeadline(_config.readTimeout);
        result = av_read_frame(self.format, self.packet);
        self.hasDeadline = false;
        if (result == AVERROR_EOF) {
            if (!self.draining) {
                self.draining = true;
                avcodec_send_packet(self.codec, nullptr);
            }
            continue;
        }
        if (result < 0) {
            LOG_ERROR(capture, net, "read failed detail={} url={}", describeError(result), _config.url);
            return output;
        }
        if (self.packet->stream_index == self.streamIndex) {
            result = avcodec_send_packet(self.codec, self.packet);
            if (result < 0 && result != AVERROR(EAGAIN)) {
                // a damaged packet is dropped and counted by the log; decoding goes on
                LOG_WARN(capture, prot, "packet dropped detail={} url={}", describeError(result), _config.url);
            }
        }
        av_packet_unref(self.packet);
    }
    // design 4.1: the earliest moment this program has the picture
    output.arrival = capture_clock_t::now();

    const int width = self.frame->width;
    const int height = self.frame->height;
    if (width != self.info.width || height != self.info.height) {
        // P3: the size may change mid-stream; the stages downstream were sized for the first one
        LOG_ERROR(capture, prot, "picture size changed width={} height={} url={}", width, height, _config.url);
        av_frame_unref(self.frame);
        return output;
    }

    const size_t lumaSize = static_cast<size_t>(width) * static_cast<size_t>(height);
    // design 4.18: a buffer that came back is used again. its planes are written below
    std::shared_ptr<std::vector<uint8_t>> pixels = _pool.acquire(lumaSize * 3 / 2);
    uint8_t* planes[4] = {pixels->data(), pixels->data() + lumaSize, pixels->data() + lumaSize + lumaSize / 4, nullptr};
    int strides[4] = {width, width / 2, width / 2, 0};

    const int format = self.frame->format;
    if (format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P) {
        av_image_copy(planes, strides, const_cast<const uint8_t**>(self.frame->data), self.frame->linesize,
                      AV_PIX_FMT_YUV420P, width, height);
    } else {
        if (self.scaler == nullptr || self.scalerFormat != format) {
            if (self.scaler != nullptr) {
                sws_freeContext(self.scaler);
            }
            self.scaler = sws_getContext(width, height, static_cast<AVPixelFormat>(format), width, height,
                                         AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
            self.scalerFormat = format;
        }
        if (self.scaler == nullptr) {
            LOG_ERROR(capture, prot, "convert failed reason=unsupported_pixel_format format={} url={}", format,
                      _config.url);
            av_frame_unref(self.frame);
            return output;
        }
        sws_scale(self.scaler, self.frame->data, self.frame->linesize, 0, height, planes, strides);
    }
    av_frame_unref(self.frame);

    output.status = video_read_status::ok;
    output.picture.width = width;
    output.picture.height = height;
    output.picture.pixels = std::move(pixels);
    return output;
}

bool FfmpegReader::rewind() {
    if (_state == nullptr) {
        return false;
    }
    const int result = av_seek_frame(_state->format, _state->streamIndex, 0, AVSEEK_FLAG_BACKWARD);
    if (result < 0) {
        LOG_WARN(capture, prot, "rewind failed detail={} url={}", describeError(result), _config.url);
        return false;
    }
    avcodec_flush_buffers(_state->codec);
    _state->draining = false;
    return true;
}

void FfmpegReader::close() {
    if (_state == nullptr) {
        return;
    }
    _state->release();
    _state.reset();
}
