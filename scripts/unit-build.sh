#!/usr/bin/env bash
# Builds the SP-16 application (APP_PLATFORM=sp16, preset unit-armel: armel/softfp NEON, glibc 2.13, Release, no tests)
# in the toolchain container and checks that it needs no glibc symbol newer than 2.13. The binary is
# build/unit-armel/src/app/freesp16 (with debug info); the stripped copy for the stick is
# deliverables/unit-armel/freesp16 (cmake/Deliverables.cmake). Running it needs the unit (or the emulator), not qemu
# alone.
#
#   scripts/unit-build.sh [toolchain image] [-jN]      defaults: sp16-toolchain:v2-gcc13, -j4
set -euo pipefail
image=${1:-sp16-toolchain:v2-gcc13}
jobs=${2:--j4}
root=$(cd "$(dirname "$0")/.." && pwd)
# deck (the hardware, board and OS layer; its toolchain file and glibc check): ../deck next to this checkout, or DECK_DIR.
deck=$(cd "${DECK_DIR:-$root/../deck}" && pwd)
docker run --rm -v "$root":/w -v "$deck":/deck -w /w -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" -e JOBS="$jobs" "$image" sh -ec '
  trap "chown -R \$HOST_UID:\$HOST_GID build/unit-armel deliverables 2>/dev/null || true" EXIT
  # A build folder configured with a toolchain file that is gone (the one before deck) cannot reconfigure: start over.
  tc=$(sed -n "s/^CMAKE_TOOLCHAIN_FILE:FILEPATH=//p" build/unit-armel/CMakeCache.txt 2>/dev/null || true)
  if [ -n "$tc" ] && [ ! -f "$tc" ]; then rm -rf build/unit-armel; fi
  cmake --preset unit-armel >/dev/null
  cmake --build --preset unit-armel -- $JOBS
  sh /deck/toolchains/sp16/check-glibc.sh build/unit-armel/src/app/freesp16
  bash scripts/ci-audit.sh --rt-audit build/unit-armel'
