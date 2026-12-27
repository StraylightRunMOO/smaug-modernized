/*
 * sm_alloc.c - Memento-backed allocator layer (implementation)
 *
 * See sm_alloc.h for the model. Notes:
 *  - memento.h is header-only behind MEMENTO_IMPLEMENTATION; exactly one
 *    translation unit in the tree defines it (this one).
 *  - Heap allocations use the calling thread heap; frees route to the
 *    recorded allocating owner. Arenas require serialized owner access.
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define MEMENTO_IMPLEMENTATION
#include "sm_alloc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* System                                                              */
/* ------------------------------------------------------------------ */

bool sm_alloc_system_init(void)
{
    return memento_init();
}

void sm_alloc_system_shutdown(void)
{
    memento_shutdown();
}

/* ------------------------------------------------------------------ */
/* Region bundle                                                       */
/* ------------------------------------------------------------------ */

sm_region_t *sm_region_create(size_t world_hint, size_t frame_hint)
{
    /* The bundle struct itself comes from calloc: memento thread heaps are
     * per-thread, and an instance may outlive the thread that created it. */
    sm_region_t *r = (sm_region_t *)calloc(1, sizeof(*r));
    if (!r)
        return NULL;

    atomic_init(&r->world_bytes,0);
    atomic_init(&r->heap_live,0);
    atomic_init(&r->heap_peak,0);
    atomic_init(&r->heap_allocs,0);
    r->heap  = memento_thread_heap_get();
    if (!r->heap) { free(r); return NULL; }
    r->world = memento_arena_create(world_hint, r->heap);
    r->frame = memento_arena_create(frame_hint, r->heap);
    if (!r->heap || !r->world || !r->frame) {
        sm_region_destroy(r);
        return NULL;
    }
    return r;
}

void sm_region_destroy(sm_region_t *r)
{
    if (!r)
        return;
    if (r->world)
        memento_arena_destroy(r->world);
    if (r->frame)
        memento_arena_destroy(r->frame);
    free(r);
}

void sm_region_frame_reset(sm_region_t *r)
{
    if (r && r->frame)
        memento_arena_reset(r->frame);
}

/* ------------------------------------------------------------------ */
/* Arena allocation                                                    */
/* ------------------------------------------------------------------ */

void *sm_world_alloc(sm_region_t *r, size_t size)
{
    return memento_arena_alloc(r->world, size, 16);
}

void *sm_world_alloc_aligned(sm_region_t *r, size_t size, size_t alignment)
{
    return memento_arena_alloc(r->world, size, alignment);
}

char *sm_world_strdup(sm_region_t *r, const char *s)
{
    size_t len;
    char *copy;

    if (!s)
        return NULL;
    len = strlen(s) + 1;
    copy = (char *)sm_world_alloc(r, len);
    if (copy)
        memcpy(copy, s, len);
    return copy;
}

void *sm_frame_alloc(sm_region_t *r, size_t size)
{
    return memento_arena_alloc(r->frame, size, 16);
}

/* ------------------------------------------------------------------ */
/* Heap allocation                                                     */
/* ------------------------------------------------------------------ */

bool sm_size_mul_overflow(size_t a, size_t b, size_t *out)
{
    if (a != 0 && b > SIZE_MAX / a)
        return true;
    *out = a * b;
    return false;
}

void *sm_heap_alloc_tag(sm_region_t *r, size_t size, uint64_t tag)
{
    sm_heap_hdr_t *hdr;
    uintptr_t payload;
    uint8_t *raw;
    size_t total;
    memento_thread_heap_t *owner = memento_thread_heap_get();

    if (!owner || !r || size > UINT32_MAX || size > SIZE_MAX - sizeof(sm_heap_hdr_t) - (SM_HEAP_ALIGN - 1u))
        return NULL;

    /* over-allocate: header + worst-case alignment padding */
    total = size + sizeof(sm_heap_hdr_t) + (SM_HEAP_ALIGN - 1u);
    raw = (uint8_t *)memento_thread_heap_alloc(owner, total);
    if (!raw)
        return NULL;

    payload = ((uintptr_t)raw + sizeof(sm_heap_hdr_t) + (SM_HEAP_ALIGN - 1u))
              & ~(uintptr_t)(SM_HEAP_ALIGN - 1u);
    hdr = (sm_heap_hdr_t *)(payload - sizeof(sm_heap_hdr_t));

    hdr->owner = owner;
    hdr->magic = SM_HEAP_MAGIC;
    hdr->size  = (uint32_t)size;
    hdr->raw   = raw;
    hdr->total = total;
    hdr->tag   = tag;

    uint64_t live = atomic_fetch_add(&r->heap_live, size) + size;
    uint64_t peak = atomic_load(&r->heap_peak);
    while (live > peak && !atomic_compare_exchange_weak(&r->heap_peak, &peak, live)) {}
    r->heap_allocs++;

    return (void *)payload;
}

void *sm_heap_calloc_tag(sm_region_t *r, size_t count, size_t size, uint64_t tag)
{
    size_t total;
    void *p;

    if (sm_size_mul_overflow(count, size, &total))
        return NULL;
    p = sm_heap_alloc_tag(r, total, tag);
    if (p)
        memset(p, 0, total);
    return p;
}

char *sm_heap_strdup_tag(sm_region_t *r, const char *s, uint64_t tag)
{
    size_t len;
    char *copy;

    if (!s)
        return NULL;
    len = strlen(s) + 1;
    copy = (char *)sm_heap_alloc_tag(r, len, tag);
    if (copy)
        memcpy(copy, s, len);
    return copy;
}

/* Contract: ptr must be NULL or a live sm_heap_alloc/calloc/strdup
 * pointer. Probing a header in front of a *foreign* pointer is UB (the
 * bytes may be unmapped or an ASan redzone), so there is deliberately no
 * fallback path here - same contract as sized delete / jemalloc sdallocx.
 * A magic mismatch means the caller broke the contract: say so and die. */
void sm_heap_free(sm_region_t *r, void *ptr)
{
    sm_heap_hdr_t *hdr;

    if (!ptr)
        return;
    hdr = (sm_heap_hdr_t *)((uintptr_t)ptr - sizeof(sm_heap_hdr_t));
    if (hdr->magic != SM_HEAP_MAGIC) {
        fprintf(stderr,
                "sm_heap_free: %p was not allocated by sm_heap "
                "(bad magic 0x%08x) - allocator contract violation\n",
                ptr, hdr->magic);
        abort();
    }
    r->heap_live -= hdr->size;
    memento_thread_heap_free(hdr->owner, hdr->raw, hdr->total);
}

/* ------------------------------------------------------------------ */
/* Stats                                                               */
/* ------------------------------------------------------------------ */

void sm_alloc_stats(const sm_region_t *r, sm_alloc_stats_t *out)
{
    out->world_used     = memento_arena_used(r->world);
    out->world_capacity = memento_arena_capacity(r->world);
    out->heap_live      = r->heap_live;
    out->heap_peak      = r->heap_peak;
    out->heap_allocs    = r->heap_allocs;
}
