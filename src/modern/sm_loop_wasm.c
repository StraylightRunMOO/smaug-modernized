/* Browser headless loop. suspenders v1.2.1 has no wasm context backend.
 * One pthread owns callbacks; a condition variable parks between game ticks.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#define _POSIX_C_SOURCE 200809L
#include "sm_loop.h"
#include "sm_net.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
typedef struct message {
    struct message *next;
    char text[];
} message;
struct sm_loop_t {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    sm_loop_config_t cfg;
    message *head, *tail;
    size_t count;
    bool stopping, ran;
    uint64_t pulse;
};
static _Thread_local bool initialized;
int sm_loop_system_init(unsigned workers)
{
    if (initialized || workers > 1)
        return -1;
    initialized = true;
    return 0;
}
const char *sm_loop_backend_name(void)
{
    return initialized ? "pthread" : "uninitialized";
}
void sm_loop_system_shutdown(void) { initialized = false; }
sm_loop_t *sm_loop_create(sm_region_t *r, const sm_loop_config_t *cfg)
{
    if (!r || !cfg || cfg->port)
        return NULL;
    sm_loop_t *l = calloc(1, sizeof(*l));
    if (!l)
        return NULL;
    if (pthread_mutex_init(&l->lock, NULL)) {
        free(l);
        return NULL;
    }
    if (pthread_cond_init(&l->wake, NULL)) {
        pthread_mutex_destroy(&l->lock);
        free(l);
        return NULL;
    }
    l->cfg = *cfg;
    return l;
}
void sm_loop_destroy(sm_loop_t *l)
{
    if (!l)
        return;
    while (l->head) {
        message *m = l->head;
        l->head = m->next;
        free(m);
    }
    pthread_cond_destroy(&l->wake);
    pthread_mutex_destroy(&l->lock);
    free(l);
}
sm_loop_input_status_t sm_loop_inject_line(sm_loop_t *l, uint32_t id,
                                           const char *line)
{
    if (!l || !line || id)
        return SM_LOOP_INPUT_INVALID;
    size_t n = strnlen(line, SM_CONN_MAXLINE);
    if (n == SM_CONN_MAXLINE || n > SIZE_MAX - sizeof(message) - 1u)
        return SM_LOOP_INPUT_INVALID;
    pthread_mutex_lock(&l->lock);
    sm_loop_input_status_t rc = SM_LOOP_INPUT_OK;
    if (l->stopping)
        rc = SM_LOOP_INPUT_SHUTDOWN;
    else if (l->count == SM_LOOP_GAME_QUEUE)
        rc = SM_LOOP_INPUT_FULL;
    else {
        message *m = malloc(sizeof(*m) + n + 1u);
        if (!m)
            rc = SM_LOOP_INPUT_NOMEM;
        else {
            m->next = NULL;
            memcpy(m->text, line, n + 1u);
            if (l->tail)
                l->tail->next = m;
            else
                l->head = m;
            l->tail = m;
            l->count++;
        }
    }
    pthread_mutex_unlock(&l->lock);
    return rc;
}
void sm_loop_stop(sm_loop_t *l)
{
    if (!l)
        return;
    pthread_mutex_lock(&l->lock);
    l->stopping = true;
    pthread_cond_signal(&l->wake);
    pthread_mutex_unlock(&l->lock);
}
int sm_loop_run(sm_loop_t *l)
{
    if (!l || !initialized || l->ran)
        return -1;
    l->ran = true;
    uint64_t ns = l->cfg.pulse_ns ? l->cfg.pulse_ns : SM_LOOP_DEFAULT_PULSE_NS;
    pthread_mutex_lock(&l->lock);
    while (!l->stopping) {
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += (time_t)(ns / 1000000000u);
        deadline.tv_nsec += (long)(ns % 1000000000u);
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&l->wake, &l->lock, &deadline);
        for (unsigned i = 0; i < SM_LOOP_GAME_QUEUE && l->head && !l->stopping;
             i++) {
            message *m = l->head;
            l->head = m->next;
            if (!l->head)
                l->tail = NULL;
            l->count--;
            pthread_mutex_unlock(&l->lock);
            if (l->cfg.on_input)
                l->cfg.on_input(l, 0, m->text, l->cfg.user);
            free(m);
            pthread_mutex_lock(&l->lock);
        }
        if (l->stopping)
            break;
        uint64_t pulse = ++l->pulse;
        pthread_mutex_unlock(&l->lock);
        if (l->cfg.on_pulse)
            l->cfg.on_pulse(l, pulse, l->cfg.user);
        pthread_mutex_lock(&l->lock);
    }
    pthread_mutex_unlock(&l->lock);
    return 0;
}
int sm_loop_send(sm_loop_t *l, uint32_t id, const char *s)
{
    (void)l;
    (void)id;
    (void)s;
    return -1;
}
void sm_loop_disconnect(sm_loop_t *l, uint32_t id)
{
    (void)l;
    (void)id;
}
uint32_t sm_loop_conn_count(const sm_loop_t *l)
{
    (void)l;
    return 0;
}
uint64_t sm_loop_pulse_count(const sm_loop_t *l)
{
    if (!l)
        return 0;
    sm_loop_t *m = (sm_loop_t *)l;
    pthread_mutex_lock(&m->lock);
    uint64_t p = l->pulse;
    pthread_mutex_unlock(&m->lock);
    return p;
}
