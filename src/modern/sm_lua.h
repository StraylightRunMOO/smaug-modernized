/*
 * sm_lua.h - Embedded Lua VM for SMAUG (MOO-like verbs and progs)
 *
 * One lua_State per MUD instance, fed by DUAF SCRP sections: each script
 * compiles to a named entry in the `mud.verb` registry, callable as
 *
 *      mud.verb["120:gatekeeper/on_enter"](actor, arg)
 *
 * Host surface (v1, deliberately small):
 *      mud.say(text)     -> routes to the loop output callback
 *      mud.log(text)     -> server log
 *      mud.pulse()       -> current pulse number
 *
 * Safety:
 *   - restricted library set (base/string/table/math/utf8); no io/os/debug
 *   - instruction-count hook caps any single call (default 1M)
 *   - custom allocator routes every Lua byte through the instance heap
 *     (Lua's realloc-style alloc gives us osize, so no size headers are
 *     needed beyond sm_heap's own)
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 *              -fsanitize=address,undefined
 */
#ifndef SM_LUA_H
#define SM_LUA_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "sm_alloc.h"
#include "sm_duaf.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SM_LUA_DEFAULT_INSTR_LIMIT 1000000u

typedef struct sm_lua_t sm_lua_t;

/* host output route for mud.say; loop layer wires this to a connection
 * or to the whole instance (broadcast). */
typedef void (*sm_lua_say_fn)(void *user, const char *text);

typedef struct sm_lua_config_t {
    sm_lua_say_fn on_say;
    void         *user;
    uint32_t      instruction_limit;   /* 0 = default */
} sm_lua_config_t;

#ifdef SMAUG_LUA
sm_lua_t *sm_lua_create(sm_region_t *region, const sm_lua_config_t *cfg);
void      sm_lua_destroy(sm_lua_t *vm);

/* Compile and register all scripts of an area (SCRP section from DUAF).
 * area_vnum prefixes the registry key ("<vnum>:<script-name>").
 * Returns 0 ok, -1 on compile error (details logged via mud.log hook). */
int sm_lua_load_scripts(sm_lua_t *vm, int area_vnum,
                        const sm_duaf_scripts_t *scripts);

/* Call a registered verb. Returns 0 ok, <0 on error (message logged).
 * actor/arg are opaque strings at this layer; the game bridge maps them
 * to CHAR_DATA pointers and argument text once glued to legacy. */
int sm_lua_call_verb(sm_lua_t *vm, const char *verb_key,
                     const char *actor, const char *arg);

/* Convenience: call verb "<vnum>:<name>". */
int sm_lua_call(sm_lua_t *vm, int area_vnum, const char *name,
                const char *actor, const char *arg);

/* Iterate all registered verbs: cb is called once per "<vnum>:<name>"
 * registry key (parsed back into vnum + name). */
typedef void (*sm_lua_verb_iter_fn)(void *user, int area_vnum,
                                    const char *name);
void sm_lua_each_verb(sm_lua_t *vm, sm_lua_verb_iter_fn cb, void *user);

/* Force a GC step (called from pulse hook). */
void sm_lua_gc_step(sm_lua_t *vm);

#else
static inline sm_lua_t *sm_lua_create(sm_region_t *r, const sm_lua_config_t *c) { (void)r; (void)c; return NULL; }
static inline void sm_lua_destroy(sm_lua_t *v) { (void)v; }
static inline int sm_lua_load_scripts(sm_lua_t *v,int n,const sm_duaf_scripts_t *s) { (void)v;(void)n;(void)s;return -1; }
static inline int sm_lua_call(sm_lua_t *v,int n,const char *c,const char *a,const char *b) { (void)v;(void)n;(void)c;(void)a;(void)b;return -1; }
static inline int sm_lua_call_verb(sm_lua_t *v,const char *c,const char *a,const char *b) { (void)v;(void)c;(void)a;(void)b;return -1; }
typedef void (*sm_lua_verb_iter_fn)(void *, int, const char *);
static inline void sm_lua_each_verb(sm_lua_t *v,sm_lua_verb_iter_fn f,void *u) { (void)v;(void)f;(void)u; }
static inline void sm_lua_gc_step(sm_lua_t *v) { (void)v; }
#endif

#ifdef __cplusplus
}
#endif
#endif /* SM_LUA_H */
