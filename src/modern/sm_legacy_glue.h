/*
 * sm_legacy_glue.h - interposition layer for the legacy SMAUG tree
 *
 * The ~190k-line legacy codebase allocates through a handful of macros
 * and functions (alloc_mem/alloc_perm/dispose/str_dup/str_free). This
 * header re-routes all of them onto the memento-backed sm_alloc layer,
 * so legacy modules keep compiling unmodified while every byte flows
 * through the instance's arenas/heap:
 *
 *   alloc_mem(n)   -> zeroed heap block (individually freed)
 *   alloc_perm(n)  -> WORLD ARENA bump allocation. Legacy "perm" blocks
 *                     are never individually freed anyway; the arena
 *                     makes that explicit, removes per-object headers,
 *                     and is the single biggest peak-RSS win.
 *   dispose(p,n)   -> heap free (size argument discarded; sm_heap
 *                     blocks carry their own header). Only valid for
 *                     alloc_mem blocks - matching legacy semantics,
 *                     where alloc_perm blocks are never disposed.
 *   str_dup/str_free -> heap string
 *
 * Usage: define SM_LEGACY_GLUE_REGION once (or assign sm_legacy_region
 * directly) before including legacy headers, e.g. in db.c:
 *
 *      sm_region_t *sm_legacy_region;            // in exactly one TU
 *      #include "sm_legacy_glue.h"               // after smaug.h decls
 *
 * Caveats:
 *   - Include AFTER the legacy prototypes; the macros then rewrite all
 *     subsequent call sites. Legacy .c files that *define* alloc_mem
 *     (db.c) must have those definitions removed/disabled.
 *   - STRALLOC/STRFREE (SMAUG's shared-string refcounting) map onto
 *     str_dup/str_free: slightly more copies, zero use-after-free risk.
 *   - The legacy tree is NOT part of the default build; this header is
 *     the migration bridge documented in docs/INTEGRATION.md.
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef SM_LEGACY_GLUE_H
#define SM_LEGACY_GLUE_H

#include "sm_alloc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The instance region legacy code allocates from. Owned by main/db. */
extern sm_region_t *sm_legacy_region;

#undef alloc_mem
#undef alloc_perm
#undef dispose
#undef str_dup
#undef str_free
#undef STRALLOC
#undef STRFREE

#define alloc_mem(sz) \
    sm_heap_calloc_tag(sm_legacy_region, 1u, (size_t)(sz), SM_TAG_GENERIC)
#define alloc_perm(sz) \
    sm_world_alloc(sm_legacy_region, (size_t)(sz))
#define dispose(ptr, sz) \
    ((void)(sz), sm_heap_free(sm_legacy_region, (ptr)))
#define str_dup(s) \
    sm_heap_strdup_tag(sm_legacy_region, (s), SM_TAG_STRING)
#define str_free(ptr) \
    sm_heap_free(sm_legacy_region, (ptr))
#define STRALLOC(s)   str_dup(s)
#define STRFREE(ptr)  str_free(ptr)

#ifdef __cplusplus
}
#endif
#endif /* SM_LEGACY_GLUE_H */
