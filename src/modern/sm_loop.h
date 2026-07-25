/*
 * sm_loop.h - suspenders.h-based game loop for SMAUG
 *
 * The legacy poll loop (select() in smaug.c::game_loop) becomes a set of
 * straight-line coroutines on suspenders' M:N scheduler:
 *
 *   listener coroutine    : hose accept loop; one spawn per connection
 *   connection coroutine  : blocking-style hose_read -> telnetty -> lines;
 *                           outgoing text arrives on a per-conn outbox
 *                           queue and is flushed between reads
 *   pulse coroutine       : sleeps one MUD pulse, resets the frame arena,
 *                           drains the input line queue, runs the game
 *                           pulse callback
 *
 * "Cooling": when nobody is connected and no input is pending, every
 * coroutine parks (queue waits and hose reads suspend; zero busy-spin).
 * The scheduler's worker threads sleep on their condition variables, so
 * the process idles at ~0% CPU instead of the legacy 250ms select spin.
 *
 * Emscripten: browsers can't host TCP listeners. The wasm build runs the
 * same pulse/connection machinery but I/O enters through the JS bridge
 * (sm_wasm_input_line / sm_wasm_poll_output in sm_wasm.c); emscripten's
 * main loop drives frames while suspenders runs on a pthread
 * (-sPROXY_TO_PTHREAD), so the page never blocks.
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 *              -fsanitize=address,undefined
 */
#ifndef SM_LOOP_H
#define SM_LOOP_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "sm_alloc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Configuration + callbacks                                           */
/* ------------------------------------------------------------------ */

#define SM_LOOP_DEFAULT_PULSE_NS  (250u * 1000u * 1000u)  /* 4 Hz classic */
#define SM_LOOP_MAX_CONNS         256u
#define SM_LOOP_INBOX_LINES       64u    /* per-conn outbox capacity    */
#define SM_LOOP_GAME_QUEUE        1024u  /* global input line capacity  */

typedef struct sm_loop_t sm_loop_t;

/* game pulse hook: called once per pulse after input dispatch.
 * pulse is monotonic from loop start. */
typedef void (*sm_loop_pulse_fn)(sm_loop_t *loop, uint64_t pulse, void *user);

/* input hook: a complete, protocol-clean line from a connection. */
typedef void (*sm_loop_input_fn)(sm_loop_t *loop, uint32_t conn_id,
                                 const char *line, void *user);

/* connection lifecycle hooks (optional). */
typedef void (*sm_loop_conn_fn)(sm_loop_t *loop, uint32_t conn_id, void *user);

typedef struct sm_loop_config_t {
    uint16_t          port;              /* 0 = headless (no listener)   */
    uint64_t          pulse_ns;          /* 0 = SM_LOOP_DEFAULT_PULSE_NS */
    sm_loop_pulse_fn  on_pulse;
    sm_loop_input_fn  on_input;
    sm_loop_conn_fn   on_connect;        /* NULL ok */
    sm_loop_conn_fn   on_disconnect;     /* NULL ok */
    void             *user;
} sm_loop_config_t;

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

/* Process-wide scheduler init. workers 0 = hardware concurrency.
 * Returns 0 ok.
 *
 * THREAD AFFINITY RULE (suspenders keeps its runtime state in TLS):
 * sm_loop_system_init(), sm_loop_run(), and sm_loop_system_shutdown()
 * MUST all be called on the same thread. sm_loop_create/destroy,
 * sm_loop_send/stop/disconnect are thread-safe from anywhere. */
int  sm_loop_system_init(unsigned workers);
void sm_loop_system_shutdown(void);

sm_loop_t *sm_loop_create(sm_region_t *region, const sm_loop_config_t *cfg);
void       sm_loop_destroy(sm_loop_t *loop);

/* Native: spawn all coroutines and block in suspenders_run() until
 * sm_loop_stop() is called (from any thread or a signal handler). */
int  sm_loop_run(sm_loop_t *loop);
void sm_loop_stop(sm_loop_t *loop);

/* ------------------------------------------------------------------ */
/* Output + connection control (callable from pulse hook)              */
/* ------------------------------------------------------------------ */

/* Inject an input line as if it arrived from conn_id (wasm JS bridge,
 * headless drivers, tests). Same inbox path as socket input; safe from
 * any thread. */
void sm_loop_inject_line(sm_loop_t *loop, uint32_t conn_id, const char *line);

/* Queue text to a connection (protocol-safe, IAC-escaped). */
int  sm_loop_send(sm_loop_t *loop, uint32_t conn_id, const char *text);

/* Disconnect a connection (drains outbox first). */
void sm_loop_disconnect(sm_loop_t *loop, uint32_t conn_id);

/* Live connection count + loop stats. */
uint32_t sm_loop_conn_count(const sm_loop_t *loop);
uint64_t sm_loop_pulse_count(const sm_loop_t *loop);

#ifdef __cplusplus
}
#endif
#endif /* SM_LOOP_H */
