# Status server (assignment 3.6). Build the base image first.
#
#   docker build -f docker/base.Dockerfile -t collection-system-base .
#   docker build -f docker/server.Dockerfile -t collection-system-server .
#   docker run --rm -p 8080:8080 collection-system-server
ARG BASE_IMAGE=collection-system-base
FROM ${BASE_IMAGE} AS build

WORKDIR /work
COPY CMakeLists.txt ./
COPY src ./src
COPY 3rdparty/spdlog ./3rdparty/spdlog
COPY 3rdparty/nlohmann ./3rdparty/nlohmann
COPY 3rdparty/cpp-httplib ./3rdparty/cpp-httplib

# the server needs none of the video libraries: BUILD_COLLECTOR=OFF leaves them out
RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_COLLECTOR=OFF \
    && cmake --build build --target status_server

FROM ubuntu:24.04

RUN useradd --system --no-create-home server
COPY --from=build /work/build/status_server /usr/local/bin/status_server

USER server
EXPOSE 8080
ENTRYPOINT ["status_server"]
CMD ["--port", "8080"]
