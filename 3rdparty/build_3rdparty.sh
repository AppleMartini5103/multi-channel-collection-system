#!/usr/bin/env bash
# Builds the third-party libraries that are not built together with the project (x264, FFmpeg,
# OpenCV) from the archives committed next to this script.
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
OPENCV_NAME=opencv-4.14.0
OPENCV_ARCHIVE="$SCRIPT_DIR/opencv/$OPENCV_NAME.tar.gz"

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
OPENCV_FLAGS=()
OPENCV_JPEG=OFF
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
    WORK_ARG="$(cygpath -m "$WORK_DIR")"
    # MSYS2 has a make of its own: name the generator, or CMake picks the wrong one
    OPENCV_FLAGS+=(-G Ninja -DBUILD_WITH_STATIC_CRT=OFF -DWITH_MSMF=ON -DWITH_DSHOW=ON)
else
    X264_FLAGS+=(--enable-pic)
    FFMPEG_FLAGS+=(--enable-pic)
    PREFIX_ARG="$PREFIX"
    WORK_ARG="$WORK_DIR"
    OPENCV_FLAGS+=(-DCMAKE_POSITION_INDEPENDENT_CODE=ON -DWITH_V4L=ON)
    # a V4L2 camera delivers its full size and rate only as Motion-JPEG, which OpenCV decodes with
    # the JPEG library it brings along. Media Foundation on Windows decodes it by itself
    OPENCV_JPEG=ON
fi

for required in "$X264_ARCHIVE" "$FFMPEG_ARCHIVE" "$OPENCV_ARCHIVE"; do
    if [ ! -f "$required" ]; then
        echo "[ERROR] archive is missing: $required" >&2
        exit 1
    fi
done
for tool in make nasm tar cmake pkg-config; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "[ERROR] $tool was not found" >&2
        exit 1
    fi
done

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR/src" "$PREFIX"

echo "[1/4] x264 ($X264_NAME)"
tar -xf "$X264_ARCHIVE" -C "$WORK_DIR/src"
# the committed x264 archive holds its text files with CRLF line ends. MSYS2 runs them as they
# are; a Linux shell does not find "/bin/bash\r", and make trips over the same in the make files
if [ "$PLATFORM" = linux-x64 ]; then
    grep -rlI $'\r' "$WORK_DIR/src/$X264_NAME" | xargs -r sed -i 's/\r$//'
fi
(
    cd "$WORK_DIR/src/$X264_NAME"
    ./configure --prefix="$PREFIX_ARG" --enable-static --disable-cli --disable-opencl \
        "${X264_FLAGS[@]}" >"$WORK_DIR/x264-configure.log" 2>&1
    make -j"$JOBS" >"$WORK_DIR/x264-make.log" 2>&1
    make install >"$WORK_DIR/x264-install.log" 2>&1
)

echo "[2/4] FFmpeg ($FFMPEG_NAME)"
tar -xf "$FFMPEG_ARCHIVE" -C "$WORK_DIR/src"
(
    cd "$WORK_DIR/src/$FFMPEG_NAME"
    # only what the file and network video sources need (demux, decode, scale) and one encoder:
    # libx264, the x264 built above, for the encoder variant encoder.backend "ffmpeg". libx264
    # makes this build of FFmpeg GPL; the collector links x264 directly and is GPL either way.
    # FFmpeg finds x264 through its pkg-config file in the prefix
    if [ "$PLATFORM" = windows-x64 ]; then
        # the file says -lx264, which the MSVC linker reads as x264.lib; x264 installs libx264.lib
        cp "$PREFIX/lib/libx264.lib" "$PREFIX/lib/x264.lib"
    fi
    PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig" ./configure --prefix="$PREFIX_ARG" "${FFMPEG_FLAGS[@]}" \
        --pkg-config-flags=--static \
        --enable-gpl --enable-libx264 \
        --enable-static --disable-shared \
        --disable-programs --disable-doc --disable-debug \
        --disable-autodetect --disable-everything \
        --disable-avdevice --disable-avfilter --disable-swresample \
        --enable-network \
        --enable-protocol=file,tcp,udp,rtp,http,hls \
        --enable-demuxer=mov,avi,matroska,mpegts,flv,h264,hevc,rtsp,rtp,sdp,hls \
        --enable-decoder=h264,hevc,mpeg4,mjpeg,mpeg2video,rawvideo \
        --enable-encoder=libx264 \
        --enable-parser=h264,hevc,mpeg4video,mjpeg,mpegvideo \
        --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,extract_extradata \
        >"$WORK_DIR/ffmpeg-configure.log" 2>&1
    make -j"$JOBS" >"$WORK_DIR/ffmpeg-make.log" 2>&1
    make install >"$WORK_DIR/ffmpeg-install.log" 2>&1
)
rm -f "$PREFIX/lib/x264.lib"

