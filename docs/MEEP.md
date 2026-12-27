# MEEP — Multi-user Entity Extension Platform

MEEP is the name of this project's object/verb world model. It sits next to
MOO, MUSH, and MUCK as a M* lineage, with a different composition contract.

**MEEP:** Multi-user Entity Extension Platform.

"Extension" is the load-bearing word. Objects **have** named parts. They do not
**inherit** a class. A player can carry combat, speech, inventory, and scripting
parts at once; a weapon can share a combat part with other objects. Lookup is
breadth-first over those `has-a` edges (self first; attachment order breaks
equal-depth ties). That is the opposite of MOO-style `is-a` prototype chains.

The repository remains `smaug-modernized`. MEEP names the runtime model, not a
rename of the tree.

## Why not MOO / MUSH / MUCK

| Family | Core metaphor |
| --- | --- |
| MOO | Objects inherit parents (`is-a`) |
| MUSH / MUCK | Soft-code over a global attribute/command soup |
| **MEEP** | Objects extend through ordered parts (`has-a`) |

MAWP ("Multi-user Annotated World Platform") was considered. Annotation is only
the command grammar layer. Extension is the object model.

## What MEEP includes here

- `sm_object` composition graph, properties, verbs, durable positive int64 IDs
- `sm_command` annotated schemas, `#<durable>` selectors, numbered clarification
- `sm_game` prototypes (Object, Player, Room, Thing, Container), scenes, travel
- optional Pigeon 0.5 packages in `examples/pigeon/` (`packages.lst`), including Speech on Player
- optional SQLite checkpoints (`sm_persist`) on native builds

Runtime handles stay generation/slot values. Durable IDs survive restart and
never reuse a number. Connections, VM heaps, and native callbacks are not
checkpointed; Pigeon source is stored and recompiled on restore.

See [OBJECTS.md](OBJECTS.md), [COMMANDS.md](COMMANDS.md), [WORLD.md](WORLD.md),
and [PERSISTENCE.md](PERSISTENCE.md).
