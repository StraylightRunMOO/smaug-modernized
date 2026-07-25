/*
 * sm_loop.c - suspenders.h-based game loop (implementation)
 *
 * suspenders.h is header-only behind SUSPENDERS_IMPLEMENTATION; this TU
 * instantiates it. Built-in tcp:// transport is used for the listener
 * and per-connection hoses (no custom transport needed natively).
 *
 * Threading model: one scheduler, N workers. Coroutines:
 *   - listener (QoS HIGH via suspenders_boost; see note in listener_main
 *     on the suspenders_spawn qos quirk)
 *   - one per connection (straight-line hose_read -> telnetty -> lines)
 *   - pulse (QoS HIGH: sleeps one pulse, drains input channel, runs game)
 *
 * Send path is synchronous from any coroutine under the connection's io
 * mutex: telnetty's out_buffer and the MCCP2 z_stream are only ever
 * touched under that lock, so pulses writing to many conns is safe.
 */
/* POSIX feature exposure for the vendored scheduler (usleep, nanosleep,
 * clock_gettime) under -std=c11 strict ISO mode. Must precede all system
 * header inclusion. */
#if !defined(_WIN32)
    #define _POSIX_C_SOURCE 200809L
    #define _DEFAULT_SOURCE
#endif

#include "sm_loop.h"
#include "sm_net.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#if defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wunused-function"
#endif
#define SUSPENDERS_IMPLEMENTATION
#include <suspenders.h>
#if defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */

typedef struct sm_inmsg_t {
    uint32_t conn_id;
    char    *line;        /* heap copy; owned by pulse after recv */
} sm_inmsg_t;

typedef struct sm_conn_slot_t {
    bool               used;
    bool               dead;
    uint32_t           id;
    sm_conn_t         *conn;      /* telnet adapter                  */
    suspenders_hose_t *hose;      /* transport                       */
    suspenders_mutex_t io_lock;   /* serializes send/flush/close     */
    suspenders_cr_t   *cr;        /* reader coroutine                */
    struct sm_loop_t  *loop;
} sm_conn_slot_t;

struct sm_loop_t {
    sm_region_t        *region;
    sm_loop_config_t    cfg;

    suspenders_hose_t  *listener;   /* NULL when headless */
    suspenders_chan_t  *inbox;      /* sm_inmsg_t* messages */
    suspenders_mutex_t  reg_lock;   /* conn registry */
    sm_conn_slot_t      conns[SM_LOOP_MAX_CONNS];

    volatile bool       stopping;
    uint64_t            pulse;
    uint32_t            conn_count;
    uint64_t            dropped_lines;
};

/* ------------------------------------------------------------------ */
/* Transport write pump for sm_conn (called under io_lock)             */
/* ------------------------------------------------------------------ */

static ssize_t hose_write_pump(void *io, const uint8_t *data, size_t len)
{
    suspenders_hose_t *h = (suspenders_hose_t *)io;
    size_t done = 0;

    while (done < len) {
        ssize_t w = suspenders_hose_write(h, data + done, len - done);
        if (w <= 0)
            return done ? (ssize_t)done : w;
        done += (size_t)w;
    }
    return (ssize_t)done;
}

/* ------------------------------------------------------------------ */
/* Connection coroutine                                                */
/* ------------------------------------------------------------------ */

/* sm_conn on_line -> loop inbox.
 *
 * Inbox messages cross threads (producer: conn coroutine or an arbitrary
 * foreign thread via sm_loop_inject_line; consumer: pulse coroutine).
 * sm_heap is a single-threaded-owner allocator by design, so cross-thread
 * messages use plain malloc/free, which is thread-safe. Input lines are
 * rare compared to the hot paths that stay on sm_heap. */
static sm_inmsg_t *inmsg_make(uint32_t conn_id, const char *line)
{
    sm_inmsg_t *msg = (sm_inmsg_t *)malloc(sizeof(*msg));
    if (!msg)
        return NULL;
    msg->conn_id = conn_id;
    msg->line = (char *)malloc(strlen(line) + 1u);
    if (!msg->line) {
        free(msg);
        return NULL;
    }
    strcpy(msg->line, line);
    return msg;
}

