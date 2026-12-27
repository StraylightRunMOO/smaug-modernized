/*
 * main.c - smaug server entry point (modern core)
 *
 * Two runtime modes:
 *
 *  - SMAUG_LEGACY_BRIDGE (default): the full legacy SMAUG command/game
 *    layer runs on the coroutine loop via src/legacy_shim.c. Connection
 *    input goes to the real interpret(); world/commands/skills come from
 *    boot_db() reading the fetched upstream data tree (RUNDIR).
 *
 *  - Bridge off: boots a DUAF world and runs a small command interpreter
 *    (look/move/say/help/quit) with Lua verb fallback:
 *    an unrecognized command "<cmd>" dispatches to mud.verb["<area>:<cmd>"].
 *
 *  - `-d world.db` (or `-w file.db`): restore a MEEP SQLite checkpoint
 *    from are2persist and walk it with look / n s e w u d.
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "sm_connection.h"
#include "sm_game.h"
#include "sm_instance.h"
#include "sm_persist.h"

#include <ctype.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(SMAUG_LEGACY_BRIDGE)
#include "legacy_shim.h"
#include "sm_game_legacy.h"
#endif

/* ------------------------------------------------------------------ */

typedef struct game_t {
    sm_instance_t *inst;
    int            start_vnum;
    int            pos[SM_LOOP_MAX_CONNS]; /* room vnum per conn, -1 unset */
#if defined(SMAUG_PERSIST)
    sm_game        *persist_game;
    sm_persist     *persist_db;
    sm_connections *persist_conns;
    sm_object_id    persist_start;
    sm_object_id    persist_actor[SM_LOOP_MAX_CONNS];
#endif
} game_t;

static game_t g_game;
#if defined(SMAUG_LEGACY_BRIDGE)
static sm_game *g_pigeon_game;
static sm_game_legacy *g_pigeon_bridge;
#endif

static volatile sig_atomic_t stop_requested;
static void on_sigint(int sig)
{
    (void)sig;
    stop_requested = 1;
}

#if defined(SMAUG_PERSIST)
typedef struct persist_start {
    sm_objects *w;
    sm_object_id id;
    int64_t vnum;
} persist_start;

static bool persist_pick_room(sm_object_id id, size_t depth, void *user)
{
    persist_start *s = (persist_start *)user;
    sm_object_info info;
    sm_value vnum = {0};
    int64_t v;
    (void)depth;
    if (sm_object_info_get(s->w, id, &info) != SM_OBJECT_OK)
        return true;
    if (!(info.flags & SM_OBJECT_ROOM) || (info.flags & SM_OBJECT_PROTOTYPE))
        return true;
    v = INT64_MAX;
    if (sm_object_get(s->w, id, "vnum", &vnum, NULL) == SM_OBJECT_OK &&
        vnum.kind == SM_VALUE_INT)
        v = vnum.as.integer;
    sm_value_clear(&vnum);
    if (!s->id || v < s->vnum) {
        s->id = id;
        s->vnum = v;
    }
    return true;
}

static void persist_send(sm_loop_t *loop, uint32_t cid, const char *text)
{
    char buf[8192];
    size_t n = 0;
    if (!text)
        return;
    for (; *text && n + 3u < sizeof buf; text++) {
        if (*text == '\n') {
            buf[n++] = '\r';
            buf[n++] = '\n';
        } else if (*text != '\r')
            buf[n++] = *text;
    }
    buf[n] = '\0';
    (void)sm_loop_send(loop, cid, buf);
}

/* Drop ROM `{X` color, CR, and (for one-line fields) embedded newlines. */
static size_t persist_plain(char *dst, size_t cap, const char *src, bool oneline)
{
    return sm_game_plain(dst, cap, src, oneline);
}

static size_t persist_put(char *buf, size_t cap, size_t n, const char *s)
{
    size_t len;
    if (!buf || n >= cap)
        return n;
    if (!s)
        return n;
    len = strlen(s);
    if (len >= cap - n)
        len = cap - n - 1u;
    memcpy(buf + n, s, len);
    n += len;
    buf[n] = '\0';
    return n;
}

