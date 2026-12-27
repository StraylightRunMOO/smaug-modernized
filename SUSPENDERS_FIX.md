> Historical debugging record. Current pins are suspenders 1.2.2 and memento
> 3.1.1; the allocator-ownership patch remains necessary. Cancellation now runs
> exclusively on the scheduler owner, woken by a control channel. See
> docs/INTEGRATION.md for the current lifecycle and lock contract.

# SUSPENDERS_FIX.md — suspenders hang: root causes and resolution

Status: **RESOLVED locally** (sm_loop.c fix + cmake patch) ·
Upstream recommendations below remain open.
Deps now pinned: suspenders.h **v1.1.0**, memento **v2.2.1**.

## Symptoms (historical)

`tests/loop_smoke` hung on this machine (aarch64, Linux 5.15.148-tegra):
the listener bound, the client connected and exchanged all lines, but the
process never exited. Initially mis-diagnosed as an io_uring-specific lost
wakeup (the poll backend passed 5/5 once, by luck). Both backends were in
fact affected; frequency differed only by timing.

## True root cause #1 — sm_loop.c (ours, fixed)

gdb at hang time showed: main in `pthread_join` (client phase complete),
both workers parked in `poll`/`io_uring_enter` with `timeout=-1`, timer
heap empty, injector/inbox empty, and `active_coroutines == 1` — the
listener coroutine parked in `suspenders_hose_accept`.

`sm_loop_stop()` and `sm_loop_disconnect()` tried to wake parked
coroutines by **closing their hoses**. `suspenders_hose_close()` just
closes the fd; a coroutine already parked in `hose_read`/`hose_accept`
on another worker observes nothing (its poll/io_uring wait is already in
progress), so it never exits and `suspenders_run()` never drains.

**Fix (src/modern/sm_loop.c):** `sm_loop_stop`/`sm_loop_disconnect` now
call `suspenders_cancel()` on the listener and connection coroutines
(`loop->listener_cr` is now tracked). Cancel delivers the wake
cross-worker (inbox) and resumes the parked I/O with an error; each
coroutine's teardown runs normally.

## True root cause #2 — suspenders v1.1.0 × memento v2.2.1 (patched)

After fixing #1, shutdown crashed in `sm_conn_destroy` (UAF).
suspenders v1.1.0 added `memento_init()` to `suspenders_init()` and
`memento_shutdown()` to `suspenders_shutdown()`. `memento_shutdown()` is
**not refcounted** — it destroys every thread heap in the process,
including those backing `sm_region_t`/`sm_heap`, which live past
`sm_loop_run()` (`sm_loop_destroy`, `sm_region_destroy` run after).

**Fix (cmake/patches/suspenders-memento-shutdown.patch):** drop the
`memento_shutdown()` call from `suspenders_shutdown()`. `memento_init()`
is idempotent and stays. The application (`sm_alloc_system_init/shutdown`)
owns the memento lifecycle for the whole process. Applied automatically
by `smaug_fetch_patched(suspenders … v1.1.0 …)`.

## Verification

- `loop_smoke`: 10/10 pass, poll backend **and** io_uring backend.
- Full `ctest`: 5/5 green with `SMAUG_SUSPENDERS_IOURING=ON` (default).
  The io_uring backend no longer needs to be disabled on this kernel.

## Recommendations for upstream (still open)

1. **memento**: make `memento_init`/`memento_shutdown` refcounted, or
   document single-owner semantics loudly.
2. **suspenders**: document that `suspenders_hose_close` does not wake
   coroutines parked in I/O on that hose — cancellation
   (`suspenders_cancel`) is the wake mechanism; consider a convenience
   `suspenders_hose_cancel()`/close-and-wake API, and document the
   memento lifecycle ownership (init but never shutdown, or refcount).
3. Keep the v1.1.0 "io_uring reliability" fixes coming — they made the
   io_uring backend viable on pre-COOP_TASKRUN kernels (5.15 tegra).

## Note on the earlier analysis

The first version of this file blamed a kernel-5.15 io_uring lost
wakeup. That was wrong: the "io_uring-only" appearance came from timing
luck in the poll backend, and the "external telnet unblocks it" effect
came from extra I/O events letting the parked accept coroutine observe
its closed hose. The scheduler evidence (timers empty,
`active_coroutines == 1`, client phase complete) points unambiguously
at the shutdown path.
