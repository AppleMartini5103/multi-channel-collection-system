# Build environment shared by the images of this project.
#
#   build_docker_window.bat (Windows) or ./build_docker_linux.sh (Linux)
FROM ubuntu:24.04

RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential \
        cmake \
        libssl-dev \
        ninja-build \
    && rm -rf /var/lib/apt/lists/*
