#include "sm_game_legacy.h"
#include "legacy_shim.h"
#include "sm_object_legacy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct sm_game_legacy {
    sm_game *game;
    sm_objects *world;
    sm_legacy_objects *map;
    sm_connections *connections;
    uint32_t connection;
    sm_object_id actor;
    struct {
        sm_object_id from;
        const void *to;
        char dir[16];
    } exits[64];
    size_t exit_count;
};
static sm_game_legacy *attached;
static int import_entity(const shim_entity_view *v, void *user)
{
    sm_game_legacy *a = user;
    sm_legacy_kind kind = (sm_legacy_kind)v->kind;
    sm_object_id id = sm_legacy_object_find(a->map, kind, v->pointer);
    if (!id) {
        sm_game_type type = v->kind == SHIM_ENTITY_ROOM ? SM_GAME_ROOM
                            : v->kind == SHIM_ENTITY_CHARACTER && !v->npc
                                ? SM_GAME_PLAYER
                            : (v->flags & SM_OBJECT_CONTAINER) || v->npc
                                ? SM_GAME_CONTAINER
                                : SM_GAME_THING;
        if (sm_game_spawn(a->game, type, 0, v->name, &id) != SM_OBJECT_OK)
            return 0;
        if (sm_legacy_object_bind(a->map, kind, (void *)v->pointer, id) !=
            SM_OBJECT_OK) {
            (void)sm_object_delete(a->world, id);
            return 0;
        }
    }
    if (v->kind == SHIM_ENTITY_CHARACTER && v->owned)
        a->actor = id;
    sm_value name = {.kind = SM_VALUE_STRING, .as.string = (char *)v->name};
    if (sm_object_set(a->world, id, "name", &name) != SM_OBJECT_OK ||
        sm_object_flags_set(a->world, id, v->flags) != SM_OBJECT_OK ||
        sm_object_owner_set(a->world, id, v->owned ? a->actor : 0) !=
            SM_OBJECT_OK)
        return 0;
    sm_object_id location =
        v->location ? sm_legacy_object_find(
                          a->map, (sm_legacy_kind)v->location_kind, v->location)
                    : 0;
    if (v->location && !location)
        return 0;
    if (sm_object_move(a->world, id, location) != SM_OBJECT_OK)
        return 0;
    if (v->kind == SHIM_ENTITY_CHARACTER) {
        sm_value gold = {.kind = SM_VALUE_INT, .as.integer = v->gold};
        sm_value silver = {.kind = SM_VALUE_INT, .as.integer = v->silver};
        sm_value copper = {.kind = SM_VALUE_INT, .as.integer = v->copper};
        if (sm_object_set(a->world, id, "gold", &gold) != SM_OBJECT_OK ||
            sm_object_set(a->world, id, "silver", &silver) != SM_OBJECT_OK ||
            sm_object_set(a->world, id, "copper", &copper) != SM_OBJECT_OK)
            return 0;
    }
    if (v->kind == SHIM_ENTITY_ROOM)
        for (int i = 0; i < v->exit_count && a->exit_count < 64; i++) {
            a->exits[a->exit_count].from = id;
            a->exits[a->exit_count].to = v->exit_to[i];
            snprintf(a->exits[a->exit_count].dir, sizeof a->exits[0].dir, "%s",
                     v->exit_dir[i] ? v->exit_dir[i] : "somewhere");
            a->exit_count++;
        }
    return 1;
}
static int apply_exits(sm_game_legacy *a)
{
    for (size_t i = 0; i < a->exit_count; i++) {
        sm_object_id dest = sm_legacy_object_find(
            a->map, SM_LEGACY_ROOM, (void *)a->exits[i].to);
        if (!dest)
            continue;
        char key[32];
        snprintf(key, sizeof key, "exit_%s", a->exits[i].dir);
        sm_value to = {.kind = SM_VALUE_OBJECT, .as.object = dest};
        if (sm_object_set(a->world, a->exits[i].from, key, &to) != SM_OBJECT_OK)
            return 0;
    }
    /* Rebuild the display list per room. */
    for (size_t i = 0; i < a->exit_count; i++) {
        char exits[SM_COMMAND_FORM];
        size_t n = 0;
        exits[0] = 0;
        sm_object_id from = a->exits[i].from;
        bool seen = false;
        for (size_t j = 0; j < i; j++)
            if (a->exits[j].from == from)
                seen = true;
        if (seen)
            continue;
        for (size_t j = 0; j < a->exit_count; j++)
            if (a->exits[j].from == from) {
                if (n && n + 2 < sizeof exits) {
                    exits[n++] = ',';
                    exits[n] = 0;
                }
                size_t len = strlen(a->exits[j].dir);
                if (n + len + 1 < sizeof exits) {
                    memcpy(exits + n, a->exits[j].dir, len + 1);
                    n += len;
                }
            }
        sm_value list = {.kind = SM_VALUE_STRING, .as.string = exits};
        if (sm_object_set(a->world, from, "exits", &list) != SM_OBJECT_OK)
            return 0;
    }
    return 1;
}
static void hide_old(sm_legacy_kind kind, const void *ptr, sm_object_id id,
                     void *user)
{
    (void)kind;
    (void)ptr;
    sm_game_legacy *a = user;
    sm_object_info info;
    if (sm_object_info_get(a->world, id, &info) == SM_OBJECT_OK)
        (void)sm_object_flags_set(a->world, id, info.flags | SM_OBJECT_HIDDEN);
}
sm_object_id sm_game_legacy_actor(sm_game_legacy *a, uint32_t cid)
{
    if (!a)
        return 0;
    sm_legacy_objects_each(a->map, hide_old, a);
    a->connection = cid;
    a->actor = 0;
    a->exit_count = 0;
    if (shim_world_snapshot(cid, import_entity, a) != 0)
        return 0;
    if (!apply_exits(a))
        return 0;
    return a->actor;
}
static void gone(int kind, const void *pointer, void *user)
{
    sm_game_legacy *a = user;
    sm_object_id id =
        sm_legacy_object_find(a->map, (sm_legacy_kind)kind, pointer);
    if (!id)
        return;
    (void)sm_connections_forget(a->connections, id);
    sm_value contents = {0};
    if (sm_object_contents(a->world, id, &contents) == SM_OBJECT_OK)
        for (size_t i = 0; i < contents.as.objects.count; i++)
            (void)sm_object_move(a->world, contents.as.objects.items[i], 0);
    sm_value_clear(&contents);
    (void)sm_legacy_object_unbind(a->map, (sm_legacy_kind)kind,
                                  (void *)pointer);
    (void)sm_object_delete(a->world, id);
}
static sm_object_status move_legacy(void *user, sm_object_id actor,
                                    const sm_object_id *items, size_t count,
                                    sm_object_id destination)
{
    sm_game_legacy *a = user;
    if (sm_legacy_object_pointer(a->map, SM_LEGACY_CHARACTER, actor) == NULL)
        return SM_OBJECT_NOT_FOUND;
    const void *pointers[SM_COMMAND_TARGETS];
    size_t mapped = 0;
    for (size_t i = 0; i < count; i++) {
        pointers[i] =
            sm_legacy_object_pointer(a->map, SM_LEGACY_ITEM, items[i]);
        if (pointers[i])
            mapped++;
    }
    if (!mapped)
        return SM_OBJECT_NOT_FOUND;
    if (mapped != count)
        return SM_OBJECT_DENIED;
    const void *dest = NULL;
    int kind;
    for (kind = 0; kind < 3; kind++)
        if ((dest = sm_legacy_object_pointer(a->map, (sm_legacy_kind)kind,
                                             destination)))
            break;
    if (!dest || actor != a->actor)
        return SM_OBJECT_DENIED;
    if (shim_world_move(a->connection, pointers, count, kind, dest, 0) != 0)
        return SM_OBJECT_DENIED;
    int rc = shim_world_move(a->connection, pointers, count, kind, dest, 1);
    (void)sm_game_legacy_actor(a, a->connection);
    return rc ? SM_OBJECT_CALL_ERROR : SM_OBJECT_OK;
}
static sm_object_status travel_legacy(void *user, sm_object_id actor,
                                      const char *direction)
{
    sm_game_legacy *a = user;
    if (actor != a->actor)
        return SM_OBJECT_DENIED;
    if (shim_world_travel(a->connection, direction) != 0)
        return SM_OBJECT_NOT_FOUND;
    if (!sm_game_legacy_actor(a, a->connection))
        return SM_OBJECT_CALL_ERROR;
    return SM_OBJECT_OK;
}
static sm_object_status write_legacy(void *user, sm_object_id actor,
                                     sm_object_id target, const char *name,
                                     const sm_value *value)
{
    (void)actor;
    (void)value;
    sm_game_legacy *a = user;
    if (!strcmp(name, "name") || !strcmp(name, "flags"))
        for (int kind = 0; kind < 3; kind++)
            if (sm_legacy_object_pointer(a->map, (sm_legacy_kind)kind, target))
                return SM_OBJECT_DENIED;
    return SM_OBJECT_NOT_FOUND;
}
static int transport(void *user, uint32_t cid, const char *text, size_t length)
{
    (void)user;
    shim_world_output_raw(cid, text, length);
    return 0;
}
static void connection_event(uint32_t cid, int opened, void *user)
{
    sm_game_legacy *a = user;
    if (opened) {
        sm_object_id actor = sm_game_legacy_actor(a, cid);
        if (actor)
            (void)sm_connection_bind(a->connections, cid, actor);
    } else
        (void)sm_connection_unbind(a->connections, cid);
}
static int output(uint32_t cid, const char *text, size_t length, void *user)
{
    sm_game_legacy *a = user;
    if (!sm_connection_object(a->connections, cid))
        return 0;
    /* Claimed output errors suppress text. They never bypass the hook. */
    (void)sm_connection_output(a->connections, cid, text, length);
    return 1;
}
static int input(uint32_t cid, const char *line, void *user)
{
    sm_game_legacy *a = user;
    char *replacement = NULL;
    bool consumed = false;
    bool bound = sm_connection_object(a->connections, cid) != 0;
    if (bound) {
        sm_object_status filtered = sm_connection_input(
            a->connections, cid, line, &replacement, &consumed);
        if (filtered != SM_OBJECT_OK || consumed) {
            free(replacement);
            return 1;
        }
    }
    const char *command = replacement ? replacement : line;
    sm_object_id bound_actor = sm_connection_object(a->connections, cid);
    if (!sm_game_claims(a->game, command) &&
        !sm_game_clarifying(a->game, bound_actor)) {
        if (replacement) {
            shim_world_interpret(cid, command);
            free(replacement);
            return 1;
        }
        return 0;
    }
    sm_object_id actor = sm_game_legacy_actor(a, cid);
    if (!actor) {
        free(replacement);
        shim_world_output(cid, "Pigeon scene unavailable.\r\n");
        return 1;
    }
    char *text = NULL;
    sm_command_status status = sm_game_input(a->game, actor, command, &text);
    if (status == SM_COMMAND_NO_MATCH) {
        if (replacement) {
            shim_world_interpret(cid, command);
            free(replacement);
            return 1;
        }
        return 0;
    }
    free(replacement);
    if (status == SM_COMMAND_OK) {
        if (text) {
            shim_world_output(cid, text);
            shim_world_output(cid, "\r\n");
        }
    } else if (status == SM_COMMAND_AMBIGUOUS) {
        if (text) {
            shim_world_output(cid, text);
            shim_world_output(cid, "\r\n");
        } else
            shim_world_output(cid, "Which object did you mean?\r\n");
    }
    else if (status == SM_COMMAND_NOT_FOUND)
        shim_world_output(cid, "You cannot find that here.\r\n");
    else
        shim_world_output(cid,
                          "That Pigeon action could not be completed.\r\n");
    free(text);
    return 1;
}
sm_game_legacy *sm_game_legacy_create(sm_game *game)
{
    if (!game || attached)
        return NULL;
    sm_game_legacy *a = calloc(1, sizeof(*a));
    if (!a)
        return NULL;
    a->game = game;
    a->world = sm_game_objects(game);
    a->map = sm_legacy_objects_create(a->world);
    if (!a->map) {
        free(a);
        return NULL;
    }
    a->connections =
        sm_connections_create(a->world, sm_game_system(game), transport, a);
    if (!a->connections) {
        sm_legacy_objects_destroy(a->map);
        free(a);
        return NULL;
    }
    sm_game_set_connections(game, a->connections);
    attached = a;
    shim_set_world_hooks(input, gone, connection_event, output, a);
    sm_game_set_write_hook(game, write_legacy, a);
    sm_game_set_move_hook(game, move_legacy, a);
    sm_game_set_travel_hook(game, travel_legacy, a);
    return a;
}
void sm_game_legacy_destroy(sm_game_legacy *a)
{
    if (!a)
        return;
    if (attached == a) {
        shim_set_world_hooks(NULL, NULL, NULL, NULL, NULL);
        attached = NULL;
    }
    sm_game_set_connections(a->game, NULL);
    (void)sm_connections_destroy(a->connections);
    sm_game_set_write_hook(a->game, NULL, NULL);
    sm_game_set_move_hook(a->game, NULL, NULL);
    sm_game_set_travel_hook(a->game, NULL, NULL);
    sm_legacy_objects_destroy(a->map);
    free(a);
}