static void inmsg_free(sm_inmsg_t *msg)
{
    free(msg->line);
    free(msg);
}

static void conn_on_line(sm_conn_t *c, const char *line)
{
    sm_conn_slot_t *slot = (sm_conn_slot_t *)c->user;
    sm_loop_t *loop = slot->loop;
    sm_inmsg_t *msg = inmsg_make(slot->id, line);

    if (!msg)
        return;
    if (suspenders_chan_try_send(loop->inbox, &msg) != 0) {
        /* inbox full: drop (MUD-fair) and count */
        inmsg_free(msg);
        loop->dropped_lines++;
    }
}

/* Public line injection (wasm JS bridge, tests): same path as a socket
 * read, but with an explicit conn_id. Thread-safe from any thread. */
void sm_loop_inject_line(sm_loop_t *loop, uint32_t conn_id, const char *line)
{
    sm_inmsg_t *msg;

    if (!loop || !line || loop->stopping)
        return;
    msg = inmsg_make(conn_id, line);
    if (!msg)
        return;
    if (suspenders_chan_try_send(loop->inbox, &msg) != 0) {
        inmsg_free(msg);
        loop->dropped_lines++;
    }
}

static void conn_coroutine(void *arg)
{
    sm_conn_slot_t *slot = (sm_conn_slot_t *)arg;
    sm_loop_t *loop = slot->loop;
    uint8_t buf[4096];

    for (;;) {
        ssize_t n = suspenders_hose_read(slot->hose, buf, sizeof buf);
        if (n <= 0)
            break;                      /* EOF or transport error */
        if (sm_conn_input(slot->conn, buf, (size_t)n) != 0)
            break;                      /* protocol error */
    }

    /* teardown: mark dead; sm_loop_stop/sm_loop_disconnect may have
     * already closed the hose, so guard the close */
    suspenders_mutex_lock(&slot->io_lock);
    if (!slot->dead) {
        slot->dead = true;
        suspenders_hose_close(slot->hose);
    }
    suspenders_mutex_unlock(&slot->io_lock);

    if (loop->cfg.on_disconnect)
        loop->cfg.on_disconnect(loop, slot->id, loop->cfg.user);

    suspenders_mutex_lock(&loop->reg_lock);
    if (loop->conn_count > 0)
        loop->conn_count--;
    suspenders_mutex_unlock(&loop->reg_lock);
}

/* ------------------------------------------------------------------ */
/* Listener coroutine                                                  */
/* ------------------------------------------------------------------ */

