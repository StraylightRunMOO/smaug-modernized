/* greatest suite: instance lifecycle - boot, lua, suspend/wake */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <greatest.h>
#include "sm_instance.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char *WORLD = "/tmp/sm_test_world";
static const char *SNAP  = "/tmp/sm_test_snap";

#ifdef SMAUG_LUA
static char g_say[512];
static int  g_says;
static void on_say(void *user, const char *text)
{
    (void)user;
    snprintf(g_say, sizeof(g_say), "%s", text);
    g_says++;
}
#endif

static diku_string_t S(const char *s)
{
    diku_string_t d;
    d.str = (char *)s;
    d.len = strlen(s);
    return d;
}

/* Author a two-file DUAF world on disk (limbo with a script, zoo). */
static void author_world(void)
{
    sm_region_t *wr = sm_region_create(1u << 20, 1u << 16);
    sm_duaf_write_opts_t opts = { false, true };
    area_t a;
    char path[512];

    mkdir(WORLD, 0755);
    mkdir(SNAP, 0755);

    memset(&a, 0, sizeof(a));
    a.name = S("Limbo"); a.filename = S("limbo.are");
    a.builders = S("Smaug");
    a.low_level = 1; a.high_level = 60;
    a.low_vnum = 100; a.high_vnum = 199;
    a.format = DIKU_FMT_SMAUG;
    a.room_count = 2;
    a.rooms = calloc(2, sizeof(room_t));
    a.rooms[0].vnum = 100; a.rooms[0].name = S("The Void");
    a.rooms[0].desc = S("Nothing but dark.");
    a.rooms[1].vnum = 101; a.rooms[1].name = S("Nexus");
    a.rooms[1].desc = S("All paths meet here.");
    {
        exit_t *x = calloc(1, sizeof(exit_t));
        x->direction = 0; x->to_vnum = 101; x->key_vnum = -1;
        a.rooms[0].exits[0] = x;
    }
    {
        char *src = "mud.say('hello ' .. actor .. ': ' .. arg)\n";
        sm_duaf_script_t one = { (char *)"gate/greet", SM_DUAF_LANG_LUA,
                                 src, strlen(src) };
        sm_duaf_scripts_t sc = { &one, 1 };
        snprintf(path, sizeof(path), "%s/limbo.duaf", WORLD);
        sm_duaf_write_file(wr, &a, &sc, &opts, path);
    }
    free(a.rooms[0].exits[0]);
    free(a.rooms);

    memset(&a, 0, sizeof(a));
    a.name = S("Zoo"); a.filename = S("zoo.are");
    a.low_vnum = 200; a.high_vnum = 299;
    a.format = DIKU_FMT_SMAUG;
    a.room_count = 1;
    a.rooms = calloc(1, sizeof(room_t));
    a.rooms[0].vnum = 200; a.rooms[0].name = S("Cage");
    a.rooms[0].desc = S("Bars.");
    a.mobile_count = 1;
    a.mobiles = calloc(1, sizeof(mobile_t));
    a.mobiles[0].vnum = 220; a.mobiles[0].name = S("tiger");
    a.mobiles[0].short_desc = S("a tiger");
    a.mobiles[0].level = 10;
    snprintf(path, sizeof(path), "%s/zoo.duaf", WORLD);
    sm_duaf_write_file(wr, &a, NULL, &opts, path);
    free(a.rooms);
    free(a.mobiles);

    sm_region_destroy(wr);
}

TEST boot_scan_and_lua_verb(void)
{
    sm_instance_t *inst = sm_instance_create(1u << 20, 1u << 16);
    ASSERT(inst != NULL);
    ASSERT_EQ(2, sm_instance_boot_world(inst, WORLD));

#ifdef SMAUG_LUA
    sm_lua_config_t lc = { on_say, NULL, 0 };
    ASSERT_EQ(0, sm_instance_init_lua(inst, &lc));
    g_says = 0;
    ASSERT_EQ(0, sm_lua_call(inst->lua, 100, "gate/greet",
                             "narrator", "enter"));
    ASSERT_EQ(1, g_says);
    ASSERT_STR_EQ("hello narrator: enter", g_say);
    /* unknown verb fails cleanly */
    ASSERT(sm_lua_call(inst->lua, 100, "gate/nope", "x", "y") != 0);

#endif
    sm_instance_stats_t st;
    sm_instance_stats(inst, &st);
    ASSERT_EQ(2u, st.areas);
    ASSERT_EQ(3u, st.rooms);
    ASSERT_EQ(1u, st.mobiles);
    ASSERT_EQ(1u, st.scripts);
    sm_instance_destroy(inst);
    PASS();
}

TEST suspend_then_wake_cold_start(void)
{
    sm_instance_t *inst = sm_instance_create(1u << 20, 1u << 16);
    ASSERT(inst != NULL);
    ASSERT_EQ(2, sm_instance_boot_world(inst, WORLD));
    ASSERT_EQ(0, sm_instance_suspend(inst, SNAP));
    sm_instance_destroy(inst);

    /* wake: manifest path, content + scripts intact */
    inst = sm_instance_create(1u << 20, 1u << 16);
    ASSERT(inst != NULL);
    ASSERT_EQ(2, sm_instance_wake(inst, SNAP));
    ASSERT_EQ(100, inst->areas[0]->low_vnum);   /* manifest order kept */
    ASSERT_EQ(200, inst->areas[1]->low_vnum);
    ASSERT_STR_EQ("Nexus", inst->areas[0]->rooms[1].name.str);
    ASSERT_EQ(&inst->areas[0]->rooms[1],
              inst->areas[0]->rooms[0].exits[0]->to_room);
    ASSERT_STR_EQ("a tiger", inst->areas[1]->mobiles[0].short_desc.str);

#ifdef SMAUG_LUA
    sm_lua_config_t lc = { on_say, NULL, 0 };
    ASSERT_EQ(0, sm_instance_init_lua(inst, &lc));
    g_says = 0;
    ASSERT_EQ(0, sm_lua_call(inst->lua, 100, "gate/greet", "waker", "back"));
    ASSERT_STR_EQ("hello waker: back", g_say);
#endif
    sm_instance_destroy(inst);
    PASS();
}

TEST boot_rejects_missing_dir(void)
{
    sm_instance_t *inst = sm_instance_create(1u << 20, 1u << 16);
    ASSERT(inst != NULL);
    ASSERT(sm_instance_boot_world(inst, "/tmp/sm_no_such_dir_xyz") < 0);
    sm_instance_destroy(inst);
    PASS();
}

SUITE(instance_suite)
{
    RUN_TEST(boot_scan_and_lua_verb);
    RUN_TEST(suspend_then_wake_cold_start);
    RUN_TEST(boot_rejects_missing_dir);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    author_world();
    RUN_SUITE(instance_suite);
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