echo "[3/4] OpenCV ($OPENCV_NAME)"
tar -xf "$OPENCV_ARCHIVE" -C "$WORK_DIR/src"
# only what the webcam source needs: the camera backends and the colour conversion. no codecs,
# no GUI, and nothing that is downloaded during the build
cmake -S "$WORK_ARG/src/$OPENCV_NAME" -B "$WORK_ARG/opencv-build" "${OPENCV_FLAGS[@]}" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$WORK_ARG/opencv-prefix" \
    -DBUILD_LIST=core,imgproc,videoio -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_TESTS=OFF -DBUILD_PERF_TESTS=OFF -DBUILD_EXAMPLES=OFF -DBUILD_opencv_apps=OFF \
    -DBUILD_JAVA=OFF -DBUILD_opencv_python3=OFF -DBUILD_opencv_python2=OFF -DBUILD_DOCS=OFF \
    -DWITH_FFMPEG=OFF -DWITH_GSTREAMER=OFF -DWITH_IPP=OFF -DWITH_ITT=OFF -DWITH_OPENCL=OFF \
    -DWITH_EIGEN=OFF -DWITH_PROTOBUF=OFF -DWITH_JPEG="$OPENCV_JPEG" -DBUILD_JPEG="$OPENCV_JPEG" -DWITH_PNG=OFF -DWITH_TIFF=OFF \
    -DWITH_WEBP=OFF -DWITH_OPENEXR=OFF -DWITH_OPENJPEG=OFF -DWITH_JASPER=OFF -DWITH_ADE=OFF \
    -DWITH_QUIRC=OFF -DWITH_LAPACK=OFF -DWITH_1394=OFF -DWITH_VTK=OFF -DWITH_WIN32UI=OFF \
    -DWITH_GTK=OFF -DWITH_QT=OFF -DWITH_OBSENSOR=OFF -DWITH_FLATBUFFERS=OFF -DWITH_IMGCODEC_HDR=OFF \
    -DBUILD_ZLIB=ON -DOPENCV_GENERATE_PKGCONFIG=OFF -DCV_TRACE=OFF \
    >"$WORK_DIR/opencv-configure.log" 2>&1
cmake --build "$WORK_ARG/opencv-build" --parallel "$JOBS" >"$WORK_DIR/opencv-build.log" 2>&1
cmake --install "$WORK_ARG/opencv-build" >"$WORK_DIR/opencv-install.log" 2>&1
# OpenCV installs into a layout of its own that differs per platform: bring the headers and the
# static libraries to where the project looks for them
if [ "$PLATFORM" = windows-x64 ]; then
    cp -r "$WORK_DIR/opencv-prefix/include/opencv2" "$PREFIX/include/"
    cp "$WORK_DIR"/opencv-prefix/x64/vc*/staticlib/*.lib "$PREFIX/lib/"
else
    cp -r "$WORK_DIR/opencv-prefix/include/opencv4/opencv2" "$PREFIX/include/"
    cp "$WORK_DIR"/opencv-prefix/lib/libopencv_*.a "$PREFIX/lib/"
    cp "$WORK_DIR"/opencv-prefix/lib/opencv4/3rdparty/*.a "$PREFIX/lib/"
fi

echo "[4/4] Copying to $INSTALL_DIR"
rm -rf "$INSTALL_DIR"
mkdir -p "$INSTALL_DIR"
cp -r "$PREFIX/include" "$PREFIX/lib" "$INSTALL_DIR/"
rm -rf "$INSTALL_DIR/lib/pkgconfig"

echo "[OK] third-party libraries are in $INSTALL_DIR"
