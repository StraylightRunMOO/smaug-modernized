/* sm_loop smoke: real TCP client against the coroutine loop */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "sm_loop.h"

#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <pthread.h>
#include <unistd.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, \
    "loop_smoke: CHECK failed: %s (line %d)\n", #x, __LINE__); \
    exit(1); } } while (0)

static sm_loop_t *g_loop;
static atomic_int g_lines;
static atomic_int g_pulses;
static uint16_t g_port = 14043;

static void on_input(sm_loop_t *loop, uint32_t conn, const char *line, void *u) {
    (void)u;
    char reply[300];
    atomic_fetch_add(&g_lines, 1);
    snprintf(reply, sizeof reply, "ACK: %s\r\n", line);
    sm_loop_send(loop, conn, reply);
    if (strcmp(line, "quit") == 0)
        sm_loop_disconnect(loop, conn);
}
static void on_pulse(sm_loop_t *loop, uint64_t pulse, void *u) {
    (void)loop; (void)u;
    atomic_fetch_add(&g_pulses, 1);
    /* stop after we've seen the client lines and a few pulses */
    if (atomic_load(&g_lines) >= 3 && pulse > 4)
        sm_loop_stop(g_loop);
}
static void *run_thread(void *arg) {
    (void)arg;
    /* suspenders runtime state is TLS: init and run on the same thread */
    CHECK(sm_loop_system_init(1) == 0);
    sm_loop_run(g_loop);
    sm_loop_system_shutdown();
    return NULL;
}

int main(void) {
    sm_alloc_system_init();

    sm_region_t *r = sm_region_create(1<<20, 1<<16);
    sm_loop_config_t cfg = {0};
    cfg.port = g_port;
    cfg.on_input = on_input;
    cfg.on_pulse = on_pulse;

    g_loop = sm_loop_create(r, &cfg);
    CHECK(g_loop);

    pthread_t th;
    CHECK(pthread_create(&th, NULL, run_thread, NULL) == 0);

    /* give the listener a moment to come up */
    usleep(400 * 1000);

    /* plain blocking client */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0);
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(g_port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (int tries = 0; tries < 20; tries++) {
        if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0) break;
        usleep(100 * 1000);
        if (tries == 19) CHECK(0 && "connect failed");
    }

    /* drain the greeting + negotiation (IAC bytes are fine, we just
     * search for our ACK lines) */
    const char *cmds[] = { "look\r\n", "north\r\n", "quit\r\n" };
    for (int i = 0; i < 3; i++)
        CHECK(write(fd, cmds[i], strlen(cmds[i])) > 0);

    char buf[4096]; size_t total = 0;
    for (;;) {
        ssize_t n = read(fd, buf + total, sizeof(buf) - 1 - total);
        if (n <= 0) break;
        total += (size_t)n;
        buf[total] = 0;
        if (total > sizeof(buf) - 2) break;
        if (strstr(buf, "ACK: quit")) break;
    }
    close(fd);
    buf[total] = 0;

    CHECK(strstr(buf, "ACK: look") != NULL);
    CHECK(strstr(buf, "ACK: north") != NULL);
    CHECK(strstr(buf, "ACK: quit") != NULL);
    printf("client received %zu bytes, all ACKs present\n", total);

    pthread_join(th, NULL);
    printf("loop stopped: %d pulses, %d lines\n",
           atomic_load(&g_pulses), atomic_load(&g_lines));
    CHECK(atomic_load(&g_pulses) >= 4);
    CHECK(sm_loop_pulse_count(g_loop) >= 4);

    sm_loop_destroy(g_loop);
    sm_region_destroy(r);
    sm_alloc_system_shutdown();
    printf("LOOP SMOKE PASSED\n");
    return 0;
}
