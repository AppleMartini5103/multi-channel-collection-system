#pragma once

// how a new file starts at a segment boundary
enum class segment_cut_mode {
    force_keyframe,  // the new file starts at a keyframe, so it decodes on its own
    plain_cut        // the stream is cut at the boundary wherever it falls
};

inline const char* toText(segment_cut_mode mode) {
    switch (mode) {
        case segment_cut_mode::force_keyframe:
            return "force_keyframe";
        case segment_cut_mode::plain_cut:
            return "plain_cut";
        default:
            return "unknown";
    }
}
