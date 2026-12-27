# Integration contracts and pinned-source audit

Dependency metadata and strict patch handling live in `cmake/Dependencies.cmake`.
The full commit pins support `FETCHCONTENT_SOURCE_DIR_<NAME>` overrides. Source
overrides supplied by the caller are trusted; patches are still checked. Configure
fails if patch(1) is missing or neither a forward nor reverse dry-run applies.

| Library | Version | Peeled commit |
| --- | --- | --- |
| memento | 3.1.1 | `5d61027fe061675b2945d6c5ae9a8c465cb16ada` |
| suspenders.h | 1.2.2 | `124539055f0888bccd0171c02b09c754823102a6` |
| Pigeon | 0.5 (untagged master) | `daf0b96aaf20e3ac2a0e83458e373666eb8634ec` |
| swizz.h | 1.1.3 | `11c40768a439a1e8408c36e5a304fd8a9462e021` |
| telnetty.h | 1.2.0 | `6d1ae2082a94e1227e4bab1bf1b922a225865f5d` |
| libdiku | untagged | `9ba03d005244fedc70e89db91e5e2a8bbb16df3e` |
| libspatial | untagged | `bad628109e2140c56f7def687a49a2d10721f8b5` |
| legacy runtime data | existing working revision | `a13b913cec1e7c8c5732f20b799cb609ebad67f6` |

## Allocator ownership

Exactly `sm_alloc.c` defines MEMENTO_IMPLEMENTATION. Heap allocations use the
calling thread's heap and record that heap and the exact allocation size in
`sm_heap_hdr_t`. Every payload remains 64-byte aligned. Frees use the recorded
owner, relying on memento 3.1.1's foreign-free stack. Region accounting is atomic.
World/frame arenas remain single-owner; boot, game execution, and teardown must
be serialized. Destroy only after all callers have quiesced. The allocator is
owned by the application for the process lifetime; join scheduler threads and
free instances/loops before `sm_alloc_system_shutdown()`.

The old per-thread TLS-cache leak observation does not apply to memento 3.1.1:
it parks heaps at thread exit and releases them at process shutdown. Repeated
shutdown is safe. NULL frees are accepted; foreign pointers still violate the
sm_heap contract. Input and pending output use one overflow-checked malloc per
message, so ownership can cross threads independently of region arenas.

## Scheduler and connection ownership

Exactly `sm_loop.c` defines SUSPENDERS_IMPLEMENTATION. Init, run, and system
shutdown must execute on the same thread. `sm_loop_run` no longer implicitly
shuts down the scheduler; call `sm_loop_system_shutdown` on every exit path,
including init-without-run. Repeated shutdown is safe. One native scheduler may
exist process-wide. Worker counts 0 and 1 select one owner; larger values return
-1. Legacy globals, Lua, protocol state and arenas are serialized on that owner.
This is a documented source-level change from the unsafe multi-worker adapter.

Foreign callers may inject, send, request disconnect, stop, or read atomic
stats while the loop is alive. Create/destroy require quiescence. A single
pthread mutex (`gate`) guards input queues, connection registration, pending
output, and close requests. It is never held across callbacks or coroutine
suspension. There is no nested lock order. Foreign callers never dereference
scheduler handles or protocol objects. A capacity-one scheduler channel wakes
the owner for stop/output/close requests; pulse deadlines preserve idle cooling.
The owner cancels parked readers/listeners, waits for reader exit, delivers the
disconnect callback, frees resources, and then makes a slot reusable.

Connection IDs encode generation plus slot. Treat them as opaque; use
`id % SM_LOOP_MAX_CONNS` only for application arrays. Old queued input and stale
send/disconnect handles cannot reach a replacement connection. Slots retire
before handle values can overflow the legacy signed descriptor representation.
Headless injection accepts only connection 0. Input returns OK, INVALID,
SHUTDOWN, FULL, or NOMEM; callers must handle rejection. The queue holds 1024
lines, each at most 8191 bytes. Rejected messages are not transferred.

Input is copied; callers retain ownership of their strings on every status.

Output acceptance is distinct from delivery. Each connection has a 64 KiB
pending-output budget. Disconnect requests reject later sends, drain previously
accepted output with nonblocking writes, and cancel the reader. A write error or
congestion drops the remainder. Stop bypasses output drain and cancels parked
I/O, bounding shutdown independently of pulse duration and client speed. Signal
handlers must only set sig_atomic_t; the server's pulse hook requests stop.

`suspenders_spawn` now honors QoS. The v1.2.2 allocator shutdown call is still
patched out with the refreshed `suspenders-memento-shutdown.patch`. No ASan fiber
hooks were found in the pinned scheduler; coroutine tests remain excluded under
ASan. UBSan covers poll and the io_uring-enabled build; this host falls back
to poll because its kernel is older than upstream's reliability threshold. v1.2.2
adds `suspenders_pump` and a Wasm stub backend, but `spawn` returns `PERM` there
(no C call stack to swap). The browser therefore still uses `sm_loop_wasm.c`, a
pthread/condition-variable headless loop.

