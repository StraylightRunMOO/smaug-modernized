/*
 * sm_instance.h - MUD instance lifecycle: boot, suspend, wake, run
 *
 * An instance owns: one memento region (world+frame arenas + heap), the
 * loaded world (libdiku areas decoded from DUAF), the Lua VM, and the
 * suspenders game loop.
 *
 * Lambda-style cold starts:
 *   - The world is already DUAF (binary, zero-parse), so a fresh instance
 *     reaches "first pulse" in milliseconds: region create -> DUAF decode
 *     -> script compile -> loop start. No text parsing, no legacy boot_db.
 *   - sm_instance_suspend() re-serializes the live world (areas mutated
 *     at runtime by OLC/builders) back to DUAF + a manifest, producing a
 *     portable snapshot directory. sm_instance_wake() boots from it. On
 *     wasm, the snapshot ships via --preload-file and wake() is the only
 *     boot path.
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 *              -fsanitize=address,undefined
 */
#ifndef SM_INSTANCE_H
#define SM_INSTANCE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "sm_alloc.h"
#include "sm_duaf.h"
#include "sm_loop.h"
#include "sm_lua.h"
#include "sm_object.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sm_instance_t {
    sm_region_t        *region;
    sm_objects         *objects;      /* dynamic composition/state/verbs */
    sm_loop_t          *loop;         /* owner-only; retained after run */
    sm_lua_t           *lua;          /* NULL when built without Lua    */

    area_t            **areas;        /* heap array of arena-owned areas */
    sm_duaf_scripts_t **scripts;      /* parallel to areas              */
    size_t              area_count;
    size_t              area_cap;

    uint64_t            boot_ns;      /* measured by bench harness      */
} sm_instance_t;

/* ------------------------------------------------------------------ */

sm_instance_t *sm_instance_create(size_t world_hint, size_t frame_hint);
/* Requires quiescent callbacks; a busy object runtime leaves the instance alive. */
void           sm_instance_destroy(sm_instance_t *inst);

/* Load one DUAF area file into the instance (arena-owned). */
int  sm_instance_load_area(sm_instance_t *inst, const char *path);

/* Load every *.duaf in a directory (sorted order), or only those listed
 * in <dir>/manifest if present. Returns count loaded or <0 on error. */
int  sm_instance_boot_world(sm_instance_t *inst, const char *dir);

/* Serialize all loaded areas + scripts into <dir> (DUAF + manifest).
 * Existing files are replaced. Returns 0 ok. */
int  sm_instance_suspend(sm_instance_t *inst, const char *dir);

/* Wake from a suspend directory. (Same fast path as boot; named for
 * clarity at call sites doing cold starts.) */
#define sm_instance_wake(inst, dir) sm_instance_boot_world((inst), (dir))

/* Create the Lua VM and register all loaded SCRP scripts.
 * cfg may be NULL (scripts still registered; mud.say goes nowhere). */
int  sm_instance_init_lua(sm_instance_t *inst, const sm_lua_config_t *cfg);

/* Start the game loop (blocks; returns after sm_loop_stop). */
int  sm_instance_run(sm_instance_t *inst, const sm_loop_config_t *cfg);

/* Owner-thread convenience. Foreign threads should retain a loop pointer
 * published before thread start and call sm_loop_stop directly. Never call
 * instance/loop operations from a signal handler; set sig_atomic_t instead. */
void sm_instance_stop(sm_instance_t *inst);

/* Aggregate stats for the bench/status surfaces. */
typedef struct sm_instance_stats_t {
    sm_alloc_stats_t alloc;
    size_t           areas;
    size_t           rooms;
    size_t           mobiles;
    size_t           items;
    size_t           scripts;
} sm_instance_stats_t;

void sm_instance_stats(const sm_instance_t *inst, sm_instance_stats_t *out);

#ifdef __cplusplus
}
#endif
#endif /* SM_INSTANCE_H */
