#define _POSIX_C_SOURCE 200809L
#include "sm_alloc.h"
#include "sm_import.h"
#include "sm_persist.h"
#include <greatest.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static sm_objects *W;
static sm_region_t *R;
static sm_game *G;
static void setup(void *u)
{
    (void)u;
    W = sm_objects_create();
    R = sm_region_create(1u << 20, 4096);
    G = sm_game_create(W, R);
}
static void teardown(void *u)
{
    (void)u;
    sm_game_destroy(G);
    (void)sm_objects_destroy(W);
    sm_region_destroy(R);
}
typedef struct {
    const char *kind;
    int vnum;
    sm_object_id id;
    int matches;
} find_ctx;
static bool find_visit(sm_object_id id, size_t depth, void *user)
{
    find_ctx *c = user;
    sm_value k = {0}, v = {0};
    (void)depth;
    if (sm_object_get(W, id, "kind", &k, NULL) != SM_OBJECT_OK) {
        sm_value_clear(&k);
        return true;
    }
    if (k.kind == SM_VALUE_STRING && k.as.string &&
        strcmp(k.as.string, c->kind) == 0 &&
        sm_object_get(W, id, "vnum", &v, NULL) == SM_OBJECT_OK &&
        v.kind == SM_VALUE_INT && v.as.integer == c->vnum) {
        c->id = id;
        c->matches++;
    }
    sm_value_clear(&k);
    sm_value_clear(&v);
    return true;
}
static sm_object_id lookup(const char *kind, int vnum)
{
    find_ctx c = {.kind = kind, .vnum = vnum, .id = 0, .matches = 0};
    (void)sm_objects_each(W, find_visit, &c);
    return c.id;
}
typedef struct {
    const char *kind;
    int count;
} kind_count;
static bool count_visit(sm_object_id id, size_t depth, void *user)
{
    kind_count *c = user;
    sm_value k = {0};
    (void)depth;
    if (sm_object_get(W, id, "kind", &k, NULL) == SM_OBJECT_OK &&
        k.kind == SM_VALUE_STRING && k.as.string &&
        strcmp(k.as.string, c->kind) == 0)
        c->count++;
    sm_value_clear(&k);
    return true;
}
static int count_of(const char *kind)
{
    kind_count c = {.kind = kind, .count = 0};
    (void)sm_objects_each(W, count_visit, &c);
    return c.count;
}
TEST import_rejects_null_game(void)
{
    ASSERT_EQ(SM_IMPORT_INVALID, sm_import_area(NULL, NULL, 0, NULL));
    ASSERT_EQ(SM_IMPORT_INVALID, sm_import_file(G, NULL, 0, NULL));
    PASS();
}
TEST import_synthetic_resets_and_exits(void)
{
    area_t area;
    room_t rooms[2];
    mobile_t mobs[1];
    item_t items[2];
    exit_t north, south;
    char *resets[] = {(char *)"M 0 120 1 100 1", (char *)"G 0 151 1",
                      (char *)"O 0 150 1 101", (char *)"P 0 151 1 150 1"};
    sm_import_stats st;
    sm_object_id hall, north_room, guard, sack, pebble, given;
    sm_object_info info;
    sm_value dest = {0};
    memset(&area, 0, sizeof area);
    memset(rooms, 0, sizeof rooms);
    memset(mobs, 0, sizeof mobs);
    memset(items, 0, sizeof items);
    memset(&north, 0, sizeof north);
    memset(&south, 0, sizeof south);
    rooms[0].vnum = 100;
    rooms[0].name.str = (char *)"The Hall";
    rooms[0].name.len = 8;
    rooms[0].desc.str = (char *)"A hall.";
    rooms[0].desc.len = 7;
    north.direction = 0;
    north.to_vnum = 101;
    rooms[0].exits[0] = &north;
    rooms[1].vnum = 101;
    rooms[1].name.str = (char *)"The North Room";
    rooms[1].name.len = 14;
    south.direction = 2;
    south.to_vnum = 100;
    rooms[1].exits[2] = &south;
    mobs[0].vnum = 120;
    mobs[0].name.str = (char *)"guard sentry";
    mobs[0].name.len = 12;
    mobs[0].short_desc.str = (char *)"a harbour guard";
    mobs[0].short_desc.len = 15;
    mobs[0].gold = 12;
    items[0].vnum = 150;
    items[0].name.str = (char *)"bag sack";
    items[0].name.len = 8;
    items[0].short_desc.str = (char *)"a sack";
    items[0].short_desc.len = 6;
    items[0].type = DIKU_ITEM_CONTAINER;
    items[1].vnum = 151;
    items[1].name.str = (char *)"pebble rock";
    items[1].name.len = 11;
    items[1].short_desc.str = (char *)"a pebble";
    items[1].short_desc.len = 8;
    items[1].type = DIKU_ITEM_TRASH;
    area.rooms = rooms;
    area.room_count = 2;
    area.mobiles = mobs;
    area.mobile_count = 1;
    area.items = items;
    area.item_count = 2;
    area.resets_raw = resets;
    area.resets_line_count = 4;
    ASSERT_EQ(SM_IMPORT_OK,
              sm_import_area(G, &area, sm_game_system(G), &st));
    ASSERT_EQ(2, st.rooms);
    ASSERT_EQ(1, st.mobiles);
    ASSERT_EQ(3, st.items);
    ASSERT_EQ(2, st.exits);
    ASSERT_EQ(2, count_of("room"));
    ASSERT_EQ(1, count_of("npc"));
    ASSERT_EQ(3, count_of("item"));
    hall = lookup("room", 100);
    north_room = lookup("room", 101);
    guard = lookup("npc", 120);
    sack = lookup("item", 150);
    ASSERT(hall && north_room && guard && sack);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, hall, "exit_north", &dest, NULL));
    ASSERT_EQ(north_room, dest.as.object);
    sm_value_clear(&dest);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, guard, &info));
    ASSERT_EQ(hall, info.location);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, sack, &info));
    ASSERT_EQ(north_room, info.location);
    given = SM_OBJECT_NONE;
    {
        sm_value contents = {0};
        ASSERT_EQ(SM_OBJECT_OK, sm_object_contents(W, guard, &contents));
        ASSERT_EQ(1, contents.as.objects.count);
        given = contents.as.objects.items[0];
        sm_value_clear(&contents);
        ASSERT_EQ(SM_OBJECT_OK, sm_object_contents(W, sack, &contents));
        ASSERT_EQ(1, contents.as.objects.count);
        pebble = contents.as.objects.items[0];
        sm_value_clear(&contents);
    }
    ASSERT(given && pebble && given != pebble);
    {
        sm_value v = {0};
        ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, given, "vnum", &v, NULL));
        ASSERT_EQ(151, v.as.integer);
        sm_value_clear(&v);
        ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, pebble, "vnum", &v, NULL));
        ASSERT_EQ(151, v.as.integer);
        sm_value_clear(&v);
        ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, guard, "gold", &v, NULL));
        ASSERT_EQ(12, v.as.integer);
        sm_value_clear(&v);
        ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, hall, "name", &v, NULL));
        ASSERT_STR_EQ("The Hall", v.as.string);
        sm_value_clear(&v);
    }
    {
        sm_object_id visitor = 0;
        sm_object_info after;
        ASSERT_EQ(SM_OBJECT_OK,
                  sm_game_spawn(G, SM_GAME_PLAYER, 0, "visitor", &visitor));
        ASSERT_EQ(SM_OBJECT_OK, sm_object_move(W, visitor, hall));
        ASSERT_EQ(SM_OBJECT_OK, sm_game_travel(G, visitor, "n"));
        ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(W, visitor, &after));
        ASSERT_EQ(north_room, after.location);
        ASSERT_EQ(SM_OBJECT_NOT_FOUND, sm_game_travel(G, visitor, "n"));
    }
    PASS();
}
TEST import_mini_are_file(void)
{
    sm_import_stats st;
#ifndef SMAUG_TEST_MINI_ARE
    SKIPm("SMAUG_TEST_MINI_ARE not defined");
#else
    ASSERT_EQ(SM_IMPORT_OK,
              sm_import_file(G, SMAUG_TEST_MINI_ARE, sm_game_system(G), &st));
    ASSERT(st.rooms >= 2);
    ASSERT(st.mobiles >= 1);
    ASSERT(st.items >= 2);
    ASSERT(lookup("room", 100));
    ASSERT(lookup("npc", 120));
    ASSERT(lookup("item", 150));
    PASS();
#endif
}
#ifdef SMAUG_PERSIST
TEST import_checkpoint_roundtrip(void)
{
    area_t area;
    room_t rooms[1];
    char db_path[] = "/tmp/smaug-import-XXXXXX";
    int fd;
    sm_persist *p;
    sm_objects *w2;
    sm_region_t *r2;
    sm_game *g2 = NULL;
    sm_object_id hall;
    sm_durable_id durable;
    memset(&area, 0, sizeof area);
    memset(rooms, 0, sizeof rooms);
    rooms[0].vnum = 42;
    rooms[0].name.str = (char *)"Limbo";
    rooms[0].name.len = 5;
    area.rooms = rooms;
    area.room_count = 1;
    ASSERT_EQ(SM_IMPORT_OK, sm_import_area(G, &area, sm_game_system(G), NULL));
    hall = lookup("room", 42);
    ASSERT(hall);
    durable = sm_object_durable(W, hall);
    fd = mkstemp(db_path);
    ASSERT(fd >= 0);
    close(fd);
    p = sm_persist_open(db_path);
    ASSERT(p);
    ASSERT_EQ(SM_PERSIST_OK, sm_persist_checkpoint(p, G));
    w2 = sm_objects_create();
    r2 = sm_region_create(65536, 4096);
    ASSERT_EQ(SM_PERSIST_OK, sm_persist_restore(p, w2, r2, &g2));
    ASSERT(g2);
    {
        sm_object_id restored = sm_object_from_durable(w2, durable);
        sm_value name = {0}, kind = {0};
        ASSERT(restored);
        ASSERT_EQ(SM_OBJECT_OK, sm_object_get(w2, restored, "name", &name, NULL));
        ASSERT_STR_EQ("Limbo", name.as.string);
        ASSERT_EQ(SM_OBJECT_OK, sm_object_get(w2, restored, "kind", &kind, NULL));
        ASSERT_STR_EQ("room", kind.as.string);
        sm_value_clear(&name);
        sm_value_clear(&kind);
    }
    sm_game_destroy(g2);
    (void)sm_objects_destroy(w2);
    sm_region_destroy(r2);
    sm_persist_close(p);
    unlink(db_path);
    {
        char extra[80];
        snprintf(extra, sizeof extra, "%s-wal", db_path);
        unlink(extra);
        snprintf(extra, sizeof extra, "%s-shm", db_path);
        unlink(extra);
    }
    PASS();
}
#endif
SUITE(import)
{
    SET_SETUP(setup, NULL);
    SET_TEARDOWN(teardown, NULL);
    RUN_TEST(import_rejects_null_game);
    RUN_TEST(import_synthetic_resets_and_exits);
    RUN_TEST(import_mini_are_file);
#ifdef SMAUG_PERSIST
    RUN_TEST(import_checkpoint_roundtrip);
#endif
}
GREATEST_MAIN_DEFS();
int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    RUN_SUITE(import);
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
