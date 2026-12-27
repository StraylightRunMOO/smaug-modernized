/* Legacy pointer/command bridge. Clean under: -std=c11 -pedantic -Wall -Wextra
 * -Werror */
#include "sm_object_legacy.h"
#include <stdlib.h>
#include <string.h>
typedef struct {
    sm_legacy_kind kind;
    void *pointer;
    sm_object_id id;
} entry;
struct sm_legacy_objects {
    sm_objects *world;
    entry *entries;
    size_t count, refs;
    bool closed;
};
static bool valid_kind(sm_legacy_kind k)
{
    return k >= SM_LEGACY_CHARACTER && k <= SM_LEGACY_ROOM;
}
sm_legacy_objects *sm_legacy_objects_create(sm_objects *w)
{
    if (!w)
        return NULL;
    sm_legacy_objects *a = calloc(1, sizeof(*a));
    if (a) {
        a->world = w;
        a->refs = 1;
    }
    return a;
}
static void drop(sm_legacy_objects *a)
{
    if (--a->refs == 0) {
        free(a->entries);
        free(a);
    }
}
void sm_legacy_objects_destroy(sm_legacy_objects *a)
{
    if (a) {
        a->closed = true;
        a->count = 0;
        drop(a);
    }
}
sm_object_id sm_legacy_object_find(const sm_legacy_objects *a,
                                   sm_legacy_kind kind, const void *ptr)
{
    if (!a || a->closed || !ptr || !valid_kind(kind))
        return SM_OBJECT_NONE;
    for (size_t i = 0; i < a->count; i++)
        if (a->entries[i].kind == kind && a->entries[i].pointer == ptr &&
            sm_object_alive(a->world, a->entries[i].id))
            return a->entries[i].id;
    return SM_OBJECT_NONE;
}
void *sm_legacy_object_pointer(const sm_legacy_objects *a, sm_legacy_kind kind,
                               sm_object_id id)
{
    if (!a || a->closed || !valid_kind(kind) || !sm_object_alive(a->world, id))
        return NULL;
    for (size_t i = 0; i < a->count; i++)
        if (a->entries[i].kind == kind && a->entries[i].id == id)
            return a->entries[i].pointer;
    return NULL;
}
sm_object_status sm_legacy_object_bind(sm_legacy_objects *a,
                                       sm_legacy_kind kind, void *ptr,
                                       sm_object_id id)
{
    if (!a || a->closed || !ptr || !valid_kind(kind))
        return SM_OBJECT_INVALID;
    if (!sm_object_alive(a->world, id))
        return SM_OBJECT_NOT_FOUND;
    for (size_t i = 0; i < a->count; i++)
        if (a->entries[i].kind == kind) {
            if (a->entries[i].pointer == ptr || a->entries[i].id == id)
                return SM_OBJECT_EXISTS;
        }
    if (a->count >= SIZE_MAX / sizeof(entry) - 1)
        return SM_OBJECT_NOMEM;
    entry *next = realloc(a->entries, (a->count + 1) * sizeof(*next));
    if (!next)
        return SM_OBJECT_NOMEM;
    a->entries = next;
    a->entries[a->count++] = (entry){kind, ptr, id};
    return SM_OBJECT_OK;
}
sm_object_status sm_legacy_object_unbind(sm_legacy_objects *a,
                                         sm_legacy_kind kind, void *ptr)
{
    if (!a || a->closed || !ptr || !valid_kind(kind))
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < a->count; i++)
        if (a->entries[i].kind == kind && a->entries[i].pointer == ptr) {
            memmove(a->entries + i, a->entries + i + 1,
                    (a->count - i - 1) * sizeof(entry));
            a->count--;
            return SM_OBJECT_OK;
        }
    return SM_OBJECT_NOT_FOUND;
}
typedef struct {
    sm_legacy_objects *adapter;
    sm_legacy_command_fn command;
} command;
static void release_command(void *code)
{
    command *c = code;
    drop(c->adapter);
    free(c);
}
static sm_object_status invoke_command(void *code, const sm_verb_call *call,
                                       sm_value *out)
{
    command *c = code;
    (void)out;
    void *actor =
        sm_legacy_object_pointer(c->adapter, SM_LEGACY_CHARACTER, call->actor);
    if (!actor)
        return SM_OBJECT_NOT_FOUND;
    if (call->argc != 1 || call->args[0].kind != SM_VALUE_STRING ||
        !call->args[0].as.string)
        return SM_OBJECT_INVALID;
    size_t n = strlen(call->args[0].as.string);
    char *argument = malloc(n + 1);
    if (!argument)
        return SM_OBJECT_NOMEM;
    memcpy(argument, call->args[0].as.string, n + 1);
    c->command(actor, argument);
    free(argument);
    return SM_OBJECT_OK;
}
sm_object_status sm_legacy_object_command(sm_legacy_objects *a, sm_object_id id,
                                          const char *name,
                                          sm_legacy_command_fn fn)
{
    if (!a || a->closed || !fn)
        return SM_OBJECT_INVALID;
    command *c = malloc(sizeof(*c));
    if (!c)
        return SM_OBJECT_NOMEM;
    *c = (command){a, fn};
    a->refs++;
    sm_verb_patch p = {name, {invoke_command, c, release_command}};
    sm_object_status rc = sm_object_patch(a->world, id, &p, 1);
    if (rc != SM_OBJECT_OK)
        release_command(c);
    return rc;
}

void sm_legacy_objects_each(sm_legacy_objects *a, sm_legacy_identity_fn fn,
                            void *user)
{
    if (!a || a->closed || !fn)
        return;
    for (size_t i = 0; i < a->count; i++)
        if (sm_object_alive(a->world, a->entries[i].id))
            fn(a->entries[i].kind, a->entries[i].pointer, a->entries[i].id,
               user);
}
