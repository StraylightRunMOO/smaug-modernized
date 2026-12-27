#include "sm_game.h"
#include <greatest.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static sm_objects *W;
static sm_region_t *R;
static sm_game *G;
static void setup(void *u)
{
    (void)u;
    W = sm_objects_create();
    R = sm_region_create(65536, 4096);
    G = sm_game_create(W, R);
}
static void teardown(void *u)
{
    (void)u;
    (void)sm_objects_destroy(W);
    sm_game_destroy(G);
    sm_region_destroy(R);
}
static sm_object_id spawn(sm_game_type t, sm_object_id owner, const char *name)
{
    sm_object_id id = 0;
    (void)sm_game_spawn(G, t, owner, name, &id);
    return id;
}
TEST builtin_containment_and_permissions(void)
{
    ASSERT(G);
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "player"),
                 room = spawn(SM_GAME_ROOM, player, "room"),
                 bag = spawn(SM_GAME_CONTAINER, player, "bag"),
                 ball = spawn(SM_GAME_THING, player, "red ball");
    ASSERT(player && room && bag && ball);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, bag, player));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, ball, bag));
    sm_value v = {0};
    sm_object_id definer = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, bag, "contents", &v, &definer));
    ASSERT_EQ(1, v.as.objects.count);
    ASSERT_EQ(ball, v.as.objects.items[0]);
    ASSERT_EQ(bag, definer);
    sm_value_clear(&v);
    ASSERT_EQ(SM_OBJECT_CYCLE, sm_object_move(W, player, bag));
    ASSERT_EQ(SM_OBJECT_BUSY, sm_object_delete(W, bag));
    sm_value forged = {.kind = SM_VALUE_OBJECT, .as.object = room};
    ASSERT_EQ(SM_OBJECT_DENIED, sm_object_set(W, ball, "location", &forged));
    ASSERT_EQ(SM_OBJECT_DENIED, sm_object_set(W, ball, "_location", &forged));
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_write(G, player, ball, "_location", &forged));
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_write(G, player, ball, "contents", &forged));
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_write(G, room, ball, "name", &forged));
    sm_object_id ids[] = {ball, bag};
    uint64_t before = sm_objects_state_revision(W);
    ASSERT_EQ(SM_OBJECT_CYCLE, sm_object_move_many(W, ids, 2, bag));
    ASSERT_EQ(before, sm_objects_state_revision(W));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_move(G, player, &ball, 1, player));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, ball, "location", &v, NULL));
    ASSERT_EQ(player, v.as.object);
    sm_value_clear(&v);
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_flags_set(W, bag,
                                  SM_OBJECT_THING | SM_OBJECT_PORTABLE |
                                      SM_OBJECT_CONTAINER));
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_move(G, player, &ball, 1, bag));
    PASS();
}
TEST prototype_creation_policy(void)
{
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "player"),
                 other = spawn(SM_GAME_PLAYER, 0, "other"),
                 proto = spawn(SM_GAME_THING, player, "my prototype"), id = 0;
    ASSERT_EQ(SM_OBJECT_DENIED, sm_object_instantiate(W, proto, other, &id));
    ASSERT_EQ(0, id);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_instantiate(W, proto, player, &id));
    sm_object_info info;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, id, &info));
    ASSERT_EQ(player, info.owner);
    ASSERT_EQ(proto, info.prototype);
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_creation_set(W, proto, SM_CREATE_ALLOWLIST, &other, 1));
    ASSERT_EQ(SM_OBJECT_DENIED, sm_object_instantiate(W, proto, player, &id));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_instantiate(W, proto, other, &id));
    ASSERT_EQ(SM_OBJECT_DENIED,
              sm_object_instantiate(W, sm_game_prototype(G, SM_GAME_PLAYER),
                                    player, &id));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_instantiate(W, player, player, &id));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, id, &info));
    ASSERT(!(info.flags & SM_OBJECT_PLAYER));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(W, other));
    ASSERT_EQ(SM_OBJECT_NOT_FOUND, sm_object_instantiate(W, proto, other, &id));
    PASS();
}
TEST mutable_metadata_and_atomic_moves(void)
{
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 other = spawn(SM_GAME_PLAYER, 0, "Bob"),
                 room = spawn(SM_GAME_ROOM, player, "room"),
                 bag = spawn(SM_GAME_CONTAINER, player, "the bag"),
                 one = spawn(SM_GAME_THING, player, "an orb");
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, bag, player));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, one, bag));
    sm_value creators = {.kind = SM_VALUE_OBJECTS, .as.objects = {&other, 1}};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_game_write(G, player, bag, "creators", &creators));
    sm_value policy = {.kind = SM_VALUE_NUMBER,
                       .as.number = SM_CREATE_ALLOWLIST};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_game_write(G, player, bag, "creation_policy", &policy));
    sm_object_id clone = 0;
    ASSERT_EQ(SM_OBJECT_OK,
              sm_game_instantiate(G, other, bag, "clone", &clone));
    ASSERT_EQ(SM_OBJECT_DENIED,
              sm_game_instantiate(G, player, bag, "denied", &clone));
    sm_value flags = {.kind = SM_VALUE_NUMBER,
                      .as.number = (double)SM_OBJECT_PLAYER};
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_write(G, player, bag, "flags", &flags));
    flags.as.number = (double)SM_OBJECT_PORTABLE;
    ASSERT_EQ(SM_OBJECT_BUSY, sm_game_write(G, player, bag, "flags", &flags));
    flags.as.number = (double)(SM_OBJECT_CONTAINER | SM_OBJECT_OPEN |
                               SM_OBJECT_PORTABLE | SM_OBJECT_THING);
    ASSERT_EQ(SM_OBJECT_OK, sm_game_write(G, player, bag, "flags", &flags));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, one, player));
    sm_object_id bad[] = {one, other};
    uint64_t revision = sm_objects_state_revision(W);
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_move(G, player, bad, 2, bag));
    ASSERT_EQ(revision, sm_objects_state_revision(W));
    sm_object_info info;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, one, &info));
    ASSERT_EQ(player, info.location);
    sm_command_scene scene;
    ASSERT_EQ(SM_COMMAND_OK, sm_game_scene(G, player, &scene));
    bool matched = false;
    for (size_t i = 0; i < scene.count; i++)
        if (scene.entities[i].id == one) {
            matched = true;
            ASSERT_STR_EQ("orb", scene.entities[i].nouns[0]);
        }
    ASSERT(matched);
    sm_value inherited = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, clone, "owner", &inherited, NULL));
    ASSERT_EQ(other, inherited.as.object);
    sm_value_clear(&inherited);
    ASSERT_EQ(SM_OBJECT_DENIED, sm_object_remove_property(W, clone, "owner"));
    PASS();
}
static sm_object_status say_ok(void *u, const sm_verb_call *call, sm_value *out)
{
    (void)u;
    (void)call;
    char *text = malloc(8);
    if (!text)
        return SM_OBJECT_NOMEM;
    memcpy(text, "ok", 3);
    out->kind = SM_VALUE_STRING;
    out->as.string = text;
    return SM_OBJECT_OK;
}
static sm_object_status install_named(sm_object_id target, const char *id,
                                      const char *alias, const char *form,
                                      const char *arg, bool receiver)
{
    sm_command_spec spec = {.id = {0},
                            .aliases = {{0}},
                            .alias_count = 1,
                            .forms = {{0}},
                            .form_count = 1,
                            .arg_count = arg ? 1 : 0};
    snprintf(spec.id, sizeof spec.id, "%s", id);
    snprintf(spec.aliases[0], sizeof spec.aliases[0], "%s", alias);
    snprintf(spec.forms[0], sizeof spec.forms[0], "%s", form);
    if (arg) {
        snprintf(spec.args[0].name, sizeof spec.args[0].name, "%s", arg);
        spec.args[0].kind = SM_ARG_OBJECT;
        spec.args[0].receiver = receiver;
    }
    sm_command_schema *schema = NULL;
    if (sm_command_schema_create(&spec, &schema) != SM_OBJECT_OK)
        return SM_OBJECT_INVALID;
    const sm_command_schema *schemas[] = {schema};
    sm_verb_patch patch = {spec.id, {say_ok, NULL, NULL}};
    sm_object_status rc =
        sm_object_patch_commands(W, target, &patch, schemas, 1);
    sm_command_schema_release(schema);
    return rc;
}
TEST travel_wealth_and_give(void)
{
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 peer = spawn(SM_GAME_PLAYER, 0, "Bob"),
                 room = spawn(SM_GAME_ROOM, player, "Hall"),
                 north = spawn(SM_GAME_ROOM, player, "North hall"),
                 npc = spawn(SM_GAME_CONTAINER, player, "guard"),
                 stone = spawn(SM_GAME_THING, player, "stone");
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, peer, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, npc, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, stone, player));
    sm_value gold = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, player, "gold", &gold, NULL));
    ASSERT_EQ(0, gold.as.integer);
    sm_value_clear(&gold);
    sm_value dest = {.kind = SM_VALUE_OBJECT, .as.object = north};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, room, "exit_north", &dest));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_travel(G, player, "n"));
    sm_object_info info;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, player, &info));
    ASSERT_EQ(north, info.location);
    ASSERT_EQ(SM_OBJECT_NOT_FOUND, sm_game_travel(G, player, "west"));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_move(G, player, &stone, 1, peer));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, stone, &info));
    ASSERT_EQ(peer, info.location);
    sm_object_id coin = spawn(SM_GAME_THING, player, "copper coin");
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, coin, player));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_move(G, player, &coin, 1, npc));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, coin, &info));
    ASSERT_EQ(npc, info.location);
    PASS();
}
static int leave_count, arrive_count;
static sm_object_status count_leave(void *u, const sm_verb_call *call,
                                    sm_value *out)
{
    (void)u;
    (void)call;
    leave_count++;
    out->kind = SM_VALUE_NIL;
    return SM_OBJECT_OK;
}
static sm_object_status count_arrive(void *u, const sm_verb_call *call,
                                     sm_value *out)
{
    (void)u;
    (void)call;
    arrive_count++;
    out->kind = SM_VALUE_NIL;
    return SM_OBJECT_OK;
}
static sm_object_status deny_accepts(void *u, const sm_verb_call *call,
                                     sm_value *out)
{
    (void)u;
    (void)call;
    out->kind = SM_VALUE_BOOL;
    out->as.boolean = false;
    return SM_OBJECT_OK;
}
TEST root_location_protocol_and_exits(void)
{
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 hall = spawn(SM_GAME_ROOM, player, "Hall"),
                 garden = spawn(SM_GAME_ROOM, player, "Garden"),
                 rock = spawn(SM_GAME_THING, player, "rock");
    sm_value loc = {0}, name = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, hall));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, player, "location", &loc, NULL));
    ASSERT_EQ(hall, loc.as.object);
    sm_value_clear(&loc);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, player, "_location", &loc, NULL));
    ASSERT_EQ(hall, loc.as.object);
    sm_value_clear(&loc);
    ASSERT_EQ(SM_OBJECT_OK, sm_game_read(G, player, "name", &name));
    ASSERT_STR_EQ("Alice", name.as.string);
    sm_value_clear(&name);
    sm_value renamed = {.kind = SM_VALUE_STRING, .as.string = (char *)"Alicia"};
    ASSERT_EQ(SM_OBJECT_OK, sm_game_write(G, player, player, "name", &renamed));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_read(G, player, "name", &name));
    ASSERT_STR_EQ("Alicia", name.as.string);
    sm_value_clear(&name);
    leave_count = arrive_count = 0;
    {
        sm_verb_patch leave = {"do_leave", {count_leave, NULL, NULL}};
        sm_verb_patch arrive = {"do_arrive", {count_arrive, NULL, NULL}};
        ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, hall, &leave, 1));
        ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, garden, &arrive, 1));
    }
    sm_value dest = {.kind = SM_VALUE_OBJECT, .as.object = garden};
    ASSERT_EQ(SM_OBJECT_OK, sm_game_write(G, player, player, "location", &dest));
    {
        sm_object_info info;
        ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, player, &info));
        ASSERT_EQ(garden, info.location);
    }
    ASSERT_EQ(1, leave_count);
    ASSERT_EQ(1, arrive_count);
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_relocate(G, player, player, rock));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_link_exit(G, garden, "south", hall));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_link_exit(G, hall, "north", garden));
    {
        sm_value reverse = {0}, kind = {0};
        sm_object_id south = 0;
        sm_value contents = {0};
        ASSERT_EQ(SM_OBJECT_OK, sm_object_contents(W, garden, &contents));
        for (size_t i = 0; i < contents.as.objects.count; i++) {
            sm_object_id id = contents.as.objects.items[i];
            if (sm_object_get(W, id, "kind", &kind, NULL) == SM_OBJECT_OK &&
                kind.kind == SM_VALUE_STRING && kind.as.string &&
                !strcmp(kind.as.string, "exit"))
                south = id;
            sm_value_clear(&kind);
        }
        sm_value_clear(&contents);
        ASSERT(south);
        ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, south, "reverse", &reverse, NULL));
        ASSERT(reverse.kind == SM_VALUE_OBJECT && reverse.as.object);
        sm_value_clear(&reverse);
    }
    ASSERT_EQ(SM_OBJECT_OK, sm_game_travel(G, player, "s"));
    {
        sm_object_info info;
        ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, player, &info));
        ASSERT_EQ(hall, info.location);
    }
    {
        sm_verb_patch deny = {"accepts", {deny_accepts, NULL, NULL}};
        ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, garden, &deny, 1));
    }
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_travel(G, player, "n"));
    {
        sm_object_info info;
        ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, player, &info));
        ASSERT_EQ(hall, info.location);
    }
    PASS();
}
TEST world_search_and_numbered_clarification(void)
{
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 here = spawn(SM_GAME_ROOM, player, "here"),
                 there = spawn(SM_GAME_ROOM, player, "there"),
                 widget = spawn(SM_GAME_THING, player, "widget"),
                 one = spawn(SM_GAME_THING, player, "red ball"),
                 two = spawn(SM_GAME_THING, player, "red ball");
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, here));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, widget, there));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, one, here));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, two, here));
    ASSERT_EQ(SM_OBJECT_OK, install_named(widget, "object.inspect", "inspect",
                                          "{target}", "target", true));
    char *text = NULL;
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, "inspect widget", &text));
    ASSERT_STR_EQ("ok", text);
    free(text);
    ASSERT_EQ(SM_OBJECT_OK,
              install_named(player, "inventory.get", "get", "{items}", "items",
                            false));
    /* Reinstall with objects kind. */
    sm_command_spec spec = {
        .id = "inventory.take",
        .aliases = {"take"},
        .alias_count = 1,
        .forms = {"{items}"},
        .form_count = 1,
        .arg_count = 1,
        .args = {{.name = "items", .kind = SM_ARG_OBJECTS}}};
    sm_command_schema *schema = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &schema));
    const sm_command_schema *schemas[] = {schema};
    sm_verb_patch patch = {spec.id, {say_ok, NULL, NULL}};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_patch_commands(W, player, &patch, schemas, 1));
    sm_command_schema_release(schema);
    ASSERT_EQ(SM_COMMAND_AMBIGUOUS,
              sm_game_input(G, player, "take red ball", &text));
    ASSERT(sm_game_clarifying(G, player));
    ASSERT(text && strstr(text, "Which items?"));
    ASSERT(strstr(text, "Type a number or #id."));
    free(text);
    ASSERT_EQ(SM_COMMAND_AMBIGUOUS, sm_game_input(G, player, "99", &text));
    free(text);
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, "1", &text));
    ASSERT_STR_EQ("ok", text);
    free(text);
    ASSERT(!sm_game_clarifying(G, player));
    ASSERT_EQ(SM_COMMAND_AMBIGUOUS,
              sm_game_input(G, player, "take red ball", &text));
    free(text);
    char pick[32];
    snprintf(pick, sizeof pick, "#%" PRId64, sm_object_durable(W, two));
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, pick, &text));
    ASSERT_STR_EQ("ok", text);
    free(text);
    PASS();
}
static int heartbeats;
static sm_object_status on_heartbeat(void *u, const sm_verb_call *call,
                                     sm_value *out)
{
    (void)u;
    (void)call;
    heartbeats++;
    out->kind = SM_VALUE_NIL;
    return SM_OBJECT_OK;
}
static int drop_send(void *u, uint32_t id, const char *text, size_t len)
{
    (void)u;
    (void)id;
    (void)text;
    (void)len;
    return 0;
}
TEST host_services_pulse_rng_and_exit_factory(void)
{
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 room = spawn(SM_GAME_ROOM, player, "Hall"),
                 other = spawn(SM_GAME_PLAYER, 0, "Bob"),
                 pebble = spawn(SM_GAME_THING, player, "pebble"),
                 part = spawn(SM_GAME_OBJECT, player, "speech");
    sm_value exit_factory = {0}, accepted = {0}, connected = {0};
    sm_value who = {.kind = SM_VALUE_OBJECT, .as.object = pebble};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_get(W, sm_game_system(G), "Exit", &exit_factory, NULL));
    ASSERT_EQ(SM_VALUE_OBJECT, exit_factory.kind);
    ASSERT(sm_object_alive(W, exit_factory.as.object));
    sm_value_clear(&exit_factory);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, other, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_call(G, player, room, "accepts", &who, 1,
                                         &accepted));
    ASSERT(accepted.kind == SM_VALUE_BOOL && accepted.as.boolean);
    sm_value_clear(&accepted);
    ASSERT_EQ(SM_OBJECT_OK, sm_game_attach(G, player, player, "speech", part));
    ASSERT_EQ(SM_OBJECT_DENIED,
              sm_game_attach(G, other, player, "speech", part));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_detach(G, player, player, "speech", part));
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_recycle(G, player, player));
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_recycle(G, player, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_recycle(G, player, pebble));
    ASSERT(!sm_object_alive(W, pebble));
    sm_game_seed(G, 1);
    int64_t a = sm_game_dice(G, 2, 6);
    sm_game_seed(G, 1);
    int64_t b = sm_game_dice(G, 2, 6);
    ASSERT_EQ(a, b);
    ASSERT(a >= 2 && a <= 12);
    ASSERT_EQ(-1, sm_game_dice(G, 0, 6));
    double r = sm_game_random(G);
    ASSERT(r >= 0.0 && r < 1.0);
    ASSERT(sm_game_time() > 0);
    heartbeats = 0;
    {
        sm_verb_patch beat = {"heartbeat", {on_heartbeat, NULL, NULL}};
        ASSERT_EQ(SM_OBJECT_OK,
                  sm_object_patch(W, sm_game_system(G), &beat, 1));
    }
    ASSERT_EQ(0, (int)sm_game_pulses(G));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_pulse(G));
    ASSERT_EQ(1, (int)sm_game_pulses(G));
    ASSERT_EQ(1, heartbeats);
    sm_connections *c = sm_connections_create(W, sm_game_system(G), drop_send,
                                              NULL);
    ASSERT(c);
    sm_game_set_connections(G, c);
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_bind(c, 1, player));
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_bind(c, 2, other));
    ASSERT(sm_connection_bound(c, player));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_connected(G, &connected));
    ASSERT_EQ(2, connected.as.objects.count);
    sm_value_clear(&connected);
    ASSERT_EQ(SM_OBJECT_OK, sm_game_notify(G, player, other, "hi\n"));
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_unbind(c, 2));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_notify(G, player, other, "still here\n"));
    sm_object_id far = spawn(SM_GAME_ROOM, player, "Far");
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, other, far));
    ASSERT_EQ(SM_OBJECT_DENIED, sm_game_notify(G, player, other, "nope\n"));
    sm_game_set_connections(G, NULL);
    ASSERT_EQ(SM_OBJECT_OK, sm_connections_destroy(c));
    PASS();
}
#ifdef SMAUG_PIGEON
TEST pigeon_core_inventory_actions(void)
{
    ASSERT_EQ(SM_OBJECT_OK, sm_game_install(G, sm_game_core_source()));
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 room = spawn(SM_GAME_ROOM, player, "Workshop"),
                 jar = spawn(SM_GAME_CONTAINER, player, "jar"),
                 bag = spawn(SM_GAME_CONTAINER, player, "backpack"), balls[2];
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, jar, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, bag, player));
    for (size_t i = 0; i < 2; i++) {
        balls[i] = spawn(SM_GAME_THING, player, "red ball");
        ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, balls[i], jar));
    }
    char *text = NULL;
    ASSERT_EQ(SM_COMMAND_OK,
              sm_game_input(G, player, "get red balls from jar", &text));
    ASSERT(text && strstr(text, "You get"));
    free(text);
    sm_object_info info;
    for (size_t i = 0; i < 2; i++) {
        ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, balls[i], &info));
        ASSERT_EQ(player, info.location);
    }
    ASSERT_EQ(SM_COMMAND_OK,
              sm_game_input(G, player, "put all balls in my backpack", &text));
    ASSERT(text && strstr(text, "You put"));
    free(text);
    for (size_t i = 0; i < 2; i++) {
        ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, balls[i], &info));
        ASSERT_EQ(bag, info.location);
    }
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, "inventory", &text));
    ASSERT(text && strstr(text, "backpack"));
    free(text);
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, "look", &text));
    ASSERT(text && strstr(text, "Workshop"));
    free(text);
    PASS();
}
TEST pigeon_travel_wealth_and_give(void)
{
    ASSERT_EQ(SM_OBJECT_OK, sm_game_install(G, sm_game_core_source()));
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 peer = spawn(SM_GAME_PLAYER, 0, "Bob"),
                 hall = spawn(SM_GAME_ROOM, player, "Hall"),
                 north = spawn(SM_GAME_ROOM, player, "Garden"),
                 gift = spawn(SM_GAME_THING, player, "pebble");
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, hall));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, peer, hall));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, gift, player));
    sm_value dest = {.kind = SM_VALUE_OBJECT, .as.object = north};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, hall, "exit_north", &dest));
    sm_value exits = {.kind = SM_VALUE_STRING, .as.string = (char *)"north"};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, hall, "exits", &exits));
    char *text = NULL;
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, "look", &text));
    ASSERT(text && strstr(text, "Exits: north"));
    free(text);
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, "n", &text));
    ASSERT(text && strstr(text, "You leave"));
    free(text);
    sm_object_info info;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, player, &info));
    ASSERT_EQ(north, info.location);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, hall));
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, "wealth", &text));
    ASSERT(text && strstr(text, "0 gold") && strstr(text, "0 silver") &&
           strstr(text, "0 copper"));
    free(text);
    ASSERT_EQ(SM_COMMAND_OK,
              sm_game_input(G, player, "give pebble to bob", &text));
    ASSERT(text && strstr(text, "You give"));
    free(text);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, gift, &info));
    ASSERT_EQ(peer, info.location);
    PASS();
}
TEST pigeon_property_facade(void)
{
    sm_object_id actor = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 room = spawn(SM_GAME_ROOM, actor, "room");
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, actor, room));
    sm_pigeon_config cfg = {.region = R, .game = G};
    const char *source =
        "class Builder "
        "{\n#!verb(id=\"build\",alias=\"build\")\n#!form=\"\"\nstatic "
        "build(call) {\nvar "
        "item=WorldObject.new(Game.create(Game.prototype(\"Thing\"),\"widget\")"
        ")\nitem.name=\"blue "
        "pebble\"\nitem.flags=ObjectFlags.portable\nitem.creators=[WorldObject."
        "new(call.actor)]\nitem.creationPolicy=CreationPolicy.allowlist\nitem."
        "location=WorldObject.new(call.actor)\nif (item.owner.id!=call.actor) "
        "return false\nif "
        "(item.prototype.id!=WorldObject.system.get(\"Thing\")) return "
        "false\nreturn item.name\n}\n}\n";
    ASSERT_EQ(SM_OBJECT_OK, sm_pigeon_install_commands(
                                W, actor, &cfg, "builder", source, "Builder"));
    char *text = NULL;
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, actor, "build", &text));
    ASSERT_STR_EQ("blue pebble", text);
    free(text);
    sm_value contents = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_contents(W, actor, &contents));
    ASSERT_EQ(1, contents.as.objects.count);
    sm_object_info info;
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_info_get(W, contents.as.objects.items[0], &info));
    ASSERT_EQ(SM_CREATE_ALLOWLIST, info.creation_policy);
    ASSERT_EQ(actor, info.owner);
    ASSERT(info.flags & SM_OBJECT_THING);
    sm_value_clear(&contents);
    PASS();
}
TEST pigeon_host_call_dice_and_heartbeat(void)
{
    ASSERT_EQ(SM_OBJECT_OK, sm_game_install(G, sm_game_core_source()));
    sm_object_id actor = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 room = spawn(SM_GAME_ROOM, actor, "Hall");
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, actor, room));
    sm_pigeon_config cfg = {.region = R, .game = G};
    const char *source =
        "class HostTools {\n#!verb(id=\"probe\",alias=\"probe\")\n#!form=\"\"\n"
        "static probe(call) {\n"
        "var room=WorldObject.new(Game.get(call.actor,\"location\"))\n"
        "var ok=room.call(\"accepts\",[WorldObject.new(call.actor)])\n"
        "var n=Game.dice(1,6)\n"
        "if (n<1 || n>6) return \"dice\"\n"
        "var r=Game.random\n"
        "if (r<0 || r>=1) return \"rng\"\n"
        "if (Game.time<=0) return \"time\"\n"
        "Game.pulses\n"
        "var exitId=Game.prototype(\"Exit\")\n"
        "if (exitId==\"0\") return \"exit\"\n"
        "if (ok) return \"ok\"\n"
        "return \"deny\"\n}\n}\n";
    ASSERT_EQ(SM_OBJECT_OK, sm_pigeon_install_commands(
                                W, actor, &cfg, "hosttools", source,
                                "HostTools"));
    char *text = NULL;
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, actor, "probe", &text));
    ASSERT_STR_EQ("ok", text);
    free(text);
    ASSERT_EQ(SM_OBJECT_OK, sm_game_pulse(G));
    PASS();
}
TEST pigeon_room_look_stacks_and_exit_invoke(void)
{
    ASSERT_EQ(SM_OBJECT_OK, sm_game_install(G, sm_game_core_source()));
    sm_object_id player = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 hall = spawn(SM_GAME_ROOM, player, "Hall"),
                 garden = spawn(SM_GAME_ROOM, player, "Garden"),
                 taxi = spawn(SM_GAME_THING, player, "taxi"),
                 taxi2 = spawn(SM_GAME_THING, player, "taxi");
    sm_value desc = {.kind = SM_VALUE_STRING,
                     .as.string = (char *)"The rank is busy."};
    sm_value long_desc = {.kind = SM_VALUE_STRING,
                          .as.string = (char *)"{xA taxi sits here.{x"};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, player, hall));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, hall, "description", &desc));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, taxi, "long_desc", &long_desc));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, taxi2, "long_desc", &long_desc));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, taxi, hall));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, taxi2, hall));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_link_exit(G, hall, "north", garden));
    char *text = NULL;
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, "look", &text));
    ASSERT(text && strstr(text, "Hall"));
    ASSERT(text && strstr(text, "The rank is busy."));
    ASSERT(text && strstr(text, "[Exits: north]"));
    ASSERT(text && strstr(text, "(2) A taxi sits here."));
    free(text);
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, player, "n", &text));
    ASSERT(text && strstr(text, "You leave"));
    free(text);
    sm_object_info info;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, player, &info));
    ASSERT_EQ(garden, info.location);
    PASS();
}
static char speech_out[2][2048];
static int speech_send(void *u, uint32_t id, const char *text, size_t len)
{
    (void)u;
    if (id != 1 && id != 2)
        return -1;
    char *buf = speech_out[id - 1];
    size_t used = strlen(buf);
    if (used + len >= sizeof speech_out[0])
        return -1;
    memcpy(buf + used, text, len);
    buf[used + len] = 0;
    return 0;
}
TEST pigeon_speech_who_tell_and_login_look(void)
{
    ASSERT_EQ(SM_OBJECT_OK, sm_game_install(G, sm_game_core_source()));
    sm_object_id alice = spawn(SM_GAME_PLAYER, 0, "Alice"),
                 bob = spawn(SM_GAME_PLAYER, 0, "Bob"),
                 carol = spawn(SM_GAME_PLAYER, 0, "Carol"),
                 hall = spawn(SM_GAME_ROOM, alice, "Hall"),
                 far = spawn(SM_GAME_ROOM, alice, "Far");
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, alice, hall));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, bob, hall));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, carol, far));
    memset(speech_out, 0, sizeof speech_out);
    sm_connections *c = sm_connections_create(W, sm_game_system(G), speech_send,
                                              NULL);
    ASSERT(c);
    sm_game_set_connections(G, c);
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_bind(c, 1, alice));
    ASSERT(strstr(speech_out[0], "Hall"));
    ASSERT(strstr(speech_out[0], "Bob"));
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_bind(c, 2, bob));
    ASSERT(strstr(speech_out[1], "Hall"));
    ASSERT(strstr(speech_out[1], "Alice"));
    char *text = NULL;
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, alice, "who", &text));
    ASSERT(text && strstr(text, "Alice") && strstr(text, "Bob"));
    ASSERT(!strstr(text, "Carol"));
    free(text);
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, alice, "say hello", &text));
    ASSERT(text && strstr(text, "You say 'hello'"));
    free(text);
    ASSERT(strstr(speech_out[1], "Alice says 'hello'"));
    ASSERT(!strstr(speech_out[0], "Alice says 'hello'"));
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, alice, "emote waves", &text));
    ASSERT(text && strstr(text, "Alice waves"));
    free(text);
    ASSERT(strstr(speech_out[1], "Alice waves"));
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, alice, "pose grins", &text));
    ASSERT(text && strstr(text, "Alice grins"));
    free(text);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, bob, far));
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, alice, "tell bob hi there", &text));
    ASSERT(text && strstr(text, "You tell Bob 'hi there'"));
    free(text);
    ASSERT(strstr(speech_out[1], "Alice tells you 'hi there'"));
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, alice, "reply later", &text));
    ASSERT(text && strstr(text, "You tell Bob 'later'"));
    free(text);
    ASSERT(strstr(speech_out[1], "Alice tells you 'later'"));
    ASSERT_EQ(SM_COMMAND_OK,
              sm_game_input(G, alice, "whisper bob secret", &text));
    ASSERT(text && strstr(text, "They are not here."));
    free(text);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, bob, hall));
    ASSERT_EQ(SM_COMMAND_OK,
              sm_game_input(G, alice, "whisper bob secret", &text));
    ASSERT(text && strstr(text, "You whisper to Bob 'secret'"));
    free(text);
    ASSERT(strstr(speech_out[1], "Alice whispers to you 'secret'"));
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, alice, "shout hey", &text));
    ASSERT(text && strstr(text, "You yell 'hey'"));
    free(text);
    ASSERT(strstr(speech_out[1], "Alice yells 'hey'"));
    ASSERT_EQ(SM_COMMAND_OK, sm_game_input(G, alice, "tell carol hi", &text));
    ASSERT(text && strstr(text, "They are not connected."));
    free(text);
    sm_game_set_connections(G, NULL);
    ASSERT_EQ(SM_OBJECT_OK, sm_connections_destroy(c));
    PASS();
}
#endif
SUITE(game)
{
    GREATEST_SET_SETUP_CB(setup, NULL);
    GREATEST_SET_TEARDOWN_CB(teardown, NULL);
    RUN_TEST(builtin_containment_and_permissions);
    RUN_TEST(prototype_creation_policy);
    RUN_TEST(mutable_metadata_and_atomic_moves);
    RUN_TEST(travel_wealth_and_give);
    RUN_TEST(root_location_protocol_and_exits);
    RUN_TEST(host_services_pulse_rng_and_exit_factory);
    RUN_TEST(world_search_and_numbered_clarification);
#ifdef SMAUG_PIGEON
    RUN_TEST(pigeon_core_inventory_actions);
    RUN_TEST(pigeon_travel_wealth_and_give);
    RUN_TEST(pigeon_property_facade);
    RUN_TEST(pigeon_host_call_dice_and_heartbeat);
    RUN_TEST(pigeon_room_look_stacks_and_exit_invoke);
    RUN_TEST(pigeon_speech_who_tell_and_login_look);
#endif
}
GREATEST_MAIN_DEFS();
int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    RUN_SUITE(game);
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