static void persist_content_line(sm_objects *w, sm_object_id id, char *dst,
                                 size_t cap)
{
    sm_value v = {0};
    const char *src = NULL;
    if (sm_object_get(w, id, "long_desc", &v, NULL) == SM_OBJECT_OK &&
        v.kind == SM_VALUE_STRING && v.as.string && v.as.string[0])
        src = v.as.string;
    else {
        sm_value_clear(&v);
        if (sm_object_get(w, id, "name", &v, NULL) == SM_OBJECT_OK &&
            v.kind == SM_VALUE_STRING && v.as.string)
            src = v.as.string;
    }
    persist_plain(dst, cap, src ? src : "something", true);
    sm_value_clear(&v);
    if (dst[0] >= 'a' && dst[0] <= 'z')
        dst[0] = (char)(dst[0] - 'a' + 'A');
}

static void persist_look(sm_loop_t *loop, uint32_t cid, sm_game *g,
                         sm_object_id actor)
{
    typedef struct {
        char text[256];
        unsigned count;
    } persist_row;
    sm_objects *w = sm_game_objects(g);
    sm_object_info info;
    sm_value name = {0}, desc = {0}, exits = {0}, contents = {0};
    persist_row rows[128];
    char buf[8192], title[256], body[2048], line[256], shown[288];
    size_t n = 0, i, nrow = 0;
    if (!w || sm_object_info_get(w, actor, &info) != SM_OBJECT_OK ||
        !info.location) {
        persist_send(loop, cid, "You are nowhere.\n");
        return;
    }
    (void)sm_object_get(w, info.location, "name", &name, NULL);
    (void)sm_object_get(w, info.location, "description", &desc, NULL);
    (void)sm_object_get(w, info.location, "exits", &exits, NULL);
    persist_plain(title, sizeof title,
                  name.kind == SM_VALUE_STRING ? name.as.string : NULL, true);
    n = persist_put(buf, sizeof buf, n, title[0] ? title : "(unnamed)");
    n = persist_put(buf, sizeof buf, n, "\n");
    persist_plain(body, sizeof body,
                  desc.kind == SM_VALUE_STRING ? desc.as.string : NULL, false);
    if (body[0]) {
        n = persist_put(buf, sizeof buf, n, body);
        n = persist_put(buf, sizeof buf, n, "\n");
    }
    n = persist_put(buf, sizeof buf, n, "[Exits: ");
    if (exits.kind == SM_VALUE_STRING && exits.as.string && exits.as.string[0]) {
        const char *s = exits.as.string;
        size_t e = 0;
        char ex[256];
        for (; *s && e + 1u < sizeof ex; s++)
            ex[e++] = (*s == ',') ? ' ' : *s;
        ex[e] = '\0';
        n = persist_put(buf, sizeof buf, n, ex);
    } else
        n = persist_put(buf, sizeof buf, n, "none");
    n = persist_put(buf, sizeof buf, n, "]\n");
    if (sm_object_contents(w, info.location, &contents) == SM_OBJECT_OK) {
        for (i = 0; i < contents.as.objects.count; i++) {
            sm_object_id id = contents.as.objects.items[i];
            size_t r;
            if (id == actor)
                continue;
            {
                sm_object_info kid;
                if (sm_object_info_get(w, id, &kid) == SM_OBJECT_OK &&
                    (kid.flags & SM_OBJECT_HIDDEN))
                    continue;
            }
            persist_content_line(w, id, line, sizeof line);
            if (!line[0])
                continue;
            for (r = 0; r < nrow; r++) {
                if (strcmp(rows[r].text, line) == 0) {
                    rows[r].count++;
                    break;
                }
            }
            if (r == nrow && nrow < sizeof rows / sizeof rows[0]) {
                memcpy(rows[nrow].text, line, sizeof line);
                rows[nrow].count = 1u;
                nrow++;
            }
        }
        for (i = 0; i < nrow; i++) {
            if (rows[i].count > 1u)
                snprintf(shown, sizeof shown, "(%u) %s\n", rows[i].count,
                         rows[i].text);
            else
                snprintf(shown, sizeof shown, "%s\n", rows[i].text);
            n = persist_put(buf, sizeof buf, n, shown);
        }
    }
    sm_value_clear(&name);
    sm_value_clear(&desc);
    sm_value_clear(&exits);
    sm_value_clear(&contents);
    persist_send(loop, cid, buf);
}

