# Building smaug-modernized

## Requirements

- CMake ≥ 3.14 (3.20+ recommended; 4.x verified)
- C11 compiler: GCC ≥ 10 or Clang ≥ 12
- zlib (system package; Emscripten uses `-sUSE_ZLIB=1`)
- POSIX threads
- `patch(1)` for the two upstream patches (optional but recommended)
- For wasm: Emscripten SDK ≥ 3.1.45

## Native

```sh
cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Targets: `sm_core` (static lib), `smaug`, `are2duaf`, `test_*` + `loop_smoke`
(ctest), `sm_bench`.

## Options

| Option | Default | Meaning |
| --- | --- | --- |
| `SMAUG_DUAF_LZ4` | ON | Per-section LZ4 compression in DUAF (fetches LZ4) |
| `SMAUG_LUA` | ON | Embedded Lua 5.4 + SCRP script sections |
| `SMAUG_BUILD_TESTS` | ON | greatest.h suites + smokes, registered with ctest |
| `SMAUG_BUILD_BENCH` | ON | `sm_bench` benchmark harness |
| `SMAUG_BUILD_TOOLS` | ON | `are2duaf` converter |
| `SMAUG_SUSPENDERS_IOURING` | ON | Use io_uring when liburing is found, else `-DSUSPENDERS_FORCE_POLL` |
| `SMAUG_SANITIZE` | off | `address`, `undefined`, or `address,undefined` |
| `SMAUG_WASM_PRELOAD` | — | World snapshot dir preloaded to `/world` in the wasm build |

## Sanitizer builds

```sh
cmake -B build-asan -DSMAUG_SANITIZE=address,undefined
cmake --build build-asan -j && ctest --test-dir build-asan
```

Under `address`, the coroutine binaries (`loop_smoke`, `sm_bench`) are
skipped automatically: suspenders switches coroutine stacks without ASan
fiber hooks (`__sanitizer_start_switch_fiber`), which false-positives.
Run them with `-DSMAUG_SANITIZE=undefined` — UBSan is fiber-safe here.

## Offline / pre-populated dependencies

Every dependency accepts a source-dir override (FetchContent standard):

```sh
cmake -B build \
  -DFETCHCONTENT_SOURCE_DIR_MEMENTO=/path/to/memento \
  -DFETCHCONTENT_SOURCE_DIR_SUSPENDERS=/path/to/suspenders.h \
  -DFETCHCONTENT_SOURCE_DIR_TELNETTY=/path/to/telnetty.h \
  -DFETCHCONTENT_SOURCE_DIR_LIBDIKU=/path/to/libdiku \
  -DFETCHCONTENT_SOURCE_DIR_LIBSPATIAL=/path/to/libspatial \
  -DFETCHCONTENT_SOURCE_DIR_LUA=/path/to/lua \
  -DFETCHCONTENT_SOURCE_DIR_LZ4=/path/to/lz4-1.10.0
```

## Install + pkg-config

```sh
cmake -B build -DCMAKE_INSTALL_PREFIX=/opt/smaug
cmake --build build -j
cmake --install build
```

Installs `lib/libsm_core.a`, `bin/smaug`, `bin/are2duaf`,
`include/smaug/*.h`, `share/smaug/world/`, and
`lib/pkgconfig/smaug.pc`:

```sh
cc my_driver.c $(pkg-config --cflags --libs /opt/smaug/lib/pkgconfig/smaug.pc)
```

## Emscripten

See [WASM.md](WASM.md).
