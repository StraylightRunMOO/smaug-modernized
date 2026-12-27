# LEGACY_BRIDGE.md — the legacy SMAUG command/game layer on the modern core

## What this is

The full SMAUG 2.0 command/game layer (the ~190k-line legacy tree in
`src/`) runs on the modern coroutine core. Player input goes through the
real `interpret()`; the world, commands, socials, skills, classes, races
and areas are loaded by the real `boot_db()`. The modern core provides
the scheduler (`sm_loop`), telnet (`sm_net`/telnetty), and process
lifecycle. The glue is one file: **`src/legacy_shim.c`** (compiled into
`libsmaug_legacy` with the rest of the legacy tree).

```
main.c on_input ─► shim_input ─► shim_nanny ─► interpret()   [legacy]
                        ▲                            │
   shim_connect/        │                     send_to_char() │
   shim_disconnect      │                            ▼
   shim_pulse           │              write_to_buffer/descriptor
        │               │                            │
        └────────  sm_loop_send ◄── shim callbacks ◄─┘
```

## Build

`SMAUG_LEGACY_BRIDGE` (default ON, native only). Fetches upstream
`smaugmuds/_smaug_` for the runtime data tree (`db/`) and applies
`cmake/patches/smaug-data-skills-slot17.patch` (missing `#SKILL` header
in `db/system/en/skills.dat` truncated the skill table at load, and
`export.are` references slot 17 → `slot_lookup` abort).

- Legacy target: `smaug_legacy` (STATIC, gnu99, `-w -fcommon`, no
  -Werror — it is 1990s C; do NOT add smaug_strict).
- Config header: `src/legacy_config/smaug.h` — hand-written replacement
  for the autotools `smaug.h`. Feature flags mirror upstream
  `configure.ac` defaults (ENABLE_ALIAS/COLOR/HOLIDAYS/WEATHER/...).
  Off vs upstream: ENABLE_HOTBOOT, ENABLE_DNS_RESOLV, HTTPD,
  OVERLANDCODE, SCRAMBLE, REQUESTS, TIMEFORMAT, REGEX, REQWHOARG
  (subsystems the modern core replaces or upstream defaults off).
- `RUNDIR` (compile def) points at the fetched `db/` tree. Player
  files, corpses, boards etc. are written there too.

### Excluded legacy files (and why)

`smaug.c` (socket loop/nanny — shim replaces the needed parts),
`win32srv.c`, `mongoose.c`/`httpd.c`, `ident.c`, `dns.c`/`resolv.c`,
`hotboot.c`, `mccp.c`/`protocol.c` (modern telnetty owns MCCP2/MSDP/GMCP),
`colorize.c` (pre-ENABLE_COLOR module), `dragonflight.c`, `set_wild.c`,
`overland.c` — matching upstream's own build list (src/Makefile.am).

## The shim (src/legacy_shim.c)

- **Globals** legacy expects from `smaug.c`: `current_time`,
  `mud_down`, `num_descriptors`, `first/last_descriptor`,
  `echo_on/off_str`, `boot_time`, `set_boot_time*`, `new_boot_*`,
  `str_boot_time`, `fpReserve`, `wizlock`, `port`,
  `immortal_host_start/end`, `lastplayercmd`.
- **Output**: `write_to_buffer`/`write_to_descriptor` → shim callback →
  `sm_loop_send`. `d->descriptor` carries the modern connection id **+ 1**
  (legacy fd 0 is "invalid": `send_to_desc_color` drops output when
  `!d->descriptor`, which silently ate everything for cid 0 — the first
  connection after boot). `write_to_pager` comes from `color.c`
  (buffered; the shim flushes it non-stop after each command via the
  copied `pager_output`).
- **Input echo**: the adapter negotiates WILL ECHO, so `shim_input`
  echoes each input line back (suppressed for the password prompt) —
  without it a TTY telnet user sees nothing they type.
- **Bridge-added commands**: `spells`/`skills` (present in classic SMAUG,
  missing from upstream 2.0 commands.dat) are implemented in the shim and
  registered via `add_command` at boot. NB: `cmd->position` uses raw
  position enums — commands.dat's "Position 100" means `position - 100`
  = 0 (any); passing a raw 100 makes `check_pos` silently reject.
- **close_socket** never frees mid-command: marks `CON_SHIM_DEAD`,
  asks the modern side to drop the connection; `shim_pulse` reaps.
- **nanny-lite**: `CON_GET_NAME` → pfile? `CON_GET_OLD_PASSWORD`
  (sha256_crypt, wrong password disconnects) : new char with default
  race/class (Human Warrior) and password `newplayer`, then an adapted
  copy of the legacy `CON_READ_MOTD` finalization (exact stat setup).
  Deferred to M3: password setting on creation, sex/class/race
  selection, MOTD, reconnect/link-dead, paging.
