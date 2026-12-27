/*
 * sm_wasm.c - Emscripten bridge for smaug_wasm
 *
 * Browsers can't host TCP listeners, so the wasm build runs the same
 * pulse/connection machinery headlessly (port 0) and I/O crosses the JS
 * boundary:
 *
 *   JS  ->  sm_wasm_input_line(text)   enqueue a player command
 *   JS  <-  sm_wasm_poll_output()      drain pending output (malloc'd;
 *                                      freed by the next poll; copy it
 *                                      in JS via UTF8ToString)
 *
 * Threading: suspenders runs on a pthread (-sPROXY_TO_PTHREAD); the
 * browser main thread only shuttles strings, so the page never blocks.
 * The world ships as a DUAF snapshot via --preload-file @/world and
 * boots through the same cold-start path as native (sm_instance_wake).
 *
 * Build (see README):
 *   emcmake cmake -B build-wasm -DSMAUG_WASM_PRELOAD=$PWD/examples/world
 *   cmake --build build-wasm
 */
#ifdef __EMSCRIPTEN__

#include "sm_instance.h"

#include <emscripten.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */

static sm_instance_t *g_inst;
static pthread_t      g_loop_thread;
static sm_loop_t *g_loop;
static int            g_pos;            /* single-player demo position */

/* output ring: JS polls, loop thread fills (mutex-guarded) */
#define SM_WASM_OUTCAP (256u * 1024u)
static char            g_out[SM_WASM_OUTCAP];
static size_t          g_out_len;
static pthread_mutex_t g_out_lock = PTHREAD_MUTEX_INITIALIZER;

static void out_append(const char *text)
{
    size_t n = strlen(text);
    if (n >= SM_WASM_OUTCAP) n = SM_WASM_OUTCAP - 1u;
    pthread_mutex_lock(&g_out_lock);
    if (g_out_len + n >= SM_WASM_OUTCAP)
        g_out_len = 0u;                 /* drop oldest: demo simplicity */
    memcpy(g_out + g_out_len, text, n);
    g_out_len += n;
    g_out[g_out_len] = '\0';
    pthread_mutex_unlock(&g_out_lock);
}

/* ------------------------------------------------------------------ */
/* Game callbacks (mirrors src/main.c, single player)                  */
/* ------------------------------------------------------------------ */

static room_t *find_room(int vnum)
{
    for (size_t a = 0u; a < g_inst->area_count; a++) {
        area_t *ar = g_inst->areas[a];
        for (int i = 0; i < ar->room_count; i++)
            if (ar->rooms[i].vnum == vnum)
                return &ar->rooms[i];
    }
    return NULL;
}

static void do_look(void)
{
    room_t *r = find_room(g_pos);
    char buf[2048];
    size_t n;
    static const char *dirs[6] = { "north", "east", "south",
                                   "west", "up", "down" };
    if (!r) {
        out_append("You are nowhere.\r\n");
        return;
    }
    n = (size_t)snprintf(buf, sizeof(buf), "\r\n%s\r\n%s\r\n[Exits:",
                         r->name.str ? r->name.str : "(unnamed)",
                         r->desc.str ? r->desc.str : "(no description)");
    for (int d = 0; d < 6 && n < sizeof(buf) - 32u; d++)
        if (r->exits[d])
            n += (size_t)snprintf(buf + n, sizeof(buf) - n, " %s", dirs[d]);
    snprintf(buf + n, sizeof(buf) - n, " ]\r\n");
    out_append(buf);
}

/* Commands run on the loop thread via the input hook (single fake
 * connection id 0; no real sockets exist in the browser build). */
