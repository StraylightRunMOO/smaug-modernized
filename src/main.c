/*
 * main.c - smaug server entry point (modern core)
 *
 * Boots a DUAF world, starts the suspenders game loop, and runs a small
 * command interpreter (look/move/say/help/quit) with Lua verb fallback:
 * an unrecognized command "<cmd>" dispatches to mud.verb["<area>:<cmd>"].
 *
 * Legacy boot_db() is gone from the critical path: DUAF decode is
 * zero-parse, so the server reaches first pulse in milliseconds.
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "sm_instance.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */

typedef struct game_t {
    sm_instance_t *inst;
    int            start_vnum;
    int            pos[SM_LOOP_MAX_CONNS]; /* room vnum per conn, -1 unset */
} game_t;

static game_t g_game;

static void on_sigint(int sig)
{
    (void)sig;
    sm_instance_stop(g_game.inst);
}

/* --- world lookup --------------------------------------------------- */

static room_t *find_room(game_t *g, int vnum, area_t **area_out)
{
    for (size_t a = 0u; a < g->inst->area_count; a++) {
        area_t *ar = g->inst->areas[a];
        for (int i = 0; i < ar->room_count; i++) {
            if (ar->rooms[i].vnum == vnum) {
                if (area_out)
                    *area_out = ar;
                return &ar->rooms[i];
            }
        }
    }
    return NULL;
}

static const char *dir_name(int d)
{
    static const char *names[6] = { "north", "east", "south",
                                    "west",  "up",   "down" };
    return (d >= 0 && d < 6) ? names[d] : "somewhere";
}

static void do_look(sm_loop_t *loop, uint32_t cid, game_t *g)
{
    area_t *ar = NULL;
    room_t *r = find_room(g, g->pos[cid], &ar);
    char buf[2048];
    size_t n;

    if (!r) {
        sm_loop_send(loop, cid, "You are nowhere.\r\n");
        return;
    }
    n = (size_t)snprintf(buf, sizeof(buf), "\r\n%s\r\n%s\r\n[Exits:",
                         r->name.str ? r->name.str : "(unnamed)",
                         r->desc.str ? r->desc.str : "(no description)");
    for (int d = 0; d < 6 && n < sizeof(buf) - 32u; d++) {
        if (r->exits[d])
            n += (size_t)snprintf(buf + n, sizeof(buf) - n, " %s",
                                  dir_name(d));
    }
    snprintf(buf + n, sizeof(buf) - n, " ]\r\n");
    sm_loop_send(loop, cid, buf);
}

/* --- input ---------------------------------------------------------- */

static void on_input(sm_loop_t *loop, uint32_t cid, const char *line,
                     void *user)
{
    game_t *g = (game_t *)user;
    char cmd[64];
    const char *arg = line;
    size_t ci = 0u;

    while (*arg == ' ')
        arg++;
    while (arg[ci] && arg[ci] != ' ' && ci < sizeof(cmd) - 1u) {
        cmd[ci] = arg[ci];
        ci++;
    }
    cmd[ci] = '\0';
    arg += ci;
    while (*arg == ' ')
        arg++;
    if (cmd[0] == '\0')
        return;

    if (strcmp(cmd, "quit") == 0) {
        sm_loop_send(loop, cid, "Goodbye.\r\n");
        sm_loop_disconnect(loop, cid);
    } else if (strcmp(cmd, "look") == 0) {
        do_look(loop, cid, g);
    } else if (strcmp(cmd, "help") == 0) {
        sm_loop_send(loop, cid,
            "Commands: look, say <text>, north/east/south/west/up/down, "
            "help, quit\r\nPlus whatever verbs the world's Lua scripts "
            "define.\r\n");
    } else if (strcmp(cmd, "say") == 0) {
        char buf[1024];
        snprintf(buf, sizeof(buf), "You say, '%s'\r\n",
                 *arg ? arg : "nothing much");
        sm_loop_send(loop, cid, buf);
    } else {
        /* movement? */
        static const struct { const char *name; int dir; } dirs[] = {
            { "north", 0 }, { "east", 1 }, { "south", 2 },
            { "west", 3 },  { "up", 4 },   { "down", 5 },
        };
        int moved = -1;
        for (size_t i = 0u; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
            if (strcmp(cmd, dirs[i].name) == 0) {
                moved = dirs[i].dir;
                break;
            }
        }
        if (moved >= 0) {
            room_t *r = find_room(g, g->pos[cid], NULL);
            if (r && r->exits[moved] && r->exits[moved]->to_room) {
                g->pos[cid] = r->exits[moved]->to_room->vnum;
                do_look(loop, cid, g);
            } else {
                sm_loop_send(loop, cid, "You can't go that way.\r\n");
            }
            return;
        }
        /* Lua verb fallback: "<area low_vnum>:<cmd>" */
        if (g->inst->lua) {
            area_t *ar = NULL;
            if (find_room(g, g->pos[cid], &ar) &&
                sm_lua_call(g->inst->lua, ar->low_vnum, cmd,
                            "you", arg) == 0)
                return;
        }
        sm_loop_send(loop, cid, "Huh?\r\n");
    }
}

