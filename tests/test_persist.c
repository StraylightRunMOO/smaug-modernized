#define _POSIX_C_SOURCE 200809L
#include "sm_alloc.h"
#include "sm_persist.h"
#include <greatest.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static char db_path[64];
static void unlink_db(void)
{
    char extra[80];
    unlink(db_path);
    snprintf(extra, sizeof extra, "%s-wal", db_path);
    unlink(extra);
    snprintf(extra, sizeof extra, "%s-shm", db_path);
    unlink(extra);
}
TEST durable_ids_never_reuse(void)
{
    sm_objects *w = sm_objects_create();
    sm_object_id a = 0, b = 0, c = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_create(w, &a));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_create(w, &b));
    ASSERT_EQ(1, sm_object_durable(w, a));
    ASSERT_EQ(2, sm_object_durable(w, b));
    ASSERT_EQ(a, sm_object_from_durable(w, 1));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(w, b));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_create(w, &c));
    ASSERT_EQ(3, sm_object_durable(w, c));
    ASSERT_EQ(0, sm_object_from_durable(w, 2));
    ASSERT_EQ(4, sm_objects_next_durable(w));
    ASSERT_EQ(SM_OBJECT_EXISTS, sm_object_create_durable(w, 1, &c));
    ASSERT_EQ(SM_OBJECT_INVALID, sm_object_create_durable(w, 0, &c));
    ASSERT_EQ(SM_OBJECT_OK, sm_objects_destroy(w));
    PASS();
}
TEST checkpoint_restores_graph_and_skips_deleted_ids(void)
{
    sm_objects *w = sm_objects_create();
    sm_region_t *r = sm_region_create(65536, 4096);
    sm_game *g = sm_game_create(w, r);
    ASSERT(g);
    sm_object_id player = 0, room = 0, bag = 0, ball = 0, gone = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_game_spawn(g, SM_GAME_PLAYER, 0, "Alice", &player));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_spawn(g, SM_GAME_ROOM, player, "Hall", &room));
    ASSERT_EQ(SM_OBJECT_OK,
              sm_game_spawn(g, SM_GAME_CONTAINER, player, "bag", &bag));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_spawn(g, SM_GAME_THING, player, "orb", &ball));
    ASSERT_EQ(SM_OBJECT_OK, sm_game_spawn(g, SM_GAME_THING, player, "dust", &gone));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(w, player, room));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(w, bag, player));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_move(w, ball, bag));
    sm_value note = {.kind = SM_VALUE_STRING, .as.string = (char *)"keep me"};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(w, ball, "note", &note));
    sm_value extra = {.kind = SM_VALUE_INT, .as.integer = 7};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(w, player, "karma", &extra));
    sm_durable_id ball_id = sm_object_durable(w, ball);
    sm_durable_id gone_id = sm_object_durable(w, gone);
    sm_durable_id player_id = sm_object_durable(w, player);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(w, gone));
    sm_durable_id next = sm_objects_next_durable(w);
    ASSERT(next > gone_id);
    sm_persist *p = sm_persist_open(db_path);
    ASSERT(p);
    ASSERT_EQ(SM_PERSIST_OK, sm_persist_checkpoint(p, g));
    ASSERT_EQ(1, sm_persist_sequence(p));
    sm_game_destroy(g);
    ASSERT_EQ(SM_OBJECT_OK, sm_objects_destroy(w));
    sm_region_destroy(r);

    sm_objects *w2 = sm_objects_create();
    sm_region_t *r2 = sm_region_create(65536, 4096);
    sm_game *g2 = NULL;
    ASSERT_EQ(SM_PERSIST_OK, sm_persist_restore(p, w2, r2, &g2));
    ASSERT(g2);
    ASSERT_EQ(1, sm_persist_sequence(p));
    ASSERT_EQ(next, sm_objects_next_durable(w2));
    sm_object_id rp = sm_object_from_durable(w2, player_id);
    sm_object_id rb = sm_object_from_durable(w2, ball_id);
    ASSERT(rp && rb);
    ASSERT_EQ(0, sm_object_from_durable(w2, gone_id));
    sm_object_info info;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_info_get(w2, rb, &info));
    sm_value bag_name = {0};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_get(w2, info.location, "name", &bag_name, NULL));
    ASSERT_STR_EQ("bag", bag_name.as.string);
    sm_value_clear(&bag_name);
    sm_value note2 = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(w2, rb, "note", &note2, NULL));
    ASSERT_STR_EQ("keep me", note2.as.string);
    sm_value_clear(&note2);
    sm_value karma = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(w2, rp, "karma", &karma, NULL));
    ASSERT_EQ(7, karma.as.integer);
    sm_value_clear(&karma);
    sm_value gold = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(w2, rp, "gold", &gold, NULL));
    ASSERT_EQ(0, gold.as.integer);
    sm_value_clear(&gold);
    sm_object_id fresh = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_create(w2, &fresh));
    ASSERT_EQ(next, sm_object_durable(w2, fresh));
    ASSERT_EQ(SM_PERSIST_INVALID, sm_persist_restore(p, w2, r2, &g2));
    sm_game_destroy(g2);
    ASSERT_EQ(SM_OBJECT_OK, sm_objects_destroy(w2));
    sm_region_destroy(r2);
    sm_persist_close(p);
    PASS();
}
TEST restore_rejects_empty_and_busy_paths(void)
{
    char empty_path[] = "/tmp/smaug-persist-empty-XXXXXX";
    int fd = mkstemp(empty_path);
    if (fd >= 0)
        close(fd);
    sm_persist *p = sm_persist_open(empty_path);
    ASSERT(p);
    sm_objects *w = sm_objects_create();
    sm_region_t *r = sm_region_create(4096, 1024);
    sm_game *g = NULL;
    ASSERT_EQ(SM_PERSIST_SCHEMA, sm_persist_restore(p, w, r, &g));
    ASSERT(!g);
    ASSERT_EQ(SM_PERSIST_INVALID, sm_persist_checkpoint(p, NULL));
    sm_persist_close(NULL);
    ASSERT_EQ(SM_OBJECT_OK, sm_objects_destroy(w));
    sm_region_destroy(r);
    sm_persist_close(p);
    unlink(empty_path);
    PASS();
}
SUITE(persist)
{
    RUN_TEST(durable_ids_never_reuse);
    RUN_TEST(checkpoint_restores_graph_and_skips_deleted_ids);
    RUN_TEST(restore_rejects_empty_and_busy_paths);
}
GREATEST_MAIN_DEFS();
int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    strcpy(db_path, "/tmp/smaug-persist-XXXXXX");
    int fd = mkstemp(db_path);
    if (fd >= 0)
        close(fd);
    RUN_SUITE(persist);
    unlink_db();
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
