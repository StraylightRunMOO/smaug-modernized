/*
 * legacy_shim.h - plain-C API between the modern core (src/main.c) and
 * the legacy SMAUG command/game layer (src/legacy_shim.c).
 *
 * No legacy types leak through this interface: the modern side passes
 * connection ids and text lines, the legacy side calls back with output
 * text and close requests. All functions are called from the sm_loop
 * pulse/connection coroutines (same thread affinity rules as the loop).
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef LEGACY_SHIM_H
#define LEGACY_SHIM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Output text for a connection (already protocol-clean, may contain
 * ANSI color sequences). Must be set before shim_boot. */
typedef void (*shim_output_fn)(uint32_t cid, const char *txt, size_t len);
/* Request the network side of a connection be closed (quit, boot
 * errors, failed login). Must be set before shim_boot. */
typedef void (*shim_close_fn)(uint32_t cid);

void shim_set_callbacks(shim_output_fn out, shim_close_fn close_fn);

/* Register a dynamic verb as a first-class command in the legacy
 * command hash (unified dispatch): interpret() finds it like any C
 * command; the shim calls fn with the actor name and raw argument.
 * Returns 0 ok, -1 when the verb table is full. */
typedef void (*shim_verb_fn)(int area_vnum, const char *name, const char *actor,
                             const char *arg, void *ctx);
int shim_register_verb(int area_vnum, const char *name, shim_verb_fn fn,
                       void *ctx);

/* Send text to the named online player (console fallback is the
 * caller's problem when the actor isn't found; returns 1 delivered). */
int shim_say_to(const char *actor, const char *text);

/* Boot the legacy world: sets the locale subdir (e.g. "en"), runs
 * boot_db() (commands/socials/skills/classes/races/areas/resets/...).
 * Returns 0 on success, -1 on failure. Logs go to stderr. */
int shim_boot(const char *locale);

/* Connection lifecycle. */
void shim_connect(uint32_t cid);
void shim_disconnect(uint32_t cid);

/* One input line from a connection (telnet line editing already done). */
void shim_input(uint32_t cid, const char *line);

/* One game pulse (250 ms): advances time and runs update_handler(). */
void shim_pulse(void);

/* Optional modern world bridge. Plain ABI: no legacy or C11 core types. */
#define SHIM_ENTITY_CHARACTER 0
#define SHIM_ENTITY_ITEM 1
#define SHIM_ENTITY_ROOM 2
typedef int (*shim_command_input_fn)(uint32_t, const char *, void *);
typedef void (*shim_entity_gone_fn)(int, const void *, void *);
typedef void (*shim_world_connection_fn)(uint32_t, int opened, void *);
typedef int (*shim_world_output_fn)(uint32_t, const char *, size_t, void *);
void shim_set_world_hooks(shim_command_input_fn, shim_entity_gone_fn,
                          shim_world_connection_fn, shim_world_output_fn,
                          void *);
void shim_entity_gone(int kind, const void *pointer);
typedef struct shim_entity_view {
    int kind, location_kind;
    const void *pointer, *location;
    const char *name;
    uint64_t flags;
    int owned;
    int gold, silver, copper, money_kind, npc;
    int exit_count;
    const char *exit_dir[11];
    const void *exit_to[11];
} shim_entity_view;
typedef int (*shim_world_visit_fn)(const shim_entity_view *, void *);
int shim_world_snapshot(uint32_t, shim_world_visit_fn, void *);
int shim_world_move(uint32_t, const void *const *items, size_t count,
                    int destination_kind, const void *destination, int apply);
void shim_world_output(uint32_t, const char *);
/* Adapter-only bypass after output interception, never calls output hook. */
void shim_world_output_raw(uint32_t, const char *, size_t);
/* Invoke the legacy parser on already-intercepted text. */
void shim_world_interpret(uint32_t, const char *);
int shim_world_travel(uint32_t, const char *direction);

#ifdef __cplusplus
}
#endif

#endif /* LEGACY_SHIM_H */
