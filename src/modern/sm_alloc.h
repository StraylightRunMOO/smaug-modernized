/*
 * sm_alloc.h - Memento-backed allocator layer for SMAUG
 *
 * Two-tier model per MUD instance:
 *   - Region arena (memento_arena_t): all world/persistent data loaded at
 *     boot. Bump-allocated, freed in one shot at teardown. This is what
 *     drops peak RSS: no per-object headers, no fragmentation, and libdiku
 *     already parses straight into a memento arena.
 *   - Thread heap (memento_thread_heap_t): individually freed runtime
 *     objects (descriptors, buffers, char data). Because memento's heap
 *     free() requires the allocation size, heap blocks carry an owner-recording
 *     header. Allocations use the calling thread heap, record that owner for
 *     cross-thread frees, and update atomic per-region accounting.
 *
 * Legacy interposition: SMAUG's alloc_mem()/alloc_perm()/dispose()/str_dup()
 * are routed here by macros in sm_legacy_glue.h, so the 190k-line legacy
 * tree keeps compiling while all memory flows through memento.
 *
 * Build standard: C11 (suspenders.h hard-requires C11; see README).
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror -fsanitize=address,undefined
 */
#ifndef SM_ALLOC_H
#define SM_ALLOC_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>

#include <memento.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Instance arena bundle                                               */
/* ------------------------------------------------------------------ */

/* One sm_region_t per MUD instance. "world" holds boot data (areas,
 * helps, socials...). "frame" is reset once per game pulse and is the
 * right home for per-tick temporaries (big win vs malloc/free churn). */
typedef struct sm_region_t {
    memento_arena_t       *world;      /* lives until instance teardown */
    memento_arena_t       *frame;      /* reset each pulse              */
    memento_thread_heap_t *heap;       /* thread-local caching heap     */

    /* Concurrent heap accounting; arenas remain single-owner. */
    _Atomic uint64_t world_bytes;              /* bump high-water               */
    _Atomic uint64_t heap_live;                /* live bytes on heap            */
    _Atomic uint64_t heap_peak;                /* peak live bytes               */
    _Atomic uint64_t heap_allocs;              /* cumulative heap allocations   */
} sm_region_t;

/* Heap blocks carry an owner-recording header immediately before the payload,
 * and every payload is 64-byte aligned. The alignment matters: vendored
 * synchronization primitives (suspenders_mutex_t et al.) require
 * cache-line (64B) alignment, and cache-line separation also keeps
 * per-connection hot data off shared lines. The header records the raw
 * memento pointer + total size so free stays single-path. */
#define SM_HEAP_MAGIC UINT32_C(0x5AFECAFE)
#define SM_HEAP_ALIGN 64u
typedef struct sm_heap_hdr_t {
    uint32_t magic;
    uint32_t size;        /* payload size in bytes (4 GiB max object)   */
    memento_thread_heap_t *owner; /* allocating thread heap, required at free */
    void    *raw;         /* original memento allocation base           */
    uint64_t total;       /* total memento allocation size              */
    uint64_t tag;         /* SM_TAG_* class for stats/debug             */
} sm_heap_hdr_t;

/* Allocation class tags (for leak hunting / per-subsystem accounting) */
#define SM_TAG_GENERIC    UINT64_C(0)
#define SM_TAG_STRING     UINT64_C(1)
#define SM_TAG_DESCRIPTOR UINT64_C(2)
#define SM_TAG_CHAR       UINT64_C(3)
#define SM_TAG_OBJ        UINT64_C(4)
#define SM_TAG_BUFFER     UINT64_C(5)

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

/* Process-wide init/teardown (memento_init/shutdown wrappers).
 * Call once from main() before any instance is created. */
bool sm_alloc_system_init(void);
void sm_alloc_system_shutdown(void);

/* Create/destroy one instance's region bundle.
 * world_hint / frame_hint are initial arena capacities (grow on demand). */
sm_region_t *sm_region_create(size_t world_hint, size_t frame_hint);
void         sm_region_destroy(sm_region_t *r);

/* Reset the per-frame arena. Call once at the top of every game pulse. */
void sm_region_frame_reset(sm_region_t *r);

/* ------------------------------------------------------------------ */
/* Arena allocation (no individual free)                               */
/* ------------------------------------------------------------------ */

void *sm_world_alloc(sm_region_t *r, size_t size);
void *sm_world_alloc_aligned(sm_region_t *r, size_t size, size_t alignment);
char *sm_world_strdup(sm_region_t *r, const char *s);

/* Frame-arena allocation: valid until next sm_region_frame_reset(). */
void *sm_frame_alloc(sm_region_t *r, size_t size);

/* ------------------------------------------------------------------ */
/* Heap allocation (individual free, memento thread heap underneath)   */
/* ------------------------------------------------------------------ */

void *sm_heap_alloc_tag(sm_region_t *r, size_t size, uint64_t tag);
void *sm_heap_calloc_tag(sm_region_t *r, size_t count, size_t size, uint64_t tag);
char *sm_heap_strdup_tag(sm_region_t *r, const char *s, uint64_t tag);

/* Frees ptr, which MUST be NULL or a live pointer from the sm_heap_*
 * family above (sized-delete-style contract; foreign pointers are a
 * caller bug and abort with a diagnostic). Arena (sm_world_/sm_frame_)
 * pointers must never be passed here. */
void  sm_heap_free(sm_region_t *r, void *ptr);

/* size-overflow-checked multiply for calloc (no UB) */
bool sm_size_mul_overflow(size_t a, size_t b, size_t *out);

/* Typed convenience macros */
#define sm_heap_alloc(r, sz)          sm_heap_alloc_tag((r), (sz), SM_TAG_GENERIC)
#define sm_heap_calloc(r, n, sz)      sm_heap_calloc_tag((r), (n), (sz), SM_TAG_GENERIC)
#define sm_heap_strdup(r, s)          sm_heap_strdup_tag((r), (s), SM_TAG_STRING)
#define sm_heap_new(r, type)          ((type *)sm_heap_alloc_tag((r), sizeof(type), SM_TAG_GENERIC))

/* ------------------------------------------------------------------ */
/* Stats                                                               */
/* ------------------------------------------------------------------ */

typedef struct sm_alloc_stats_t {
    uint64_t world_used;
    uint64_t world_capacity;
    uint64_t heap_live;
    uint64_t heap_peak;
    uint64_t heap_allocs;
} sm_alloc_stats_t;

void sm_alloc_stats(const sm_region_t *r, sm_alloc_stats_t *out);

#ifdef __cplusplus
}
#endif
#endif /* SM_ALLOC_H */
