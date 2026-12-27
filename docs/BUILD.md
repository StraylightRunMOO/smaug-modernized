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

Targets: `sm_core` (static lib), `smaug`, `are2duaf`, `are2persist`, `test_*` +
`loop_smoke` (ctest), `sm_bench`.

## Options

| Option | Default | Meaning |
| --- | --- | --- |
| `SMAUG_DUAF_LZ4` | ON | Per-section LZ4 compression in DUAF (fetches LZ4) |
| `SMAUG_LUA` | ON | Embedded Lua 5.4 + SCRP script sections |
| `SMAUG_PIGEON` | ON | Embed Pigeon 0.5 (FetchContent; override with `SMAUG_PIGEON_SOURCE`) |
| `SMAUG_PERSIST` | ON | Native SQLite 3.51.1 checkpoints (`sm_persist`); off for wasm |
| `SMAUG_BUILD_TESTS` | ON | greatest.h suites + smokes, registered with ctest |
| `SMAUG_BUILD_BENCH` | ON | `sm_bench` benchmark harness |
| `SMAUG_BUILD_TOOLS` | ON | `are2duaf` and `are2persist` converters |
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
  -DFETCHCONTENT_SOURCE_DIR_PIGEON=/path/to/Pigeon \
  -DFETCHCONTENT_SOURCE_DIR_SWIZZ=/path/to/swizz.h \
  -DFETCHCONTENT_SOURCE_DIR_TELNETTY=/path/to/telnetty.h \
  -DFETCHCONTENT_SOURCE_DIR_LIBDIKU=/path/to/libdiku \
  -DFETCHCONTENT_SOURCE_DIR_LIBSPATIAL=/path/to/libspatial \
  -DFETCHCONTENT_SOURCE_DIR_LUA=/path/to/lua \
  -DFETCHCONTENT_SOURCE_DIR_LZ4=/path/to/lz4-1.10.0 \
  -DFETCHCONTENT_SOURCE_DIR_SQLITE=/path/to/sqlite-amalgamation-3510100
```

## Install + pkg-config

```sh
cmake -B build -DCMAKE_INSTALL_PREFIX=/opt/smaug
cmake --build build -j
cmake --install build
```

Installs `lib/libsm_core.a`, `bin/smaug`, `bin/are2duaf`, `bin/are2persist`,
`include/smaug/*.h`, `share/smaug/world/`, and
`lib/pkgconfig/smaug.pc`:

```sh
cc my_driver.c $(pkg-config --cflags --libs /opt/smaug/lib/pkgconfig/smaug.pc)
```

## Emscripten

See [WASM.md](WASM.md).

## Reproducible modernization builds

The core dependencies and legacy runtime data are pinned by full commits
in `cmake/Dependencies.cmake`; release versions and the patch audit are in
`INTEGRATION.md`. Fetches use full Git histories so commit pins work. Lua 5.4.7,
LZ4 1.10.0, and greatest remain at their existing versions/workflow.

For offline builds provide `FETCHCONTENT_SOURCE_DIR_MEMENTO`, `SUSPENDERS`,
`PIGEON`, `SWIZZ`, `TELNETTY`, `LIBDIKU`, `LIBSPATIAL`, `LUA`, `LZ4`, `SQLITE`,
and (with the bridge enabled) `SMAUG_DATA` using the full `FETCHCONTENT_SOURCE_DIR_`
prefix for each. Set
`SMAUG_GREATEST_INCLUDE_DIR` to a directory containing greatest.h. Configuration
recognizes already-applied patches and rejects patch drift. Do not use stale
pre-upgrade sources as overrides.

Native game loops use one owner: `sm_loop_system_init(0)` and `(1)` are valid;
larger counts fail. Init/run/shutdown belong to one thread. Shutdown is explicit
and idempotent, including before run. Never destroy a loop while foreign calls
or callbacks can still access it. `sm_instance_run` retains its loop until
instance destruction. Native signal handlers set a sig_atomic_t flag rather
than calling synchronization APIs.

Installed static consumers use `pkg-config --cflags --libs --static smaug`.
Installation includes the dependency headers referenced by public headers and
optional Lua/LZ4 archives. The pkg-config prefix is relocatable.

See `MODERNIZATION.md` for validation results and `BENCHMARKS.md` for the
current `sm_bench` and Pigeon-vs-Wren timing sheet.

## VM comparison (Pigeon / Wren / Lua)

```sh
./bench/setup_vm_compare.sh
python3 bench/run_vm_compare.py \
  --pigeon-test /tmp/vm-bench/pigeon-rel/bin/pigeon_test \
  --wren-test /tmp/vm-bench/wren/bin/wren_test \
  --pigeon-src /path/to/Pigeon \
  --wren-src /tmp/vm-bench/wren \
  --trials 10 --markdown /tmp/vm-bench/vm.md
```

Both VMs build at `-O2 -DNDEBUG`. Ten trials, best time kept. This host's
published sheet is poll-only (Linux 5.15); regenerate on a kernel that
selects io_uring before quoting loop throughput as an io_uring number.

## Pigeon object verbs

`SMAUG_PIGEON` (default ON) FetchContents Pigeon 0.5 (`daf0b96`) and swizz.h
v1.1.3. Override with `SMAUG_PIGEON_SOURCE` / `SMAUG_SWIZZ_SOURCE` or
`FETCHCONTENT_SOURCE_DIR_PIGEON` / `FETCHCONTENT_SOURCE_DIR_SWIZZ`.
`-DSMAUG_PIGEON=OFF` keeps the composition/property/native-verb API and skips
the VM. See `OBJECTS.md` for BFS lookup, hot patching, lifetime rules, fuel
limits and the custom legacy-command migration shim.
