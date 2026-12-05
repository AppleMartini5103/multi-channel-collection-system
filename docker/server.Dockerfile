# Status server (assignment 3.6), built on top of the base image.
# The build context is the repository root. VERSION comes from docker/versions.env through
# the caller; there is no default, so that a build without it stops instead of taking an old base.
#
#   build_docker_window.bat            (Windows)
#   ./build_docker_linux.sh            (Linux)
ARG VERSION
FROM collection-system-base:${VERSION} AS build

WORKDIR /work
COPY CMakeLists.txt ./
COPY src ./src
COPY 3rdparty/spdlog ./3rdparty/spdlog
COPY 3rdparty/nlohmann ./3rdparty/nlohmann
COPY 3rdparty/cpp-httplib ./3rdparty/cpp-httplib
COPY 3rdparty/paho.mqtt.c ./3rdparty/paho.mqtt.c
COPY 3rdparty/sqlite ./3rdparty/sqlite

# the server needs none of the video libraries: BUILD_COLLECTOR=OFF leaves them out
RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_COLLECTOR=OFF \
    && cmake --build build --target status_server

# self-check: a build that "succeeds" without the executable must fail here
RUN test -x build/status_server && build/status_server --help

FROM ubuntu:24.04

# libssl3: TLS. tzdata: set TZ (for example TZ=Asia/Seoul) to get local time in received_at
RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        libssl3 \
        tzdata \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --no-create-home server \
    && mkdir /data \
    && chown server /data
COPY --from=build /work/build/status_server /usr/local/bin/status_server

# /data holds the status history when the server is started with --db /data/<file>. a volume
# mounted here keeps it over a new container
USER server
VOLUME /data
EXPOSE 8080
ENTRYPOINT ["status_server"]
CMD ["--port", "8080"]