static void listener_coroutine(void *arg)
{
    sm_loop_t *loop = (sm_loop_t *)arg;
    char uri[64];

    /* suspenders_spawn() currently drops its qos argument (upstream
     * quirk): boost ourselves instead. */
    suspenders_boost(suspenders_self(), SUSPENDERS_QOS_HIGH);

    snprintf(uri, sizeof uri, "tcp://0.0.0.0:%u", (unsigned)loop->cfg.port);

    loop->listener = (suspenders_hose_t *)sm_heap_alloc_tag(
        loop->region, sizeof(*loop->listener), SM_TAG_GENERIC);
    if (!loop->listener)
        return;
    suspenders_hose_init(loop->listener, NULL);
    if (!suspenders_hose_listen(loop->listener, uri)) {
        fprintf(stderr, "sm_loop: listen %s failed\n", uri);
        return;
    }
    fprintf(stderr, "sm_loop: listening on %s\n", uri);

    while (!loop->stopping) {
        suspenders_hose_t *client = (suspenders_hose_t *)sm_heap_alloc_tag(
            loop->region, sizeof(*client), SM_TAG_DESCRIPTOR);
        int slot_id = -1, i;

        if (!client)
            break;
        suspenders_hose_init(client, NULL);
        if (!suspenders_hose_accept(loop->listener, client)) {
            if (loop->stopping)
                break;
            sm_heap_free(loop->region, client);
            continue;
        }

        /* find a free slot */
        suspenders_mutex_lock(&loop->reg_lock);
        for (i = 0; i < (int)SM_LOOP_MAX_CONNS; i++) {
            if (!loop->conns[i].used) {
                slot_id = i;
                loop->conns[i].used = true;
                loop->conn_count++;
                break;
            }
        }
        suspenders_mutex_unlock(&loop->reg_lock);

        if (slot_id < 0) {
            suspenders_hose_close(client);
            sm_heap_free(loop->region, client);
            continue;
        }

        {
            sm_conn_slot_t *slot = &loop->conns[slot_id];
            memset(slot, 0, sizeof(*slot));
            slot->used = true;
            slot->id = (uint32_t)slot_id;
            slot->hose = client;
            slot->loop = loop;
            suspenders_mutex_init(&slot->io_lock);

            slot->conn = sm_conn_create(loop->region, conn_on_line, slot);
            if (!slot->conn) {
                suspenders_hose_close(client);
                sm_heap_free(loop->region, client);
                slot->used = false;
                suspenders_mutex_lock(&loop->reg_lock);
                loop->conn_count--;
                suspenders_mutex_unlock(&loop->reg_lock);
                continue;
            }
            sm_conn_set_transport(slot->conn, client, hose_write_pump);

            slot->cr = suspenders_spawn(conn_coroutine, slot,
                                        SUSPENDERS_QOS_NORMAL);
            if (loop->cfg.on_connect)
                loop->cfg.on_connect(loop, slot->id, loop->cfg.user);

            /* greet + flush negotiation burst */
            sm_loop_send(loop, slot->id,
                         "Welcome to SMAUG (modernized core).\r\n");
        }
    }
}

/* ------------------------------------------------------------------ */
/* Pulse coroutine                                                     */
/* ------------------------------------------------------------------ */

