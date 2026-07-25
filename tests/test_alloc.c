/* greatest suite: memento-backed allocator layer */
#include <greatest.h>
#include "sm_alloc.h"

#include <string.h>
#include <stdint.h>

static sm_region_t *R;

TEST heap_block_is_64_aligned_and_headered(void)
{
    void *p = sm_heap_alloc_tag(R, 100, SM_TAG_GENERIC);
    ASSERT(p != NULL);
    ASSERT_EQ(0u, (unsigned)((uintptr_t)p % SM_HEAP_ALIGN));

    sm_heap_hdr_t *h = (sm_heap_hdr_t *)((uint8_t *)p - sizeof(*h));
    ASSERT_EQ(SM_HEAP_MAGIC, h->magic);
    ASSERT_EQ(100u, h->size);

    sm_alloc_stats_t st;
    sm_alloc_stats(R, &st);
    ASSERT(st.heap_live >= 100u);
    sm_heap_free(R, p);
    sm_alloc_stats(R, &st);
    ASSERT_EQ(0u, (unsigned)st.heap_live);
    PASS();
}

TEST calloc_overflow_is_caught(void)
{
    size_t out;
    ASSERT(sm_size_mul_overflow((size_t)-1, 2u, &out));
    ASSERT(!sm_size_mul_overflow(16u, 16u, &out));
    ASSERT_EQ(256u, (unsigned)out);
    ASSERT_EQ(NULL, sm_heap_calloc_tag(R, (size_t)-1, 2u, SM_TAG_GENERIC));
    PASS();
}

TEST calloc_zeroes(void)
{
    uint8_t *p = (uint8_t *)sm_heap_calloc_tag(R, 32u, 4u, SM_TAG_BUFFER);
    ASSERT(p != NULL);
    for (int i = 0; i < 128; i++)
        ASSERT_EQ(0u, p[i]);
    sm_heap_free(R, p);
    PASS();
}

TEST heap_strdup_roundtrip(void)
{
    char *s = sm_heap_strdup(R, "memento mori");
    ASSERT(s != NULL);
    ASSERT_STR_EQ("memento mori", s);
    sm_heap_free(R, s);
    PASS();
}

TEST world_arena_bump_and_accounting(void)
{
    sm_alloc_stats_t before, after;
    sm_alloc_stats(R, &before);
    void *a = sm_world_alloc(R, 4096);
    char *s = sm_world_strdup(R, "arena string");
    ASSERT(a != NULL && s != NULL);
    ASSERT_STR_EQ("arena string", s);
    sm_alloc_stats(R, &after);
    ASSERT(after.world_used > before.world_used);
    PASS();
}

TEST world_alloc_aligned(void)
{
    void *p = sm_world_alloc_aligned(R, 200, 64);
    ASSERT(p != NULL);
    ASSERT_EQ(0u, (unsigned)((uintptr_t)p % 64u));
    PASS();
}

TEST frame_reset_recycles(void)
{
    void *a = sm_frame_alloc(R, 1024);
    void *b = sm_frame_alloc(R, 1024);
    ASSERT(a != NULL && b != NULL && a != b);
    sm_region_frame_reset(R);
    /* arena storage is reused after reset; no leak, no crash */
    void *c = sm_frame_alloc(R, 1024);
    ASSERT(c != NULL);
    PASS();
}

TEST alloc_free_storm_accounts_to_zero(void)
{
    /* mixed-size storm: every block freed, accounting returns to zero */
    void *ptrs[256];
    for (int round = 0; round < 4; round++) {
        for (int i = 0; i < 256; i++) {
            ptrs[i] = sm_heap_alloc_tag(R, (size_t)(i * 37 % 2048 + 1),
                                        SM_TAG_GENERIC);
            ASSERT(ptrs[i] != NULL);
            ASSERT_EQ(0u, (unsigned)((uintptr_t)ptrs[i] % SM_HEAP_ALIGN));
        }
        /* free in shuffled order */
        for (int i = 0; i < 256; i++) {
            int j = (i * 131 + round * 17) % 256;
            sm_heap_free(R, ptrs[j]);
            ptrs[j] = NULL;
        }
        for (int i = 0; i < 256; i++)
            sm_heap_free(R, ptrs[i]);
    }
    sm_alloc_stats_t st;
    sm_alloc_stats(R, &st);
    ASSERT_EQ(0u, (unsigned)st.heap_live);
    PASS();
}

TEST null_free_is_noop(void)
{
    sm_heap_free(R, NULL);
    PASS();
}

SUITE(alloc_suite)
{
    RUN_TEST(heap_block_is_64_aligned_and_headered);
    RUN_TEST(calloc_overflow_is_caught);
    RUN_TEST(calloc_zeroes);
    RUN_TEST(heap_strdup_roundtrip);
    RUN_TEST(world_arena_bump_and_accounting);
    RUN_TEST(world_alloc_aligned);
    RUN_TEST(frame_reset_recycles);
    RUN_TEST(alloc_free_storm_accounts_to_zero);
    RUN_TEST(null_free_is_noop);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    R = sm_region_create(1u << 16, 1u << 12);
    RUN_SUITE(alloc_suite);
    sm_region_destroy(R);
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