- **Verbatim copies from smaug.c** (do not "improve"): `check_parse_name`,
  `check_playing`, `is_reserved_name`, `myobj`, `obj_short`, `act_string`,
  `act`, `do_name`, `make_color_sequence`, `getcolor`, `colorlen`,
  `c_strlen`, `default_prompt`, `default_fprompt`, `display_prompt`.
  `log_string` is a macro (mud.h → `log_string_plus` in db.c);
  `boot_log`/`shutdown_mud`/`bug` live in db.c.
- **Pulse**: `shim_pulse` sets `current_time` and runs
  `update_handler()` (fights, regen, aggr, resets, weather, calendar)
  at the loop's 250 ms cadence (== stock 4 pulses/sec).

## Legacy source edits (all under `#ifdef SMAUG_MODERN_BRIDGE`)

1. `magic.c` `slot_lookup()`: log + return -1 instead of `abort()` on
   bad spell slot during boot (upstream data inconsistency; see above).
   That's all so far — legacy logic is otherwise untouched.

## Runtime notes

- Boot: `boot_db()` parses all of `db/area/area.lst` (~27 areas) in
  ~0.1 s on this machine.
- `sm_loop` greeting is now configurable (`cfg.greeting`, NULL = none);
  the legacy shim does its own greeting/name prompt.
- Known non-fatal boot noise (upstream data, harmless): missing
  `homeaccessories.dat`/`homebuy.dat`, `load_news(): # not found`,
  `load_holidays` count, a few cross-area exit prunes ("Deleting north
  exit in room …"), house file garbage line.
- `SMAUGlocale` is fixed to `"en"` by the shim (commands/socials/skills
  are read from `db/system/en/`).

## Testing

- `tests/legacy_smoke.c` — end-to-end: boots the world in-process and
  drives a full session (name → look/aliases/exits/doors/items/say/who/
  help/save-gate/quit) asserting stock output. Registered as ctest
  `legacy_smoke` (skipped under ASan like loop_smoke).
- All modern-core tests stay green; the two worlds (DUAF/wasm headless
  vs legacy bridge) share only sm_core.

## M5 notes (optimization review)

- **Movement fast-path: rejected.** In this tree `n`/`e`/`s`/`w` are NOT
  command-table aliases — they resolve through interpret's auto-exit path
  (`find_door` + `EX_xAUTO` flag). A fast path would make them work in
  rooms without xAUTO exits, changing 1:1 behavior, and the existing path
  is already O(bucket) with early-out.
- **Command lookup trie: rejected.** ~600 commands in first-letter hash
  buckets with `str_prefix` early-out — microseconds per pulse; not
  measurable next to a 250 ms tick.
- **Unified Lua/C registry: implemented.** DUAF SCRP verbs (`-w dir`)
  are registered as first-class legacy commands via `add_command` +
  per-slot static stubs (DO_FUN carries no user data), dispatching to
  `sm_lua_call` with the actor's name; `mud.say` routes to the acting
  player (`shim_say_to`), console fallback.
- **Zero-copy parsing / static-buffer reentrancy: skipped** (1:1 churn
  risk; the loop is single-threaded per pulse).

## Deferred

- Full nanny: password on creation, sex/class/race selection, MOTD,
  reconnect/kick-old-link, link-dead handling, interactive pager
  (pager content is currently flushed non-stop after each command).
- sm_legacy_glue.h interposition (route legacy CREATE/DISPOSE/STRALLOC
  through memento regions) — currently legacy allocates with libc.
- DUAF fast boot for the legacy world (converter) — boot is already
  fast enough that this is pure polish.
- Housing accessory data files (`homeaccessories.dat`, `homebuy.dat`)
  absent upstream; holiday count; news file format.

## Verified gameplay (M2–M5, manual sessions + legacy_smoke)

- Login: nanny-lite (name -> new char Human Warrior / pfile + password),
  save -> pfile under `db/player/<letter>/`, reconnect restores level/
  title/room; wrong password rejected.
- Movement: n/e/s/w/u/d aliases, look/l, exits, doors (open s; door
  flags enforced), cross-area travel, quit recall vortex.
- Items: get/drop/remove/hold/give, inventory (pager path), equipment,
  the Adventurer's Guide creation gift with its get-prog speech.
- Comms: say/tell/chat channel, login/logout broadcasts, multi-client
  room presence.
- Info: score sheet, who, help topics + SUMMARY (buffered pager flush),
  slist (skills/weapons/tongues; common at 100%), practice queries.
- Combat: kill, fight rounds (hit/miss/maul), multi-mob aggro, XP and
  level gains, quit blocked while fighting, protected mobs (Tsythia),
  wandering arena mobs, global area resets, level-up mudprog.

## Composable object adapter

`src/modern/sm_object_legacy.[ch]` provides an opt-in pointer identity map and
DO_FUN wrapper for custom legacy commands. It preserves existing structs and
function implementations, copies mutable command arguments, and validates object
generations. Automatic entity-lifecycle/field migration remains a separate step.
See `OBJECTS.md` for the migration plan, source examples and limits.
