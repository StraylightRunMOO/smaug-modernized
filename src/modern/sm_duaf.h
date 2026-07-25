/*
 * sm_duaf.h - DUAF (Diku Unified Area Format) container I/O
 *
 * DUAF is the compiled/binary form of a diku area. libdiku remains the
 * primary *loader* for legacy text formats (.are, .wld/.mob/.obj/.zon,
 * Merc/ROM/Circle/Smaug variants); DUAF is the persistence and
 * distribution format:
 *
 *      limbo.are  --libdiku-->  area_t  --sm_duaf-->  limbo.duaf
 *      limbo.duaf --sm_duaf-->  area_t  (zero-parse, mmap-friendly)
 *
 * Container v1 layout (all integers little-endian, no struct punning):
 *
 *   off  size  field
 *    0    8    magic: "DUAF\x0D\x0A\x1A\x0A"
 *    8    1    container version (1)
 *    9    1    container flags: bit0 LZ4, bit1 has SCRP section
 *   10    2    section count
 *   12    4    header CRC-32C (bytes 0..11)
 *   16  32*N   section directory:
 *                fourcc[4], u16 version, u16 flags,
 *                u32 offset, u32 stored_size, u32 raw_size, u32 crc32,
 *                u32 reserved0, u32 reserved1
 *   ..   ..    payloads, each 64-byte aligned; a payload is LZ4-compressed
 *              iff (per-section flags bit0) && stored_size < raw_size
 *
 * Sections (v1): AREA (fixed record), STRT (interned string table),
 * ROOM/MOBS/OBJS (typed records, strings by id), RSET/SHOP/SPCL/HELP/XTRA
 * (raw line tables, faithful roundtrip of libdiku's raw arrays), SCRP
 * (language-tagged script sources for the embedded Lua VM).
 *
 * Design rules: bounds-checked everywhere, fuzzable, no endian or
 * alignment assumptions, CRC-32C per section, constant-time rejects for
 * truncated input. Reader allocates exclusively from a memento arena so a
 * bad/crafted file costs at most arena bytes and zero leaks.
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 *              -fsanitize=address,undefined
 */
#ifndef SM_DUAF_H
#define SM_DUAF_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <diku.h>          /* libdiku: area_t, room_t, mobile_t, item_t */
#include "sm_alloc.h"      /* sm_region_t (memento arenas)              */

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Public constants                                                    */
/* ------------------------------------------------------------------ */

#define SM_DUAF_MAGIC              "DUAF\x0D\x0A\x1A\x0A"
#define SM_DUAF_CONTAINER_VERSION  1u
#define SM_DUAF_SECTION_VERSION    1u

#define SM_DUAF_FLAG_LZ4      0x01u
#define SM_DUAF_FLAG_SCRIPTS  0x02u

#define SM_DUAF_MAX_SECTIONS   16u
#define SM_DUAF_MAX_STRINGS    (UINT32_C(1) << 22)   /* 4M interned max */
#define SM_DUAF_MAX_RECORDS    (UINT32_C(1) << 22)
#define SM_DUAF_MAX_RAWLINE    (UINT32_C(1) << 16)   /* 64 KiB/line cap */

/* ------------------------------------------------------------------ */
/* Error codes                                                         */
/* ------------------------------------------------------------------ */

typedef enum sm_duaf_err_t {
    SM_DUAF_OK = 0,
    SM_DUAF_ERR_IO,            /* open/read/write failed             */
    SM_DUAF_ERR_TRUNCATED,     /* input ends mid-structure           */
    SM_DUAF_ERR_BADMAGIC,      /* not a DUAF container               */
    SM_DUAF_ERR_VERSION,       /* unsupported container/section ver  */
    SM_DUAF_ERR_CRC,           /* header or section CRC mismatch     */
    SM_DUAF_ERR_BOUNDS,        /* directory/payload inconsistency    */
    SM_DUAF_ERR_LIMIT,         /* sanity limit exceeded (fuzz guard) */
    SM_DUAF_ERR_LZ4,           /* decompressor failure               */
    SM_DUAF_ERR_NOMEM,         /* arena/heap exhaustion              */
    SM_DUAF_ERR_BADARG
} sm_duaf_err_t;

const char *sm_duaf_strerror(sm_duaf_err_t err);

/* ------------------------------------------------------------------ */
/* Scripts (SCRP sidecar; area_t has no script storage)                */
/* ------------------------------------------------------------------ */

#define SM_DUAF_LANG_LUA 1u

typedef struct sm_duaf_script_t {
    char    *name;      /* arena-owned */
    uint8_t  lang;      /* SM_DUAF_LANG_* */
    char    *source;    /* arena-owned, NUL-terminated */
    size_t   source_len;
} sm_duaf_script_t;

typedef struct sm_duaf_scripts_t {
    sm_duaf_script_t *items;   /* arena-owned array */
    uint32_t          count;
} sm_duaf_scripts_t;

/* ------------------------------------------------------------------ */
/* Write                                                               */
/* ------------------------------------------------------------------ */

typedef struct sm_duaf_write_opts_t {
    bool lz4;          /* attempt per-section LZ4 (needs SMAUG_DUAF_LZ4) */
    bool keep_raw;     /* include RSET/SHOP/SPCL/HELP raw sections       */
} sm_duaf_write_opts_t;

/* Serialize area (+optional scripts) into a freshly heap-allocated image.
 * *out must be released with sm_duaf_free_image(). */
sm_duaf_err_t sm_duaf_write_mem(sm_region_t *region,
                                const area_t *area,
                                const sm_duaf_scripts_t *scripts,
                                const sm_duaf_write_opts_t *opts,
                                uint8_t **out, size_t *out_len);

sm_duaf_err_t sm_duaf_write_file(sm_region_t *region,
                                 const area_t *area,
                                 const sm_duaf_scripts_t *scripts,
                                 const sm_duaf_write_opts_t *opts,
                                 const char *path);

void sm_duaf_free_image(sm_region_t *region, uint8_t *img);

/* ------------------------------------------------------------------ */
/* Read                                                                */
/* ------------------------------------------------------------------ */

/* Decode a DUAF image. All output objects (area, strings, scripts) are
 * allocated from region->world; *area_out owns its array storage in the
 * same arena. scripts_out may be NULL if the caller ignores SCRP. */
sm_duaf_err_t sm_duaf_read_mem(sm_region_t *region,
                               const uint8_t *img, size_t img_len,
                               area_t **area_out,
                               sm_duaf_scripts_t *scripts_out);

sm_duaf_err_t sm_duaf_read_file(sm_region_t *region,
                                const char *path,
                                area_t **area_out,
                                sm_duaf_scripts_t *scripts_out);

/* Cheap probe: magic+version+crc of header only (for area.lst scanning). */
bool sm_duaf_probe(const uint8_t *img, size_t img_len);

#ifdef __cplusplus
}
#endif
#endif /* SM_DUAF_H */
