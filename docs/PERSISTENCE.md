# Persistence and multi-VM state

## What exists today

- `sm_persist` is an opt-in native SQLite checkpoint (`SMAUG_PERSIST`, default
  ON; off for wasm). It uses the SQLite 3.51.1 amalgamation, WAL, and FULL
  synchronous with one writer connection. Schema version is `SM_PERSIST_SCHEMA_VERSION`.
- Durable IDs are positive int64 values, independent of runtime generation/slot
  handles, and never reused. Restore loads into an **empty** `sm_objects` world,
  remaps durable→runtime, then `sm_game_bind`s stored System/prototype IDs.
- A checkpoint dumps live objects, ordered composition edges, typed properties,
  creator grants, and stored Pigeon package source. Restore reinstalls scripts
  through `sm_pigeon_install_commands` when Pigeon is built. VM heaps, native
  callbacks, connections, fibers, and DUAF areas are not stored.
- `sm_instance_suspend` still writes libdiku areas as DUAF. The legacy bridge
  still owns SMAUG player/world save files for legacy-backed entities.
- `sm_import` instantiates a parsed `area_t` into the object world: every room,
  plus unique NPC and item instances from reset `M`/`O`/`G`/`E`/`P` commands.
  NPCs spawn as open Containers (inventory, no Player flag). Item containers
  use the Container prototype. Cross-area exit targets are skipped. `are2persist`
  is the CLI: `.are` → libdiku → `sm_import` → `sm_persist` SQLite file.
  Walk a checkpoint with `./build/smaug -d examples/world/fragrant.db -p 4000`
  then telnet and use `look`, `n`/`s`/`e`/`w`/`u`/`d`. If bind fails, pick
  another `-p` (port 4000 is often taken by other services).
- This is a whole-world checkpoint, not a per-verb mutation journal. See the
  proposed multi-VM stage below.

## SQLite with one writer

SQLite is a good fit for a single-server embedded world database: transactions,
indexes, constraints, online backup, schema versions and recovery already exist.
Keep DUAF as the portable static area/bootstrap format. Use SQLite for dynamic
objects, typed properties, ordered composition edges, owner/creation metadata,
System registry references, script source and module revision records. Store
source/native binding names and recompile/rebind code on boot; do not serialize
VM pointers, call handles, native contexts or raw VM heaps.

