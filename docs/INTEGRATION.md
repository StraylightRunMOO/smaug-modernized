# Integration points + upstream audit

Four StraylightRunMOO libraries (plus libspatial, Lua, LZ4, zlib,
greatest.h) are integrated. This document records *where* each one plugs
in, the non-obvious contract each imposes, and the upstream defects we
found and how each is handled (patch file, adapter workaround, or
documented constraint).

## memento (allocator)

**Plug-in:** `sm_alloc.[ch]`. Exactly one TU defines
`MEMENTO_IMPLEMENTATION` (`sm_alloc.c`); libdiku's impl TU
(`sm_diku_impl.c`) deliberately does *not* — one memento implementation
per link.

Contract notes:

- `memento_thread_heap_free()` needs the allocation size; sm_heap blocks
  carry a 32-byte header and are **64-byte aligned** (suspenders'
  sync primitives require cache-line alignment — see below).
- `sm_heap_free` is a *sized-delete-style* contract: NULL or a live
  sm_heap pointer only. There is intentionally **no foreign-pointer
  fallback** — probing a header in front of a malloc pointer is UB
  (unmapped / ASan redzone) and was caught by the test suite.
- Cross-thread allocations must not flow through sm_heap: the region
  heap has a single-threaded owner. The loop's input inbox (producer:
  conn coroutine or any foreign thread; consumer: pulse coroutine) uses
  plain malloc/free for exactly this reason (`inmsg_make` in sm_loop.c).
- **Known upstream behavior:** memento's per-thread TLS heap
  (`memento_thread_heap_get`) is a process-lifetime cache with no
  thread-exit hook. LSan reports a one-time ~2.4 KB "leak" per
  memento-using thread. It does not grow; we document rather than patch.

## suspenders.h (coroutine scheduler)

**Plug-in:** `sm_loop.[ch]` — listener / connection / pulse coroutines
replace `select()`. Cooling: with no connections and no input, every
coroutine parks and the process idles at ~0% CPU.

Contract notes (all discovered the hard way):

- **Thread affinity:** runtime state is TLS. `sm_loop_system_init`,
  `sm_loop_run`, and the internal `suspenders_shutdown` must run on the
  *same* thread. `sm_loop_create/destroy/send/stop/inject_line` are
  thread-safe.
- **Never call `suspenders_shutdown()` from inside a coroutine** — it
  destroys the running coroutine's own stack (segfault). Our stop path
  only sets a flag and closes hoses; coroutines exit; `suspenders_run()`
  returns; *then* the run thread shuts down.
- `suspenders_spawn` ignores its QoS argument upstream; use
  `suspenders_boost(suspenders_self(), …)` inside the coroutine instead.
- **io_uring** is the default backend on Linux; without liburing the
  build defines `SUSPENDERS_FORCE_POLL` (CMake auto-detects,
  `SMAUG_SUSPENDERS_IOURING`).
- `suspenders_mutex_t`/hoses need 64-byte-aligned storage — sm_heap
  payloads are 64-aligned for this reason.
- **ASan incompatible:** suspenders switches coroutine stacks without
  `__sanitizer_start_switch_fiber`, so ASan false-positives stack
  overflows. Loop binaries are built/runnable with UBSan only (CMake
  skips them when `SMAUG_SANITIZE` contains `address`).

## telnetty.h (telnet protocol)

**Plug-in:** `sm_net.[ch]`. Only the core (IAC state machine,
negotiation events, buffering) is used; MCCP2 and the MSDP/GMCP WILLs
are adapter-local.

Upstream defects found:

1. **SB option byte never captured** (patched).
   On `IAC SB`, telnetty enters `TELNETTY_STATE_SUBNEG` without consuming
   the option byte: `sub.option` stays stale (0) and the option byte
   lands in the SB payload. NAWS/MSDP/GMCP subnegotiation is unusable
   as shipped. Fix: `cmake/patches/telnetty-sb-option.patch` adds a
   `TELNETTY_STATE_SUBNEG_OPTION` state, applied automatically by
   FetchContent. `sm_net.c` keeps a defensive fallback for unpatched
   trees (`opt == 0 && payload[0]`).
2. **Leaky enable-stubs** (worked around).
   `telnetty_enable_msdp/gmcp/mccp2` allocate per-option data and never
   register it into the context ("In full implementation…" comments);
   the MCCP2 send path can never reach its stream. We do not call them:
   the adapter emits raw WILLs and runs its own zlib deflate stream
   (`sm_mccp_t` in sm_net.c).
3. **`telnetty_msdp_send_variable`** is declared `static` but never
   defined (breaks `-Werror` builds that reference it). Vendored headers
   are wrapped in a pragma shield; not referenced by our code.
4. MCCP2 start marker correctness: `telnetty_send` IAC-escapes its
   payload, so the 5-byte `IAC SB 86 IAC SE` marker is written directly
   to the transport *before* the deflate stream activates — otherwise
   the marker itself gets compressed or escaped (both observed).

## libdiku (legacy area loader)

**Plug-in:** `tools/are2duaf.c` (conversion) + `sm_diku_impl.c` (one TU
with `DIKU_PARSER_IMPLEMENTATION`). libdiku is the **primary loader**
for legacy text formats; DUAF is the runtime format.

Upstream defects found:

1. **Raw-line array leak** (patched).
   Unknown sections hit
   `area->extra_section_count++; diku_fmt_store_raw(lex, arena, &(int){0});`
   — the malloc'd line array is discarded (leak) *and* the count no
   longer matches the `extra_sections` pointer (NULL). Fix:
   `cmake/patches/libdiku-rawline-leak.patch` frees the array.
   Additionally, all DUAF writers clamp counts to 0 when the matching
   array pointer is NULL (defense in depth for unpatched trees).
2. **`diku_free_area` is incomplete:** it releases the parse arena and
   vnum hash but not the malloc'd `helps_raw/resets_raw/shops_raw/
   specials_raw/objfuns_raw` arrays. `are2duaf` frees them explicitly.
3. **Upstream CMake mis-uses `CMAKE_SOURCE_DIR`** (memento target) and
   builds tools/tests unconditionally — we FetchContent-populate only
   and define clean interface targets ourselves.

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