static const char *persist_dir(const char *cmd, const char *arg)
{
    static const char *names[] = {"north", "east",  "south", "west",
                                  "up",    "down",  "northeast", "northwest",
                                  "southeast", "southwest"};
    static const char *abbr[] = {"n", "e", "s", "w", "u", "d",
                                 "ne", "nw", "se", "sw"};
    size_t i;
    if (strcmp(cmd, "go") == 0 || strcmp(cmd, "walk") == 0)
        cmd = arg;
    if (!cmd || !cmd[0])
        return NULL;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcmp(cmd, names[i]) == 0 || strcmp(cmd, abbr[i]) == 0)
            return names[i];
    return NULL;
}

static void persist_on_connect(sm_loop_t *loop, uint32_t cid, void *user)
{
    game_t *g = (game_t *)user;
    size_t slot = (size_t)(cid % SM_LOOP_MAX_CONNS);
    sm_object_id actor = 0;
    if (!g->persist_game || !g->persist_start)
        return;
    if (sm_game_spawn(g->persist_game, SM_GAME_PLAYER, 0, "visitor", &actor) !=
            SM_OBJECT_OK ||
        sm_object_move(sm_game_objects(g->persist_game), actor,
                       g->persist_start) != SM_OBJECT_OK) {
        persist_send(loop, cid, "The world refuses you.\n");
        sm_loop_disconnect(loop, cid);
        return;
    }
    g->persist_actor[slot] = actor;
    if (g->persist_conns)
        (void)sm_connection_bind(g->persist_conns, cid, actor);
    persist_send(loop, cid,
                 "Welcome to smaug-modernized.\n"
                 "Type 'look', then n/s/e/w/u/d to walk. 'help' and 'quit' "
                 "work too.\n\n");
    persist_look(loop, cid, g->persist_game, actor);
}

static void persist_on_disconnect(sm_loop_t *loop, uint32_t cid, void *user)
{
    game_t *g = (game_t *)user;
    size_t slot = (size_t)(cid % SM_LOOP_MAX_CONNS);
    sm_object_id actor = g->persist_actor[slot];
    (void)loop;
    if (g->persist_conns)
        (void)sm_connection_unbind(g->persist_conns, cid);
    if (actor && g->persist_game)
        (void)sm_object_move(sm_game_objects(g->persist_game), actor, 0);
    g->persist_actor[slot] = 0;
}

static void persist_on_input(sm_loop_t *loop, uint32_t cid, const char *line,
                             void *user)
{
    game_t *g = (game_t *)user;
    size_t slot = (size_t)(cid % SM_LOOP_MAX_CONNS);
    sm_object_id actor = g->persist_actor[slot];
    char cmd[64];
    const char *arg = line ? line : "";
    const char *dir;
    size_t ci = 0u;
    while (*arg == ' ')
        arg++;
    while (arg[ci] && arg[ci] != ' ' && ci < sizeof(cmd) - 1u) {
        cmd[ci] = (char)tolower((unsigned char)arg[ci]);
        ci++;
    }
    cmd[ci] = '\0';
    arg += ci;
    while (*arg == ' ')
        arg++;
    if (!actor || !g->persist_game) {
        persist_send(loop, cid, "You are nowhere.\n");
        return;
    }
    if (cmd[0] == '\0' || strcmp(cmd, "look") == 0 || strcmp(cmd, "l") == 0) {
        persist_look(loop, cid, g->persist_game, actor);
        return;
    }
    if (strcmp(cmd, "quit") == 0) {
        persist_send(loop, cid, "Goodbye.\n");
        sm_loop_disconnect(loop, cid);
        return;
    }
    if (strcmp(cmd, "help") == 0) {
        persist_send(loop, cid,
                     "Commands: look, n/s/e/w/u/d, go <dir>, help, quit\n");
        return;
    }
    dir = persist_dir(cmd, arg);
    if (dir) {
        if (sm_game_travel(g->persist_game, actor, dir) != SM_OBJECT_OK)
            persist_send(loop, cid, "You can't go that way.\n");
        else
            persist_look(loop, cid, g->persist_game, actor);
        return;
    }
    persist_send(loop, cid, "Huh?\n");
}

