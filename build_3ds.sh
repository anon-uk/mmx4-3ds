#!/usr/bin/env bash
set -euo pipefail

VERSION="${1:-us}"
if [[ ! "$VERSION" =~ ^(us|jp|eu)$ ]]; then
    echo "Usage: $0 [us|jp|eu]" >&2
    exit 1
fi

BUILD_DIR="build-3ds-${VERSION}"

if [[ -n "${DEVKITPRO:-}" && -f "${DEVKITPRO}/cmake/3DS.cmake" ]]; then
    cmake -S . -B "${BUILD_DIR}" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="${DEVKITPRO}/cmake/3DS.cmake" \
        -DCMAKE_BUILD_TYPE=Release \
        -DMMX4_PC_VERSION="${VERSION}"
    cmake --build "${BUILD_DIR}" -j"$(nproc)"
else
    docker run --rm -u "$(id -u):$(id -g)" -v "$PWD:/work" -w /work \
        devkitpro/devkitarm:latest bash -c "
            cmake -S . -B '${BUILD_DIR}' -G Ninja \
                -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/3DS.cmake \
                -DCMAKE_BUILD_TYPE=Release \
                -DMMX4_PC_VERSION='${VERSION}' &&
            cmake --build '${BUILD_DIR}' -j\$(nproc)
        "
fi

echo ""
echo "Built: ${BUILD_DIR}/mmx4_3ds.3dsx"
