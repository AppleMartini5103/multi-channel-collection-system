#!/usr/bin/env bash
# Builds the Docker images: base (build environment), then the status server on top of it.
#
#   ./build_docker_linux.sh              base and status server
#   ./build_docker_linux.sh collector    also the collector, which builds x264, FFmpeg and OpenCV
#
# Start and stop afterwards:
#   docker compose --env-file docker/versions.env up -d
#   docker compose --env-file docker/versions.env down
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

# shellcheck source=docker/versions.env
source docker/versions.env
if [ -z "${VERSION:-}" ]; then
    echo "[ERROR] docker/versions.env must set VERSION" >&2
    exit 1
fi

echo "[1/2] collection-system-base:${VERSION}"
docker build -f docker/base.Dockerfile -t "collection-system-base:${VERSION}" .

echo "[2/2] collection-system-server:${VERSION}"
docker build -f docker/server.Dockerfile --build-arg "VERSION=${VERSION}" -t "collection-system-server:${VERSION}" .

if [ "${1:-}" = "collector" ]; then
    echo "[3/3] collection-system-collector:${VERSION}"
    docker build -f docker/collector.Dockerfile --build-arg "VERSION=${VERSION}" -t "collection-system-collector:${VERSION}" .
elif [ -n "${1:-}" ]; then
    echo "[ERROR] unknown argument: $1 (the only one is: collector)" >&2
    exit 1
fi

echo "[OK] images built. start them with: docker compose --env-file docker/versions.env up -d"
