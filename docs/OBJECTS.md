# Composable objects, properties, and live verbs

`sm_object.[ch]` is the domain model; `sm_pigeon.[ch]` embeds the local Pigeon
fork; `sm_object_legacy.[ch]` adapts existing custom C commands. Every instance
owns `inst->objects`. All operations run on the game owner thread. Foreign
threads must enqueue work to that owner rather than mutate object state.

## Composition and lookup

Objects have no parent class or `is-a` relationship. They may have multiple
named `has-a` edges, including several targets with the same role and one target
under multiple roles. For example, a player can have combat, speech, inventory,
and scripting parts; a weapon can share the combat part with other objects.

Property lookup, verb lookup, and explicit traversal all use one breadth-first
walker: receiver first, then its parts in attachment order, then their parts.
Equal-depth conflicts resolve to the first attachment path. A shared object is
visited once, even in diamonds and cycles. Cycles are supported, not recursively
expanded. A visitor may stop early; mutation during traversal returns BUSY.

Local definitions override composed definitions. Setting a property writes to
the receiver only, so using a shared part never accidentally edits that part's
state. Removing the local definition exposes the next breadth-first match.
An explicit nil value masks a composed property. Verb removal similarly exposes
a composed verb. Roles label relationships but do not filter default lookup.

Handles are runtime-scoped 64-bit generation/slot IDs, with zero reserved for
no object. Deletion removes incoming edges and releases local state; reused
slots receive a new generation. Each live object also has a durable positive
int64 identity (`sm_object_durable` / `sm_object_from_durable`) that never
reuses a number. SQLite checkpoints store durable IDs, not runtime handles.
Values support nil, bool, int64, number, owned string, and object handle. Set
copies values, and get/call return owned values. Initialize outputs with `{0}`
and release them using `sm_value_clear`. Failed operations leave outputs intact.

Flecs remains an optional future storage backend. The initial implementation is
an ordered graph with explicit traversal semantics and no added ECS dependency.
An ECS adapter must retain edge ordinals and this BFS/conflict contract instead
of relying on inheritance or incidental query iteration order.

## Verbs and hot patches

A verb call contains receiver, definer, actor, arguments and code revision. The
receiver remains the original target; the definer identifies the part providing
the code. This gives composed behavior access to receiver state without class
inheritance. Native callbacks and script-backed code use the same binding API.

`sm_object_patch` atomically replaces a batch of named verbs on one object.
`sm_object_reload` first prepares every script in isolation, then publishes the
entire batch. Failed preparation/allocation/validation releases staged code and
leaves existing bindings and revision untouched. Context ownership transfers
only on successful native patch; callers retain failed patch contexts. Give each
entry its own retained context/reference even if several entries share a VM.

Each code binding is reference-counted. An active call retains its version while
a patch is installed. Subsequent and nested calls resolve the new version; old
VMs/handles are released after the last old call returns. Properties live outside
VMs and survive reload. Native callbacks may patch their own code or delete their
object safely. Destruction of the whole runtime during a call returns BUSY.
Release/prepare hooks cannot mutate the runtime or invoke verbs. Release hooks
must not throw/longjmp. Code revisions describe publications, not world-state
transactions: a failing verb does not undo property writes it already performed.

Reload is an explicit host API. A watcher/editor can submit source and ask the
game thread to call it between inputs/pulses. There is no filesystem watcher,
network editor, dynamic C-library loader, or unauthenticated eval command. The
initial atomic unit is a batch on one object, not a transaction across objects.

## Building with Pigeon

Pigeon is opt-in so native, minimal, and browser builds remain usable without a
local language checkout:

```sh
cmake -B build-modern \
  -DSMAUG_PIGEON_SOURCE=/home/damus/Projects/Pigeon \
  -DSMAUG_SWIZZ_SOURCE=/home/damus/Projects/swizz.h
cmake --build build-modern -j
ctest --test-dir build-modern --output-on-failure
```

The adapter builds Pigeon's VM sources directly, excluding pigeon_runtime.c and
its duplicate Memento/Suspenders implementations. It supplies the allocator hook
through sm_heap and uses the server's allocator lifecycle. There is no second
scheduler. Meta, random, module stdlib, filesystem and OS modules are disabled.
The Pigeon checkout is not modified. A build-tree VM copy adds a fuel check to
switch dispatch; configuration fails if the audited source marker changes and
tracks the original VM source for reconfiguration. No generated .pg.inc file is
edited. Current integration was verified against the supplied local Pigeon 0.5
working tree (HEAD 66abb68e22224f68d2e666c1255e344f55378602, with existing changes),
not an independently pinned public release.

Each prepared verb has its own VM generation and rooted closure/call handles.
Source is a **verb body**, not an arbitrary existing module, and entry is `call`.
The wrapper supplies `receiver`, `definer`, `actor`, and `args`. IDs cross the VM
boundary as exact decimal strings, never lossy doubles. Pigeon numeric values
use doubles; int64 arguments outside the exact double-integer range and
non-finite values are rejected. VM strings containing NUL are rejected on return.

The only host methods are `Host.get(name)` and `Host.set(name, value)`, operating
on the current receiver. Get performs BFS; set writes locally. There is no host
mutation during prepare. Imports have no loader and privileged optional modules
are absent. The trusted host sets actor identity and decides whether invocation
is authorized; knowledge of an object ID does not grant host operations on it.
This does not implement full MOO ownership/wizard/property permission rules.

