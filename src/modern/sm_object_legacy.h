/*
 * sm_object_legacy.h - Optional identity/command adapter for legacy custom C.
 * Existing CHAR_DATA/OBJ_DATA/ROOM_INDEX_DATA layouts remain authoritative.
 * Bind/unbind at creation/extraction boundaries; never persist raw pointers.
 * No core header depends on mud.h. This preserves source-level callbacks,
 * not binary plugins or arbitrary direct-field access after entity migration.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef SM_OBJECT_LEGACY_H
#define SM_OBJECT_LEGACY_H
#include "sm_object.h"
typedef enum {
    SM_LEGACY_CHARACTER,
    SM_LEGACY_ITEM,
    SM_LEGACY_ROOM
} sm_legacy_kind;
typedef struct sm_legacy_objects sm_legacy_objects;
sm_legacy_objects *sm_legacy_objects_create(sm_objects *objects);
/* Close the adapter before destroying its object runtime. Registered wrappers
 * become inert; their retained adapter storage is freed when code is retired.
 */
void sm_legacy_objects_destroy(sm_legacy_objects *adapter);
sm_object_status sm_legacy_object_bind(sm_legacy_objects *, sm_legacy_kind,
                                       void *pointer, sm_object_id);
sm_object_status sm_legacy_object_unbind(sm_legacy_objects *, sm_legacy_kind,
                                         void *pointer);
sm_object_id sm_legacy_object_find(const sm_legacy_objects *, sm_legacy_kind,
                                   const void *pointer);
void *sm_legacy_object_pointer(const sm_legacy_objects *, sm_legacy_kind,
                               sm_object_id);
typedef void (*sm_legacy_identity_fn)(sm_legacy_kind, const void *,
                                      sm_object_id, void *);
void sm_legacy_objects_each(sm_legacy_objects *, sm_legacy_identity_fn, void *);
/* Custom DO_FUN-style wrappers can cast actor to CHAR_DATA* and call old code.
 * Exactly one string argument is accepted, preserving the old command shape.
 * The adapter does not grant authority: the host must authorize the call. */
/* Argument storage is a private mutable copy for old DO_FUN parsers. */
#define SM_LEGACY_COMMAND_ADAPTER(wrapper, actor_type, legacy_function)        \
    static void wrapper(void *actor, char *argument)                           \
    {                                                                          \
        legacy_function((actor_type *)actor, argument);                        \
    }
typedef void (*sm_legacy_command_fn)(void *actor, char *argument);
sm_object_status sm_legacy_object_command(sm_legacy_objects *, sm_object_id,
                                          const char *verb,
                                          sm_legacy_command_fn);
#endif
