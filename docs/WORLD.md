# World objects and connections

`sm_object.[ch]` owns canonical state. `sm_game.[ch]` supplies the initial world
prototypes, owner-authorized script services, bounded physical scenes, and a
small Pigeon command port. `sm_connection.[ch]` binds opaque transport IDs to
world objects and dispatches optional text/lifecycle events. All three run on
the game owner thread. These APIs do not enable concurrent world mutation.

## Built-in state

These properties are local kernel fields, never inherited/shadowed through a
behavior part. Generic `sm_object_set` and property removal reject them.

| Property | Value | Script mutation |
| --- | --- | --- |
| `owner` | object ID or zero | trusted host only |
| `location` / `_location` | immediate container ID or zero | setter runs the relocate protocol; `_location` is read-only kernel |
| `contents` | owned list of immediate child IDs | inverse of `_location`; read-only |
| `prototype` | designated factory/behavior object or zero | trusted host only |
| `flags` | integer bitset | owner may replace mutable bits |
| `creation_policy` | owner/public/allowlist/closed | object owner |
| `creators` | object ID list | object owner |

Physical containment is separate from the ordered, multiple `has-a` behavior
edges. `_location` is the kernel field; `contents` is derived from it. There is
no second list that can drift out of sync. `sm_object_move` is the trusted host
write of `_location`. Gameplay assignment `obj.location = dest` (and
`sm_game_write` / `sm_game_relocate` / travel / `Game.move`) runs:

1. `dest.accepts(obj)` — missing verb uses the Object default (open unlocked
   container). False/nil denies and leaves `_location` unchanged.
2. `obj.location.do_leave(obj, dest)` if the object is somewhere.
3. kernel `_location = dest` (cycle/container preflight first).
4. `dest.do_arrive(obj)`.

Leave/arrive errors are ignored after a successful accepts check so a noisy
hook cannot strand the object. Missing leave/arrive verbs are no-ops. The Object
prototype (RootObject) provides `accepts`, `do_leave`, `do_arrive`, `get_name`,
and `set_name`. Every other prototype composes Object, so rooms and players
answer those verbs unless they install a local override. `name` stays a regular
property; RootObject getters/setters wrap it. `contents` assignment is denied.

Exits are hidden objects (`kind=exit`) located in the source room, with
`direction`, `source`, `dest`, and optional `reverse` sibling. `sm_game_link_exit`
also writes the compatibility `exit_<dir>` room pointer and the display `exits`
string. Opposite directions pair when both sides exist. Travel prefers the exit
object, then `exit_<dir>`. Import builds both.

Native `sm_object_move_many` preflights every target, destination, duplicate, and
containment cycle before changing any location. Children prevent deleting a
container or clearing its container flag. Move them first. Moving to zero is a
trusted host operation. A single-parent ancestor walk is a degenerate BFS.
Scene expansion through open containers uses a queue and deduplicates objects.
Hidden objects are omitted from scenes, `Game` contents, and persist look.

`sm_objects_state_revision` changes for state/graph mutations. It is separate
from code revisions. Scenes and intents record the state revision; stale intents
must be rebound. Rejected native moves leave state/revision unchanged. A whole
verb is **not** a rollback transaction: earlier successful writes survive a later
script failure. Maximum batch/scene/creator-list size is currently 128.

Creation policies are `SM_CREATE_OWNER` (default for new objects),
`SM_CREATE_PUBLIC`, `SM_CREATE_ALLOWLIST`, and `SM_CREATE_CLOSED`. The allowlist
is exact, without an implicit owner exception; closed denies all script callers.
A creator must be live. New instances belong to the creator and attach the
factory under the `prototype` role. This is a composed behavior edge, not a class
base. Other named parts remain available, and all behavior lookup remains BFS.
Changing policies preserves the allowlist. Native `sm_game_spawn` is the trusted
bootstrap/import path and deliberately bypasses script creation policy.

Flags include container, open, portable, locked, player, room, thing, prototype,
and an adapter-only hidden bit. Application bits 16–31 are reserved for game
use. Player/room/thing/prototype/hidden bits are host-managed; a normal clone
cannot acquire the authenticated-player, prototype, or hidden flags from its
factory. Mutable flags never grant administrator authority. Script flags accept
mutable bits alone or a complete value with unchanged host-managed bits.
Owner, property access, and creation policies here are a small permission model;
MOO wizard/programmer permissions, per-property permissions, and quotas are not
implemented yet. Accept/leave/arrive are the RootObject movement hooks above.

