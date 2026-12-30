# Collector, built on top of the base image.
# The build context is the repository root. VERSION comes from docker/versions.env through
# the caller; there is no default, so that a build without it stops instead of taking an old base.
#
#   build_docker_window.bat collector   (Windows)
#   ./build_docker_linux.sh collector   (Linux)
#
# The image reads video files, network streams and the sensor inputs. A webcam is not passed
# into the container by this file.
ARG VERSION
FROM collection-system-base:${VERSION} AS build

# nasm: assembly of x264 and FFmpeg. pkg-config: FFmpeg finds x264 with it. xz-utils: the FFmpeg
# archive. the same packages a native Linux build needs (docs/usage.md)
RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        nasm \
        pkg-config \
        xz-utils \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /work
# x264, FFmpeg and OpenCV first: this layer is rebuilt only when an archive or the script changes
COPY 3rdparty ./3rdparty
RUN 3rdparty/build_3rdparty.sh

COPY CMakeLists.txt ./
COPY src ./src
# the test sources are named by the build files; only the collector is built here
COPY tests ./tests
RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build --target collector

# self-check: a build that "succeeds" without the executable must fail here
RUN test -x build/collector && build/collector --help

FROM ubuntu:24.04

# libssl3: TLS. tzdata: set TZ (for example TZ=Asia/Seoul) to get local time in the file names,
# the log and the status
RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        libssl3 \
        tzdata \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --no-create-home collector \
    && mkdir /data /config /video \
    && chown collector /data
COPY --from=build /work/build/collector /usr/local/bin/collector

# self-check: every shared library the executable needs is in this image
RUN collector --help

# /config: the configuration file, mounted read-only. /video: the input files, mounted read-only.
# /data: storage.output_dir of the configuration; a volume mounted here keeps the session folders
USER collector
VOLUME /data
WORKDIR /data
ENTRYPOINT ["collector"]
CMD ["--config", "/config/collector.docker.example.json"]