Use one writer connection owned by the state coordinator. WAL can allow
independent readers to continue while the writer commits, but it still permits
only one writer at a time and has checkpoint behavior to manage. A ring buffer
would not remove that serialization. Keep each DB connection and statement on
its assigned thread, even when SQLite is configured for serialized access.
WAL requires cooperating processes on the same machine rather than a network
filesystem. See [SQLite WAL](https://www.sqlite.org/wal.html),
[threading](https://www.sqlite.org/threadsafe.html), and
[appropriate uses](https://www.sqlite.org/whentouse.html).

Use a current, audited SQLite release through an optional native CMake target;
do not silently substitute a stale system library in a release package. The
browser needs its own storage backend (e.g. OPFS/IndexedDB integration and an
explicit durability model); native SQLite filesystem/WAL assumptions must not
be advertised as portable browser persistence.

## Stable identity and records

Allocate a durable positive ID independent of the runtime slot/generation, with
zero representing no object. Keep a database-ID-to-runtime-handle map at boot.
Never persist a legacy address or assume room vnums uniquely identify dynamic
item instances. References in owners, locations, properties and creator lists
must use durable IDs. SQLite INTEGER is signed 64-bit: either limit durable IDs
to positive int64 or define an explicit 8-byte/blob encoding; never cast arbitrary
runtime uint64 handles into signed SQL values.

Suggested versioned tables:

| Record | Essential data |
| --- | --- |
| world metadata | schema version, commit sequence, System ID |
| object | durable ID, object version, owner, location, factory, flags, creation policy |
| composition | owner ID, role, target ID, deterministic edge ordinal |
| property | object ID, property name, value type and typed payload/reference |
| creator grant | factory ID, creator ID, explicit ordinal |
| code/module | target ID, canonical verb ID, source, entry, descriptor, code version |
| commit | sequence, request ID, actor ID, mutation format version, owned batch payload |

Represent object lists as ordered reference rows or a documented versioned
encoding. Preserve attachment ordinals on reload so equal-depth BFS behavior
does not change after restart. Derive contents from location; do not persist an
independently mutable duplicate. Compile and validate all restored code before
publishing a recovered world. Stable module formats and migrations need their
own tests, especially for retired verbs and changed annotation schemas.

## Multi-VM requests and the commit boundary

The existing design already separates canonical state from per-verb VMs, and
all foreign host mutations go through C services. Retain one world owner for the
first multi-VM stage. Each VM uses an immutable snapshot or owned read results;
never share a Pigeon VM heap, object pointer, arena pointer or foreign handle
across workers. Retain the scheduler's existing owner-thread contract.

The future request envelope should contain:

```
request ID, VM/session generation, actor durable ID,
expected object/code versions, ordered typed mutations, deferred effects
```

Mutation examples: set/remove a property, move a set, attach/detach an ordered
part, change creation metadata, create/delete an object, publish code/schema.
Captured actor identity and connection capabilities come from the trusted host;
they are not supplied by arbitrary request payloads. The coordinator validates
permissions, referenced identities, expected versions, containment cycles and
all limits for the whole batch. Per-object versions avoid rejecting unrelated
writes; the existing global scene epoch is a conservative initial guard, not a
complete optimistic concurrency scheme.

A safe commit sequence is:

1. Stage the complete new state and allocate everything needed to publish it.
   Validation or allocation failure leaves the live world unchanged.
2. Begin a SQLite transaction; write affected records, the canonical mutation
   batch, request deduplication key and new commit sequence. Commit durably under
   an explicit synchronous policy.
3. Publish the already-staged state with a no-fail swap, then acknowledge the
   sequence. If the process dies after SQL commit and before publish, replay or
   reload the committed database on restart.
4. Release deferred notifications/network effects only after commit. Network
   delivery itself cannot be rolled back; any durable outbox needs explicit
   at-least-once/idempotence semantics. Never rerun a verb during recovery to
   reconstruct its effects.

Retry a conflicting VM task from a new snapshot or report a conflict; do not
silently apply stale intent. Batches must have a defined read-your-writes model
and explicit per-verb failure behavior. Current `Game.set`/`Game.move` calls are
synchronous immediate mutations, not staged transactions. Adding a journal only
to one setter would leave holes through native setters, composition, extraction
and legacy writes. Migrate all of those boundaries before promising rollback,
replay, or crash consistency for a whole verb.

## Queue choice

A bounded queue is useful for transport and backpressure. Start with the existing
mutex-protected owner inbox design, plus owned payloads, a byte/count budget,
explicit FULL/STOPPED/CONFLICT responses and completion tickets. Never overwrite
unread work. Add an MPSC ring only when measurements show the queue lock matters;
its algorithm, wraparound/generation rules and memory reclamation need dedicated
stress tests. A ring is neither durable storage nor a transaction validator.

Keep request submission separate from committed-change publication. Consumers
that miss a bounded committed-change window must request a snapshot or replay
from SQLite, not continue from incomplete state. Include sequence/schema versions
so extra VMs, editors and future replicas can detect gaps. Cross-world shards
should eventually have independent owners; atomic cross-shard operations require
a further protocol and are not solved by sharing the same ring.

## Acceptance for implementation

Before making SQLite authoritative: test graph/property/code round trips with
stable references and BFS order, schema migrations, malformed/partial records,
restart after each commit phase, duplicate/reordered requests, conflicts, queue
saturation, failed allocations/SQL commits, backup/restore, code reload failure,
and bounded shutdown with pending acknowledgements. Specify how old SMAUG saves
map to durable IDs and whether legacy or modern state owns each field. Preserve
DUAF compatibility and make the new storage opt-in until those checks pass.