## Core objects and Pigeon access

`sm_game_create` creates Object, Player, Room, Thing, and Container prototypes.
Player/Room have open contents; Thing is portable; Container composes Thing.
The other packages compose Object. Authenticated Players require native spawn;
public factories are available for the other four packages. The System singleton
is self-owned, closed to cloning, composes Object behavior, and records references
to the five prototypes plus an Exit factory. System is a world object, not an
implicit administrator identity for any caller who can discover its ID.

`WorldObject` is a VM-local facade over an exact decimal object ID. State lives
in the world, so a hot patch or VM replacement does not erase it. The structured
module prefix exposes these services:

```pigeon
var player = WorldObject.new(call.actor)
var item = WorldObject.new(Game.create(Game.prototype("Thing"), "red ball"))
item.name = "blue ball"
item.flags = ObjectFlags.portable
item.creators = [player]
item.creationPolicy = CreationPolicy.allowlist
item.location = player                    // accepts / do_leave / _location / do_arrive
var inventory = player.contents           // facade list (hidden omitted)
var owner = item.owner                    // facade or null
var factory = item.prototype              // facade or null
var system = WorldObject.system
var roomFactoryId = system.get("Room")
player.notify("You notice a blue ball.")
```

The facade exposes `id`, `name`, `owner`, `location`, `contents`, `prototype`,
`flags`, `creationPolicy`, `creators`, `get`, `set`, `moveTo`, `notify`,
`call`, `attach`, `detach`, and `destroy`.
`Game.get/set/move/create/prototype/system/notify/travel/call/random/dice/connected/attach/detach/destroy/time/pulses/plain/bitand`
are the underlying foreign services. Named properties and mutable metadata
require current actor ownership.
`location=` / `moveTo` call `Game.set(..., "location")`, which relocates:
self-assignment uses `sm_game_relocate`; moving another object uses `Game.move`
portability/accessibility checks and then the same accepts/leave/arrive
protocol. `_location` and `contents` assignment are denied.
A Player/Room/prototype cannot be picked up. Built-in IDs cross as strings and
contents/creators cross as lists of those strings; numeric flags/policies are
checked integral values. Reads of game contents omit adapter-hidden objects.
`obj.call(verb, args)` is LambdaMOO `obj:verb`: decimal ID strings in `args`
become object references. Native RootObject verbs (`accepts`, `do_leave`,
`do_arrive`) take positional arguments this way.
`Game.notify` may address the actor, an actor-owned object, anyone in the same
location (room announce), or another connected player when the actor is also
connected (tell). It goes through output interception for every bound
connection. A target with no live binding is a no-op success so room announce
can walk contents. Receiving an ID does not allow arbitrary socket access.
`Game.random` is `[0,1)`; `Game.dice(n, sides)` sums `n` dice (`n` 1–100,
sides 1–1000). `Game.time` is Unix seconds; `Game.pulses` is the heartbeat
count. `sm_game_pulse` increments that count and calls `System.heartbeat`
when present (`#!event(id="heartbeat")` in SystemVerbs).
`Game.attach`/`detach` compose `has-a` parts on an object the actor owns.
`Game.destroy` (`sm_game_recycle`) recycles an owned Thing/Container; it refuses System,
prototypes, players, rooms, and containers that still have children.
`Game.prototype("Exit")` is the System-held Exit factory (hidden Object
prototype, no sixth persist column). `sm_game_link_exit` stamps new exit
objects with that factory.
Package install: `sm_game_install` / `sm_game_install_packages` publish each
file in `examples/pigeon/packages.lst` (Object, Player, Speech, Room, Thing,
Container, System, Exit). Speech installs onto the Player prototype. Use
`sm_game_install_named` for one class. `Game.plain` strips
ROM `{X` color; `Game.bitand` is integer `&` for flag tests. Missing `Game.get`
properties are `null`. Structured events accept positional `Game.call` lists
(`accepts`, `invoke`, `look_self`).

