/*
 * Single-owner coroutine loop. Game callbacks, protocol state and scheduler
 * handles belong to the run thread. Foreign callers hold only gate, never a
 * scheduler lock. gate is never held across a coroutine suspension or callback.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "sm_loop.h"
#include "sm_net.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#define SUSPENDERS_IMPLEMENTATION
#include <suspenders.h>

typedef struct sm_inmsg_t {
    struct sm_inmsg_t *next;
    uint32_t id;
    char line[];
} sm_inmsg_t;
typedef struct sm_conn_slot_t {
    uint32_t id;
    bool used, closing, finished;
    sm_inmsg_t *out_head, *out_tail;
    size_t out_bytes;
    sm_conn_t *conn;
    suspenders_hose_t *hose;
    suspenders_cr_t *cr;
    struct sm_loop_t *loop;
} sm_conn_slot_t;
struct sm_loop_t {
    sm_region_t *region;
    sm_loop_config_t cfg;
    pthread_mutex_t gate;
    suspenders_chan_t *control;
    sm_inmsg_t *head, *tail;
    size_t queued;
    sm_conn_slot_t conns[SM_LOOP_MAX_CONNS];
    suspenders_hose_t *listener;
    suspenders_cr_t *listener_cr;
    atomic_bool stopping;
    atomic_uint conn_count;
    atomic_uint_fast64_t pulse;
    bool ran;
    int result;
};
static _Thread_local bool scheduler_up;
static void notify_owner(sm_loop_t *loop)
{
    unsigned char byte = 1;
    (void)suspenders_chan_try_send(loop->control, &byte);
}
static pthread_mutex_t scheduler_gate = PTHREAD_MUTEX_INITIALIZER;
static bool scheduler_claimed;

/* Sockets are nonblocking. A send never parks while gate is held. Congested
 * clients receive a bounded best-effort drain and are disconnected on error. */