static void pulse_coroutine(void *arg)
{
    sm_loop_t *loop = (sm_loop_t *)arg;
    uint64_t pulse_ns = loop->cfg.pulse_ns ? loop->cfg.pulse_ns
                                           : SM_LOOP_DEFAULT_PULSE_NS;

    suspenders_boost(suspenders_self(), SUSPENDERS_QOS_HIGH);

    while (!loop->stopping) {
        sm_inmsg_t *msg;

        suspenders_sleep_ns(pulse_ns);
        if (loop->stopping)
            break;

        /* per-pulse frame arena: scratch for the whole tick */
        sm_region_frame_reset(loop->region);

        /* dispatch queued input. Lines from a conn slot that was used
         * but is now dead (disconnected mid-queue) are dropped; lines
         * from never-used slots are VIRTUAL connections - injected via
         * sm_loop_inject_line (wasm bridge, headless drivers) - and are
         * always dispatched. */
        while (suspenders_chan_try_recv(loop->inbox, &msg) == 0) {
            if (loop->cfg.on_input &&
                msg->conn_id < SM_LOOP_MAX_CONNS &&
                (!loop->conns[msg->conn_id].used ||
                 !loop->conns[msg->conn_id].dead))
                loop->cfg.on_input(loop, msg->conn_id, msg->line,
                                   loop->cfg.user);
            inmsg_free(msg);
        }

        loop->pulse++;
        if (loop->cfg.on_pulse)
            loop->cfg.on_pulse(loop, loop->pulse, loop->cfg.user);
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

int sm_loop_system_init(unsigned workers)
{
    return suspenders_init(workers, 0) == 0 ? 0 : -1;
}

void sm_loop_system_shutdown(void)
{
    /* suspenders_shutdown is invoked by sm_loop_run's return path; this
     * hook exists for symmetry and future process-wide cleanup. */
}

sm_loop_t *sm_loop_create(sm_region_t *region, const sm_loop_config_t *cfg)
{
    sm_loop_t *loop;
    int i;

    if (!region || !cfg)
        return NULL;
    loop = (sm_loop_t *)sm_heap_calloc_tag(region, 1, sizeof(*loop),
                                           SM_TAG_GENERIC);
    if (!loop)
        return NULL;

    loop->region = region;
    loop->cfg = *cfg;
    loop->inbox = suspenders_chan_create(sizeof(sm_inmsg_t *),
                                         SM_LOOP_GAME_QUEUE);
    if (!loop->inbox) {
        sm_heap_free(region, loop);
        return NULL;
    }
    suspenders_mutex_init(&loop->reg_lock);
    for (i = 0; i < (int)SM_LOOP_MAX_CONNS; i++)
        loop->conns[i].used = false;
    return loop;
}

void sm_loop_destroy(sm_loop_t *loop)
{
    int i;

    if (!loop)
        return;
    for (i = 0; i < (int)SM_LOOP_MAX_CONNS; i++) {
        sm_conn_slot_t *slot = &loop->conns[i];
        if (slot->used) {
            if (slot->conn)
                sm_conn_destroy(slot->conn);
            if (slot->hose)
                sm_heap_free(loop->region, slot->hose);
            slot->used = false;
        }
    }
    if (loop->listener)
        sm_heap_free(loop->region, loop->listener);
    suspenders_chan_destroy(loop->inbox);
    sm_heap_free(loop->region, loop);
}

int sm_loop_run(sm_loop_t *loop)
{
    if (!loop)
        return -1;

    suspenders_spawn(pulse_coroutine, loop, SUSPENDERS_QOS_HIGH);
    if (loop->cfg.port != 0)
        suspenders_spawn(listener_coroutine, loop, SUSPENDERS_QOS_HIGH);

    /* Blocks until every coroutine has exited (sm_loop_stop closes the
     * hoses, which wakes and ends the listener/connection coroutines;
     * the pulse coroutine exits on its next tick). */
    suspenders_run();

    /* Per upstream contract: shutdown runs on the init/run thread,
     * after run has returned - never from inside a coroutine. */
    suspenders_shutdown();
    return 0;
}

void sm_loop_stop(sm_loop_t *loop)
{
    int i;

    if (!loop)
        return;
    loop->stopping = true;

    /* Wake every parked coroutine by closing its hose. The coroutines
     * then exit on their own, which lets suspenders_run() return and the
     * run thread perform the actual scheduler shutdown. Safe to call
     * from any thread, including from within a coroutine. */
    suspenders_mutex_lock(&loop->reg_lock);
    if (loop->listener)
        suspenders_hose_close(loop->listener);
    for (i = 0; i < (int)SM_LOOP_MAX_CONNS; i++) {
        sm_conn_slot_t *slot = &loop->conns[i];
        if (slot->used && !slot->dead && slot->hose) {
            slot->dead = true;
            suspenders_hose_close(slot->hose);
        }
    }
    suspenders_mutex_unlock(&loop->reg_lock);
}

int sm_loop_send(sm_loop_t *loop, uint32_t conn_id, const char *text)
{
    sm_conn_slot_t *slot;
    int rc;

    if (!loop || conn_id >= SM_LOOP_MAX_CONNS)
        return -1;
    slot = &loop->conns[conn_id];
    if (!slot->used || slot->dead || !slot->conn)
        return -1;

    suspenders_mutex_lock(&slot->io_lock);
    rc = sm_conn_send_safe(slot->conn, text);
    if (rc == 0)
        rc = (sm_conn_flush(slot->conn) < 0) ? -1 : 0;
    suspenders_mutex_unlock(&slot->io_lock);
    return rc;
}

void sm_loop_disconnect(sm_loop_t *loop, uint32_t conn_id)
{
    sm_conn_slot_t *slot;

    if (!loop || conn_id >= SM_LOOP_MAX_CONNS)
        return;
    slot = &loop->conns[conn_id];
    if (!slot->used)
        return;

    suspenders_mutex_lock(&slot->io_lock);
    if (!slot->dead) {
        sm_conn_flush(slot->conn);
        slot->dead = true;
        suspenders_hose_close(slot->hose);
    }
    suspenders_mutex_unlock(&slot->io_lock);
}

uint32_t sm_loop_conn_count(const sm_loop_t *loop)
{
    return loop ? loop->conn_count : 0;
}

uint64_t sm_loop_pulse_count(const sm_loop_t *loop)
{
    return loop ? loop->pulse : 0;
}
