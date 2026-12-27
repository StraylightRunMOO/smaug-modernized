#!/usr/bin/env bash
# Build Release Pigeon and current Wren for bench/run_vm_compare.py.
#
# Wren's stock Linux makefile passes -m64, which is x86-only. This script
# strips that flag so the 64-bit release config builds on aarch64 too.
set -euo pipefail

ROOT="${VM_BENCH_ROOT:-/tmp/vm-bench}"
HERE="$(cd "$(dirname "$0")" && pwd)"
# bench/ -> smaug-modernized -> smaug -> Projects/Pigeon (sibling of smaug/)
PIGEON_SRC="${PIGEON_SRC:-$(cd "$HERE/../../.." && pwd)/Pigeon}"
if [[ ! -d "$PIGEON_SRC" ]]; then
  PIGEON_SRC="${PIGEON_SRC_FALLBACK:-/home/damus/Projects/Pigeon}"
fi
CC="${CC:-clang-22}"
CFLAGS_RELEASE="${CFLAGS_RELEASE:--O2 -DNDEBUG}"
JOBS="${JOBS:-$(nproc)}"

mkdir -p "$ROOT"

if [[ ! -d "$ROOT/wren/.git" ]]; then
  git clone --depth 1 https://github.com/wren-lang/wren.git "$ROOT/wren"
fi
# Drop the x86-only -m64 so release_64bit links on aarch64.
sed -i 's/ -m64 / /g; s/-m64 //g' "$ROOT/wren/projects/make/"*.make
make -C "$ROOT/wren/projects/make" config=release_64bit CC="$CC" wren_test -j"$JOBS"

cmake -B "$ROOT/pigeon-rel" -S "$PIGEON_SRC" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER="$CC" \
  -DCMAKE_C_FLAGS_RELEASE="$CFLAGS_RELEASE"
cmake --build "$ROOT/pigeon-rel" -j"$JOBS"

echo
echo "pigeon_test: $ROOT/pigeon-rel/bin/pigeon_test"
echo "wren_test:   $ROOT/wren/bin/wren_test"
echo "wren HEAD:   $(git -C "$ROOT/wren" rev-parse HEAD)"
echo "pigeon HEAD: $(git -C "$PIGEON_SRC" rev-parse HEAD)"
