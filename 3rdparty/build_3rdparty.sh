#!/usr/bin/env bash
# Builds the third-party libraries that have no CMake build of their own (x264, FFmpeg)
# from the archives committed next to this script.
#
#   Windows: run build_3rdparty_window.bat (it enters the MSVC environment and calls this).
#   Linux:   3rdparty/build_3rdparty.sh
#
# Output: 3rdparty/_install/<platform>/{include,lib}
#
# The build runs in a work directory outside the repository because the make files of
# x264 and FFmpeg do not survive a path that contains spaces.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

X264_NAME=x264-stable-b35605ac
X264_ARCHIVE="$SCRIPT_DIR/x264/$X264_NAME.tar.gz"
FFMPEG_NAME=ffmpeg-8.0.1
FFMPEG_ARCHIVE="$SCRIPT_DIR/ffmpeg/$FFMPEG_NAME.tar.xz"

case "$(uname -s)" in
    MSYS* | MINGW* | CYGWIN*)
        PLATFORM=windows-x64
        WORK_DIR="${THIRD_PARTY_WORK_DIR:-/c/cs3p}"
        ;;
    *)
        PLATFORM=linux-x64
        WORK_DIR="${THIRD_PARTY_WORK_DIR:-/tmp/cs3p}"
        ;;
esac

case "$WORK_DIR" in
    *" "*)
        echo "[ERROR] the work directory must not contain spaces: $WORK_DIR" >&2
        exit 1
        ;;
esac

INSTALL_DIR="$SCRIPT_DIR/_install/$PLATFORM"
PREFIX="$WORK_DIR/prefix"
JOBS="$(nproc 2>/dev/null || echo 4)"

X264_FLAGS=()
FFMPEG_FLAGS=()
if [ "$PLATFORM" = windows-x64 ]; then
    if ! command -v cl >/dev/null 2>&1; then
        echo "[ERROR] cl was not found. Run build_3rdparty_window.bat instead of this script." >&2
        exit 1
    fi
    # MSYS2 ships its own link.exe; the directory of cl must come first so that MSVC's is used
    PATH="$(dirname "$(command -v cl)"):$PATH"
    export PATH
    export CC=cl
    # -MD: same C runtime as the project, which CMake builds with the DLL runtime by default
    X264_FLAGS+=(--extra-cflags=-MD)
    FFMPEG_FLAGS+=(--toolchain=msvc --target-os=win64 --arch=x86_64 --extra-cflags=-MD)
    PREFIX_ARG="$(cygpath -m "$PREFIX")"
else
    X264_FLAGS+=(--enable-pic)
    FFMPEG_FLAGS+=(--enable-pic)
    PREFIX_ARG="$PREFIX"
fi

for required in "$X264_ARCHIVE" "$FFMPEG_ARCHIVE"; do
    if [ ! -f "$required" ]; then
        echo "[ERROR] archive is missing: $required" >&2
        exit 1
    fi
done
for tool in make nasm tar; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "[ERROR] $tool was not found" >&2
        exit 1
    fi
done

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR/src" "$PREFIX"

echo "[1/3] x264 ($X264_NAME)"
tar -xf "$X264_ARCHIVE" -C "$WORK_DIR/src"
(
    cd "$WORK_DIR/src/$X264_NAME"
    ./configure --prefix="$PREFIX_ARG" --enable-static --disable-cli --disable-opencl \
        "${X264_FLAGS[@]}" >"$WORK_DIR/x264-configure.log" 2>&1
    make -j"$JOBS" >"$WORK_DIR/x264-make.log" 2>&1
    make install >"$WORK_DIR/x264-install.log" 2>&1
)

echo "[2/3] FFmpeg ($FFMPEG_NAME)"
tar -xf "$FFMPEG_ARCHIVE" -C "$WORK_DIR/src"
(
    cd "$WORK_DIR/src/$FFMPEG_NAME"
    # only what the file and network video sources need: demux, decode, scale. No encoders,
    # no GPL parts; H.264 encoding goes through x264 directly.
    ./configure --prefix="$PREFIX_ARG" "${FFMPEG_FLAGS[@]}" \
        --enable-static --disable-shared \
        --disable-programs --disable-doc --disable-debug \
        --disable-autodetect --disable-everything \
        --disable-avdevice --disable-avfilter --disable-swresample \
        --enable-network \
        --enable-protocol=file,tcp,udp,rtp,http,hls \
        --enable-demuxer=mov,avi,matroska,mpegts,flv,h264,hevc,rtsp,rtp,sdp,hls \
        --enable-decoder=h264,hevc,mpeg4,mjpeg,mpeg2video,rawvideo \
        --enable-parser=h264,hevc,mpeg4video,mjpeg,mpegvideo \
        --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,extract_extradata \
        >"$WORK_DIR/ffmpeg-configure.log" 2>&1
    make -j"$JOBS" >"$WORK_DIR/ffmpeg-make.log" 2>&1
    make install >"$WORK_DIR/ffmpeg-install.log" 2>&1
)

echo "[3/3] Copying to $INSTALL_DIR"
rm -rf "$INSTALL_DIR"
mkdir -p "$INSTALL_DIR"
cp -r "$PREFIX/include" "$PREFIX/lib" "$INSTALL_DIR/"
rm -rf "$INSTALL_DIR/lib/pkgconfig"

echo "[OK] third-party libraries are in $INSTALL_DIR"
