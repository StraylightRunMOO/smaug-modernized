# Annotated commands and expressive targets

The command layer separates a verb's stable identity, its text forms, and its
resolved arguments. `sm_command.[ch]` compiles immutable schemas and binds input
against a host-supplied scene. Binding never executes gameplay. The result is an
owned intent with named, typed arguments, original input, receiver/actor IDs, and
code/scene revisions. Verbs need not parse text themselves.

## Pigeon declarations

```pigeon
class InventoryVerbs {
  #!verb(id="inventory.get", alias="g*et", alias="take")
  #!form = "{items} from {source}"
  #!arg_items(type="objects", within="source")
  #!arg_source(type="object", scope="visible", requires="container")
  static take(call) {
    // Target resolution is complete; this is a list of exact object-ID strings.
    return call.args["items"].count
  }
}
```

```pigeon
class ContainerVerbs {
  #!verb(id="container.put", alias="put", alias="place")
  #!form = "{items} (in|into|inside) {destination}"
  #!arg_items(type="objects", scope="inventory")
  #!arg_destination(type="object", requires="container", bind="receiver")
  static put(call) {
    return call.args["items"].count
  }
}
```

These declarations compile with Pigeon's existing runtime annotations; no new
annotation syntax is needed. `#!` is required so metadata survives compilation.
Repeated `alias` and `form` keys are ordered lists. Each argument uses its own
`arg_<name>` group: repeated groups with parallel `name/type` keys would lose
record boundaries in Pigeon's attribute maps, so they are deliberately avoided.
`id` is a stable dispatch key and does not depend on the alias or method name.
Classes package methods; they do not create game-object inheritance.

Load using `sm_pigeon_install_commands(objects, target, config, module, source,
class_name)`. Annotated entries must be static `method(call)` methods. All
annotated entries are compiled and validated before one atomic binding patch
publishes code and retained schemas together. Invalid metadata, duplicate IDs,
invalid code or a failed allocation leaves the old bindings intact. As with the
existing patch API, IDs omitted from a patch remain present; this is not yet a
whole-module deletion/migration mechanism. Do not expose code editing without
host authorization. Each entry currently gets an isolated VM generation.

`call` exposes `receiver`, `definer`, `actor`, `args` (a named map), `raw`, and
`revision`, and `form` (the matched grammar). IDs and revisions are exact decimal strings in Pigeon. `object`
arguments are ID strings, `objects` arguments are lists of ID strings, and `text`
arguments are strings. Older body-style scripts retain the existing positional
`receiver, definer, actor, args` calling convention. Existing Host.get/set operate
on the original receiver for both styles.

## Interpretation

The implemented frontend supports:

- Mandatory named captures and literal words or alternatives such as
  `(in|into|inside)`. Multiple complete forms can be declared. Captures can span
  several words; the parser explores possible boundaries under a shared budget.
- Explicit noun and plural aliases plus adjective vocabulary from the scene.
  There is no guesswork stemming or substring matching against arbitrary names.
- `all`, an explicit quantity, `my`, and articles; quoted display names preserve
  names containing spaces and prepositions. Quoted selector words are literal.
- Visible scope, immediate inventory scope, a named `within` dependency, and
  host-supplied capabilities. Dependencies resolve topologically, not in
  argument declaration order. Cyclic dependencies and irrelevant object constraints on text arguments are
  rejected at installation. `within` supplies the scope instead of combining
  with inventory scope.

For `get red balls from jar`, the source jar resolves first, then only visible
red balls immediately inside that jar are considered. A plural noun selects the
matching collection. For `put all balls in my backpack`, items resolve from the
actor's inventory, and the destination must be visible, owned by the actor, and
have the host's container capability. No inventory movement occurs during binding.
The host must still port/invoke the actual gameplay operation after authorization.

A singular phrase matching several objects returns AMBIGUOUS with the argument
name and candidate IDs. `my` uses explicit ownership, not an inferred name or
implicit possession. A decimal numeric quantity cannot silently choose an arbitrary
subset of distinguishable matches: too few gives NOT_FOUND; too many gives
AMBIGUOUS. Quoting an exact name does not make two identically named objects
unambiguous. Invisible objects never appear in candidate diagnostics.

`sm_object_commands` discovers providers breadth-first and deduplicates canonical
verb IDs. A nearer unannotated definition also masks a deeper annotated definition.
Attachment order continues to resolve equal-depth definitions of the same ID.
`sm_command_interpret` considers discovered schemas for a receiver, prefers exact
aliases over abbreviations, and rejects competing interpretations. `g*et` means
`g`, `ge`, or `get`, not an arbitrary glob. There are no automatic fuzzy aliases.
If a different receiver is named with `bind="receiver"`, the host should consider
that receiver's commands; the binder verifies the target matches the receiver
rather than silently executing another object's code.

