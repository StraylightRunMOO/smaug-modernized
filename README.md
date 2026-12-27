# smaug-modernized

A production-grade modernization of [SMAUG](https://github.com/smaugmuds/_smaug_)
built around four StraylightRunMOO libraries. The legacy poll loop, raw telnet
layer, text area parsing, and malloc/free churn are replaced by a modern core:

| Concern | Legacy SMAUG | This fork |
| --- | --- | --- |
| Game loop | `select()` spin, 250 ms | **suspenders.h** M:N coroutines; zero-CPU idle ("cooling") |
| Telnet | hand-rolled socket code | **telnetty.h** + adapter-local MCCP2 (zlib), NAWS, MSDP/GMCP negotiation |
| Area format | text `.are`, parsed at boot | **DUAF**: compact, versioned, CRC-32C'd binary; optional LZ4 |
| Legacy loader | `boot_db()` | **libdiku** (primary loader) → `are2duaf` / `are2persist` |
| Allocator | `alloc_mem`/`alloc_perm` | **memento** arenas + thread heap; per-instance regions |
| Scripting | mudprogs (interpreted) | Embedded **Lua 5.4** VM, sandboxed, instruction-capped |
| Objects | C commands + mudprogs | **MEEP** composition graph (`has-a` parts); optional Pigeon |
| Cold start | seconds of text parsing | **~1 ms** instance boot from DUAF snapshot |
| Browser | — | `smaug_wasm` (Emscripten, PROXY_TO_PTHREAD) |

Everything in `src/modern/`, `src/main.c`, `tools/`, `tests/`, `bench/` is
clean under:

```
-std=c11 -pedantic -Wall -Wextra -Werror
-fsanitize=address,undefined          # loop/bench binaries: UBSan only (see docs/INTEGRATION.md)
```

## Quick start

```sh
cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
ctest --test-dir build --output-on-failure

./build/smaug -w examples/world -p 4000
# telnet localhost 4000   →  look / north / say hi / greet / quit
```

First build fetches all dependencies with CMake FetchContent (memento,
suspenders.h, telnetty.h, libdiku, libspatial, Lua 5.4, LZ4, greatest.h).
Two upstream patches are applied automatically
(`cmake/patches/`, see docs/INTEGRATION.md). Offline/pre-populated builds:
`-DFETCHCONTENT_SOURCE_DIR_<NAME>=<path>` per dependency.

Convert your own areas:

```sh
./build/are2duaf limbo.are limbo.duaf --lz4 --script greet=greet.lua
./build/are2persist limbo.are limbo.db
./build/smaug -d limbo.db -p 4000   # telnet localhost 4000, then look / n
```

Browser build (needs emsdk):

```sh
emcmake cmake -B build-wasm -DSMAUG_WASM_PRELOAD=$PWD/examples/world
cmake --build build-wasm -j
python3 tools/serve_coop_coep.py build-wasm 8000
# open http://localhost:8000/smaug_wasm.html
```

## Benchmarks

`./build/sm_bench` (world: 8 areas × 100 rooms/20 mobiles/20 items,
gcc 12, -O2, sandbox VM):

```
B1 area load   :      95 us/area decode (DUAF, zero-parse)
B2 cold start  :    0.87 ms avg, 0.69 ms best (create + boot 8 areas + Lua)
B3 memory      : 411 KiB world arena, 192 B heap live (800 rooms loaded)
B4 loop cycles : 242,380 lines/sec through the coroutine pipeline
```

## Repository layout

```
src/modern/          the modern core (the deliverable)
  sm_alloc.[ch]        memento-backed regions: world arena / frame arena / heap
  sm_duaf.[ch]         DUAF container writer+reader (CRC-32C, LZ4, interning)
  sm_net.[ch]          telnetty adapter: negotiation, line editing, MCCP2
  sm_loop.[ch]         suspenders game loop: listener/conn/pulse coroutines
  sm_lua.[ch]          sandboxed Lua VM + mud.verb registry
  sm_instance.[ch]     instance lifecycle: boot / suspend / wake / run
  sm_legacy_glue.h     alloc_mem/alloc_perm/dispose/str_dup interposition
  sm_diku_impl.c       single TU carrying libdiku's implementation
src/main.c           the `smaug` server binary
src/wasm/sm_wasm.c   Emscripten bridge (smaug_wasm)
tools/are2duaf.c     legacy .are → DUAF converter (libdiku primary loader)
tools/are2persist.c  legacy .are → SQLite MEEP world (rooms + reset instances)
tests/               greatest.h suites + loop smoke (ctest)
bench/sm_bench.c     decode time / cold start / memory / loop throughput
examples/world/      minimal world (real limbo.are + daycare.are as DUAF)
examples/web/        browser terminal (shell.html)
cmake/patches/       upstream fixes applied via FetchContent
docs/                BUILD, DUAF, INTEGRATION, SUSPENSION, WASM
```

## Documentation

- [docs/BUILD.md](docs/BUILD.md) — options, sanitizers, install, pkg-config, offline
- [docs/DUAF.md](docs/DUAF.md) — the DUAF binary format specification
- [docs/INTEGRATION.md](docs/INTEGRATION.md) — integration points + upstream bug audit
- [docs/SUSPENSION.md](docs/SUSPENSION.md) — coroutine cooling + suspend/wake cold starts
- [docs/WASM.md](docs/WASM.md) — browser build and JS bridge

## License

Same as upstream SMAUG (see legacy `LICENSE`); new code under
`src/modern/`, `tools/`, `tests/`, `bench/`, `examples/`, `docs/` is provided
under the same terms as the original SMAUG license.