static void persist_on_pulse(sm_loop_t *loop, uint64_t pulse, void *user)
{
    game_t *g = user;
    (void)pulse;
    if (g && g->persist_game)
        (void)sm_game_pulse(g->persist_game);
    if (stop_requested)
        sm_loop_stop(loop);
}

static int persist_send_fn(void *user, uint32_t cid, const char *text,
                           size_t len)
{
    game_t *g = (game_t *)user;
    (void)len;
    if (!g || !g->inst || !g->inst->loop || !text)
        return -1;
    return sm_loop_send(g->inst->loop, cid, text);
}

static bool persist_boot(game_t *g, const char *path)
{
    persist_start start;
    sm_persist_status rc;
    g->persist_db = sm_persist_open(path);
    if (!g->persist_db) {
        fprintf(stderr, "smaug: cannot open %s\n", path);
        return false;
    }
    rc = sm_persist_restore(g->persist_db, g->inst->objects, g->inst->region,
                            &g->persist_game);
    if (rc != SM_PERSIST_OK || !g->persist_game) {
        fprintf(stderr, "smaug: restore %s failed (%d)\n", path, (int)rc);
        return false;
    }
    memset(&start, 0, sizeof start);
    start.w = g->inst->objects;
    (void)sm_objects_each(g->inst->objects, persist_pick_room, &start);
    if (!start.id) {
        fprintf(stderr, "smaug: %s has no rooms\n", path);
        return false;
    }
    g->persist_start = start.id;
    g->persist_conns = sm_connections_create(g->inst->objects,
                                             sm_game_system(g->persist_game),
                                             persist_send_fn, g);
    if (g->persist_conns)
        sm_game_set_connections(g->persist_game, g->persist_conns);
    printf("smaug: persist world %s (start vnum %lld)\n", path,
           (long long)start.vnum);
    return true;
}

static void persist_shutdown(game_t *g)
{
    if (g->persist_conns) {
        sm_game_set_connections(g->persist_game, NULL);
        (void)sm_connections_destroy(g->persist_conns);
        g->persist_conns = NULL;
    }
    sm_game_destroy(g->persist_game);
    g->persist_game = NULL;
    sm_persist_close(g->persist_db);
    g->persist_db = NULL;
}

static bool is_persist_path(const char *path)
{
    size_t n;
    struct stat st;
    if (!path || !*path)
        return false;
    n = strlen(path);
    if (n < 3 || strcmp(path + n - 3, ".db") != 0)
        return false;
    if (stat(path, &st) != 0)
        return false;
    return S_ISREG(st.st_mode);
}
#endif /* SMAUG_PERSIST */

#if defined(SMAUG_LEGACY_BRIDGE)
/* --- legacy bridge callbacks ----------------------------------------- */

static sm_loop_t *shim_loop(void)
{
    return g_game.inst ? g_game.inst->loop : NULL;
}

static void shim_out(uint32_t cid, const char *txt, size_t len)
{
    sm_loop_t *loop = shim_loop();
    char *copy;

    if (!loop || !txt || len == 0u)
        return;
    /* sm_loop_send takes NUL-terminated text; legacy output is
     * length-delimited and never contains NULs. */
    copy = (char *)malloc(len + 1u);
    if (!copy)
        return;
    memcpy(copy, txt, len);
    copy[len] = '\0';
    if (sm_loop_send(loop, cid, copy) != 0)
        sm_loop_disconnect(loop, cid);
    free(copy);
}

static void shim_close(uint32_t cid)
{
    sm_loop_t *loop = shim_loop();
    if (loop)
        sm_loop_disconnect(loop, cid);
}

/* Unified Lua/C dispatch (M5): a Lua verb registered as a legacy
 * command lands here via the shim's stub. */
static const char *g_lua_actor;   /* set around verb calls for mud.say */

static void lua_verb_dispatch(int area_vnum, const char *name,
                              const char *actor, const char *arg,
                              void *ctx)
{
    game_t *g = (game_t *)ctx;
    if (!g->inst->lua)
        return;
    g_lua_actor = actor;
    (void)sm_lua_call(g->inst->lua, area_vnum, name, actor, arg);
    g_lua_actor = NULL;
}

static void register_lua_verb(void *user, int area_vnum, const char *name)
{
    game_t *g = (game_t *)user;
    if (shim_register_verb(area_vnum, name, lua_verb_dispatch, g) == 0)
        printf("smaug: lua verb '%s' registered as command\n", name);
}

