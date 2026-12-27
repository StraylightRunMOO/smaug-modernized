#define _POSIX_C_SOURCE 200809L
#include "sm_game.h"
#include "sm_game_core_source.h"
const char *sm_game_core_source(void) { return (const char *)sm_game_source; }
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define ENTITIES SM_COMMAND_TARGETS
#define WORDS 32u
typedef struct {
    char name[SM_COMMAND_FORM], words[WORDS][SM_COMMAND_WORD],
        plural[WORDS][SM_COMMAND_WORD];
    const char *nouns[WORDS], *plurals[WORDS], *adjectives[WORDS],
        *capabilities[1];
    size_t count;
} vocabulary;
struct sm_game {
    sm_objects *objects;
    sm_region_t *region;
    sm_object_id prototypes[SM_GAME_TYPES], system;
    sm_connections *connections;
    sm_pigeon_config pigeon;
    sm_game_write_fn write;
    void *write_user;
    sm_game_move_fn move;
    void *move_user;
    sm_game_travel_fn travel;
    void *travel_user;
    sm_command_entity scene[ENTITIES];
    vocabulary vocabulary[ENTITIES];
    size_t scene_count;
    bool scene_limit;
    sm_object_id pending_actor;
    char pending_input[SM_COMMAND_INPUT];
    sm_command_diagnostic pending;
    bool pending_active;
    uint64_t rng, pulses;
};
static sm_object_id property_object(sm_objects *, sm_object_id, const char *);
static sm_object_status ensure_exit_factory(sm_game *);
static void rng_seed(sm_game *g, uint64_t seed)
{
    g->rng = seed ? seed : UINT64_C(0x9E3779B97F4A7C15);
}
sm_objects *sm_game_objects(sm_game *g) { return g ? g->objects : NULL; }
sm_object_id sm_game_prototype(const sm_game *g, sm_game_type type)
{
    return g && type >= 0 && type < SM_GAME_TYPES ? g->prototypes[type] : 0;
}
static sm_object_status text_set(sm_objects *w, sm_object_id id,
                                 const char *name, const char *text)
{
    sm_value v = {.kind = SM_VALUE_STRING, .as.string = (char *)text};
    return sm_object_set(w, id, name, &v);
}
static sm_object_status obj_set(sm_objects *w, sm_object_id id, const char *name,
                                sm_object_id target)
{
    sm_value v = {.kind = SM_VALUE_OBJECT, .as.object = target};
    return sm_object_set(w, id, name, &v);
}
static bool truthy(const sm_value *v)
{
    if (!v)
        return false;
    if (v->kind == SM_VALUE_BOOL)
        return v->as.boolean;
    if (v->kind == SM_VALUE_INT)
        return v->as.integer != 0;
    if (v->kind == SM_VALUE_NIL)
        return false;
    return true;
}
static sm_object_status default_accepts(sm_objects *w, sm_object_id dest)
{
    sm_object_info info;
    if (sm_object_info_get(w, dest, &info) != SM_OBJECT_OK)
        return SM_OBJECT_NOT_FOUND;
    if ((info.flags & SM_OBJECT_CONTAINER) && (info.flags & SM_OBJECT_OPEN) &&
        !(info.flags & SM_OBJECT_LOCKED))
        return SM_OBJECT_OK;
    return SM_OBJECT_DENIED;
}
static sm_object_status verb_accepts(void *code, const sm_verb_call *call,
                                     sm_value *result)
{
    (void)code;
    if (!call || call->argc < 1 || call->args[0].kind != SM_VALUE_OBJECT)
        return SM_OBJECT_INVALID;
    sm_object_status rc = default_accepts(call->objects, call->receiver);
    result->kind = SM_VALUE_BOOL;
    result->as.boolean = rc == SM_OBJECT_OK;
    return SM_OBJECT_OK;
}
static sm_object_status verb_noop(void *code, const sm_verb_call *call,
                                  sm_value *result)
{
    (void)code;
    (void)call;
    result->kind = SM_VALUE_NIL;
    return SM_OBJECT_OK;
}
static sm_object_status verb_get_name(void *code, const sm_verb_call *call,
                                      sm_value *result)
{
    (void)code;
    sm_object_status rc =
        sm_object_get(call->objects, call->receiver, "name", result, NULL);
    if (rc != SM_OBJECT_NOT_FOUND)
        return rc;
    char *empty = malloc(1);
    if (!empty)
        return SM_OBJECT_NOMEM;
    empty[0] = '\0';
    result->kind = SM_VALUE_STRING;
    result->as.string = empty;
    return SM_OBJECT_OK;
}
static sm_object_status verb_set_name(void *code, const sm_verb_call *call,
                                      sm_value *result)
{
    (void)code;
    if (!call || call->argc < 1 || call->args[0].kind != SM_VALUE_STRING ||
        !call->args[0].as.string)
        return SM_OBJECT_INVALID;
    result->kind = SM_VALUE_NIL;
    return sm_object_set(call->objects, call->receiver, "name", &call->args[0]);
}
static sm_object_status install_root_verbs(sm_game *g)
{
    sm_verb_patch patch[] = {
        {"accepts", {verb_accepts, NULL, NULL}},
        {"do_leave", {verb_noop, NULL, NULL}},
        {"do_arrive", {verb_noop, NULL, NULL}},
        {"get_name", {verb_get_name, NULL, NULL}},
        {"set_name", {verb_set_name, NULL, NULL}},
    };
    return sm_object_patch(g->objects, g->prototypes[SM_GAME_OBJECT], patch,
                           sizeof patch / sizeof patch[0]);
}
static sm_object_status call_optional(sm_game *g, sm_object_id receiver,
                                      sm_object_id actor, const char *name,
                                      const sm_value *args, size_t argc)
{
    sm_value result = {0};
    sm_object_status rc =
        sm_object_call(g->objects, receiver, actor, name, args, argc, &result);
    sm_value_clear(&result);
    if (rc == SM_OBJECT_NOT_FOUND)
        return SM_OBJECT_OK;
    return rc;
}
sm_game *sm_game_create(sm_objects *w, sm_region_t *region)
{
    if (!w || !region)
        return NULL;
    sm_game *g = calloc(1, sizeof(*g));
    if (!g)
        return NULL;
    g->objects = w;
    g->region = region;
    g->pigeon = (sm_pigeon_config){.region = region, .game = g};
    const char *names[] = {"Object", "Player", "Room", "Thing", "Container"};
    uint64_t flags[] = {0,
                        SM_OBJECT_PLAYER | SM_OBJECT_CONTAINER | SM_OBJECT_OPEN,
                        SM_OBJECT_ROOM | SM_OBJECT_CONTAINER | SM_OBJECT_OPEN,
                        SM_OBJECT_THING | SM_OBJECT_PORTABLE,
                        SM_OBJECT_THING | SM_OBJECT_PORTABLE |
                            SM_OBJECT_CONTAINER | SM_OBJECT_OPEN};
    for (size_t i = 0; i < SM_GAME_TYPES; i++) {
        sm_object_id id;
        if (sm_object_create(w, &id) != SM_OBJECT_OK)
            goto fail;
        g->prototypes[i] = id;
        if (sm_object_flags_set(w, id, flags[i] | SM_OBJECT_PROTOTYPE) !=
                SM_OBJECT_OK ||
            text_set(w, id, "name", names[i]) != SM_OBJECT_OK ||
            sm_object_creation_set(w, id,
                                   i == SM_GAME_PLAYER ? SM_CREATE_CLOSED
                                                       : SM_CREATE_PUBLIC,
                                   NULL, 0) != SM_OBJECT_OK)
            goto fail;
        if (i && sm_object_attach(
                     w, id, "object",
                     g->prototypes[i == SM_GAME_CONTAINER ? SM_GAME_THING
                                                          : SM_GAME_OBJECT]) !=
                     SM_OBJECT_OK)
            goto fail;
    }
    if (sm_object_create(w, &g->system) != SM_OBJECT_OK ||
        sm_object_owner_set(w, g->system, g->system) != SM_OBJECT_OK ||
        sm_object_creation_set(w, g->system, SM_CREATE_CLOSED, NULL, 0) !=
            SM_OBJECT_OK ||
        text_set(w, g->system, "name", "System") != SM_OBJECT_OK ||
        sm_object_attach(w, g->system, "object",
                         g->prototypes[SM_GAME_OBJECT]) != SM_OBJECT_OK)
        goto fail;
    for (size_t i = 0; i < SM_GAME_TYPES; i++) {
        sm_value proto = {.kind = SM_VALUE_OBJECT,
                          .as.object = g->prototypes[i]};
        if (sm_object_set(w, g->system, names[i], &proto) != SM_OBJECT_OK)
            goto fail;
    }
    rng_seed(g, (uint64_t)time(NULL) ^ (uint64_t)(uintptr_t)g);
    if (ensure_exit_factory(g) != SM_OBJECT_OK)
        goto fail;
    if (install_root_verbs(g) != SM_OBJECT_OK)
        goto fail;
    return g;
fail:
    if (g->system)
        (void)sm_object_delete(w, g->system);
    for (size_t i = 0; i < SM_GAME_TYPES; i++)
        if (g->prototypes[i])
            (void)sm_object_delete(w, g->prototypes[i]);
    free(g);
    return NULL;
}
sm_game *sm_game_bind(sm_objects *w, sm_region_t *region,
                      const sm_object_id prototypes[SM_GAME_TYPES],
                      sm_object_id system)
{
    if (!w || !region || !prototypes || !sm_object_alive(w, system))
        return NULL;
    for (size_t i = 0; i < SM_GAME_TYPES; i++)
        if (!sm_object_alive(w, prototypes[i]))
            return NULL;
    sm_game *g = calloc(1, sizeof(*g));
    if (!g)
        return NULL;
    g->objects = w;
    g->region = region;
    g->system = system;
    g->pigeon = (sm_pigeon_config){.region = region, .game = g};
    memcpy(g->prototypes, prototypes, sizeof g->prototypes);
    rng_seed(g, (uint64_t)time(NULL) ^ (uint64_t)(uintptr_t)g);
    if (ensure_exit_factory(g) != SM_OBJECT_OK ||
        install_root_verbs(g) != SM_OBJECT_OK) {
        free(g);
        return NULL;
    }
    return g;
}
void sm_game_destroy(sm_game *g) { free(g); }
sm_object_id sm_game_system(const sm_game *g) { return g ? g->system : 0; }
void sm_game_set_connections(sm_game *g, sm_connections *c)
{
    if (g)
        g->connections = c;
}
static bool same_place(sm_objects *w, sm_object_id a, sm_object_id b)
{
    sm_object_info ia, ib;
    if (sm_object_info_get(w, a, &ia) != SM_OBJECT_OK ||
        sm_object_info_get(w, b, &ib) != SM_OBJECT_OK)
        return false;
    if (a == b)
        return true;
    if (ib.location == a || ia.location == b)
        return true;
    return ia.location && ia.location == ib.location;
}
sm_object_status sm_game_notify(sm_game *g, sm_object_id actor,
                                sm_object_id target, const char *text)
{
    sm_object_status rc;
    if (!g || !g->connections)
        return SM_OBJECT_NOT_FOUND;
    sm_object_info info;
    if (!sm_object_alive(g->objects, actor) ||
        sm_object_info_get(g->objects, target, &info) != SM_OBJECT_OK)
        return SM_OBJECT_NOT_FOUND;
    bool peer = g->connections && sm_connection_bound(g->connections, actor) &&
                sm_connection_bound(g->connections, target);
    if (target != actor && info.owner != actor &&
        !same_place(g->objects, actor, target) && !peer)
        return SM_OBJECT_DENIED;
    rc = sm_connections_notify(g->connections, target, text);
    if (rc == SM_OBJECT_NOT_FOUND)
        return SM_OBJECT_OK;
    return rc;
}
typedef struct {
    sm_object_id ids[SM_CONNECTION_LIMIT];
    size_t count;
} connected_acc;
static bool collect_connected(uint32_t id, sm_object_id object, void *user)
{
    connected_acc *acc = user;
    (void)id;
    if (!object)
        return true;
    for (size_t i = 0; i < acc->count; i++)
        if (acc->ids[i] == object)
            return true;
    if (acc->count < SM_CONNECTION_LIMIT)
        acc->ids[acc->count++] = object;
    return true;
}
sm_object_status sm_game_connected(sm_game *g, sm_value *out)
{
    if (!g || !out)
        return SM_OBJECT_INVALID;
    connected_acc acc = {0};
    if (g->connections)
        (void)sm_connections_each(g->connections, collect_connected, &acc);
    sm_value v = {.kind = SM_VALUE_OBJECTS, .as.objects = {NULL, acc.count}};
    if (acc.count) {
        v.as.objects.items = calloc(acc.count, sizeof(sm_object_id));
        if (!v.as.objects.items)
            return SM_OBJECT_NOMEM;
        memcpy(v.as.objects.items, acc.ids, acc.count * sizeof(sm_object_id));
    }
    sm_value_clear(out);
    *out = v;
    return SM_OBJECT_OK;
}
sm_object_status sm_game_call(sm_game *g, sm_object_id actor,
                              sm_object_id receiver, const char *verb,
                              const sm_value *args, size_t argc,
                              sm_value *result)
{
    if (!g || !verb || (!args && argc) || !result)
        return SM_OBJECT_INVALID;
    if (!sm_object_alive(g->objects, actor) ||
        !sm_object_alive(g->objects, receiver))
        return SM_OBJECT_NOT_FOUND;
    return sm_object_call(g->objects, receiver, actor, verb, args, argc,
                          result);
}
static sm_object_status require_owner(sm_game *g, sm_object_id actor,
                                      sm_object_id id, sm_object_info *info)
{
    if (sm_object_info_get(g->objects, id, info) != SM_OBJECT_OK)
        return SM_OBJECT_NOT_FOUND;
    if (actor != id && info->owner != actor)
        return SM_OBJECT_DENIED;
    return SM_OBJECT_OK;
}
sm_object_status sm_game_attach(sm_game *g, sm_object_id actor, sm_object_id id,
                                const char *role, sm_object_id part)
{
    sm_object_info info;
    sm_object_status rc;
    if (!g || !role)
        return SM_OBJECT_INVALID;
    rc = require_owner(g, actor, id, &info);
    if (rc != SM_OBJECT_OK)
        return rc;
    return sm_object_attach(g->objects, id, role, part);
}
sm_object_status sm_game_detach(sm_game *g, sm_object_id actor, sm_object_id id,
                                const char *role, sm_object_id part)
{
    sm_object_info info;
    sm_object_status rc;
    if (!g || !role)
        return SM_OBJECT_INVALID;
    rc = require_owner(g, actor, id, &info);
    if (rc != SM_OBJECT_OK)
        return rc;
    return sm_object_detach(g->objects, id, role, part);
}
sm_object_status sm_game_recycle(sm_game *g, sm_object_id actor, sm_object_id id)
{
    sm_object_info info;
    sm_object_status rc;
    if (!g)
        return SM_OBJECT_INVALID;
    rc = require_owner(g, actor, id, &info);
    if (rc != SM_OBJECT_OK)
        return rc;
    if (id == g->system ||
        (info.flags & (SM_OBJECT_PROTOTYPE | SM_OBJECT_PLAYER | SM_OBJECT_ROOM)))
        return SM_OBJECT_DENIED;
    return sm_object_delete(g->objects, id);
}
void sm_game_seed(sm_game *g, uint64_t seed)
{
    if (g)
        rng_seed(g, seed);
}
static uint64_t rng_next(sm_game *g)
{
    uint64_t x = g->rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g->rng = x;
    return x * UINT64_C(2685821657736338717);
}
double sm_game_random(sm_game *g)
{
    if (!g)
        return 0.0;
    return (double)(rng_next(g) >> 11) * (1.0 / 9007199254740992.0);
}
int64_t sm_game_dice(sm_game *g, int64_t n, int64_t sides)
{
    if (!g || n < 1 || sides < 1 || n > 100 || sides > 1000)
        return -1;
    int64_t sum = 0;
    for (int64_t i = 0; i < n; i++)
        sum += 1 + (int64_t)(rng_next(g) % (uint64_t)sides);
    return sum;
}
int64_t sm_game_time(void) { return (int64_t)time(NULL); }
uint64_t sm_game_pulses(const sm_game *g) { return g ? g->pulses : 0; }
sm_object_status sm_game_pulse(sm_game *g)
{
    if (!g)
        return SM_OBJECT_INVALID;
    if (g->pulses < UINT64_MAX)
        g->pulses++;
    return call_optional(g, g->system, g->system, "heartbeat", NULL, 0);
}
sm_object_status sm_game_spawn(sm_game *g, sm_game_type type,
                               sm_object_id owner, const char *name,
                               sm_object_id *out)
{
    if (!g || type < 0 || type >= SM_GAME_TYPES || !name || !out)
        return SM_OBJECT_INVALID;
    sm_object_id id = 0;
    sm_object_status rc = sm_object_create(g->objects, &id);
    if (rc != SM_OBJECT_OK)
        return rc;
    sm_object_info p;
    (void)sm_object_info_get(g->objects, g->prototypes[type], &p);
    rc = sm_object_prototype_set(g->objects, id, g->prototypes[type]);
    if (rc == SM_OBJECT_OK)
        rc =
            sm_object_flags_set(g->objects, id, p.flags & ~SM_OBJECT_PROTOTYPE);
    if (rc == SM_OBJECT_OK)
        rc = sm_object_owner_set(g->objects, id,
                                 type == SM_GAME_PLAYER && !owner ? id : owner);
    if (rc == SM_OBJECT_OK)
        rc = text_set(g->objects, id, "name", name);
    if (rc == SM_OBJECT_OK && type == SM_GAME_PLAYER) {
        sm_value zero = {.kind = SM_VALUE_INT, .as.integer = 0};
        rc = sm_object_set(g->objects, id, "gold", &zero);
        if (rc == SM_OBJECT_OK)
            rc = sm_object_set(g->objects, id, "silver", &zero);
        if (rc == SM_OBJECT_OK)
            rc = sm_object_set(g->objects, id, "copper", &zero);
    }
    if (rc == SM_OBJECT_OK && type == SM_GAME_ROOM)
        rc = text_set(g->objects, id, "exits", "");
    if (rc != SM_OBJECT_OK) {
        (void)sm_object_delete(g->objects, id);
        return rc;
    }
    *out = id;
    return SM_OBJECT_OK;
}
sm_object_status sm_game_read(sm_game *g, sm_object_id id, const char *name,
                              sm_value *out)
{
    if (!g || !name || !out)
        return SM_OBJECT_INVALID;
    if (!strcmp(name, "name")) {
        sm_object_status rc =
            sm_object_call(g->objects, id, id, "get_name", NULL, 0, out);
        if (rc != SM_OBJECT_NOT_FOUND)
            return rc;
    }
    sm_object_status rc = sm_object_get(g->objects, id, name, out, NULL);
    if (rc == SM_OBJECT_OK && !strcmp(name, "contents")) {
        size_t n = 0;
        for (size_t i = 0; i < out->as.objects.count; i++) {
            sm_object_info info;
            if (sm_object_info_get(g->objects, out->as.objects.items[i],
                                   &info) == SM_OBJECT_OK &&
                !(info.flags & SM_OBJECT_HIDDEN))
                out->as.objects.items[n++] = out->as.objects.items[i];
        }
        out->as.objects.count = n;
    }
    return rc;
}
sm_object_status sm_game_write(sm_game *g, sm_object_id actor, sm_object_id id,
                               const char *name, const sm_value *value)
{
    if (!g || !name || !value)
        return SM_OBJECT_INVALID;
    sm_object_info info;
    if (sm_object_info_get(g->objects, id, &info) != SM_OBJECT_OK)
        return SM_OBJECT_NOT_FOUND;
    if (!strcmp(name, "_location") || !strcmp(name, "contents"))
        return SM_OBJECT_DENIED;
    if (!strcmp(name, "location")) {
        sm_object_id dest = 0;
        if (value->kind == SM_VALUE_OBJECT)
            dest = value->as.object;
        else if (value->kind == SM_VALUE_STRING && value->as.string) {
            char *end = NULL;
            unsigned long long n = strtoull(value->as.string, &end, 10);
            if (!end || *end || n == 0)
                return SM_OBJECT_INVALID;
            dest = (sm_object_id)n;
        } else
            return SM_OBJECT_INVALID;
        if (actor == id)
            return sm_game_relocate(g, actor, id, dest);
        return sm_game_move(g, actor, &id, 1, dest);
    }
    if (!actor || info.owner != actor)
        return SM_OBJECT_DENIED;
    if (!strcmp(name, "name")) {
        sm_value result = {0};
        sm_object_status rc =
            sm_object_call(g->objects, id, actor, "set_name", value, 1, &result);
        sm_value_clear(&result);
        if (rc != SM_OBJECT_NOT_FOUND)
            return rc;
        return sm_object_set(g->objects, id, name, value);
    }
    if (g->write) {
        sm_object_status rc = g->write(g->write_user, actor, id, name, value);
        if (rc != SM_OBJECT_NOT_FOUND)
            return rc;
    }
    sm_value converted = *value;
    if ((!strcmp(name, "flags") || !strcmp(name, "creation_policy")) &&
        value->kind == SM_VALUE_NUMBER) {
        double n = value->as.number;
        if (!isfinite(n) || n < 0 || n > 9007199254740991.0 || floor(n) != n)
            return SM_OBJECT_INVALID;
        converted.kind = SM_VALUE_INT;
        converted.as.integer = (int64_t)n;
        value = &converted;
    }
    if (!strcmp(name, "flags")) {
        if (value->kind != SM_VALUE_INT || value->as.integer < 0 ||
            (((uint64_t)value->as.integer & ~SM_OBJECT_USER_FLAGS) &&
             ((uint64_t)value->as.integer & ~SM_OBJECT_USER_FLAGS) !=
                 (info.flags & ~SM_OBJECT_USER_FLAGS)))
            return SM_OBJECT_DENIED;
        return sm_object_flags_set(g->objects, id,
                                   (info.flags & ~SM_OBJECT_USER_FLAGS) |
                                       (uint64_t)value->as.integer);
    }
    if (!strcmp(name, "creation_policy")) {
        if (value->kind != SM_VALUE_INT ||
            value->as.integer < SM_CREATE_OWNER ||
            value->as.integer > SM_CREATE_CLOSED)
            return SM_OBJECT_INVALID;
        sm_value creators = {0};
        sm_object_status rc =
            sm_object_get(g->objects, id, "creators", &creators, NULL);
        if (rc == SM_OBJECT_OK)
            rc = sm_object_creation_set(
                g->objects, id, (sm_creation_policy)value->as.integer,
                creators.as.objects.items, creators.as.objects.count);
        sm_value_clear(&creators);
        return rc;
    }
    if (!strcmp(name, "creators")) {
        if (value->kind != SM_VALUE_OBJECTS)
            return SM_OBJECT_INVALID;
        return sm_object_creation_set(g->objects, id, info.creation_policy,
                                      value->as.objects.items,
                                      value->as.objects.count);
    }
    return sm_object_set(g->objects, id, name, value);
}
sm_object_status sm_game_instantiate(sm_game *g, sm_object_id actor,
                                     sm_object_id proto, const char *name,
                                     sm_object_id *out)
{
    if (!g || !name || !out)
        return SM_OBJECT_INVALID;
    sm_object_id id = 0;
    sm_object_status rc = sm_object_instantiate(g->objects, proto, actor, &id);
    if (rc != SM_OBJECT_OK)
        return rc;
    rc = text_set(g->objects, id, "name", name);
    if (rc != SM_OBJECT_OK) {
        (void)sm_object_delete(g->objects, id);
        return rc;
    }
    *out = id;
    return SM_OBJECT_OK;
}
void sm_game_set_write_hook(sm_game *g, sm_game_write_fn fn, void *user)
{
    if (g) {
        g->write = fn;
        g->write_user = user;
    }
}
void sm_game_set_move_hook(sm_game *g, sm_game_move_fn fn, void *user)
{
    if (g) {
        g->move = fn;
        g->move_user = user;
    }
}
void sm_game_set_travel_hook(sm_game *g, sm_game_travel_fn fn, void *user)
{
    if (g) {
        g->travel = fn;
        g->travel_user = user;
    }
}
static const char *normalize_dir(const char *dir, char *out, size_t cap)
{
    static const char *names[] = {"north",      "east",      "south",
                                  "west",       "up",        "down",
                                  "northeast",  "northwest", "southeast",
                                  "southwest"};
    static const char *abbr[] = {"n", "e", "s", "w", "u", "d",
                                 "ne", "nw", "se", "sw"};
    if (!dir || !out || cap < 12)
        return NULL;
    size_t n = 0;
    for (const char *p = dir; *p && n + 1 < cap; p++)
        if (!isspace((unsigned char)*p))
            out[n++] = (char)tolower((unsigned char)*p);
    out[n] = 0;
    for (size_t i = 0; i < 10; i++)
        if (!strcmp(out, names[i]) || !strcmp(out, abbr[i]))
            return names[i];
    return NULL;
}
static const char *reverse_dir(const char *dir)
{
    static const char *names[] = {"north",     "east",      "south",
                                  "west",      "up",        "down",
                                  "northeast", "northwest", "southeast",
                                  "southwest"};
    static const char *revs[] = {"south",     "west",      "north",
                                 "east",      "down",      "up",
                                 "southwest", "southeast", "northwest",
                                 "northeast"};
    for (size_t i = 0; i < 10; i++)
        if (!strcmp(dir, names[i]))
            return revs[i];
    return NULL;
}
static bool kind_is(sm_objects *w, sm_object_id id, const char *want)
{
    sm_value k = {0};
    bool ok = sm_object_get(w, id, "kind", &k, NULL) == SM_OBJECT_OK &&
              k.kind == SM_VALUE_STRING && k.as.string &&
              !strcmp(k.as.string, want);
    sm_value_clear(&k);
    return ok;
}
static sm_object_id find_exit(sm_objects *w, sm_object_id room, const char *dir)
{
    sm_value contents = {0}, direction = {0};
    sm_object_id found = 0;
    if (sm_object_contents(w, room, &contents) != SM_OBJECT_OK)
        return 0;
    for (size_t i = 0; i < contents.as.objects.count; i++) {
        sm_object_id id = contents.as.objects.items[i];
        if (!kind_is(w, id, "exit"))
            continue;
        if (sm_object_get(w, id, "direction", &direction, NULL) ==
                SM_OBJECT_OK &&
            direction.kind == SM_VALUE_STRING && direction.as.string &&
            !strcmp(direction.as.string, dir))
            found = id;
        sm_value_clear(&direction);
        if (found)
            break;
    }
    sm_value_clear(&contents);
    return found;
}
static sm_object_id property_object(sm_objects *w, sm_object_id id,
                                    const char *name)
{
    sm_value v = {0};
    sm_object_id out = 0;
    if (sm_object_get(w, id, name, &v, NULL) == SM_OBJECT_OK &&
        v.kind == SM_VALUE_OBJECT)
        out = v.as.object;
    sm_value_clear(&v);
    return out;
}
static sm_object_status ensure_exit_factory(sm_game *g)
{
    if (property_object(g->objects, g->system, "Exit"))
        return SM_OBJECT_OK;
    sm_object_id id = 0;
    sm_object_status rc =
        sm_game_spawn(g, SM_GAME_OBJECT, g->system, "Exit", &id);
    if (rc != SM_OBJECT_OK)
        return rc;
    rc = sm_object_flags_set(g->objects, id,
                             SM_OBJECT_PROTOTYPE | SM_OBJECT_HIDDEN);
    if (rc == SM_OBJECT_OK)
        rc = text_set(g->objects, id, "kind", "exit");
    if (rc == SM_OBJECT_OK)
        rc = sm_object_creation_set(g->objects, id, SM_CREATE_PUBLIC, NULL, 0);
    if (rc == SM_OBJECT_OK)
        rc = obj_set(g->objects, g->system, "Exit", id);
    if (rc != SM_OBJECT_OK) {
        (void)sm_object_delete(g->objects, id);
        return rc;
    }
    return SM_OBJECT_OK;
}
static sm_object_id travel_dest(sm_objects *w, sm_object_id room, const char *dir)
{
    sm_object_id gate = find_exit(w, room, dir);
    if (gate) {
        sm_object_id dest = property_object(w, gate, "dest");
        if (dest)
            return dest;
    }
    char key[32];
    snprintf(key, sizeof key, "exit_%s", dir);
    sm_object_id tagged = property_object(w, room, key);
    if (!tagged)
        return 0;
    sm_object_info info;
    if (sm_object_info_get(w, tagged, &info) != SM_OBJECT_OK)
        return 0;
    if (info.flags & SM_OBJECT_ROOM)
        return tagged;
    return property_object(w, tagged, "dest");
}
static sm_object_status append_exit_label(sm_objects *w, sm_object_id room,
                                          const char *dir)
{
    sm_value cur = {0};
    char buf[512];
    size_t n = 0;
    buf[0] = '\0';
    if (sm_object_get(w, room, "exits", &cur, NULL) == SM_OBJECT_OK &&
        cur.kind == SM_VALUE_STRING && cur.as.string) {
        const char *p = cur.as.string;
        size_t dlen = strlen(dir);
        bool present = false;
        while (*p) {
            while (*p == ',' || isspace((unsigned char)*p))
                p++;
            if (!strncmp(p, dir, dlen) &&
                (p[dlen] == '\0' || p[dlen] == ',' ||
                 isspace((unsigned char)p[dlen])))
                present = true;
            while (*p && *p != ',')
                p++;
        }
        if (present) {
            sm_value_clear(&cur);
            return SM_OBJECT_OK;
        }
        n = strlen(cur.as.string);
        if (n >= sizeof buf)
            n = sizeof buf - 1u;
        memcpy(buf, cur.as.string, n);
        buf[n] = '\0';
        if (n && n + 1u < sizeof buf) {
            buf[n++] = ',';
            buf[n] = '\0';
        }
    }
    sm_value_clear(&cur);
    if (n + strlen(dir) + 1u >= sizeof buf)
        return SM_OBJECT_NOMEM;
    memcpy(buf + n, dir, strlen(dir) + 1u);
    return text_set(w, room, "exits", buf);
}
sm_object_status sm_game_relocate(sm_game *g, sm_object_id actor,
                                  sm_object_id obj, sm_object_id destination)
{
    if (!g || !obj || !destination)
        return SM_OBJECT_INVALID;
    sm_object_info here;
    if (sm_object_info_get(g->objects, obj, &here) != SM_OBJECT_OK ||
        !sm_object_alive(g->objects, destination))
        return SM_OBJECT_NOT_FOUND;
    sm_value who = {.kind = SM_VALUE_OBJECT, .as.object = obj};
    sm_value accepted = {0};
    sm_object_status rc =
        sm_object_call(g->objects, destination, actor, "accepts", &who, 1,
                       &accepted);
    if (rc == SM_OBJECT_NOT_FOUND)
        rc = default_accepts(g->objects, destination);
    else if (rc == SM_OBJECT_OK) {
        rc = truthy(&accepted) ? SM_OBJECT_OK : SM_OBJECT_DENIED;
        sm_value_clear(&accepted);
    } else
        sm_value_clear(&accepted);
    if (rc != SM_OBJECT_OK)
        return rc;
    rc = sm_object_can_move_many(g->objects, &obj, 1, destination);
    if (rc != SM_OBJECT_OK)
        return rc;
    if (here.location) {
        sm_value leave_args[2] = {
            {.kind = SM_VALUE_OBJECT, .as.object = obj},
            {.kind = SM_VALUE_OBJECT, .as.object = destination}};
        (void)call_optional(g, here.location, actor, "do_leave", leave_args, 2);
    }
    rc = sm_object_move(g->objects, obj, destination);
    if (rc != SM_OBJECT_OK)
        return rc;
    (void)call_optional(g, destination, actor, "do_arrive", &who, 1);
    return SM_OBJECT_OK;
}
sm_object_status sm_game_link_exit(sm_game *g, sm_object_id from, const char *dir,
                                   sm_object_id to)
{
    if (!g || !dir)
        return SM_OBJECT_INVALID;
    char buf[32];
    const char *name = normalize_dir(dir, buf, sizeof buf);
    sm_object_info src, dst;
    if (!name)
        return SM_OBJECT_NOT_FOUND;
    if (sm_object_info_get(g->objects, from, &src) != SM_OBJECT_OK ||
        sm_object_info_get(g->objects, to, &dst) != SM_OBJECT_OK)
        return SM_OBJECT_NOT_FOUND;
    if (!(src.flags & SM_OBJECT_ROOM) || !(dst.flags & SM_OBJECT_ROOM))
        return SM_OBJECT_DENIED;
    sm_object_id gate = find_exit(g->objects, from, name);
    sm_object_status rc;
    if (!gate) {
        rc = sm_game_spawn(g, SM_GAME_OBJECT, src.owner, name, &gate);
        if (rc != SM_OBJECT_OK)
            return rc;
        rc = sm_object_flags_set(g->objects, gate, SM_OBJECT_HIDDEN);
        if (rc == SM_OBJECT_OK)
            rc = text_set(g->objects, gate, "kind", "exit");
        if (rc == SM_OBJECT_OK)
            rc = text_set(g->objects, gate, "direction", name);
        if (rc == SM_OBJECT_OK) {
            sm_object_id factory =
                property_object(g->objects, g->system, "Exit");
            if (factory)
                rc = sm_object_prototype_set(g->objects, gate, factory);
        }
        if (rc != SM_OBJECT_OK) {
            (void)sm_object_delete(g->objects, gate);
            return rc;
        }
        rc = sm_object_move(g->objects, gate, from);
        if (rc != SM_OBJECT_OK) {
            (void)sm_object_delete(g->objects, gate);
            return rc;
        }
    }
    rc = obj_set(g->objects, gate, "source", from);
    if (rc == SM_OBJECT_OK)
        rc = obj_set(g->objects, gate, "dest", to);
    if (rc == SM_OBJECT_OK) {
        char key[32];
        snprintf(key, sizeof key, "exit_%s", name);
        rc = obj_set(g->objects, from, key, to);
    }
    if (rc == SM_OBJECT_OK)
        rc = append_exit_label(g->objects, from, name);
    if (rc != SM_OBJECT_OK)
        return rc;
    const char *back = reverse_dir(name);
    sm_object_id sibling = back ? find_exit(g->objects, to, back) : 0;
    if (sibling) {
        (void)obj_set(g->objects, gate, "reverse", sibling);
        (void)obj_set(g->objects, sibling, "reverse", gate);
    }
    return SM_OBJECT_OK;
}
sm_object_status sm_game_travel(sm_game *g, sm_object_id actor, const char *dir)
{
    if (!g || !dir)
        return SM_OBJECT_INVALID;
    char buf[32];
    const char *name = normalize_dir(dir, buf, sizeof buf);
    if (!name)
        return SM_OBJECT_NOT_FOUND;
    if (g->travel) {
        sm_object_status rc = g->travel(g->travel_user, actor, name);
        if (rc != SM_OBJECT_NOT_FOUND)
            return rc;
    }
    sm_object_info info;
    if (sm_object_info_get(g->objects, actor, &info) != SM_OBJECT_OK ||
        !info.location)
        return SM_OBJECT_NOT_FOUND;
    sm_object_id gate = find_exit(g->objects, info.location, name);
    if (gate) {
        sm_value result = {0};
        sm_object_status rc =
            sm_game_call(g, actor, gate, "invoke", NULL, 0, &result);
        sm_value_clear(&result);
        if (rc != SM_OBJECT_NOT_FOUND)
            return rc;
    }
    sm_object_id room = travel_dest(g->objects, info.location, name);
    if (!room)
        return SM_OBJECT_NOT_FOUND;
    sm_object_info there;
    if (sm_object_info_get(g->objects, room, &there) != SM_OBJECT_OK ||
        !(there.flags & SM_OBJECT_ROOM))
        return SM_OBJECT_DENIED;
    return sm_game_relocate(g, actor, actor, room);
}
static bool accessible(sm_game *g, sm_object_id actor, sm_object_id room,
                       sm_object_id id)
{
    sm_object_info info;
    size_t steps = 0;
    while (id && ++steps <= ENTITIES) {
        if (id == actor || id == room)
            return true;
        if (sm_object_info_get(g->objects, id, &info) != SM_OBJECT_OK)
            return false;
        if ((info.flags & SM_OBJECT_HIDDEN) || !(info.flags & SM_OBJECT_OPEN) ||
            (info.flags & SM_OBJECT_LOCKED))
            return false;
        id = info.location;
    }
    return false;
}
sm_object_status sm_game_move(sm_game *g, sm_object_id actor,
                              const sm_object_id *items, size_t count,
                              sm_object_id destination)
{
    if (!g || !actor)
        return SM_OBJECT_DENIED;
    sm_object_info player, dest;
    if (sm_object_info_get(g->objects, actor, &player) != SM_OBJECT_OK ||
        sm_object_info_get(g->objects, destination, &dest) != SM_OBJECT_OK)
        return SM_OBJECT_NOT_FOUND;
    if (!(dest.flags & SM_OBJECT_CONTAINER) || !(dest.flags & SM_OBJECT_OPEN) ||
        (dest.flags & SM_OBJECT_LOCKED) ||
        !accessible(g, actor, player.location, destination))
        return SM_OBJECT_DENIED;
    sm_object_status rc =
        sm_object_can_move_many(g->objects, items, count, destination);
    if (rc != SM_OBJECT_OK)
        return rc;
    for (size_t i = 0; i < count; i++) {
        sm_object_info info;
        (void)sm_object_info_get(g->objects, items[i], &info);
        if ((info.flags & SM_OBJECT_HIDDEN) ||
            !(info.flags & SM_OBJECT_PORTABLE) ||
            (info.flags &
             (SM_OBJECT_PLAYER | SM_OBJECT_ROOM | SM_OBJECT_PROTOTYPE)))
            return SM_OBJECT_DENIED;
        if (info.location) {
            if (!accessible(g, actor, player.location, info.location))
                return SM_OBJECT_DENIED;
        } else if (info.owner != actor)
            return SM_OBJECT_DENIED;
    }
    if (g->move) {
        rc = g->move(g->move_user, actor, items, count, destination);
        if (rc != SM_OBJECT_NOT_FOUND)
            return rc;
    }
    for (size_t i = 0; i < count; i++) {
        rc = sm_game_relocate(g, actor, items[i], destination);
        if (rc != SM_OBJECT_OK)
            return rc;
    }
    return SM_OBJECT_OK;
}
static void vocabulary_build(sm_game *g, size_t n, sm_object_id id)
{
    vocabulary *v = &g->vocabulary[n];
    memset(v, 0, sizeof(*v));
    sm_value name = {0};
    if (sm_object_get(g->objects, id, "name", &name, NULL) == SM_OBJECT_OK &&
        name.kind == SM_VALUE_STRING)
        snprintf(v->name, sizeof v->name, "%s", name.as.string);
    else
        snprintf(v->name, sizeof v->name, "object");
    sm_value_clear(&name);
    const char *p = v->name;
    while (*p && v->count < WORDS) {
        while (*p && !isalnum((unsigned char)*p))
            p++;
        if (!*p)
            break;
        size_t len = 0;
        while (*p && isalnum((unsigned char)*p)) {
            if (len + 2 < SM_COMMAND_WORD)
                v->words[v->count][len++] = (char)tolower((unsigned char)*p);
            p++;
        }
        v->words[v->count][len] = 0;
        if (!strcmp(v->words[v->count], "a") ||
            !strcmp(v->words[v->count], "an") ||
            !strcmp(v->words[v->count], "the"))
            continue;
        strcpy(v->plural[v->count], v->words[v->count]);
        if (len && v->words[v->count][len - 1] != 's')
            strcat(v->plural[v->count], "s");
        v->nouns[v->count] = v->words[v->count];
        v->plurals[v->count] = v->plural[v->count];
        v->adjectives[v->count] = v->words[v->count];
        v->count++;
    }
    v->capabilities[0] = "container";
}
typedef struct {
    sm_game *g;
    sm_object_id parent;
    bool limit;
} collect;
static bool scene_child(sm_object_id id, size_t depth, void *user)
{
    (void)depth;
    collect *c = user;
    sm_object_info info;
    (void)sm_object_info_get(c->g->objects, id, &info);
    if (info.location != c->parent ||
        (info.flags & (SM_OBJECT_PROTOTYPE | SM_OBJECT_HIDDEN)))
        return true;
    for (size_t i = 0; i < c->g->scene_count; i++)
        if (c->g->scene[i].id == id)
            return true;
    if (c->g->scene_count == ENTITIES) {
        c->limit = true;
        return false;
    }
    size_t n = c->g->scene_count++;
    vocabulary_build(c->g, n, id);
    vocabulary *v = &c->g->vocabulary[n];
    c->g->scene[n] = (sm_command_entity){
        .id = id,
        .contained_by = info.location,
        .owner = info.owner,
        .name = v->name,
        .nouns = v->nouns,
        .noun_count = v->count,
        .plurals = v->plurals,
        .plural_count = v->count,
        .adjectives = v->adjectives,
        .adjective_count = v->count,
        .capabilities = v->capabilities,
        .capability_count = (info.flags & SM_OBJECT_CONTAINER) ? 1 : 0,
        .visible = true};
    return true;
}
sm_command_status sm_game_scene(sm_game *g, sm_object_id actor,
                                sm_command_scene *out)
{
    if (!g || !out)
        return SM_COMMAND_INVALID;
    sm_object_info info;
    if (sm_object_info_get(g->objects, actor, &info) != SM_OBJECT_OK)
        return SM_COMMAND_INVALID;
    g->scene_count = 0;
    collect c = {g, actor, false};
    (void)sm_objects_each(g->objects, scene_child, &c);
    if (info.location) {
        c.parent = info.location;
        (void)sm_objects_each(g->objects, scene_child, &c);
    }
    for (size_t head = 0; head < g->scene_count && !c.limit; head++) {
        sm_object_info child;
        (void)sm_object_info_get(g->objects, g->scene[head].id, &child);
        if ((child.flags &
             (SM_OBJECT_CONTAINER | SM_OBJECT_OPEN | SM_OBJECT_LOCKED)) ==
            (SM_OBJECT_CONTAINER | SM_OBJECT_OPEN)) {
            c.parent = g->scene[head].id;
            (void)sm_objects_each(g->objects, scene_child, &c);
        }
    }
    if (c.limit)
        return SM_COMMAND_LIMIT;
    *out = (sm_command_scene){g->scene, g->scene_count,
                              sm_objects_state_revision(g->objects)};
    return SM_COMMAND_OK;
}
static bool world_child(sm_object_id id, size_t depth, void *user)
{
    (void)depth;
    collect *c = user;
    sm_object_info info;
    if (sm_object_info_get(c->g->objects, id, &info) != SM_OBJECT_OK)
        return true;
    if (info.flags & (SM_OBJECT_PROTOTYPE | SM_OBJECT_HIDDEN))
        return true;
    for (size_t i = 0; i < c->g->scene_count; i++)
        if (c->g->scene[i].id == id)
            return true;
    if (c->g->scene_count == ENTITIES) {
        c->limit = true;
        return false;
    }
    size_t n = c->g->scene_count++;
    vocabulary_build(c->g, n, id);
    vocabulary *v = &c->g->vocabulary[n];
    c->g->scene[n] = (sm_command_entity){
        .id = id,
        .contained_by = info.location,
        .owner = info.owner,
        .name = v->name,
        .nouns = v->nouns,
        .noun_count = v->count,
        .plurals = v->plurals,
        .plural_count = v->count,
        .adjectives = v->adjectives,
        .adjective_count = v->count,
        .capabilities = v->capabilities,
        .capability_count = (info.flags & SM_OBJECT_CONTAINER) ? 1 : 0,
        .visible = true};
    return true;
}
static sm_command_status scene_world(sm_game *g, sm_command_scene *out)
{
    g->scene_count = 0;
    collect c = {g, 0, false};
    (void)sm_objects_each(g->objects, world_child, &c);
    if (c.limit)
        return SM_COMMAND_LIMIT;
    *out = (sm_command_scene){g->scene, g->scene_count,
                              sm_objects_state_revision(g->objects)};
    return SM_COMMAND_OK;
}
typedef struct {
    const char *line;
    bool matched;
} claim;
static bool claim_schema(const sm_command_schema *schema, sm_object_id definer,
                         uint64_t revision, void *user)
{
    (void)definer;
    (void)revision;
    claim *c = user;
    const char *p = c->line;
    while (isspace((unsigned char)*p))
        p++;
    size_t n = 0;
    while (p[n] && !isspace((unsigned char)p[n]))
        n++;
    if (!n || n >= SM_COMMAND_WORD)
        return true;
    const sm_command_spec *spec = sm_command_schema_spec(schema);
    for (size_t i = 0; i < spec->alias_count; i++) {
        char alias[SM_COMMAND_WORD];
        strcpy(alias, spec->aliases[i]);
        char *star = strchr(alias, '*');
        size_t min = star ? (size_t)(star - alias) : strlen(alias);
        if (star)
            memmove(star, star + 1, strlen(star));
        if (n < min || n > strlen(alias))
            continue;
        size_t j = 0;
        while (j < n &&
               tolower((unsigned char)p[j]) == tolower((unsigned char)alias[j]))
            j++;
        if (j == n) {
            c->matched = true;
            return false;
        }
    }
    return true;
}
bool sm_game_claims(sm_game *g, const char *line)
{
    if (!g || !line)
        return false;
    claim c = {line, false};
    (void)sm_objects_commands(g->objects, claim_schema, &c);
    return c.matched;
}
bool sm_game_clarifying(sm_game *g, sm_object_id actor)
{
    return g && g->pending_active && g->pending_actor == actor;
}
static bool authorize(void *user, const sm_command_intent *intent)
{
    sm_game *g = user;
    return intent->scene_revision == sm_objects_state_revision(g->objects) &&
           sm_object_alive(g->objects, intent->actor);
}
static sm_command_status interpret_providers(sm_game *g, sm_object_id actor,
                                             const char *line,
                                             sm_command_scene *scene,
                                             sm_command_intent *intent,
                                             sm_command_diagnostic *d)
{
    sm_command_status rc =
        sm_command_interpret(g->objects, actor, actor, line, scene, intent, d);
    if (rc == SM_COMMAND_NO_MATCH) {
        sm_object_info who;
        if (sm_object_info_get(g->objects, actor, &who) == SM_OBJECT_OK &&
            who.location)
            rc = sm_command_interpret(g->objects, who.location, actor, line,
                                      scene, intent, d);
    }
    if (rc != SM_COMMAND_NO_MATCH && rc != SM_COMMAND_NOT_FOUND)
        return rc;
    sm_command_status failure = rc;
    bool found = false;
    for (size_t i = 0; i < scene->count; i++) {
        if (scene->entities[i].id == actor)
            continue;
        sm_command_intent candidate = {0};
        sm_command_status next =
            sm_command_interpret(g->objects, scene->entities[i].id, actor, line,
                                 scene, &candidate, d);
        if (next == SM_COMMAND_OK) {
            if (found) {
                sm_command_intent_clear(&candidate);
                sm_command_intent_clear(intent);
                return SM_COMMAND_AMBIGUOUS;
            }
            sm_command_intent_clear(intent);
            *intent = candidate;
            memset(&candidate, 0, sizeof candidate);
            found = true;
        } else if (next == SM_COMMAND_AMBIGUOUS) {
            sm_command_intent_clear(&candidate);
            sm_command_intent_clear(intent);
            return next;
        } else if (next != SM_COMMAND_NO_MATCH)
            failure = next;
        sm_command_intent_clear(&candidate);
    }
    return found ? SM_COMMAND_OK : failure;
}
static bool parse_choice(const char *line, size_t *number, sm_durable_id *id)
{
    while (isspace((unsigned char)*line))
        line++;
    *number = 0;
    *id = 0;
    if (*line == '#') {
        line++;
        if (!isdigit((unsigned char)*line))
            return false;
        sm_durable_id n = 0;
        for (; isdigit((unsigned char)*line); line++) {
            if (n > (INT64_MAX - (*line - '0')) / 10)
                return false;
            n = n * 10 + (*line - '0');
        }
        while (isspace((unsigned char)*line))
            line++;
        if (*line || !n)
            return false;
        *id = n;
        return true;
    }
    if (!isdigit((unsigned char)*line))
        return false;
    size_t n = 0;
    for (; isdigit((unsigned char)*line); line++) {
        if (n > (SIZE_MAX - (size_t)(*line - '0')) / 10)
            return false;
        n = n * 10 + (size_t)(*line - '0');
    }
    while (isspace((unsigned char)*line))
        line++;
    if (*line || !n)
        return false;
    *number = n;
    return true;
}
static sm_command_status finish_input(sm_game *g, sm_object_id actor,
                                      const char *line, sm_command_scene *scene,
                                      sm_command_intent *intent,
                                      sm_command_diagnostic *d,
                                      sm_command_status rc, char **text)
{
    if (rc == SM_COMMAND_AMBIGUOUS) {
        g->pending_actor = actor;
        g->pending_active = true;
        g->pending = *d;
        snprintf(g->pending_input, sizeof g->pending_input, "%s", line);
        (void)sm_command_describe(g->objects, scene, d, text);
        sm_command_intent_clear(intent);
        return rc;
    }
    g->pending_active = false;
    if (rc == SM_COMMAND_OK) {
        sm_value result = {0};
        sm_object_status called = sm_command_execute(
            g->objects, intent, scene, authorize, g, &result);
        if (called != SM_OBJECT_OK)
            rc = called == SM_OBJECT_STALE ? SM_COMMAND_STALE
                                           : SM_COMMAND_INVALID;
        else if (result.kind == SM_VALUE_STRING) {
            *text = result.as.string;
            result.kind = SM_VALUE_NIL;
        }
        sm_value_clear(&result);
    }
    sm_command_intent_clear(intent);
    return rc;
}
sm_command_status sm_game_input(sm_game *g, sm_object_id actor,
                                const char *line, char **text)
{
    if (!g || !line || !text)
        return SM_COMMAND_INVALID;
    *text = NULL;
    size_t choice = 0;
    sm_durable_id durable = 0;
    if (g->pending_active && g->pending_actor == actor &&
        parse_choice(line, &choice, &durable)) {
        sm_object_id chosen = 0;
        if (durable)
            chosen = sm_object_from_durable(g->objects, durable);
        else if (choice >= 1 && choice <= g->pending.candidate_count)
            chosen = g->pending.candidates[choice - 1];
        bool allowed = false;
        for (size_t i = 0; i < g->pending.candidate_count; i++)
            if (g->pending.candidates[i] == chosen)
                allowed = true;
        if (!allowed || !chosen) {
            sm_command_scene scene;
            sm_command_status rc = sm_game_scene(g, actor, &scene);
            if (rc != SM_COMMAND_OK)
                return rc;
            return sm_command_describe(g->objects, &scene, &g->pending, text) ==
                           SM_COMMAND_OK
                       ? SM_COMMAND_AMBIGUOUS
                       : SM_COMMAND_INVALID;
        }
        char original[SM_COMMAND_INPUT];
        snprintf(original, sizeof original, "%s", g->pending_input);
        line = original;
        sm_command_scene scene;
        sm_command_status rc = sm_game_scene(g, actor, &scene);
        if (rc != SM_COMMAND_OK)
            return rc;
        for (size_t i = 0; i < scene.count; i++)
            for (size_t c = 0; c < g->pending.candidate_count; c++)
                if (scene.entities[i].id == g->pending.candidates[c] &&
                    scene.entities[i].id != chosen)
                    g->scene[i].visible = false;
        sm_command_intent intent = {0};
        sm_command_diagnostic d = {0};
        rc = interpret_providers(g, actor, line, &scene, &intent, &d);
        return finish_input(g, actor, line, &scene, &intent, &d, rc, text);
    }
    if (!sm_game_claims(g, line))
        return SM_COMMAND_NO_MATCH;
    sm_command_scene scene;
    sm_command_status rc = sm_game_scene(g, actor, &scene);
    if (rc != SM_COMMAND_OK)
        return rc;
    sm_command_intent intent = {0};
    sm_command_diagnostic d = {0};
    rc = interpret_providers(g, actor, line, &scene, &intent, &d);
    if (rc == SM_COMMAND_NO_MATCH || rc == SM_COMMAND_NOT_FOUND) {
        sm_command_scene world;
        if (scene_world(g, &world) == SM_COMMAND_OK) {
            sm_command_intent_clear(&intent);
            sm_command_status wide =
                interpret_providers(g, actor, line, &world, &intent, &d);
            if (wide != SM_COMMAND_NO_MATCH)
                return finish_input(g, actor, line, &world, &intent, &d, wide,
                                    text);
        }
    }
    return finish_input(g, actor, line, &scene, &intent, &d, rc, text);
}
sm_object_status sm_game_install_class(sm_game *g, sm_object_id target,
                                       const char *module, const char *source,
                                       const char *class_name)
{
    if (!g || !module || !source || !class_name)
        return SM_OBJECT_INVALID;
    return sm_pigeon_install_commands(g->objects, target, &g->pigeon, module,
                                      source, class_name);
}
sm_object_status sm_game_install_named(sm_game *g, const char *target,
                                       const char *module, const char *source,
                                       const char *class_name)
{
    if (!g || !target)
        return SM_OBJECT_INVALID;
    sm_object_id id = 0;
    if (!strcmp(target, "System"))
        id = g->system;
    else if (!strcmp(target, "Exit"))
        id = property_object(g->objects, g->system, "Exit");
    else {
        const char *names[] = {"Object", "Player", "Room", "Thing",
                               "Container"};
        for (int i = 0; i < SM_GAME_TYPES; i++)
            if (!strcmp(target, names[i])) {
                id = g->prototypes[i];
                break;
            }
    }
    if (!id)
        return SM_OBJECT_NOT_FOUND;
    return sm_game_install_class(g, id, module, source, class_name);
}
const sm_game_package *sm_game_packages(size_t *count)
{
    size_t n = sizeof sm_game_package_table / sizeof sm_game_package_table[0];
    if (count)
        *count = n;
    return sm_game_package_table;
}
sm_object_status sm_game_install_packages(sm_game *g)
{
    size_t n = 0;
    const sm_game_package *pkgs;
    if (!g)
        return SM_OBJECT_INVALID;
    pkgs = sm_game_packages(&n);
    for (size_t i = 0; i < n; i++) {
        sm_object_status rc =
            sm_game_install_named(g, pkgs[i].target, pkgs[i].module,
                                  pkgs[i].source, pkgs[i].class_name);
        if (rc != SM_OBJECT_OK)
            return rc;
    }
    return SM_OBJECT_OK;
}
sm_object_status sm_game_install(sm_game *g, const char *source)
{
    if (!g)
        return SM_OBJECT_INVALID;
    if (!source || source == sm_game_core_source())
        return sm_game_install_packages(g);
    const char *classes[] = {"ObjectVerbs", "Player", "Room", "Thing",
                             "Container", "SystemVerbs", "Exit"};
    const char *targets[] = {"Object", "Player", "Room", "Thing",
                             "Container", "System", "Exit"};
    for (size_t i = 0; i < sizeof classes / sizeof classes[0]; i++) {
        sm_object_status rc = sm_game_install_named(g, targets[i], "game/core",
                                                    source, classes[i]);
        if (rc != SM_OBJECT_OK)
            return rc;
    }
    return SM_OBJECT_OK;
}
size_t sm_game_plain(char *dst, size_t cap, const char *src, bool oneline)
{
    size_t n = 0;
    if (!dst || cap == 0)
        return 0;
    if (!src) {
        dst[0] = '\0';
        return 0;
    }
    while (*src && n + 1u < cap) {
        if (*src == '{' && src[1]) {
            src += 2;
            continue;
        }
        if (*src == '\r') {
            src++;
            continue;
        }
        if (oneline && (*src == '\n' || *src == '\t')) {
            if (n && dst[n - 1u] != ' ')
                dst[n++] = ' ';
            src++;
            continue;
        }
        dst[n++] = *src++;
    }
    while (n > 0 && isspace((unsigned char)dst[n - 1u]))
        n--;
    {
        size_t start = 0;
        while (start < n && isspace((unsigned char)dst[start]))
            start++;
        if (start) {
            n -= start;
            memmove(dst, dst + start, n);
        }
    }
    dst[n] = '\0';
    return n;
}
