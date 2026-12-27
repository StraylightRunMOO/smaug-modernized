/* Queue rejection and quiescent lifecycle coverage, safe under ASan. */
#define _POSIX_C_SOURCE 200809L
#include "sm_loop.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            fprintf(stderr, "test_loop:%d: %s\n", __LINE__, #x);               \
            exit(1);                                                           \
        }                                                                      \
    } while (0)
#ifdef SMAUG_TEST_WRAP_MALLOC
static bool fail_malloc;
void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    if (fail_malloc) {
        fail_malloc = false;
        return NULL;
    }
    return __real_malloc(size);
}
#endif
int main(void)
{
    CHECK(sm_alloc_system_init());
    sm_region_t *r = sm_region_create(65536, 4096);
    sm_loop_config_t cfg = {0};
    CHECK(r);
    CHECK(!sm_loop_create(NULL, &cfg));
    CHECK(!sm_loop_create(r, NULL));
    CHECK(sm_loop_inject_line(NULL, 0, "x") == SM_LOOP_INPUT_INVALID);
    for (unsigned run = 0; run < 10; run++) {
        sm_loop_t *l = sm_loop_create(r, &cfg);
        CHECK(l);
#ifdef SMAUG_TEST_WRAP_MALLOC
        fail_malloc = true;
        CHECK(sm_loop_inject_line(l, 0, "x") == SM_LOOP_INPUT_NOMEM);
#endif
        CHECK(sm_loop_inject_line(l, 1, "x") == SM_LOOP_INPUT_INVALID);
        CHECK(sm_loop_inject_line(l, 0, NULL) == SM_LOOP_INPUT_INVALID);
        for (unsigned i = 0; i < SM_LOOP_GAME_QUEUE; i++)
            CHECK(sm_loop_inject_line(l, 0, "look") == SM_LOOP_INPUT_OK);
        CHECK(sm_loop_inject_line(l, 0, "look") == SM_LOOP_INPUT_FULL);
        sm_loop_stop(l);
        sm_loop_stop(l);
        CHECK(sm_loop_inject_line(l, 0, "look") == SM_LOOP_INPUT_SHUTDOWN);
        sm_loop_destroy(l);
    }
    sm_loop_destroy(NULL);
    sm_loop_system_shutdown();
    sm_loop_system_shutdown();
    sm_region_destroy(r);
    sm_alloc_system_shutdown();
    sm_alloc_system_shutdown();
    puts("QUEUE LIFECYCLE PASSED");
    return 0;
}
