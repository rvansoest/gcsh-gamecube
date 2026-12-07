#!/bin/sh
# ./build.sh [payload.dol]  — bouwt loadertest.dol met de opgegeven DOL (standaard ../../../hifi-gc/hifi-gc.dol) ingebed
set -e
cd "$(dirname "$0")"
cp "${1:-../../../hifi-gc/hifi-gc.dol}" payload.dol
IMAGE=${IMAGE:-ghcr.io/extremscorner/libogc2:latest}
if command -v docker >/dev/null 2>&1; then RT=docker; VOL="$PWD/../..:/src"; else RT=podman; VOL="$PWD/../..:/src:Z"; fi
$RT run --rm -v "$VOL" -w /src/tests/loadertest "$IMAGE" make