`sm_game_input` tries the actor, then the current room, then other scene
providers. A local `NO_MATCH` or `NOT_FOUND` expands the scene to every
non-prototype, non-hidden object and retries. Singular ambiguity does not
guess: `sm_command_describe` prints numbered candidates with durable IDs
(`1. red ball (#12, in jar)`) and `Type a number or #id.` The next line is a
choice; other candidates are hidden and the original input is rebound. `#12`
also selects that object in ordinary noun position.

The host supplies each scene entry's live ID, visibility, immediate container,
owner, display name, noun/plural/adjective vocabulary and capability tags. This
keeps the parser independent of legacy structures or future ECS storage. Relation
queries over behavior composition still use sm_object's BFS; immediate physical
containment is a separate scene fact. Nested container visibility/reachability
must be calculated by the host, not inferred by the parser.

## Invocation and reload safety

```c
sm_command_intent intent = {0};
sm_command_diagnostic diagnostic = {0};
sm_command_status status = sm_command_interpret(inst->objects, receiver, actor,
    input, &scene, &intent, &diagnostic);
if (status == SM_COMMAND_OK) {
    sm_value result = {0};
    /* authorize is a host policy check, not annotation-controlled code. */
    sm_object_status invoked = sm_command_execute(inst->objects, &intent,
        &scene, authorize, policy_context, &result);
    /* Handle invoked/result, including STALE; abbreviated here. */
    (void)invoked;
    sm_value_clear(&result);
}
sm_command_intent_clear(&intent);
```

Bind failures leave the output intent unchanged. Always clear owned intents and
values. Retain a schema if keeping it beyond an enumeration callback. The new
SM_VALUE_OBJECTS kind owns its ID array and deep-copies like string values.

The matched form and its index are preserved: distinct grammar forms need not
imply the same semantics, even when their object arguments coincide. Alternatives
inside one literal group are treated as equivalent spellings.

A bound intent pins a code revision by value, not permission or executable code.
Execution rejects stale code, deleted targets and a changed scene revision. The
host must advance the scene revision for relevant name, visibility, containment,
ownership or capability changes. Do not reuse a scene epoch after mutations.
Authorization must approve the specific operation and targets; alias/schema
metadata cannot grant authority. Code changes during authorization are caught by
the final version check. Rebind and reauthorize after a clarification response.
Active calls retain their old binding and schema until return.

This layer is an opt-in parser/dispatch API; the existing telnet game driver still
uses the legacy interpreter. A ported command family should claim its aliases and
report binding/permission failures without falling through to a different legacy
action. Unclaimed commands can continue through the legacy fallback.

## Bounds and future syntax

Current explicit bounds: 2047 input bytes, 64 tokens, 63 bytes per token, eight
arguments/forms/aliases, 24 pattern operations, 128 targets, 4096 parse/resolution
steps per schema, and 128 inspected schemas per receiver. Exhaustion fails with
LIMIT rather than selecting an incomplete candidate set. Parsing and binding are
owner-thread operations over a read-only scene. Case folding is byte-oriented;
Unicode normalization is not implemented. Lexical words in host vocabularies are
single tokens; multiword display names can be quoted.

The stable boundary is the resolved intent, not this first grammar. Future
frontends can add a noun-phrase AST with `and`, `except`, ordinals, nested relation
phrases (`jar on the table`), pronouns, discourse context, or suggestions from an
intent model. Those frontends should emit the same named typed bindings, preserve
alternatives and provenance, obey budgets, and still pass host scope/authorization
checks. Current unsupported constructions fail; they do not run guessed actions.
Collections returned from Pigeon and arbitrary nested value maps remain outside
the initial value bridge; command target collections are supported as inputs.

This gives us a path to richer intent understanding without making game logic
rely on a particular text parser or replacing deterministic checks with guesses.

## Verification

Native legacy-enabled suite: 10/10; ASan/UBSan units: 7/7; UBSan integration:
9/9; Lua/LZ4/Pigeon-disabled build: 9/9. The Pigeon-enabled Emscripten build
compiles successfully. An installed pkg-config static consumer loads an
annotated no-argument command, binds its input, authorizes it, and invokes it.
The command suite has 13 cases / 123 assertions with Pigeon and Linux allocation
wrappers, including both example phrases, scoped plural binding, ownership,
ambiguous singulars, quantities, quoted names, BFS metadata shadowing, alias
collisions, budget exhaustion, owned collection copies, failed metadata/code
publication, stale intent rejection and real Pigeon named frames.
