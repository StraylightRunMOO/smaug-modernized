#define _POSIX_C_SOURCE 200809L
#include "sm_loop.h"
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            fprintf(stderr, "loop_races:%d: %s\n", __LINE__, #x);              \
            exit(1);                                                           \
        }                                                                      \
    } while (0)
static atomic_uint cid;
static atomic_bool sending;
static sm_loop_t *loop;
static void pause_ms(void)
{
    struct timespec t = {0, 1000000};
    nanosleep(&t, NULL);
}
static uint64_t now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
static void connected(sm_loop_t *l, uint32_t id, void *u)
{
    (void)l;
    (void)u;
    atomic_store(&cid, id);
}
static void *run(void *u)
{
    (void)u;
    CHECK(sm_loop_system_init(1) == 0);
    printf("runtime backend: %s\n", sm_loop_backend_name());
    CHECK(sm_loop_run(loop) == 0);
    sm_loop_system_shutdown();
    sm_loop_system_shutdown();
    return NULL;
}
static void *sender(void *u)
{
    uint32_t id = *(uint32_t *)u;
    char text[4096];
    memset(text, 'x', sizeof text - 1);
    text[sizeof text - 1] = 0;
    while (atomic_load(&sending))
        (void)sm_loop_send(loop, id, text);
    return NULL;
}
int main(void)
{
    CHECK(sm_alloc_system_init());
    sm_region_t *r = sm_region_create(65536, 4096);
    CHECK(r);
    CHECK(sm_loop_system_init(2) == -1);
    for (unsigned i = 0; i < 4; i++) {
        CHECK(sm_loop_system_init(1) == 0);
        CHECK(sm_loop_system_init(1) == -1);
        sm_loop_system_shutdown();
        sm_loop_system_shutdown();
    }
    for (unsigned cycle = 0; cycle < 4; cycle++) {
        int probe = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(probe >= 0);
        struct sockaddr_in sa = {0};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(probe, (struct sockaddr *)&sa, sizeof sa) == 0);
        socklen_t len = sizeof sa;
        CHECK(getsockname(probe, (struct sockaddr *)&sa, &len) == 0);
        if (cycle == 0) {
            CHECK(listen(probe, 1) == 0);
            sm_loop_config_t bad = {0};
            bad.port = ntohs(sa.sin_port);
            sm_loop_t *failed = sm_loop_create(r, &bad);
            CHECK(failed);
            CHECK(sm_loop_system_init(1) == 0);
            CHECK(sm_loop_run(failed) == -1);
            CHECK(sm_loop_inject_line(failed, 0, "x") ==
                  SM_LOOP_INPUT_SHUTDOWN);
            sm_loop_system_shutdown();
            sm_loop_destroy(failed);
        }
        close(probe);
        sm_loop_config_t cfg = {0};
        cfg.port = ntohs(sa.sin_port);
        cfg.on_connect = connected;
        loop = sm_loop_create(r, &cfg);
        CHECK(loop);
        pthread_t th;
        CHECK(pthread_create(&th, NULL, run, NULL) == 0);
        uint32_t old = 0;
        for (unsigned reuse = 0; reuse < 3; reuse++) {
            atomic_store(&cid, 0);
            int fd = -1;
            for (unsigned tries = 0; tries < 1000; tries++) {
                fd = socket(AF_INET, SOCK_STREAM, 0);
                CHECK(fd >= 0);
                if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0)
                    break;
                close(fd);
                fd = -1;
                pause_ms();
            }
            CHECK(fd >= 0);
            for (unsigned tries = 0; tries < 1000 && !atomic_load(&cid);
                 tries++)
                pause_ms();
            uint32_t id = atomic_load(&cid);
            CHECK(id && id != old);
            if (old) {
                CHECK(sm_loop_send(loop, old, "stale") == -1);
                CHECK(sm_loop_inject_line(loop, old, "stale") ==
                      SM_LOOP_INPUT_INVALID);
            }
            CHECK(sm_loop_send(loop, id, "hello\r\n") == 0);
            atomic_store(&sending, true);
            pthread_t sendth;
            CHECK(pthread_create(&sendth, NULL, sender, &id) == 0);
            for (unsigned i = 0; i < 20; i++)
                pause_ms();
            uint64_t start = now();
            sm_loop_disconnect(loop, id);
            atomic_store(&sending, false);
            pthread_join(sendth, NULL);
            for (unsigned i = 0; i < 1000 && sm_loop_conn_count(loop); i++)
                pause_ms();
            CHECK(sm_loop_conn_count(loop) == 0);
            CHECK(now() - start < 1000000000u);
            close(fd);
            old = id;
        }
        atomic_store(&cid, 0);
        int parked = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(parked >= 0);
        CHECK(connect(parked, (struct sockaddr *)&sa, sizeof sa) == 0);
        for (unsigned i = 0; i < 1000 && !atomic_load(&cid); i++)
            pause_ms();
        CHECK(atomic_load(&cid));
        uint64_t start = now();
        sm_loop_stop(loop);
        pthread_join(th, NULL);
        CHECK(now() - start < 1000000000u);
        CHECK(sm_loop_conn_count(loop) == 0);
        close(parked);
        sm_loop_destroy(loop);
    }
    sm_region_destroy(r);
    sm_alloc_system_shutdown();
    puts("CONCURRENT SEND / REUSE / PARKED STOP PASSED");
}
