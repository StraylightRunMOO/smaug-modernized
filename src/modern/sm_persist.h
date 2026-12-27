/*
 * sm_persist.h - Opt-in SQLite checkpoint for the MEEP object world.
 * Durable IDs are positive int64 values, independent of runtime handles.
 * Checkpoints capture graph, properties, creators and Pigeon package source.
 * VM heaps, native callbacks, connections and DUAF areas are not stored.
 * One writer connection; WAL + FULL synchronous. Native builds only.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef SM_PERSIST_H
#define SM_PERSIST_H
#include "sm_game.h"
#define SM_PERSIST_SCHEMA_VERSION 1
typedef enum {
    SM_PERSIST_OK,
    SM_PERSIST_INVALID,
    SM_PERSIST_NOMEM,
    SM_PERSIST_IO,
    SM_PERSIST_SCHEMA,
    SM_PERSIST_BUSY,
    SM_PERSIST_COMPILE
} sm_persist_status;
typedef struct sm_persist sm_persist;
#ifdef SMAUG_PERSIST
sm_persist *sm_persist_open(const char *path);
void sm_persist_close(sm_persist *);
int64_t sm_persist_sequence(const sm_persist *);
sm_persist_status sm_persist_checkpoint(sm_persist *, sm_game *);
/* Load into an empty object world and bind a game to restored prototypes. */
sm_persist_status sm_persist_restore(sm_persist *, sm_objects *, sm_region_t *,
                                     sm_game **out);
#else
static inline sm_persist *sm_persist_open(const char *path)
{
    (void)path;
    return NULL;
}
static inline void sm_persist_close(sm_persist *p) { (void)p; }
static inline int64_t sm_persist_sequence(const sm_persist *p)
{
    (void)p;
    return 0;
}
static inline sm_persist_status sm_persist_checkpoint(sm_persist *p, sm_game *g)
{
    (void)p;
    (void)g;
    return SM_PERSIST_IO;
}
static inline sm_persist_status sm_persist_restore(sm_persist *p, sm_objects *w,
                                                   sm_region_t *r, sm_game **o)
{
    (void)p;
    (void)w;
    (void)r;
    (void)o;
    return SM_PERSIST_IO;
}
#endif
#endif
