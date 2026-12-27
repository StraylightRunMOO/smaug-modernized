/*
 * sm_loop.h - Single-owner coroutine game loop and thread-safe bounded inbox.
 * Native callbacks and protocol state run on one scheduler owner. Browser
 * callbacks run on one pthread using condition-variable waits (the pinned
 * scheduler has no wasm context backend). No application callback runs under
 * a loop lock. Connection IDs are opaque generation-bearing handles; use
 * id % SM_LOOP_MAX_CONNS only for application storage, never as a handle.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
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
    const char       *greeting;          /* NULL = none (app greets)     */
    void             *user;
} sm_loop_config_t;

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

/* Process-wide scheduler init. workers 0 or 1 select one owner; larger values
 * return -1.
 * Returns 0 ok.
 *
 * THREAD AFFINITY RULE (suspenders keeps its runtime state in TLS):
 * sm_loop_system_init(), sm_loop_run(), and sm_loop_system_shutdown()
 * MUST all be called on the same thread. Create/destroy require quiescence;
 * stop/disconnect/inject are thread-safe.
 * send queues bounded output from any thread. Join before destroy. */
int  sm_loop_system_init(unsigned workers);
void sm_loop_system_shutdown(void);
/* Owner-thread diagnostic; reports the backend actually selected at runtime. */
const char *sm_loop_backend_name(void);

sm_loop_t *sm_loop_create(sm_region_t *region, const sm_loop_config_t *cfg);
void       sm_loop_destroy(sm_loop_t *loop);

/* Native: spawn all coroutines and block in suspenders_run() until
 * sm_loop_stop() is called (from any ordinary thread). */
int  sm_loop_run(sm_loop_t *loop);
void sm_loop_stop(sm_loop_t *loop);

/* ------------------------------------------------------------------ */
/* Output + connection control (callable from pulse hook)              */
/* ------------------------------------------------------------------ */

/* Inject an input line as if it arrived from conn_id (wasm JS bridge,
 * headless drivers, tests). Same inbox path as socket input; safe from
 * any ordinary thread while the loop is alive. Headless accepts only id 0.
 * Returns OK when accepted, INVALID for null/oversize/stale input,
 * SHUTDOWN after stop, FULL for saturation, NOMEM for allocation failure.
 * The line is copied; caller ownership is unchanged. Maximum length: 8191. */
typedef enum { SM_LOOP_INPUT_OK, SM_LOOP_INPUT_INVALID, SM_LOOP_INPUT_SHUTDOWN,
               SM_LOOP_INPUT_FULL, SM_LOOP_INPUT_NOMEM } sm_loop_input_status_t;
sm_loop_input_status_t sm_loop_inject_line(sm_loop_t *loop, uint32_t conn_id, const char *line);

/* Queue text (IAC-escaped) from any thread. 0 accepted, -1 rejected;
 * each connection has a 64 KiB output budget. Acceptance is not delivery. */
int  sm_loop_send(sm_loop_t *loop, uint32_t conn_id, const char *text);

/* Request disconnect. Nonblocking best-effort drain; congested output is dropped. */
void sm_loop_disconnect(sm_loop_t *loop, uint32_t conn_id);

/* Live connection count + loop stats. */
uint32_t sm_loop_conn_count(const sm_loop_t *loop);
uint64_t sm_loop_pulse_count(const sm_loop_t *loop);

#ifdef __cplusplus
}
#endif
#endif /* SM_LOOP_H */
