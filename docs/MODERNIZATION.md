# Modernization review and validation

## Review stages

Existing uncommitted legacy-bridge work was preserved. Changes remain uncommitted
for review. The stages are separated by concern rather than staging unrelated
existing work into commits:

1. Dependency/build: `cmake/Dependencies.cmake`, refreshed scheduler patch,
   removed telnet patch, CMake offline options and installed headers/archives.
2. Runtime/interfaces: allocator owner recording, single-owner native loop,
   locked input/output queues, generation IDs, owner cancellation, explicit
   shutdown, browser pthread loop, caller updates, converter cleanup, regressions.
3. Measurement: isolated benchmark worlds, exact accepted/processed accounting,
   idle CPU/shutdown measurements. The only later optimization was replacing
   measured periodic stop polling with a capacity-one channel wake.

No DUAF migration or gameplay-internal changes were added. Existing Lua sandbox
restrictions remain in place. Source-level API changes are in INTEGRATION.md.

## Environment and results

Local AArch64 Linux, Clang 22, RelWithDebInfo, same machine and compiler as the
preserved `build/` baseline. Local socket and LSan checks require execution
outside the workspace sandbox. All dependency builds below use explicit offline
source overrides at the pinned revisions. Original `build/` was left intact.

| Configuration/check | Result |
| --- | --- |
| Original baseline | 6/6 tests |
| `build-modern`, legacy ON, poll | 8/8 tests |
| `build-modern-minimal`, legacy/Lua/LZ4 OFF | 7/7 tests |
| `build-modern-asan`, bridge OFF, address+undefined | 5/5 tests, LSan enabled |
| `build-modern-ubsan`, bridge OFF, io_uring build enabled | 7/7 tests; runtime selected poll |
| Emscripten pthread build | HTML/JS/Wasm/data built |
| Chromium headless at localhost:18080 | world boot, look, say, shutdown, rejection after stop passed |
| Browser isolation/console | crossOriginIsolated=true; no page/console errors |
| Installed pkg-config static consumer | compiled, loaded world, initialized Lua, cleaned up |
| Offline reconfigure | passed; already-applied patches recognized |
| Deliberately incompatible patch source | configuration failed with Patch drift |
| ASan converter success and unwritable output | expected success/failure, no leaks |

The io_uring-linked configuration is exercised, but this environment selects
poll at runtime: this host runs Linux 5.15.148-tegra, below the scheduler's
5.19 reliability threshold. A direct ring-initialization probe succeeds, but
upstream deliberately disables that backend on this kernel. It must not be
counted as io_uring execution coverage; the upstream guard was preserved. Native
ASan coroutine exclusions remain because no fiber hooks were found upstream.
Browser validation uses local Playwright because no browser connector is
available. Only desktop Chromium was exercised; other browsers were not tested.

New regressions cover queue full/invalid/shutdown/malloc-failure statuses,
unconsumed queue destruction, bind/listen initialization failure, repeated
init/shutdown without run, concurrent
send/disconnect, slow clients, parked-I/O stop, and generation-based connection
reuse. Existing tests cover DUAF malformed input and legacy gameplay. Added net
checks cover byte-fragmented NAWS/MSDP/GMCP with IAC payloads, byte-exact escaping,
compressed IACs, full repetitive payload comparison, and zlib stream finish.

## Repeated performance measurements

Three consecutive original runs and three final runs on the same machine and
RelWithDebInfo configuration. World: 8 areas of 100 rooms, 20 mobs, 20 items.
Measurements are local observations, not guarantees.

| Measurement | Original (3 runs) | Final (3 runs) |
| --- | --- | --- |
| DUAF decode, us/area | 106.2 / 105.3 / 204.7 | 94.1 / 101.7 / 164.2 |
| Cold-start harness average, ms | 5.58 / 4.16 / 4.39 | 1.19 / 1.25 / 1.57 |
| Best world boot, ms | 0.81 / 0.78 / 0.79 | 0.81 / 0.89 / 0.84 |
| World arena payload | 411 KiB | 411 KiB |
| Instance heap live/peak payload | 192 / 416 B | 192 / 416 B |
| Harness input rate, lines/s | 230228 / 221172 / 238216 | 770382 / 722204 / 562018 |
| Counted lines | 20480, overshoots 20000 target | exactly 20000 accepted and processed |
| Idle process CPU, 1 s sample | not instrumented in original harness | 0.003 / 0.004 / 0.004% |
| Stop/join latency, 60 s pulse | not instrumented in original harness | 0.290 / 0.254 / 0.326 ms |

Decode timing has substantial machine variability; no regression outside that
range was observed. Cold-start average includes create/Lua/destroy; best boot
measures only loading. Heap numbers describe tracked payload, not RSS or header
cost. The owner-recording heap header is larger than before.

Input rates are **not an apples-to-apples pipeline speedup**: the original
producer sleeps after every 512 sends and cannot count accepted lines. The new
producer retries FULL with backoff and stops at exactly the target. The numbers
show complete workloads for each harness, not an isolated optimization claim.
The single-allocation message change removes one malloc/free pair per line.

A matched standalone idle probe was also linked against the preserved original
and final libraries, using the same 250 ms pulse, 100 ms settling period and
one-second CPU sample (three sequential runs each). Original: 0.0471 / 0.0395 /
0.0309% idle process CPU and 154.378 / 152.895 / 153.419 ms stop/join. Final:
0.0301 / 0.0284 / 0.0302% and 0.300 / 0.509 / 0.273 ms. Both runtimes selected
poll on this kernel. Idle CPU remains near zero; owner notification removes the
remaining-pulse delay from foreign stop requests. These small CPU samples have
limited precision and should not be treated as a general CPU-speedup claim.

The first implementation used 10 ms stop polling. Measurements showed
0.413–0.509% idle CPU and 9.10–10.27 ms stop latency. Replacing polling with a
scheduler channel produced the final idle/stop numbers above. No other speculative
hot-path optimizations were made. Temporary benchmark worlds use mkdtemp and are
removed on successful completion, so concurrent benchmark runs are isolated.

## Reproduction

Use the normal commands in BUILD.md with an isolated build directory and the
source overrides listed there. Run `ctest --test-dir <build> --output-on-failure`.
Run `<build>/sm_bench` three times on an otherwise idle machine; retain build
type/compiler/backend when comparing results. The benchmark prints accepted,
processed, full retries, idle process CPU and stop latency. The loop-race test
prints `sm_loop_backend_name()` so linked support and runtime selection can be
distinguished. Current `sm_bench` numbers live in `BENCHMARKS.md`. Pigeon vs Wren lives
on the [Pigeon performance page](https://straylightrunmoo.github.io/Pigeon/performance.html).
Installation consumers must request pkg-config's `--static` flags.
