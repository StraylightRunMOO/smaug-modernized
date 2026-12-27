/*
 * sm_pigeon.h - Isolated Pigeon VM generations implementing object verbs.
 * Source is a verb body with receiver/definer/actor (exact decimal ID strings)
 * and args (list). Annotated modules instead receive a named command frame
 * (see sm_command.h). Host.get/Host.set operate on the original receiver only;
 * an optional game config adds actor-authorized Game/WorldObject services
 * (call, random, dice, connected, attach, detach, destroy, time, pulses,
 * plain, bitand).
 * Each compiled body owns its VM and handles until its last call returns.
 * Run on the game owner thread. Module imports/meta/stdlib are disabled.
 * Fuel bounds bytecode, not native primitive allocation or compiler memory.
 * This is for trusted game authors; not a hostile-code memory sandbox.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef SM_PIGEON_H
#define SM_PIGEON_H
#include "sm_alloc.h"
#include "sm_command.h"
#include "sm_object.h"
typedef struct sm_game sm_game;
typedef struct sm_pigeon_config {
    sm_region_t *region;        /* must outlive all compiled code */
    sm_game *game;              /* optional actor-authorized game services */
    uint64_t instruction_limit; /* zero = 1M per prepare/call */
} sm_pigeon_config;
/* Config must stay alive until the last prepare operation. Each VM copies it.
 * entry must be "call". An exhausted/failed VM is inert until reloaded. */
#ifdef SMAUG_PIGEON
sm_object_status sm_pigeon_backend(sm_script_backend *out,
                                   const sm_pigeon_config *config);
/* Compile #!verb and #!event static method(call) entries, validate schemas, and
 * atomically patch their canonical IDs on target. Unmentioned IDs are retained.
 * The caller must authorize editing; source is trusted author code. */
sm_object_status sm_pigeon_install_commands(sm_objects *, sm_object_id target,
                                            const sm_pigeon_config *,
                                            const char *module,
                                            const char *source,
                                            const char *class_name);
#else
static inline sm_object_status sm_pigeon_backend(sm_script_backend *out,
                                                 const sm_pigeon_config *config)
{
    (void)out;
    (void)config;
    return SM_OBJECT_NOT_FOUND;
}
static inline sm_object_status
sm_pigeon_install_commands(sm_objects *w, sm_object_id target,
                           const sm_pigeon_config *c, const char *m,
                           const char *s, const char *k)
{
    (void)w;
    (void)target;
    (void)c;
    (void)m;
    (void)s;
    (void)k;
    return SM_OBJECT_NOT_FOUND;
}

#endif
#endif