/* mud.say: to the acting player when known, else the server console. */
static void on_lua_say(void *user, const char *text)
{
    (void)user;
    if (!g_lua_actor || !shim_say_to(g_lua_actor, text)) {
        printf("[lua] %s\n", text);
        fflush(stdout);
    }
}

static void on_connect(sm_loop_t *loop, uint32_t cid, void *user)
{
    (void)loop; (void)user;
    shim_connect(cid);
}

static void on_disconnect(sm_loop_t *loop, uint32_t cid, void *user)
{
    (void)loop; (void)user;
    shim_disconnect(cid);
}

static void on_input(sm_loop_t *loop, uint32_t cid, const char *line,
                     void *user)
{
    (void)loop; (void)user;
    shim_input(cid, line);
}

static void on_pulse(sm_loop_t *loop, uint64_t pulse, void *user)
{
    (void)loop; (void)pulse; (void)user;
    if (stop_requested) sm_loop_stop(loop);
    shim_pulse();
    if (g_pigeon_game)
        (void)sm_game_pulse(g_pigeon_game);
}

#else /* !SMAUG_LEGACY_BRIDGE */
static void on_pulse(sm_loop_t *loop, uint64_t pulse, void *user)
{ (void)pulse; (void)user; if (stop_requested) sm_loop_stop(loop); }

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
    room_t *r = find_room(g, g->pos[cid % SM_LOOP_MAX_CONNS], &ar);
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
            room_t *r = find_room(g, g->pos[cid % SM_LOOP_MAX_CONNS], NULL);
            if (r && r->exits[moved] && r->exits[moved]->to_room) {
                g->pos[cid % SM_LOOP_MAX_CONNS] = r->exits[moved]->to_room->vnum;
                do_look(loop, cid, g);
            } else {
                sm_loop_send(loop, cid, "You can't go that way.\r\n");
            }
            return;
        }
        /* Lua verb fallback: "<area low_vnum>:<cmd>" */
        if (g->inst->lua) {
            area_t *ar = NULL;
            if (find_room(g, g->pos[cid % SM_LOOP_MAX_CONNS], &ar) &&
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
    g->pos[cid % SM_LOOP_MAX_CONNS] = g->start_vnum;
    sm_loop_send(loop, cid,
        "Welcome to smaug-modernized.\r\n"
        "Type 'help' if you're lost.\r\n");
    do_look(loop, cid, g);
}

static void on_disconnect(sm_loop_t *loop, uint32_t cid, void *user)
{
    game_t *g = (game_t *)user;
    (void)loop;
    g->pos[cid % SM_LOOP_MAX_CONNS] = -1;
}

/* Lua mud.say: no actor context at this layer yet (the legacy bridge
 * maps CHAR_DATA); log to the server console. */
static void on_lua_say(void *user, const char *text)
{
    (void)user;
    printf("[lua] %s\n", text);
    fflush(stdout);
}
#endif /* SMAUG_LEGACY_BRIDGE */

/* --- main ------------------------------------------------------------ */

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [-w world_dir] [-d world.db] [-p port] [-s suspend_dir] "
            "[-n] [-P]\n"
            "  -w  directory of .duaf areas (default: world); a .db file also "
            "works\n"
            "  -d  SQLite MEEP world from are2persist (look / n s e w to walk)\n"
            "  -p  telnet port (default: 4000)\n"
            "  -s  after shutdown, suspend the world to this directory\n"
            "  -n  no Lua (skip script VM)\n"
            "  -P  opt into Pigeon core commands over the legacy world\n",
            argv0);
}

int main(int argc, char **argv)
{
    const char *world_dir = "world";
    const char *persist_path = NULL;
    const char *suspend_dir = NULL;
    unsigned port = 4000u;
    bool use_lua = true;
    bool use_pigeon = false;
    int rc = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-w") == 0 && i + 1 < argc)
            world_dir = argv[++i];
        else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc)
            persist_path = argv[++i];
        else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            port = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc)
            suspend_dir = argv[++i];
        else if (strcmp(argv[i], "-P") == 0)
            use_pigeon = true;
        else if (strcmp(argv[i], "-n") == 0)
            use_lua = false;
        else {
            usage(argv[0]);
            return 2;
        }
    }
