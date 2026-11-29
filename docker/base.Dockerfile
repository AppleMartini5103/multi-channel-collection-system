# Build environment shared by the images of this project.
#
#   docker build -f docker/base.Dockerfile -t collection-system-base .
FROM ubuntu:24.04

RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential \
        cmake \
        ninja-build \
    && rm -rf /var/lib/apt/lists/*