static void on_input(sm_loop_t *loop, uint32_t cid, const char *line,
                     void *user)
{
    (void)loop;
    (void)cid;
    (void)user;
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
    if (!cmd[0])
        return;

    if (strcmp(cmd, "look") == 0) {
        do_look();
        return;
    }
    {
        static const struct { const char *name; int dir; } dirs[] = {
            { "north", 0 }, { "east", 1 }, { "south", 2 },
            { "west", 3 },  { "up", 4 },   { "down", 5 },
        };
        for (size_t i = 0u; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
            if (strcmp(cmd, dirs[i].name) == 0) {
                room_t *r = find_room(g_pos);
                if (r && r->exits[dirs[i].dir] &&
                    r->exits[dirs[i].dir]->to_room) {
                    g_pos = r->exits[dirs[i].dir]->to_room->vnum;
                    do_look();
                } else {
                    out_append("You can't go that way.\r\n");
                }
                return;
            }
        }
    }
    if (strcmp(cmd, "say") == 0) {
        char buf[1024];
        snprintf(buf, sizeof(buf), "You say, '%s'\r\n",
                 *arg ? arg : "nothing much");
        out_append(buf);
        return;
    }
    if (g_inst->lua) {
        area_t *ar = NULL;
        room_t *r = find_room(g_pos);
        (void)r;
        for (size_t a = 0u; a < g_inst->area_count; a++) {
            ar = g_inst->areas[a];
            for (int i = 0; i < ar->room_count; i++)
                if (ar->rooms[i].vnum == g_pos)
                    goto found;
        }
    found:
        if (ar && sm_lua_call(g_inst->lua, ar->low_vnum, cmd,
                              "you", arg) == 0)
            return;
    }
    out_append("Huh?\r\n");
}

static void on_lua_say(void *user, const char *text)
{
    (void)user;
    out_append(text);
    out_append("\r\n");
}

/* ------------------------------------------------------------------ */
/* Exported JS API                                                     */
/* ------------------------------------------------------------------ */

static void *loop_main(void *arg)
{
    (void)arg;

    /* THREAD AFFINITY RULE: init/run/shutdown on the same thread. */
    if (sm_loop_system_init(1) != 0)
        return NULL;
    (void)sm_loop_run(g_loop);
    sm_loop_system_shutdown();
    return NULL;
}

EMSCRIPTEN_KEEPALIVE
int sm_wasm_boot(const char *world_dir)
{
    if (g_inst)
        return -1;
    if (!sm_alloc_system_init())
        return -1;
    g_inst = sm_instance_create(16u << 20, 1u << 20);
    if (!g_inst)
        goto fail;
    if (sm_instance_wake(g_inst, world_dir ? world_dir : "/world") <= 0 || g_inst->areas[0]->room_count == 0)
        goto fail;
    {
        sm_lua_config_t lc = { on_lua_say, NULL, 0 };
        (void)sm_instance_init_lua(g_inst, &lc);
    }
    g_pos = g_inst->areas[0]->rooms[0].vnum;
    sm_loop_config_t cfg = {0};
    cfg.on_input=on_input;
    g_loop=sm_loop_create(g_inst->region,&cfg);
    if (!g_loop) goto fail;
    if (pthread_create(&g_loop_thread, NULL, loop_main, NULL) != 0)
        goto fail;
    out_append("smaug_wasm: world loaded. Type 'look'.\r\n");
    return 0;
fail:
    sm_loop_destroy(g_loop); g_loop=NULL;
    sm_instance_destroy(g_inst); g_inst=NULL;
    sm_alloc_system_shutdown(); return -1;
}

EMSCRIPTEN_KEEPALIVE
int sm_wasm_input_line(const char *line)
{
    return g_loop ? (int)sm_loop_inject_line(g_loop,0u,line) : SM_LOOP_INPUT_SHUTDOWN;
}

EMSCRIPTEN_KEEPALIVE
void sm_wasm_shutdown(void)
{
    if (!g_loop) return;
    sm_loop_stop(g_loop);
    pthread_join(g_loop_thread,NULL);
    sm_loop_destroy(g_loop); g_loop=NULL;
    sm_instance_destroy(g_inst); g_inst=NULL;
    sm_alloc_system_shutdown();
}

EMSCRIPTEN_KEEPALIVE
const char *sm_wasm_poll_output(void)
{
    static char *copy;
    free(copy);
    pthread_mutex_lock(&g_out_lock);
    copy = malloc(g_out_len+1u);
    if (copy) memcpy(copy,g_out,g_out_len+1u);
    g_out_len = 0u;
    g_out[0] = '\0';
    pthread_mutex_unlock(&g_out_lock);
    return copy ? copy : "";
}

int main(void)
{
    /* The page calls sm_wasm_boot("/world") once the FS is ready; parking
     * here keeps the runtime alive without blocking the main thread. */
    emscripten_exit_with_live_runtime();
    return 0;
}

#endif /* __EMSCRIPTEN__ */