#if defined(SMAUG_PERSIST)
    if (!persist_path && is_persist_path(world_dir))
        persist_path = world_dir;
#else
    if (persist_path) {
        fprintf(stderr, "smaug: this build has SMAUG_PERSIST disabled\n");
        return 1;
    }
#endif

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

#if defined(SMAUG_PERSIST)
    if (persist_path) {
        (void)use_lua;
        (void)use_pigeon;
        if (!persist_boot(&g_game, persist_path))
            goto out;
    } else
#endif
#if defined(SMAUG_LEGACY_BRIDGE)
    {
    (void)use_lua;
    shim_set_callbacks(shim_out, shim_close);
    printf("smaug: booting legacy world (RUNDIR data tree)...\n");
    if (shim_boot("en") != 0) {
        fprintf(stderr, "smaug: legacy boot failed\n");
        goto out;
    }
    if(use_pigeon) {
        g_pigeon_game=sm_game_create(g_game.inst->objects,g_game.inst->region);
        if(!g_pigeon_game||sm_game_install(g_pigeon_game,sm_game_core_source())!=SM_OBJECT_OK||
           !(g_pigeon_bridge=sm_game_legacy_create(g_pigeon_game))) {
            fprintf(stderr,"smaug: Pigeon core initialization failed (build with SMAUG_PIGEON=ON)\n");goto out;
        }
        printf("smaug: Pigeon inventory/room command port enabled\n");
    }
    /* Optional DUAF script world (-w): loads SCRP Lua verbs and
     * registers them as first-class legacy commands (unified dispatch).
     * The legacy world from boot_db stays authoritative for gameplay. */
    {
        int n = sm_instance_boot_world(g_game.inst, world_dir);
        if (n > 0) {
            sm_lua_config_t lc = { on_lua_say, &g_game, 0 };
            if (sm_instance_init_lua(g_game.inst, &lc) == 0 &&
                g_game.inst->lua)
                sm_lua_each_verb(g_game.inst->lua, register_lua_verb,
                                 &g_game);
        }
    }
    }
#else
    (void)use_pigeon;
    if (!persist_path) {
        int n = sm_instance_boot_world(g_game.inst, world_dir);
        if (n <= 0) {
            fprintf(stderr, "smaug: no areas loaded from '%s'\n", world_dir);
            goto out;
        }
        printf("smaug: %d area(s) from %s\n", n, world_dir);
        if (use_lua) {
            sm_lua_config_t lc = { on_lua_say, &g_game, 0 };
            if (sm_instance_init_lua(g_game.inst, &lc) != 0)
                fprintf(stderr, "smaug: lua init failed (continuing)\n");
        }
        g_game.start_vnum = g_game.inst->areas[0]->rooms[0].vnum;
    }
#endif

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
        cfg.on_pulse = on_pulse;
        cfg.user = &g_game;
#if defined(SMAUG_PERSIST)
        if (persist_path) {
            cfg.on_input = persist_on_input;
            cfg.on_connect = persist_on_connect;
            cfg.on_disconnect = persist_on_disconnect;
            cfg.on_pulse = persist_on_pulse;
        }
#endif

        printf("smaug: starting on port %u (Ctrl-C to stop)\n", port);
        fflush(stdout);
        rc = (sm_instance_run(g_game.inst, &cfg) == 0) ? 0 : 1;
        if (rc != 0)
            fprintf(stderr,
                    "smaug: failed to run on port %u (already in use? try -p)\n",
                    port);
    }

    if (suspend_dir) {
        if (sm_instance_suspend(g_game.inst, suspend_dir) == 0)
            printf("smaug: world suspended to %s\n", suspend_dir);
        else
            fprintf(stderr, "smaug: suspend to %s failed\n", suspend_dir);
    }

out:
#if defined(SMAUG_PERSIST)
    persist_shutdown(&g_game);
#endif
#if defined(SMAUG_LEGACY_BRIDGE)
    sm_game_legacy_destroy(g_pigeon_bridge);
#endif
    sm_instance_destroy(g_game.inst);
#if defined(SMAUG_LEGACY_BRIDGE)
    sm_game_destroy(g_pigeon_game);
#endif
    sm_loop_system_shutdown();
    sm_alloc_system_shutdown();
    return rc;
}