The default fuel allowance is 1M bytecodes per prepare and invocation. Exceeding
it returns an error and poisons that VM until reload. Failed VM calls are also
retired from use until reload. Core bootstrap uses its own fixed allowance.
Bytecode fuel is not a hard time/memory sandbox: compiler work, native primitives,
and allocation are not preempted or hard-memory-capped. Pigeon authors remain
trusted. The existing Lua sandbox and instruction limits are unchanged.

## Example

```c
#include "sm_instance.h"
#include "sm_pigeon.h"

/* On the game owner thread; inst is already created. */
sm_object_id player, combat;
sm_object_create(inst->objects, &player);
sm_object_create(inst->objects, &combat);
sm_object_attach(inst->objects, player, "combat", combat);
sm_value hp = { .kind = SM_VALUE_INT, .as.integer = 10 };
sm_object_set(inst->objects, player, "hp", &hp);

sm_pigeon_config config = { .region = inst->region };
sm_script_backend backend;
sm_pigeon_backend(&backend, &config);
sm_script_patch heal = {
    "heal", "combat",
    "Host.set(\"hp\", Host.get(\"hp\") + args[0])\n"
    "return Host.get(\"hp\")", "call"
};
/* Check status at every host integration boundary; abbreviated here. */
sm_object_status status = sm_object_reload(inst->objects, combat, &backend, &heal, 1);
sm_value amount = { .kind = SM_VALUE_INT, .as.integer = 5 }, result = {0};
if (status == SM_OBJECT_OK)
    status = sm_object_call(inst->objects, player, player, "heal", &amount, 1, &result);
sm_value_clear(&result);
/* Changing heal.source and calling reload again preserves player.hp. */
```

Config must remain alive until the last prepare; the compiled VM copies it.
The region and any future host callback state must outlive compiled generations.
Instance destruction releases object code before freeing the region.

## Legacy custom-code migration

The existing legacy shim/game layer continues to compile unchanged. The new
adapter is opt-in, with no changes to CHAR_DATA/OBJ_DATA/ROOM_INDEX_DATA layouts:

```c
/* In a file that also includes legacy mud.h. */
SM_LEGACY_COMMAND_ADAPTER(old_kick, CHAR_DATA, do_kick)
/* At the host's character creation/link boundary: */
sm_legacy_object_bind(adapter, SM_LEGACY_CHARACTER, ch, player);
sm_legacy_object_command(adapter, combat, "kick", old_kick);
```

The wrapper keeps the old command implementation and mutable argument parser.
The bridge resolves the actor's object ID to its live legacy pointer and gives
the command a private mutable copy of one string argument. Unbind at extraction
**before freeing or reusing the pointer**. Generational object validation rejects
stale handles; it cannot detect reuse of an address whose owner forgot to unbind.
Close adapters before destroying their object runtime. Registered commands retain
adapter storage; closing makes them inert until bindings are retired.

Next migration stages:

1. Add explicit character/item/room creation and extraction hooks where the host
   chooses to bridge live entities. Keep legacy structs authoritative.
2. Map selected fields through accessors with explicit synchronization policy
   (HP, location, inventory). Direct custom C struct writes are not intercepted
   by a function shim; source code using them remains on the legacy model.
3. Route selected command/prog dispatch through object verbs, retaining a legacy
   fallback. Add persistent object IDs, graph/property serialization, an editing
   permission model, and transactional migrations before treating objects as the
   authoritative persisted world. DUAF has not changed in this step.

This preserves source-level custom commands incrementally; it does not promise
binary ABI compatibility, arbitrary old macros against new layouts, or automatic
translation of all legacy fields/mudprogs.

## Validation

`test_object` covers BFS vs deeper definitions, deterministic ties, multiple
roles, diamonds/cycles, nil masking, owned strings, stale IDs, mutation guards,
active-call patching, failed multi-verb compilation, allocation failure at each
patch allocation point, state preservation, and legacy argument/lifetime rules.
With Pigeon enabled it compiles and executes real code, changes behavior while
preserving a property, rejects invalid replacement code, and terminates runaway
bytecode. The allocation-failure sweep is enabled with linker wrappers on Linux.

Verified configurations for this change: native legacy bridge with Pigeon
(9/9 ctests), ASan/UBSan units with Pigeon (6/6), UBSan coroutine integration
with Pigeon (8/8), and the Lua/LZ4/Pigeon-disabled build (8/8). The final object
suite itself has 11 tests / 151 assertions with Pigeon on Linux, including the
allocator fault sweep. An installed pkg-config static consumer compiles,
reloads and executes a real Pigeon verb. The Emscripten build also compiles the
object model and the optional Pigeon adapter. These are integration checks of the embedded subset; they do not
replace the Pigeon project's own full language test suite.

## Annotated commands and targeting

`COMMANDS.md` describes the implemented descriptor and intent layer. Pigeon
modules can declare runtime verb/argument/form annotations and receive a named
call frame. Code and schemas publish together. Target binding supports scoped
plural phrases, ownership, quantities and explicit ambiguity results; it does
not execute world mutations. The earlier body-style API remains supported.