/* --- connection lifecycle ------------------------------------------- */

static void on_connect(sm_loop_t *loop, uint32_t cid, void *user)
{
    game_t *g = (game_t *)user;
    g->pos[cid] = g->start_vnum;
    sm_loop_send(loop, cid,
        "Welcome to smaug-modernized.\r\n"
        "Type 'help' if you're lost.\r\n");
    do_look(loop, cid, g);
}

static void on_disconnect(sm_loop_t *loop, uint32_t cid, void *user)
{
    game_t *g = (game_t *)user;
    (void)loop;
    g->pos[cid] = -1;
}

/* Lua mud.say: no actor context at this layer yet (the legacy bridge
 * maps CHAR_DATA); log to the server console. */
static void on_lua_say(void *user, const char *text)
{
    (void)user;
    printf("[lua] %s\n", text);
    fflush(stdout);
}

/* --- main ------------------------------------------------------------ */

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [-w world_dir] [-p port] [-s suspend_dir] [-n]\n"
            "  -w  directory of .duaf areas (default: world)\n"
            "  -p  telnet port (default: 4000)\n"
            "  -s  after shutdown, suspend the world to this directory\n"
            "  -n  no Lua (skip script VM)\n",
            argv0);
}

int main(int argc, char **argv)
{
    const char *world_dir = "world";
    const char *suspend_dir = NULL;
    unsigned port = 4000u;
    bool use_lua = true;
    int rc = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-w") == 0 && i + 1 < argc)
            world_dir = argv[++i];
        else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            port = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc)
            suspend_dir = argv[++i];
        else if (strcmp(argv[i], "-n") == 0)
            use_lua = false;
        else {
            usage(argv[0]);
            return 2;
        }
    }

    if (!sm_alloc_system_init()) {
        fprintf(stderr, "smaug: allocator init failed\n");
        return 1;
    }
    /* THREAD AFFINITY: loop init/run/shutdown all on this thread. */
    if (sm_loop_system_init(0) != 0) {
        fprintf(stderr, "smaug: scheduler init failed\n");
        sm_alloc_system_shutdown();
        return 1;
    }

    memset(&g_game, 0, sizeof(g_game));
    for (size_t i = 0u; i < SM_LOOP_MAX_CONNS; i++)
        g_game.pos[i] = -1;

    g_game.inst = sm_instance_create(16u << 20, 1u << 20);
    if (!g_game.inst) {
        fprintf(stderr, "smaug: instance create failed\n");
        goto out;
    }
    {
        int n = sm_instance_boot_world(g_game.inst, world_dir);
        if (n <= 0) {
            fprintf(stderr, "smaug: no areas loaded from '%s'\n", world_dir);
            goto out;
        }
        printf("smaug: %d area(s) from %s\n", n, world_dir);
    }
    if (use_lua) {
        sm_lua_config_t lc = { on_lua_say, &g_game, 0 };
        if (sm_instance_init_lua(g_game.inst, &lc) != 0)
            fprintf(stderr, "smaug: lua init failed (continuing)\n");
    }
    g_game.start_vnum = g_game.inst->areas[0]->rooms[0].vnum;

    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_sigint;
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);

        sm_loop_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.port = (uint16_t)port;
        cfg.on_input = on_input;
        cfg.on_connect = on_connect;
        cfg.on_disconnect = on_disconnect;
        cfg.user = &g_game;

        printf("smaug: listening on port %u (Ctrl-C to stop)\n", port);
        rc = (sm_instance_run(g_game.inst, &cfg) == 0) ? 0 : 1;
    }

    if (suspend_dir) {
        if (sm_instance_suspend(g_game.inst, suspend_dir) == 0)
            printf("smaug: world suspended to %s\n", suspend_dir);
        else
            fprintf(stderr, "smaug: suspend to %s failed\n", suspend_dir);
    }

out:
    sm_instance_destroy(g_game.inst);
    sm_loop_system_shutdown();
    sm_alloc_system_shutdown();
    return rc;
}