static ssize_t hose_write_pump(void *io, const uint8_t *data, size_t len)
{
    suspenders_hose_t *h = io;
    size_t done = 0;
    while (done < len) {
        ssize_t n = send(h->fd, data + done, len - done, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return (ssize_t)done;
}
static sm_conn_slot_t *lookup(sm_loop_t *loop, uint32_t id)
{
    sm_conn_slot_t *s = &loop->conns[id % SM_LOOP_MAX_CONNS];
    return s->used && s->id == id ? s : NULL;
}
sm_loop_input_status_t sm_loop_inject_line(sm_loop_t *loop, uint32_t id,
                                           const char *line)
{
    size_t n;
    sm_inmsg_t *msg;
    if (!loop || !line)
        return SM_LOOP_INPUT_INVALID;
    n = strnlen(line, SM_CONN_MAXLINE);
    if (n == SM_CONN_MAXLINE || n > SIZE_MAX - sizeof(*msg) - 1u)
        return SM_LOOP_INPUT_INVALID;
    pthread_mutex_lock(&loop->gate);
    if (atomic_load(&loop->stopping)) {
        pthread_mutex_unlock(&loop->gate);
        return SM_LOOP_INPUT_SHUTDOWN;
    }
    if ((loop->cfg.port == 0 && id != 0) ||
        (loop->cfg.port != 0 &&
         (!lookup(loop, id) || lookup(loop, id)->closing))) {
        pthread_mutex_unlock(&loop->gate);
        return SM_LOOP_INPUT_INVALID;
    }
    if (loop->queued == SM_LOOP_GAME_QUEUE) {
        pthread_mutex_unlock(&loop->gate);
        return SM_LOOP_INPUT_FULL;
    }
    msg = malloc(sizeof(*msg) + n + 1u);
    if (!msg) {
        pthread_mutex_unlock(&loop->gate);
        return SM_LOOP_INPUT_NOMEM;
    }
    msg->next = NULL;
    msg->id = id;
    memcpy(msg->line, line, n + 1u);
    if (loop->tail)
        loop->tail->next = msg;
    else
        loop->head = msg;
    loop->tail = msg;
    loop->queued++;
    pthread_mutex_unlock(&loop->gate);
    return SM_LOOP_INPUT_OK;
}
static void conn_on_line(sm_conn_t *c, const char *line)
{
    sm_conn_slot_t *s = c->user;
    /* Protocol input runs on the owner without gate, so enqueue can lock. */
    if (sm_loop_inject_line(s->loop, s->id, line) != SM_LOOP_INPUT_OK)
        sm_loop_disconnect(s->loop, s->id);
}
static void conn_coroutine(void *arg)
{
    sm_conn_slot_t *s = arg;
    uint8_t buf[4096];
    for (;;) {
        ssize_t n = suspenders_hose_read(s->hose, buf, sizeof buf);
        if (n <= 0 || atomic_load(&s->loop->stopping))
            break;
        /* No external thread touches protocol state: send() queues text. */
        if (sm_conn_input(s->conn, buf, (size_t)n) != 0)
            break;
    }
    s->cr = NULL;
    pthread_mutex_lock(&s->loop->gate);
    s->closing = true;
    s->finished = true;
    pthread_mutex_unlock(&s->loop->gate);
    notify_owner(s->loop);
}
/* Both foreign and owner sends enqueue under gate; only the owner touches
 * protocol buffers. Each connection has a bounded 64 KiB pending budget. */
int sm_loop_send(sm_loop_t *loop, uint32_t id, const char *text)
{
    if (!loop || !text)
        return -1;
    size_t n = strnlen(text, 65537u);
    if (n > 65536u)
        return -1;
    pthread_mutex_lock(&loop->gate);
    sm_conn_slot_t *s = lookup(loop, id);
    if (!s || s->closing || atomic_load(&loop->stopping) ||
        n + 1u > 65536u - s->out_bytes) {
        pthread_mutex_unlock(&loop->gate);
        return -1;
    }
    sm_inmsg_t *m = malloc(sizeof(*m) + n + 1u);
    if (!m) {
        pthread_mutex_unlock(&loop->gate);
        return -1;
    }
    m->next = NULL;
    memcpy(m->line, text, n + 1u);
    if (s->out_tail)
        s->out_tail->next = m;
    else
        s->out_head = m;
    s->out_tail = m;
    s->out_bytes += n + 1u;
    pthread_mutex_unlock(&loop->gate);
    notify_owner(loop);
    return 0;
}
static void drain_output(sm_loop_t *loop, sm_conn_slot_t *s)
{
    pthread_mutex_lock(&loop->gate);
    sm_inmsg_t *m = s->out_head;
    s->out_head = s->out_tail = NULL;
    s->out_bytes = 0;
    pthread_mutex_unlock(&loop->gate);
    bool failed = atomic_load(&loop->stopping);
    while (m) {
        sm_inmsg_t *next = m->next;
        if (!failed && (sm_conn_send_safe(s->conn, m->line) != 0 ||
                        sm_conn_flush(s->conn) < 0))
            failed = true;
        free(m);
        m = next;
    }
    if (!failed && sm_conn_flush(s->conn) < 0)
        failed = true;
    if (failed)
        sm_loop_disconnect(loop, s->id);
}
void sm_loop_disconnect(sm_loop_t *loop, uint32_t id)
{
    if (!loop)
        return;
    pthread_mutex_lock(&loop->gate);
    sm_conn_slot_t *s = lookup(loop, id);
    if (s)
        s->closing = true;
    pthread_mutex_unlock(&loop->gate);
    notify_owner(loop);
}
static void reap(sm_loop_t *loop)
{
    for (unsigned i = 0; i < SM_LOOP_MAX_CONNS; i++) {
        sm_conn_slot_t *s = &loop->conns[i];
        if (s->used)
            drain_output(loop, s);
        pthread_mutex_lock(&loop->gate);
        bool close = s->used && (s->closing || atomic_load(&loop->stopping));
        bool finished = s->finished;
        pthread_mutex_unlock(&loop->gate);
        if (!close)
            continue;
        if (!finished && s->cr) {
            suspenders_cancel(s->cr);
            continue;
        }
        if (!finished)
            continue;
        suspenders_hose_close(s->hose);
        if (loop->cfg.on_disconnect)
            loop->cfg.on_disconnect(loop, s->id, loop->cfg.user);
        sm_conn_destroy(s->conn);
        sm_heap_free(loop->region, s->hose);
        pthread_mutex_lock(&loop->gate);
        s->used = false;
        s->conn = NULL;
        s->hose = NULL;
        atomic_fetch_sub(&loop->conn_count, 1);
        pthread_mutex_unlock(&loop->gate);
    }
}
static void listener_coroutine(void *arg)
{
    sm_loop_t *loop = arg;
    while (!atomic_load(&loop->stopping)) {
        suspenders_hose_t *h = sm_heap_alloc(loop->region, sizeof(*h));
        if (!h) {
            loop->result = -1;
            sm_loop_stop(loop);
            break;
        }
        suspenders_hose_init(h, NULL);
        if (!suspenders_hose_accept(loop->listener, h)) {
            sm_heap_free(loop->region, h);
            if (atomic_load(&loop->stopping) || suspenders_canceled())
                break;
            continue;
        }
        sm_conn_slot_t *s = NULL;
        for (unsigned i = 0; i < SM_LOOP_MAX_CONNS; i++)
            if (!loop->conns[i].used && loop->conns[i].id < 0x7ffffe00u) {
                s = &loop->conns[i];
                break;
            }
        if (!s) {
            suspenders_hose_close(h);
            sm_heap_free(loop->region, h);
            continue;
        }
        s->conn = sm_conn_create(loop->region, conn_on_line, s);
        if (!s->conn) {
            suspenders_hose_close(h);
            sm_heap_free(loop->region, h);
            continue;
        }
        s->hose = h;
        s->loop = loop;
        sm_conn_set_transport(s->conn, h, hose_write_pump);
        pthread_mutex_lock(&loop->gate);
        s->id += SM_LOOP_MAX_CONNS;
        s->used = true;
        s->closing = false;
        s->finished = false;
        atomic_fetch_add(&loop->conn_count, 1);
        pthread_mutex_unlock(&loop->gate);
        s->cr = suspenders_spawn(conn_coroutine, s, SUSPENDERS_QOS_NORMAL);
        if (!s->cr) {
            s->finished = true;
            s->closing = true;
            continue;
        }
        if (loop->cfg.on_connect)
            loop->cfg.on_connect(loop, s->id, loop->cfg.user);
        if (loop->cfg.greeting)
            (void)sm_loop_send(loop, s->id, loop->cfg.greeting);
        notify_owner(loop);
    }
    loop->listener_cr = NULL;
}
static void pulse_coroutine(void *arg)
{
    sm_loop_t *loop = arg;
    uint64_t period =
        loop->cfg.pulse_ns ? loop->cfg.pulse_ns : SM_LOOP_DEFAULT_PULSE_NS;
    uint64_t deadline = suspenders_now_ns() + period;
    while (!atomic_load(&loop->stopping)) {
        unsigned char byte;
        (void)suspenders_chan_recv_dl(loop->control, &byte, deadline);
        reap(loop);
        if (suspenders_now_ns() < deadline)
            continue;
        deadline = suspenders_now_ns() + period;
        sm_region_frame_reset(loop->region);
        for (unsigned i = 0;
             i < SM_LOOP_GAME_QUEUE && !atomic_load(&loop->stopping); i++) {
            pthread_mutex_lock(&loop->gate);
            sm_inmsg_t *m = loop->head;
            if (m) {
                loop->head = m->next;
                if (!loop->head)
                    loop->tail = NULL;
                loop->queued--;
            }
            bool valid =
                m && (loop->cfg.port == 0 ||
                      (lookup(loop, m->id) && !lookup(loop, m->id)->closing));
            pthread_mutex_unlock(&loop->gate);
            if (!m)
                break;
            if (valid && loop->cfg.on_input)
                loop->cfg.on_input(loop, m->id, m->line, loop->cfg.user);
            free(m);
        }
        uint64_t p = atomic_fetch_add(&loop->pulse, 1) + 1;
        if (loop->cfg.on_pulse)
            loop->cfg.on_pulse(loop, p, loop->cfg.user);
    }
    if (loop->listener_cr)
        suspenders_cancel(loop->listener_cr);
    while (atomic_load(&loop->conn_count)) {
        reap(loop);
        suspenders_yield();
    }
}
int sm_loop_system_init(unsigned workers)
{
    /* Legacy game state, Lua and arenas require one scheduler owner. */
    if (workers > 1 || scheduler_up)
        return -1;
    pthread_mutex_lock(&scheduler_gate);
    if (scheduler_claimed) {
        pthread_mutex_unlock(&scheduler_gate);
        return -1;
    }
    scheduler_claimed = true;
    pthread_mutex_unlock(&scheduler_gate);
    if (suspenders_init(1, 0) != 0) {
        pthread_mutex_lock(&scheduler_gate);
        scheduler_claimed = false;
        pthread_mutex_unlock(&scheduler_gate);
        return -1;
    }
    scheduler_up = true;
    return 0;
}
const char *sm_loop_backend_name(void)
{
    if (!scheduler_up)
        return "uninitialized";
    if (s_backend_is_iouring())
        return "io_uring";
#if SUSPENDERS_HAS_KQUEUE
    return "kqueue";
#else
    return "poll";
#endif
}
void sm_loop_system_shutdown(void)
{
    if (!scheduler_up)
        return;
    suspenders_shutdown();
    scheduler_up = false;
    pthread_mutex_lock(&scheduler_gate);
    scheduler_claimed = false;
    pthread_mutex_unlock(&scheduler_gate);
}
sm_loop_t *sm_loop_create(sm_region_t *r, const sm_loop_config_t *cfg)
{
    if (!r || !cfg)
        return NULL;
    sm_loop_t *loop = calloc(1, sizeof(*loop));
    if (!loop)
        return NULL;
    if (pthread_mutex_init(&loop->gate, NULL)) {
        free(loop);
        return NULL;
    }
    loop->control = suspenders_chan_create(1, 1);
    if (!loop->control) {
        pthread_mutex_destroy(&loop->gate);
        free(loop);
        return NULL;
    }
    loop->region = r;
    loop->cfg = *cfg;
    atomic_init(&loop->stopping, false);
    atomic_init(&loop->pulse, 0);
    atomic_init(&loop->conn_count, 0);
    for (unsigned i = 0; i < SM_LOOP_MAX_CONNS; i++)
        loop->conns[i].id = i;
    return loop;
}
void sm_loop_destroy(sm_loop_t *loop)
{
    if (!loop)
        return;
    while (loop->head) {
        sm_inmsg_t *m = loop->head;
        loop->head = m->next;
        free(m);
    }
    if (loop->listener) {
        suspenders_hose_close(loop->listener);
        sm_heap_free(loop->region, loop->listener);
    }
    suspenders_chan_destroy(loop->control);
    pthread_mutex_destroy(&loop->gate);
    free(loop);
}
int sm_loop_run(sm_loop_t *loop)
{
    if (!loop || !scheduler_up || loop->ran)
        return -1;
    loop->ran = true;
    if (loop->cfg.port && !atomic_load(&loop->stopping)) {
        char uri[64];
        snprintf(uri, sizeof uri, "tcp://0.0.0.0:%u", loop->cfg.port);
        loop->listener = sm_heap_alloc(loop->region, sizeof(*loop->listener));
        if (!loop->listener) {
            sm_loop_stop(loop);
            return -1;
        }
        suspenders_hose_init(loop->listener, NULL);
        if (!suspenders_hose_listen(loop->listener, uri)) {
            int e = errno;
            fprintf(stderr, "sm_loop: cannot bind %s: %s\n", uri,
                    (e != 0) ? strerror(e) : "listen failed");
            sm_loop_stop(loop);
            return -1;
        }
        loop->listener_cr =
            suspenders_spawn(listener_coroutine, loop, SUSPENDERS_QOS_NORMAL);
        if (!loop->listener_cr) {
            fprintf(stderr, "sm_loop: listener spawn failed on %s\n", uri);
            sm_loop_stop(loop);
            return -1;
        }
    }
    if (!suspenders_spawn(pulse_coroutine, loop, SUSPENDERS_QOS_NORMAL)) {
        sm_loop_stop(loop);
        if (loop->listener_cr)
            suspenders_cancel(loop->listener_cr);
        loop->result = -1;
    }
    suspenders_run();
    return loop->result;
}
void sm_loop_stop(sm_loop_t *loop)
{
    if (loop) {
        atomic_store(&loop->stopping, true);
        notify_owner(loop);
    }
}
uint32_t sm_loop_conn_count(const sm_loop_t *loop)
{
    return loop ? atomic_load(&loop->conn_count) : 0;
}
uint64_t sm_loop_pulse_count(const sm_loop_t *loop)
{
    return loop ? atomic_load(&loop->pulse) : 0;
}
