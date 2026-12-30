#!/usr/bin/env bash
# TSan needs its own objects and runtime, separate from ASan and release.
set -euo pipefail
cd "$(dirname "$0")/../.."
out="$PWD/build/gc-sanitizers/tsan"
mkdir -p "$out"
make -C build/project/gmake/linux/test_gc_refactor -j"${JOBS:-2}" config=release_x64 \
    OBJDIR="$out/obj" TARGETDIR="$out" TARGET="$out/test" \
    CXXFLAGS="-fsanitize=thread -g1 -fno-omit-frame-pointer" LDFLAGS="-fsanitize=thread -no-pie"
TSAN_OPTIONS=halt_on_error=1 "$out/test"