The earlier body-style `sm_pigeon_backend` still exposes Host.get/set; Game and
facades are available to structured annotated modules. Without `config.game`,
Host retains its original trusted-host generic property API. With a game config,
Host uses the same actor ownership checks. Authors remain trusted code authors;
this is not a hostile-code or memory sandbox.

[packages.lst](../examples/pigeon/packages.lst) installs Object/Player/Speech/Room/Thing/
Container/System/Exit from one file per class. Room.look prints name, description,
`[Exits:]`, and stacked `long_desc` lines (`(N) …`). Compass aliases include
NE/NW/SE/SW. Player.look delegates to `location.look_self`. Exit.invoke relocates
through `dest`. Speech provides `say`/`emote`/`pose`/`tell`/`reply`/`whisper`/
`yell`/`shout`/`who`. `tell` searches the whole world and requires a live
connection on the target; `whisper` is same-room; `reply` repeats the last
outgoing tell. `System.opened` (`connection.open`) notifies a login look; the
bind result is discarded, so the look must use `actor.notify`. For example:

```
get red balls from jar
put all balls in my backpack
give pebble to bob
wealth
look
n
go north
say hello
tell bob hi
who
```

Rooms store a display `exits` string and `exit_<direction>` object properties.
`sm_import` copies those from a libdiku `area_t`, stamps `kind`/`vnum` on rooms,
NPCs, and items, and places reset instances into rooms, NPC inventories, or
item containers.
`Game.travel` uses the travel hook when present (legacy `move_char`), then those
exit properties. Players start with `gold`/`silver`/`copper` integer properties.
Give is ordinary movement onto another container in the scene, including NPCs.

The initial scene vocabulary is inferred from display names, including articles
and simple `s` plurals. Hosts needing irregular nouns and specialized adjectives
can supply explicit `sm_command_entity` vocabularies to the existing parser.
Dispatch tries actor, then current room, then visible object providers. Competing
successful visible-object interpretations return ambiguity. Named targets and
receiver binding prevent the first visible container from swallowing another
container's put verb. Failed claimed commands never fall through to legacy.

Pigeon already defines language-level Object and System classes. The world root
behavior package is named `ObjectVerbs`, and the System package is `SystemVerbs`;
Player, Speech, Room, Thing and Container are behavior packages, with no game class
inheritance. Installed packages live under `share/smaug/pigeon/` (`packages.lst`).
Each class's code and schemas publish atomically; installing the listed packages is
currently a sequence of those transactions, not one cross-object publication.
Reloading a package retains unmentioned IDs; explicitly remove retired bindings.

## Connection events

A trusted host creates `sm_connections`, supplies a transport callback, and calls
`sm_connection_bind(connections, opaque_connection_id, object_id)` after it knows
the object identity. Multiple connections may bind one object. Rebinding a live
ID to another object returns EXISTS; explicitly unbind first. IDs are transport
handles including their generation, never an array slot. There are 256 bindings.
The native object runtime itself has no socket dependency.

Optional methods are:

| Canonical method | Fired |
| --- | --- |
| `connection.open` | after binding, while output to this connection is possible |
| `connection.input` | before command parsing |
| `connection.output` | before sending application text to transport |
| `connection.close` | before unbinding, while the object is still live |

Lookup is ordinary BFS on the bound object. Only a missing binding falls back to
the System object's BFS handler. A defined handler returning an error never
falls back to System. The event frame has receiver, definer, actor (the bound
object), and `args["connection"]`, `args["object"]`, `args["text"]`. System fallback
retains the bound object's actor identity; it does not elevate that actor to
System's owner. Lifecycle text is empty. Connection IDs fit exactly in VM
numbers; object IDs remain decimal strings.

Events use a distinct annotation, with no command aliases/forms:

```pigeon
class ConnectionBehavior {
  #!event(id="connection.input")
  static input(call) {
    if (call.args["text"] == "ping") {
      WorldObject.new(call.actor).notify("pong\r\n")
      return true
    }
    return call.args["text"]     // optional transformed input
  }

  #!event(id="connection.output")
  static output(call) {
    return call.args["text"].replace("secret", "[redacted]")
  }
}
```

Install with `sm_pigeon_install_commands` on the object, a composed behavior
part, Player prototype, or System singleton. Command and event bindings in that
class publish in the same transaction; events have no parser schema and cannot
be invoked as user commands. Allowed event IDs are the four above. Native verbs
can implement the same method names without Pigeon.

