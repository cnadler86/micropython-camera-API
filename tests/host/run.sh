#!/bin/bash
# Tests the API on the host (no hardware needed): ./run.sh <path to micropython>
set -e
HOST_DIR=$(dirname "$(realpath "$0")")
ROOT_DIR=${CAMERA_ROOT:-$(realpath "$HOST_DIR/../..")}
MPY_DIR=$(realpath "${1:?Usage: $0 <path to micropython>}")
# Do not name it BUILD: that would also be used by mpy-cross
BUILD_DIR=${BUILD_DIR:-$MPY_DIR/ports/unix/build-camera_host}

MODULE="$BUILD_DIR/usermod/camera_host"
mkdir -p "$MODULE"
ln -sfn "$ROOT_DIR/src" "$MODULE/src"
ln -sfn "$ROOT_DIR/esp32-camera" "$MODULE/esp32-camera"
ln -sfn "$HOST_DIR" "$MODULE/host"
ln -sfn "$HOST_DIR/micropython.mk" "$MODULE/micropython.mk"

make -s -C "$MPY_DIR/mpy-cross" -j"$(nproc)"
make -s -C "$MPY_DIR/ports/unix" submodules
make -s -C "$MPY_DIR/ports/unix" -j"$(nproc)" BUILD="$BUILD_DIR" USER_C_MODULES="$BUILD_DIR/usermod"
MICROPYPATH="$ROOT_DIR/src:.frozen" "$BUILD_DIR/micropython" "$HOST_DIR/host_test.py"
echo "All host tests passed"
