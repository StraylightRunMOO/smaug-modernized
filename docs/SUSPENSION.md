# Suspension model: cooling, coroutines, cold starts

## Coroutine game loop ("cooling")

Legacy SMAUG spins on `select()` with a 250 ms timeout — the process
burns CPU forever, even with zero players. In this fork the loop is a
set of straight-line coroutines on suspenders' M:N scheduler:

- **listener coroutine** — blocks in `accept`; spawns one connection
  coroutine per client.
- **connection coroutine** — blocking-style `hose_read` → telnetty state
  machine → complete lines into the inbox channel.
- **pulse coroutine** — sleeps one MUD pulse (default 250 ms), resets the
  per-frame arena, drains the inbox, runs the game pulse callback.

When nobody is connected and no input is pending, *every* coroutine
parks (channel waits and hose reads suspend), the scheduler's worker
threads sleep on their condition variables, and the process idles at
~0% CPU. No busy-spin anywhere: this is the "cooling" the legacy loop
could never do.

Per-verb tasks: any heavy command can be spawned as its own coroutine
from the pulse hook and suspended mid-work without stalling the pulse —
the model MOO verbs assume.

## Lambda-style cold starts (suspend / wake)

Two facts combine into fast cold starts:

1. **The world is already binary.** DUAF decode is zero-parse: region
   create → section decode (CRC check, intern, relink) → script compile
   → loop start. Measured: **0.87 ms average** for an 8-area world
   (`sm_bench` B2). Legacy `boot_db()` text parsing is gone from the
   critical path.
2. **`sm_instance_suspend()` re-serializes the live world.** Areas
   mutated at runtime (OLC/builders) are written back to DUAF plus a
   `manifest`, producing a portable snapshot directory:

```c
sm_instance_suspend(inst, "/snap/prod-42");     /* live world → DUAF dir */
/* …process exits, machine freezes, container is recycled… */
sm_instance_t *inst = sm_instance_create(16u<<20, 1u<<20);
sm_instance_wake(inst, "/snap/prod-42");        /* DUAF dir → live world */
```

`wake` is literally the boot fast path (`#define sm_instance_wake
sm_instance_boot_world`) — a snapshot *is* a world directory, with a
manifest pinning the load order. Round-trip fidelity is covered by
`tests/test_instance.c` (rooms, exits relinked, mobiles, scripts).

Scope notes:

- The snapshot is the **world** (areas, resets, scripts). Player files,
  descriptor state, and in-flight coroutines are out of scope for v1 —
  on wake, players relog. That is the lambda model: the function (world
  + code) cold-starts; the connection is re-established per invocation.
- On wasm the snapshot ships inside the binary package via
  `--preload-file dir@/world` and `wake("/world")` is the only boot path.

## Memory model per instance

- **world arena** (bump): everything loaded at boot/wake. No per-object
  headers, no fragmentation, freed in one shot at teardown. Peak RSS for
  800 rooms: ~411 KiB (B3).
- **frame arena** (bump): reset at the top of every pulse; per-tick
  temporaries never touch malloc.
- **heap** (memento thread heap): individually-freed runtime objects
  (connections, Lua VM). 64-byte-aligned payloads, sized-delete contract.

## Current ownership and stop contract

The native adapter uses one scheduler owner. External stop/output/close requests
wake a capacity-one scheduler channel, so no periodic stop polling is needed.
Game pulses retain their configured cadence. Stop discards pending output,
cancels parked I/O, and waits for reader cleanup. Disconnect attempts bounded
nonblocking output drain first. Create/destroy require quiescent callers and
system shutdown is explicit on the init/run thread. See `INTEGRATION.md`.
