/*
 * sm_import.h - Load a libdiku area_t into the MEEP object world.
 *
 * Rooms become Room objects. Reset M/O/G/E/P commands spawn unique NPC
 * (open Container) and item instances. Exits are hidden objects in the
 * source room (kind=exit, dest/source/reverse) plus exit_<dir> room
 * pointers and a display `exits` string. Opposite directions pair as
 * reverse siblings. Templates without a reset are not instantiated.
 * Native spawn bypasses script creation policy.
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef SM_IMPORT_H
#define SM_IMPORT_H
#include "sm_game.h"
#include <diku.h>
#include <stdint.h>
typedef enum {
    SM_IMPORT_OK,
    SM_IMPORT_INVALID,
    SM_IMPORT_NOMEM,
    SM_IMPORT_PARSE
} sm_import_status;
typedef struct sm_import_stats {
    uint32_t rooms;
    uint32_t mobiles;
    uint32_t items;
    uint32_t exits;
    uint32_t skipped;
} sm_import_stats;
sm_import_status sm_import_area(sm_game *, const area_t *, sm_object_id owner,
                                sm_import_stats *);
sm_import_status sm_import_file(sm_game *, const char *path, sm_object_id owner,
                                sm_import_stats *);
void sm_import_free_area(area_t *);
#endif