Input/output return nil or false to pass unchanged, a string to replace, or true
to consume/suppress. Other return values, fuel exhaustion, failed handlers,
stale objects and transport rejection fail closed. Lifecycle return values are
ignored, but errors are reported; a failed open removes the binding and a failed
close still unbinds it. Same-binding recursive output is rejected with BUSY;
callbacks must not bypass the filter to work around this. Bind/unbind/destruction
inside an event return BUSY. Input hooks may notify the actor; those notifications
still pass through the output hook. Maximum text chunk is 65,535 bytes.

Hooks process protocol-clean application text. They do not intercept telnet
negotiation, password negotiation, or raw compressed bytes. Output chunking is
caller-defined, not line-defined; hooks should handle prompt/echo fragments.
Transport acceptance is not proof of client delivery. Foreign threads use the
loop inbox; they may not invoke object events/VMs directly.

## Legacy adapter and opt-in server mode

A SQLite checkpoint from `are2persist` boots with `-d`:

```sh
./build/smaug -d examples/world/fragrant.db -p 4000
# telnet localhost 4000
# look / n / s / e / w / u / d / go north / help / quit
# if 4000 is already bound, use another -p (e.g. 4100)
```

You land in the lowest-vnum room. Movement uses `exit_<direction>` properties. This path skips the legacy SMAUG command layer.

Build with Pigeon and run `./build-modern/smaug -P -p 4000` to enable this initial
port. Without `-P`, existing legacy parsing/output remains the default. The shim
binds the imported Player after login/location setup; selected commands refresh
a visible scene from live C objects. Unclaimed commands retain legacy dispatch;
rewritten input is routed to the appropriate parser once. Application output,
including legacy output/echo/prompts, crosses connection output interception.
Objects/characters are unbound before extraction/address reuse. The adapter
tracks opaque pointers only inside `sm_legacy_objects`, without changing legacy
struct layouts.

The transfer shim preflights visibility, wear state, takeability, closed
containers, no-drop/permanent/prototype restrictions, carry limits and container
capacity before using the old obj_from/obj_to functions. Those functions can
merge/extract stacks; the adapter refreshes IDs afterward. Existing stacks with
count > 1 are conservatively refused rather than pretending that an entity count
is an item quantity. Mixed modern/legacy batches are refused. This is an initial
get/put/drop port, not full stock get/put behavior: mudprog acceptance/entry hooks,
all special item effects, money, NPC inventory, and full room formatting/exits
remain migration work. Keep the default legacy path when those semantics are
required. Legacy-mirrored names and flags are read-only through Game.set; changing them
requires a future field-specific C adapter. Custom Pigeon properties remain local.
Direct custom C field writes are synchronized at scene refresh, not
intercepted as modern transactions. Modern-only spawned objects are not yet
saved or materialized into legacy structs.

The host must quiesce callbacks, detach the legacy adapter/connections, destroy
or retire object code, then free game services and their allocator region.
Connections are transient and are not part of area snapshots. See
[PERSISTENCE.md](PERSISTENCE.md) for the current persistence boundary and proposed
multi-VM commit design.

## Inspiration and verification

ToastStunt's owner/location/contents/fertile built-ins and toastcore's generic
Room/Thing/Player objects informed these choices. The local ToastStunt
programmer guide and toastcore.db were inspected; no MOO implementation or verb
bodies were copied. This implementation uses ordered composition instead of
MOO parent inheritance. References: [ToastStunt](https://github.com/lisdude/toaststunt)
and [toastcore](https://github.com/lisdude/toastcore).

`test_game` checks inverse containment, cycles, atomic rejected moves, ownership,
all creation policies, protected flags, real Pigeon property setters, and plural
get/put commands. `test_connection` checks lifecycle, System fallback, rewriting,
suppression, error handling, recursion, stale objects, event/code hot patching,
notification authority, and event/command separation. `legacy_game_smoke` boots
real legacy data and verifies physical get/put transfers, legacy command fallback,
input rewrite/consume, output filtering, and extraction invalidation. The legacy
fixture is a separate GNU99 translation unit so mud.h's historical bool ABI does
not enter modern headers.