## Telnet adapter

Exactly `sm_net.c` defines TELNETTY_IMPLEMENTATION. The v1.2.0 core captures the
SB option byte upstream; the obsolete telnetty patch and payload fallback are
removed. Enable helpers are implemented upstream now, but the adapter retains
its tested local MCCP2 stream and generic MSDP/GMCP subnegotiation hooks.
Application IAC bytes are escaped exactly once before compression. Fragmented
NAWS, escaped SB payloads, MSDP/GMCP, editing and MCCP2 roundtrips are tested.

## libdiku converter

Exactly `sm_diku_impl.c` defines DIKU_PARSER_IMPLEMENTATION and shares the app's
allocator implementation. The raw-line discard leak still exists at the pinned
commit: `libdiku-rawline-leak.patch` remains necessary. `diku_free_area` still
does not free raw arrays; `are2duaf` and `sm_import_free_area` free them on
success and output failure, plus every script allocation. DUAF's pointer/count
validation and binary format are unchanged. `sm_import` walks `resets_raw` to
spawn unique instances (libdiku's `diku_parse_resets` only attaches prototype
pointers). Dependency headers remain SYSTEM includes; upstream CMake files
are populated without adding their tool/test targets.

## legacy SMAUG tree (command/game layer)

**Plug-in:** `src/legacy_shim.c` (in `libsmaug_legacy`), documented in
`docs/LEGACY_BRIDGE.md`. The full SMAUG 2.0 command set runs on the
coroutine loop: `boot_db()` loads the upstream data tree (fetched via
FetchContent, `SMAUG_LEGACY_BRIDGE=ON` default), `interpret()` handles
input, output flows through shim callbacks to `sm_loop_send`.

Key constraints:

- `SMAUGlocale` is pinned to `"en"` by the shim; `fpLOG` must be opened
  before `boot_db` (legacy main did it).
- `boot_db()` must not die in `slot_lookup`: upstream master data is
  self-inconsistent (export.are references skill slot 17, absent from
  skills.dat), fixed by `cmake/patches/smaug-data-skills-slot17.patch`
  (missing `#SKILL` header that truncated the table at 307/325) plus a
  non-fatal `SMAUG_MODERN_BRIDGE` branch in `magic.c:slot_lookup`.
- `close_socket` never frees descriptors mid-command (CON_SHIM_DEAD +
  pulse reaping); `write_to_buffer`/`write_to_descriptor` are the shim's
  only output paths; `display_prompt`/`act`/`make_color_sequence` are
  verbatim smaug.c copies kept 1:1.

## Lua 5.4

**Plug-in:** `sm_lua.[ch]`. `lua_newstate` with a custom allocator routed
through sm_heap (Lua's realloc-style callback supplies `osize`, so no
extra headers). Restricted libraries (base/string/table/math/utf8;
`dofile`/`loadfile`/`require`/`collectgarbage` removed), instruction-count
hook (default 1M per call) — a runaway verb returns `-2` and cannot wedge
the pulse thread.

## greatest.h

Single-header test framework, downloaded at configure time into the
build tree. Note: greatest resets setup/teardown hooks between suites —
register them *inside* each `SUITE` body (see `tests/test_net.c`).

## Composable objects and optional Pigeon

Each instance owns an `sm_objects` graph. Property/verb lookup and explicit
walking share deterministic breadth-first traversal. Native and script verb
bindings use reference-counted versions, so an owner-thread patch can publish
atomically while an executing old binding remains valid. State is separate from
code. Pigeon 0.5 is FetchContent-pinned (`SMAUG_PIGEON`, default ON) from
[StraylightRunMOO/Pigeon](https://github.com/StraylightRunMOO/Pigeon) at
`daf0b96`, with swizz.h v1.1.3. The adapter compiles those VM sources without
their allocator/scheduler implementation TU, adds a guarded build-tree fuel
hook, and retains each VM until its binding is retired. Existing Lua behavior
is unchanged. Local checkouts override via `SMAUG_PIGEON_SOURCE` /
`SMAUG_SWIZZ_SOURCE`.

The opt-in legacy adapter maps existing character/item/room pointers to object
handles and wraps DO_FUN-style commands. It does not change legacy layouts or
intercept arbitrary direct field writes. See `OBJECTS.md` for build flags, API
examples, ownership contracts, permission/persistence limits and migration steps.

## Command schemas and intent binding

Annotated Pigeon static methods can now publish immutable command schemas with
code in one versioned binding. Discovery uses the existing BFS composition
walker, including unannotated overrides. The independent `sm_command` layer
resolves named object/text arguments against an explicit read-only scene,
returns ambiguity candidates, and requires host authorization and current
code/scene versions before invocation. Collections use owned SM_VALUE_OBJECTS
values; earlier positional native/body-style verbs remain supported. See
`COMMANDS.md` for annotation syntax, budgets, target semantics and the boundary
between this parser API and the existing legacy input driver.
