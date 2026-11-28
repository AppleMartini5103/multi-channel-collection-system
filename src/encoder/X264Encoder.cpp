#include "encoder/X264Encoder.h"

#include <cstddef>
#include <cstdint>

#include <memory>

extern "C" {
#include <x264.h>
}

#include "util/log/Logger.h"

namespace {

// appends the access unit x264 just produced. x264 lays the NAL units of one call out back to back,
// so the first payload pointer and the returned size cover all of them
void appendPacket(const x264_nal_t* nals, int frameSize, const x264_picture_t& picture,
                  std::vector<encoded_packet>& output) {
    encoded_packet packet;
    packet.tick = static_cast<uint64_t>(picture.i_pts);
    packet.keyframe = picture.b_keyframe != 0;
    packet.data = std::make_shared<const std::vector<uint8_t>>(nals[0].p_payload, nals[0].p_payload + frameSize);
    output.push_back(std::move(packet));
}

}  // namespace

X264Encoder::X264Encoder()
    : _handle(nullptr) {
}

X264Encoder::~X264Encoder() {
    close();
}

const char* X264Encoder::get_name() const {
    return "x264";
}

bool X264Encoder::open(const encoder_config& config) {
    close();
    if (config.width <= 0 || config.height <= 0 || config.width % 2 != 0 || config.height % 2 != 0 || config.fps <= 0) {
        LOG_ERROR(encode, cfg, "open failed reason=bad_config width={} height={} fps={}", config.width, config.height,
                  config.fps);
        return false;
    }

    x264_param_t param;
    const char* preset = config.preset.empty() ? nullptr : config.preset.c_str();
    const char* tune = config.zeroLatency ? "zerolatency" : nullptr;
    if (x264_param_default_preset(&param, preset, tune) < 0) {
        LOG_ERROR(encode, cfg, "open failed reason=unknown_preset preset={}", config.preset);
        return false;
    }
    param.i_csp = X264_CSP_I420;
    param.i_width = config.width;
    param.i_height = config.height;
    param.i_fps_num = static_cast<uint32_t>(config.fps);
    param.i_fps_den = 1;
    // the pts is the capture tick, one tick per picture
    param.i_timebase_num = 1;
    param.i_timebase_den = static_cast<uint32_t>(config.fps);
    param.i_threads = config.threads > 0 ? config.threads : X264_THREADS_AUTO;
    // SPS and PPS in front of every IDR picture: every segment file decodes on its own
    param.b_repeat_headers = 1;
    param.b_annexb = 1;
    param.i_log_level = X264_LOG_WARNING;

    _handle = x264_encoder_open(&param);
    if (_handle == nullptr) {
        LOG_ERROR(encode, sys, "open failed reason=encoder_open width={} height={}", config.width, config.height);
        return false;
    }
    _config = config;
    LOG_INFO(encode, life, "opened encoder={} width={} height={} fps={} preset={} zerolatency={} threads={}",
             get_name(), config.width, config.height, config.fps, config.preset.empty() ? "default" : config.preset,
             config.zeroLatency, config.threads);
    return true;
}

bool X264Encoder::encode(const decoded_picture& picture, uint64_t tick, bool forceKeyframe,
                         std::vector<encoded_packet>& output) {
    if (_handle == nullptr) {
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

    x264_picture_t input;
    x264_picture_init(&input);
    // x264 only reads the planes; the buffer stays owned by the picture
    uint8_t* base = const_cast<uint8_t*>(picture.pixels->data());
    input.img.i_csp = X264_CSP_I420;
    input.img.i_plane = 3;
    input.img.plane[0] = base;
    input.img.plane[1] = base + lumaSize;
    input.img.plane[2] = base + lumaSize + lumaSize / 4;
    input.img.i_stride[0] = _config.width;
    input.img.i_stride[1] = _config.width / 2;
    input.img.i_stride[2] = _config.width / 2;
    input.i_pts = static_cast<int64_t>(tick);
    input.i_type = forceKeyframe ? X264_TYPE_IDR : X264_TYPE_AUTO;

    x264_nal_t* nals = nullptr;
    int nalCount = 0;
    x264_picture_t encoded;
    const int frameSize = x264_encoder_encode(_handle, &nals, &nalCount, &input, &encoded);
    if (frameSize < 0) {
        LOG_ERROR(encode, sys, "encode failed tick={}", tick);
        return false;
    }
    if (frameSize > 0 && nalCount > 0) {
        appendPacket(nals, frameSize, encoded, output);
    }
    return true;
}

bool X264Encoder::flush(std::vector<encoded_packet>& output) {
    if (_handle == nullptr) {
        return false;
    }
    while (x264_encoder_delayed_frames(_handle) > 0) {
        x264_nal_t* nals = nullptr;
        int nalCount = 0;
        x264_picture_t encoded;
        const int frameSize = x264_encoder_encode(_handle, &nals, &nalCount, nullptr, &encoded);
        if (frameSize < 0) {
            LOG_ERROR(encode, sys, "flush failed");
            return false;
        }
        if (frameSize > 0 && nalCount > 0) {
            appendPacket(nals, frameSize, encoded, output);
        }
    }
    return true;
}

void X264Encoder::close() {
    if (_handle == nullptr) {
        return;
    }
    x264_encoder_close(_handle);
    _handle = nullptr;
}
