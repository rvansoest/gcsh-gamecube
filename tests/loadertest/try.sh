#!/bin/sh
# ./try.sh "<-DLD_...>" naam  — bouwt loadertest met loader-variant, draait 25 s in Dolphin en maakt een screenshot (scratchpad)
set -e; cd "$(dirname "$0")"
OUT=${OUT:-/tmp}
rm -f *.o *.elf loadertest.dol
if command -v docker >/dev/null 2>&1; then RT=docker; VOL="$PWD/../..:/src"; else RT=podman; VOL="$PWD/../..:/src:Z"; fi
cp "${PAYLOAD:-../../../hifi-gc/hifi-gc.dol}" payload.dol
$RT run --rm -v "$VOL" -w /src/tests/loadertest ghcr.io/extremscorner/libogc2:latest make EXTRA="$1" >/dev/null 2>&1
(timeout 30 flatpak run --filesystem=$PWD org.DolphinEmu.dolphin-emu -b -e $PWD/loadertest.dol >/dev/null 2>&1 &)
sleep 24; spectacle -b -n -f -o "$OUT/dolphin-$2.png" >/dev/null 2>&1; sleep 7; echo "klaar: $OUT/dolphin-$2.png"
