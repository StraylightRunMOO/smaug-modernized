/*
 * sm_duaf.c - DUAF container I/O (implementation)
 *
 * Map:
 *   1. CRC-32C (Castagnoli, table-driven)
 *   2. Little-endian encode helpers + growable byte vector
 *   3. String interner (content-keyed, FNV-1a, open addressing)
 *   4. Section writers
 *   5. Container assembly + public write API
 *   6. Bounds-checked cursor + section readers
 *   7. Public read API + probe + file I/O
 */
#include "sm_duaf.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#if defined(SMAUG_DUAF_LZ4)
    #include <lz4.h>
#endif

/* ================================================================== */
/* 1. CRC-32C                                                          */
/* ================================================================== */

static uint32_t s_crc32c_table[256];
static bool     s_crc32c_ready = false;

static void crc32c_init(void)
{
    uint32_t i, k, crc;

    if (s_crc32c_ready)
        return;
    for (i = 0; i < 256; i++) {
        crc = i;
        for (k = 0; k < 8; k++)
            crc = (crc & 1u) ? (crc >> 1) ^ UINT32_C(0x82F63B78) : (crc >> 1);
        s_crc32c_table[i] = crc;
    }
    s_crc32c_ready = true;
}

static uint32_t crc32c_update(uint32_t crc, const uint8_t *data, size_t len)
{
    size_t i;

    crc32c_init();
    crc = ~crc;
    for (i = 0; i < len; i++)
        crc = s_crc32c_table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

/* ================================================================== */
/* 2. LE encode helpers + byte vector                                  */
/* ================================================================== */

static void put_u32le(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v);
    dst[1] = (uint8_t)(v >> 8);
    dst[2] = (uint8_t)(v >> 16);
    dst[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32le(const uint8_t *src)
{
    return (uint32_t)src[0]
         | ((uint32_t)src[1] << 8)
         | ((uint32_t)src[2] << 16)
         | ((uint32_t)src[3] << 24);
}

static void put_u16le(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v);
    dst[1] = (uint8_t)(v >> 8);
}

static uint16_t get_u16le(const uint8_t *src)
{
    return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

typedef struct dvec_t {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
    bool     oom;
} dvec_t;

static void dvec_init(dvec_t *v)
{
    v->buf = NULL;
    v->len = 0;
    v->cap = 0;
    v->oom = false;
}

static void dvec_free(dvec_t *v)
{
    free(v->buf);
    dvec_init(v);
}

static bool dvec_reserve(dvec_t *v, size_t extra)
{
    size_t need, cap;
    uint8_t *nb;

    if (v->oom)
        return false;
    if (extra > SIZE_MAX - v->len) {
        v->oom = true;
        return false;
    }
    need = v->len + extra;
    if (need <= v->cap)
        return true;
    cap = v->cap ? v->cap : 4096;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    nb = (uint8_t *)realloc(v->buf, cap);
    if (!nb) {
        v->oom = true;
        return false;
    }
    v->buf = nb;
    v->cap = cap;
    return true;
}

static void dvec_raw(dvec_t *v, const void *src, size_t n)
{
    if (!dvec_reserve(v, n))
        return;
    memcpy(v->buf + v->len, src, n);
    v->len += n;
}

static void dvec_u8(dvec_t *v, uint8_t x)  { dvec_raw(v, &x, 1); }

static void dvec_u16(dvec_t *v, uint16_t x)
{
    uint8_t b[2];
    put_u16le(b, x);
    dvec_raw(v, b, sizeof b);
}

static void dvec_u32(dvec_t *v, uint32_t x)
{
    uint8_t b[4];
    put_u32le(b, x);
    dvec_raw(v, b, sizeof b);
}

static void dvec_u64(dvec_t *v, uint64_t x)
{
    dvec_u32(v, (uint32_t)x);
    dvec_u32(v, (uint32_t)(x >> 32));
}

/* pad to 4-byte boundary inside a section payload */
static void dvec_pad4(dvec_t *v)
{
    static const uint8_t zeros[4] = { 0, 0, 0, 0 };
    size_t pad = (4u - (v->len & 3u)) & 3u;
    if (pad)
        dvec_raw(v, zeros, pad);
}

/* ================================================================== */
/* 3. String interner                                                  */
/* ================================================================== */

/* Content-keyed: identical strings across rooms/mobs/objs share one id.
 * FNV-1a over bytes, open addressing, power-of-two table. Transient to
 * the writer; entries own malloc'd copies released at destroy. */

typedef struct sintern_slot_t {
    uint32_t hash;
    uint32_t id;        /* UINT32_MAX = empty */
    uint32_t len;
    char    *bytes;
} sintern_slot_t;

typedef struct sintern_t {
    sintern_slot_t *slots;
    uint32_t        cap;        /* power of two */
    uint32_t        count;
    bool            oom;
} sintern_t;

static uint32_t fnv1a(const char *s, size_t len)
{
    uint32_t h = UINT32_C(2166136261);
    size_t i;

    for (i = 0; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= UINT32_C(16777619);
    }
    return h;
}

static bool sintern_init(sintern_t *t)
{
    uint32_t i;

    t->cap = 1024;
    t->count = 0;
    t->oom = false;
    t->slots = (sintern_slot_t *)calloc(t->cap, sizeof(*t->slots));
    if (!t->slots)
        return false;
    for (i = 0; i < t->cap; i++)
        t->slots[i].id = UINT32_MAX;
    return true;
}

static void sintern_destroy(sintern_t *t)
{
    uint32_t i;

    if (!t->slots)
        return;
    for (i = 0; i < t->cap; i++)
        if (t->slots[i].id != UINT32_MAX)
            free(t->slots[i].bytes);
    free(t->slots);
    t->slots = NULL;
}

static bool sintern_grow(sintern_t *t)
{
    sintern_slot_t *old = t->slots;
    uint32_t old_cap = t->cap, i;

    t->cap *= 2;
    t->slots = (sintern_slot_t *)calloc(t->cap, sizeof(*t->slots));
    if (!t->slots) {
        t->slots = old;
        t->cap = old_cap;
        return false;
    }
    for (i = 0; i < t->cap; i++)
        t->slots[i].id = UINT32_MAX;

    t->count = 0;
    for (i = 0; i < old_cap; i++) {
        if (old[i].id != UINT32_MAX) {
            uint32_t mask = t->cap - 1, j = old[i].hash & mask;
            while (t->slots[j].id != UINT32_MAX)
                j = (j + 1) & mask;
            t->slots[j] = old[i];
            t->count++;
        }
    }
    free(old);
    return true;
}

/* Insert (or find) a string; returns id, or UINT32_MAX on OOM/limit. */
static uint32_t sintern_put(sintern_t *t, const char *s, size_t len)
{
    uint32_t h, mask, i;

    if (!s)
        s = "";
    if (len == 0)
        len = strlen(s);
    if (len > SM_DUAF_MAX_RAWLINE * 64u) {   /* absurd string; refuse */
        t->oom = true;
        return UINT32_MAX;
    }
    if (t->count >= SM_DUAF_MAX_STRINGS) {
        t->oom = true;
        return UINT32_MAX;
    }
    if ((t->count + 1) * 4 >= t->cap * 3)    /* 75% load factor */
        if (!sintern_grow(t)) {
            t->oom = true;
            return UINT32_MAX;
        }

    h = fnv1a(s, len);
    mask = t->cap - 1;
    i = h & mask;
    for (;;) {
        sintern_slot_t *sl = &t->slots[i];
        if (sl->id == UINT32_MAX) {
            char *copy = (char *)malloc(len + 1);
            if (!copy) {
                t->oom = true;
                return UINT32_MAX;
            }
            memcpy(copy, s, len);
            copy[len] = '\0';
            sl->hash  = h;
            sl->id    = t->count;
            sl->len   = (uint32_t)len;
            sl->bytes = copy;
            t->count++;
            return sl->id;
        }
        if (sl->hash == h && sl->len == len &&
            memcmp(sl->bytes, s, len) == 0)
            return sl->id;
        i = (i + 1) & mask;
    }
}

/* diku_string_t convenience */
static uint32_t sintern_ds(sintern_t *t, const diku_string_t *ds)
{
    if (!ds || !ds->str)
        return sintern_put(t, "", 0);
    return sintern_put(t, ds->str, ds->len ? ds->len : strlen(ds->str));
}

/* ================================================================== */
/* 4. Section writers                                                  */
/* ================================================================== */

typedef struct sec_desc_t {
    char     fourcc[4];
    uint16_t version;
    uint16_t flags;
    dvec_t   payload;
} sec_desc_t;

static void sec_write_string_table(sintern_t *t, dvec_t *out)
{
    uint32_t i;
    sintern_slot_t **by_id;

    dvec_u32(out, t->count);
    by_id = (sintern_slot_t **)calloc(t->count ? t->count : 1,
                                      sizeof(*by_id));
    if (!by_id) {
        out->oom = true;
        return;
    }
    for (i = 0; i < t->cap; i++)
        if (t->slots[i].id != UINT32_MAX)
            by_id[t->slots[i].id] = &t->slots[i];
    for (i = 0; i < t->count; i++) {
        dvec_u32(out, by_id[i]->len);
        dvec_raw(out, by_id[i]->bytes, by_id[i]->len);
        dvec_pad4(out);
    }
    free(by_id);
}

static void sec_write_area(const area_t *a, sintern_t *t, dvec_t *out)
{
    dvec_u32(out, sintern_ds(t, &a->name));
    dvec_u32(out, sintern_ds(t, &a->filename));
    dvec_u32(out, sintern_ds(t, &a->builders));
    dvec_u32(out, sintern_ds(t, &a->credits));
    dvec_u32(out, sintern_ds(t, &a->ambient_sound));
    dvec_u32(out, sintern_ds(t, &a->owner));
    dvec_u32(out, sintern_ds(t, &a->reset_msg));
    dvec_u32(out, sintern_ds(t, &a->weather));
    dvec_u32(out, sintern_ds(t, &a->pay_info));
    dvec_u32(out, sintern_ds(t, &a->teleport_info));
    dvec_u32(out, sintern_ds(t, &a->magic_info));

    dvec_u32(out, (uint32_t)a->low_level);
    dvec_u32(out, (uint32_t)a->high_level);
    dvec_u32(out, (uint32_t)a->low_vnum);
    dvec_u32(out, (uint32_t)a->high_vnum);
    dvec_u32(out, (uint32_t)a->security);
    dvec_u32(out, (uint32_t)a->version);
    dvec_u32(out, (uint32_t)a->reset_interval);
    dvec_u32(out, (uint32_t)a->format);
    dvec_u32(out, (uint32_t)a->room_count);
    dvec_u32(out, (uint32_t)a->mobile_count);
    dvec_u32(out, (uint32_t)a->item_count);
}

static void sec_write_rooms(const area_t *a, sintern_t *t, dvec_t *out)
{
    int i, d, e;
    int count = a->rooms ? a->room_count : 0;

    dvec_u32(out, (uint32_t)count);
    for (i = 0; i < count; i++) {
        const room_t *r = &a->rooms[i];
        uint32_t mask = 0;

        for (d = 0; d < DIKU_MAX_EXITS; d++)
            if (r->exits[d])
                mask |= (UINT32_C(1) << d);

        dvec_u32(out, (uint32_t)r->vnum);
        dvec_u32(out, sintern_ds(t, &r->name));
        dvec_u32(out, sintern_ds(t, &r->desc));
        dvec_u32(out, (uint32_t)r->flags);
        dvec_u32(out, (uint32_t)r->sector);
        dvec_u32(out, (uint32_t)r->coord.x);
        dvec_u32(out, (uint32_t)r->coord.y);
        dvec_u32(out, (uint32_t)r->coord.z);
        dvec_u32(out, r->coord_assigned ? 1u : 0u);
        {
            int edc = r->extra_descs ? r->extra_desc_count : 0;
            dvec_u32(out, (uint32_t)edc);
            dvec_u32(out, mask);

            for (e = 0; e < edc; e++) {
                dvec_u32(out, sintern_ds(t, &r->extra_descs[e].keywords));
                dvec_u32(out, sintern_ds(t, &r->extra_descs[e].desc));
            }
        }
        for (d = 0; d < DIKU_MAX_EXITS; d++) {
            const exit_t *x = r->exits[d];
            if (!x)
                continue;
            dvec_u32(out, (uint32_t)x->to_vnum);
            dvec_u32(out, (uint32_t)x->flags);
            dvec_u32(out, (uint32_t)x->key_vnum);
            dvec_u32(out, sintern_ds(t, &x->desc));
            dvec_u32(out, sintern_ds(t, &x->keywords));
        }
    }
}

static void sec_write_mobiles(const area_t *a, sintern_t *t, dvec_t *out)
{
    int i, j;
    int count = a->mobiles ? a->mobile_count : 0;

    dvec_u32(out, (uint32_t)count);
    for (i = 0; i < count; i++) {
        const mobile_t *m = &a->mobiles[i];

        dvec_u32(out, (uint32_t)m->vnum);
        dvec_u32(out, sintern_ds(t, &m->name));
        dvec_u32(out, sintern_ds(t, &m->short_desc));
        dvec_u32(out, sintern_ds(t, &m->long_desc));
        dvec_u32(out, sintern_ds(t, &m->description));
        dvec_u32(out, (uint32_t)m->level);
        dvec_u32(out, (uint32_t)m->alignment);
        dvec_u32(out, (uint32_t)m->sex);
        dvec_u32(out, (uint32_t)m->race);
        dvec_u32(out, m->act_flags);
        dvec_u32(out, m->aff_flags);
        dvec_u32(out, m->off_flags);
        dvec_u32(out, m->imm_flags);
        dvec_u32(out, m->res_flags);
        dvec_u32(out, m->vuln_flags);
        dvec_u32(out, (uint32_t)m->hitroll);
        dvec_u32(out, (uint32_t)m->damroll);
        for (j = 0; j < 4; j++) dvec_u32(out, (uint32_t)m->ac[j]);
        for (j = 0; j < 3; j++) dvec_u32(out, (uint32_t)m->hit[j]);
        for (j = 0; j < 3; j++) dvec_u32(out, (uint32_t)m->mana[j]);
        for (j = 0; j < 3; j++) dvec_u32(out, (uint32_t)m->damage[j]);
        dvec_u32(out, (uint32_t)m->start_pos);
        dvec_u32(out, (uint32_t)m->default_pos);
        dvec_u64(out, (uint64_t)m->gold);
        dvec_u64(out, (uint64_t)m->silver);
        dvec_u32(out, (uint32_t)m->form);
        dvec_u32(out, (uint32_t)m->parts);
        dvec_u32(out, (uint32_t)m->size);
        dvec_u32(out, sintern_ds(t, &m->material));

        {
            int xc = m->extra_lines ? m->extra_count : 0;
            dvec_u32(out, (uint32_t)xc);
            for (j = 0; j < xc; j++)
                dvec_u32(out, sintern_put(t, m->extra_lines[j], 0));
        }

        {
            int ic = m->inventory ? m->inventory_count : 0;
            dvec_u32(out, (uint32_t)ic);
            for (j = 0; j < ic; j++) {
                /* intra-area item references persist as item vnums */
                int ivnum = m->inventory[j].item
                                ? m->inventory[j].item->vnum : -1;
                dvec_u32(out, (uint32_t)ivnum);
                dvec_u32(out, (uint32_t)m->inventory[j].wear_loc);
            }
        }
    }
}

static void sec_write_items(const area_t *a, sintern_t *t, dvec_t *out)
{
    int i, j;
    int count = a->items ? a->item_count : 0;

    dvec_u32(out, (uint32_t)count);
    for (i = 0; i < count; i++) {
        const item_t *it = &a->items[i];

        dvec_u32(out, (uint32_t)it->vnum);
        dvec_u32(out, sintern_ds(t, &it->name));
        dvec_u32(out, sintern_ds(t, &it->short_desc));
        dvec_u32(out, sintern_ds(t, &it->long_desc));
        dvec_u32(out, sintern_ds(t, &it->description));
        dvec_u32(out, (uint32_t)it->type);
        for (j = 0; j < 5; j++) dvec_u32(out, (uint32_t)it->value[j]);
        dvec_u32(out, (uint32_t)it->weight);
        dvec_u32(out, (uint32_t)it->cost);
        dvec_u32(out, (uint32_t)it->level);
        dvec_u32(out, it->extra_flags);
        dvec_u32(out, it->wear_flags);
        dvec_u32(out, sintern_ds(t, &it->material));

        {
            int ac = it->affects ? it->affect_count : 0;
            int edc = it->extra_descs ? it->extra_desc_count : 0;
            int xc = it->extra_lines ? it->extra_count : 0;
            dvec_u32(out, (uint32_t)ac);
            for (j = 0; j < ac; j++) {
                dvec_u32(out, (uint32_t)it->affects[j].location);
                dvec_u32(out, (uint32_t)it->affects[j].modifier);
            }
            dvec_u32(out, (uint32_t)edc);
            for (j = 0; j < edc; j++) {
                dvec_u32(out, sintern_ds(t, &it->extra_descs[j].keywords));
                dvec_u32(out, sintern_ds(t, &it->extra_descs[j].desc));
            }
            dvec_u32(out, (uint32_t)xc);
            for (j = 0; j < xc; j++)
                dvec_u32(out, sintern_put(t, it->extra_lines[j], 0));
        }
    }
}

/* raw line sections (RSET/SHOP/SPCL/HELP share this shape).
 * libdiku can report a positive count with a NULL array on exotic
 * inputs; treat that as "no lines" rather than trusting the count. */
static void sec_write_rawlines(char **lines, int count, sintern_t *t, dvec_t *out)
{
    int i;

    if (!lines)
        count = 0;
    dvec_u32(out, (uint32_t)(count > 0 ? count : 0));
    for (i = 0; i < count; i++)
        dvec_u32(out, sintern_put(t, lines[i], 0));
}

static void sec_write_xtra(const area_t *a, sintern_t *t, dvec_t *out)
{
    int i, j;
    int count = a->extra_sections ? a->extra_section_count : 0;

    dvec_u32(out, (uint32_t)count);
    for (i = 0; i < count; i++) {
        char **lines = a->extra_sections[i].lines;
        int lc = lines ? a->extra_sections[i].line_count : 0;
        dvec_u32(out, sintern_ds(t, &a->extra_sections[i].section_name));
        dvec_u32(out, (uint32_t)lc);
        for (j = 0; j < lc; j++)
            dvec_u32(out, sintern_put(t, lines[j], 0));
    }
}

static void sec_write_scripts(const sm_duaf_scripts_t *sc, sintern_t *t, dvec_t *out)
{
    uint32_t i;

    dvec_u32(out, sc ? sc->count : 0u);
    if (!sc)
        return;
    for (i = 0; i < sc->count; i++) {
        const sm_duaf_script_t *s = &sc->items[i];
        dvec_u32(out, sintern_put(t, s->name, 0));
        dvec_u8(out, s->lang);
        dvec_u8(out, 0);              /* script flags, reserved */
        dvec_u16(out, 0);             /* reserved */
        dvec_u32(out, (uint32_t)s->source_len);
        dvec_u32(out, sintern_put(t, s->source, s->source_len));
    }
}

/* ================================================================== */
/* 5. Container assembly + public write API                            */
/* ================================================================== */

static size_t align64_up(size_t x) { return (x + 63u) & ~(size_t)63u; }

static sm_duaf_err_t assemble_container(sm_region_t *region,
                                        sec_desc_t *secs, uint32_t nsec,
                                        bool want_lz4,
                                        uint8_t **out, size_t *out_len)
{
    size_t dir_bytes, data_off, total, off;
    uint8_t *img;
    uint32_t i;
    uint8_t cflags = 0;
    bool any_scripts = false;

    /* optionally compress payloads (only when it wins) */
#if defined(SMAUG_DUAF_LZ4)
    if (want_lz4) {
        for (i = 0; i < nsec; i++) {
            dvec_t *p = &secs[i].payload;
            int bound = LZ4_compressBound((int)p->len);
            uint8_t *dst;
            int got;

            if (p->len < 64 || bound <= 0)
                continue;
            dst = (uint8_t *)malloc((size_t)bound);
            if (!dst)
                return SM_DUAF_ERR_NOMEM;
            got = LZ4_compress_default((const char *)p->buf, (char *)dst,
                                       (int)p->len, bound);
            if (got > 0 && (size_t)got < p->len) {
                free(p->buf);
                p->buf = dst;
                p->len = (size_t)got;
                secs[i].flags |= 0x1u;  /* stored = lz4(raw) */
            } else {
                free(dst);
            }
        }
        cflags |= SM_DUAF_FLAG_LZ4;
    }
#else
    (void)want_lz4;
#endif

    for (i = 0; i < nsec; i++)
        if (memcmp(secs[i].fourcc, "SCRP", 4) == 0)
            any_scripts = true;
    if (any_scripts)
        cflags |= SM_DUAF_FLAG_SCRIPTS;

    dir_bytes = (size_t)nsec * 32u;
    data_off  = align64_up(16u + dir_bytes);

    total = data_off;
    for (i = 0; i < nsec; i++)
        total = align64_up(total) + align64_up(secs[i].payload.len);

    img = (uint8_t *)sm_heap_alloc_tag(region, total, SM_TAG_BUFFER);
    if (!img)
        return SM_DUAF_ERR_NOMEM;
    memset(img, 0, total);

    /* header */
    memcpy(img, SM_DUAF_MAGIC, 8);
    img[8] = (uint8_t)SM_DUAF_CONTAINER_VERSION;
    img[9] = cflags;
    put_u16le(img + 10, (uint16_t)nsec);
    put_u32le(img + 12, crc32c_update(0, img, 12));

    /* directory + payloads (raw_size patched by caller post-LZ4) */
    off = data_off;
    for (i = 0; i < nsec; i++) {
        uint8_t *ent = img + 16u + (size_t)i * 32u;
        dvec_t *p = &secs[i].payload;

        memcpy(ent, secs[i].fourcc, 4);
        put_u16le(ent + 4, secs[i].version);
        put_u16le(ent + 6, secs[i].flags);
        put_u32le(ent + 8,  (uint32_t)off);
        put_u32le(ent + 12, (uint32_t)p->len);          /* stored size */
        put_u32le(ent + 20, crc32c_update(0, p->buf, p->len));
        put_u32le(ent + 24, 0);
        put_u32le(ent + 28, 0);

        memcpy(img + off, p->buf, p->len);
        off = align64_up(off) + align64_up(p->len);
    }

    *out = img;
    *out_len = total;
    return SM_DUAF_OK;
}

sm_duaf_err_t sm_duaf_write_mem(sm_region_t *region,
                                const area_t *area,
                                const sm_duaf_scripts_t *scripts,
                                const sm_duaf_write_opts_t *opts,
                                uint8_t **out, size_t *out_len)
{
    sec_desc_t secs[SM_DUAF_MAX_SECTIONS];
    uint32_t nsec = 0;
    sintern_t intern;
    sm_duaf_err_t rc = SM_DUAF_OK;
    sm_duaf_write_opts_t defopts;
    uint32_t raw_sizes[SM_DUAF_MAX_SECTIONS];
    uint32_t i;

    if (!region || !area || !out || !out_len)
        return SM_DUAF_ERR_BADARG;
    if (!opts) {
        defopts.lz4 = false;
        defopts.keep_raw = true;
        opts = &defopts;
    }
    if (!sintern_init(&intern))
        return SM_DUAF_ERR_NOMEM;

    for (i = 0; i < SM_DUAF_MAX_SECTIONS; i++) {
        dvec_init(&secs[i].payload);
        secs[i].version = (uint16_t)SM_DUAF_SECTION_VERSION;
        secs[i].flags = 0;
    }

    /* snapshot raw payload sizes before any LZ4 shrink */
    memcpy(secs[nsec].fourcc, "AREA", 4);
    sec_write_area(area, &intern, &secs[nsec].payload);
    nsec++;

    if (area->room_count > 0) {
        memcpy(secs[nsec].fourcc, "ROOM", 4);
        sec_write_rooms(area, &intern, &secs[nsec].payload);
        nsec++;
    }
    if (area->mobile_count > 0) {
        memcpy(secs[nsec].fourcc, "MOBS", 4);
        sec_write_mobiles(area, &intern, &secs[nsec].payload);
        nsec++;
    }
    if (area->item_count > 0) {
        memcpy(secs[nsec].fourcc, "OBJS", 4);
        sec_write_items(area, &intern, &secs[nsec].payload);
        nsec++;
    }

    if (opts->keep_raw) {
        if (area->resets_line_count > 0) {
            memcpy(secs[nsec].fourcc, "RSET", 4);
            sec_write_rawlines(area->resets_raw, area->resets_line_count,
                               &intern, &secs[nsec].payload);
            nsec++;
        }
        if (area->shops_line_count > 0) {
            memcpy(secs[nsec].fourcc, "SHOP", 4);
            sec_write_rawlines(area->shops_raw, area->shops_line_count,
                               &intern, &secs[nsec].payload);
            nsec++;
        }
        if (area->specials_line_count > 0) {
            memcpy(secs[nsec].fourcc, "SPCL", 4);
            sec_write_rawlines(area->specials_raw, area->specials_line_count,
                               &intern, &secs[nsec].payload);
            nsec++;
        }
        if (area->helps_line_count > 0) {
            memcpy(secs[nsec].fourcc, "HELP", 4);
            sec_write_rawlines(area->helps_raw, area->helps_line_count,
                               &intern, &secs[nsec].payload);
            nsec++;
        }
    }
    if (area->extra_section_count > 0) {
        memcpy(secs[nsec].fourcc, "XTRA", 4);
        sec_write_xtra(area, &intern, &secs[nsec].payload);
        nsec++;
    }
    if (scripts && scripts->count > 0) {
        memcpy(secs[nsec].fourcc, "SCRP", 4);
        sec_write_scripts(scripts, &intern, &secs[nsec].payload);
        nsec++;
    }

    /* STRT emitted last (all interning complete) */
    memcpy(secs[nsec].fourcc, "STRT", 4);
    sec_write_string_table(&intern, &secs[nsec].payload);
    nsec++;

    if (intern.oom)
        rc = SM_DUAF_ERR_NOMEM;
    for (i = 0; rc == SM_DUAF_OK && i < nsec; i++)
        if (secs[i].payload.oom)
            rc = SM_DUAF_ERR_NOMEM;

    if (rc == SM_DUAF_OK) {
        for (i = 0; i < nsec; i++)
            raw_sizes[i] = (uint32_t)secs[i].payload.len;

        rc = assemble_container(region, secs, nsec, opts->lz4, out, out_len);

        if (rc == SM_DUAF_OK) {
            for (i = 0; i < nsec; i++) {
                uint8_t *ent = *out + 16u + (size_t)i * 32u;
                put_u32le(ent + 16, raw_sizes[i]);
            }
        }
    }

    for (i = 0; i < SM_DUAF_MAX_SECTIONS; i++)
        dvec_free(&secs[i].payload);
    sintern_destroy(&intern);
    return rc;
}

void sm_duaf_free_image(sm_region_t *region, uint8_t *img)
{
    if (region && img)
        sm_heap_free(region, img);
}

sm_duaf_err_t sm_duaf_write_file(sm_region_t *region,
                                 const area_t *area,
                                 const sm_duaf_scripts_t *scripts,
                                 const sm_duaf_write_opts_t *opts,
                                 const char *path)
{
    uint8_t *img = NULL;
    size_t img_len = 0;
    sm_duaf_err_t rc;
    FILE *fp;

    rc = sm_duaf_write_mem(region, area, scripts, opts, &img, &img_len);
    if (rc != SM_DUAF_OK)
        return rc;

    fp = fopen(path, "wb");
    if (!fp) {
        sm_duaf_free_image(region, img);
        return SM_DUAF_ERR_IO;
    }
    if (fwrite(img, 1, img_len, fp) != img_len || fclose(fp) != 0) {
        sm_duaf_free_image(region, img);
        return SM_DUAF_ERR_IO;
    }
    sm_duaf_free_image(region, img);
    return SM_DUAF_OK;
}

/* ================================================================== */
/* 6. Bounds-checked cursor + section readers                          */
/* ================================================================== */

typedef struct dcur_t {
    const uint8_t *p;
    const uint8_t *end;
    bool           err;
} dcur_t;

static void dcur_init(dcur_t *c, const uint8_t *p, size_t len)
{
    c->p = p;
    c->end = p + len;
    c->err = false;
}

static bool dcur_need(dcur_t *c, size_t n)
{
    if (c->err || n > (size_t)(c->end - c->p)) {
        c->err = true;
        return false;
    }
    return true;
}

static uint8_t dcur_u8(dcur_t *c)
{
    if (!dcur_need(c, 1))
        return 0;
    return *c->p++;
}

static uint16_t dcur_u16(dcur_t *c)
{
    uint16_t v;
    if (!dcur_need(c, 2))
        return 0;
    v = get_u16le(c->p);
    c->p += 2;
    return v;
}

static uint32_t dcur_u32(dcur_t *c)
{
    uint32_t v;
    if (!dcur_need(c, 4))
        return 0;
    v = get_u32le(c->p);
    c->p += 4;
    return v;
}

static uint64_t dcur_u64(dcur_t *c)
{
    uint64_t lo = dcur_u32(c);
    uint64_t hi = dcur_u32(c);
    return lo | (hi << 32);
}

/* align cursor up to 4 within the section */
static void dcur_pad4(dcur_t *c, const uint8_t *base)
{
    size_t used = (size_t)(c->p - base);
    size_t pad = (4u - (used & 3u)) & 3u;
    if (!dcur_need(c, pad))
        return;
    c->p += pad;
}

/* ------------------------------------------------------------------ */
/* Interned string materialization (into world arena)                  */
/* ------------------------------------------------------------------ */

typedef struct rstrs_t {
    char    **ptrs;
    uint32_t *lens;
    uint32_t  count;
} rstrs_t;

static void rs_set(diku_string_t *ds, const rstrs_t *t, uint32_t id)
{
    if (id < t->count) {
        ds->str = t->ptrs[id];
        ds->len = t->lens[id];
    } else {
        ds->str = NULL;
        ds->len = 0;
    }
}

static char *rs_cstr(const rstrs_t *t, uint32_t id)
{
    return (id < t->count) ? t->ptrs[id] : NULL;
}

static sm_duaf_err_t read_strt(sm_region_t *region, dcur_t *c, rstrs_t *t)
{
    uint32_t i;
    const uint8_t *base = c->p;

    t->count = dcur_u32(c);
    if (c->err)
        return SM_DUAF_ERR_TRUNCATED;
    if (t->count > SM_DUAF_MAX_STRINGS)
        return SM_DUAF_ERR_LIMIT;

    t->ptrs = (char **)sm_world_alloc(region, (size_t)(t->count + 1) * sizeof(char *));
    t->lens = (uint32_t *)sm_world_alloc(region, (size_t)(t->count + 1) * sizeof(uint32_t));
    if (!t->ptrs || !t->lens)
        return SM_DUAF_ERR_NOMEM;

    for (i = 0; i < t->count; i++) {
        uint32_t len = dcur_u32(c);
        char *copy;
        if (c->err)
            return SM_DUAF_ERR_TRUNCATED;
        if (!dcur_need(c, len))
            return SM_DUAF_ERR_TRUNCATED;
        copy = (char *)sm_world_alloc(region, (size_t)len + 1u);
        if (!copy)
            return SM_DUAF_ERR_NOMEM;
        memcpy(copy, c->p, len);
        copy[len] = '\0';
        c->p += len;
        t->ptrs[i] = copy;
        t->lens[i] = len;
        dcur_pad4(c, base);
        if (c->err)
            return SM_DUAF_ERR_TRUNCATED;
    }
    return SM_DUAF_OK;
}

/* ------------------------------------------------------------------ */
/* AREA                                                                */
/* ------------------------------------------------------------------ */

static sm_duaf_err_t read_area_rec(sm_region_t *region, dcur_t *c,
                                   const rstrs_t *t, area_t *a)
{
    rs_set(&a->name, t, dcur_u32(c));
    rs_set(&a->filename, t, dcur_u32(c));
    rs_set(&a->builders, t, dcur_u32(c));
    rs_set(&a->credits, t, dcur_u32(c));
    rs_set(&a->ambient_sound, t, dcur_u32(c));
    rs_set(&a->owner, t, dcur_u32(c));
    rs_set(&a->reset_msg, t, dcur_u32(c));
    rs_set(&a->weather, t, dcur_u32(c));
    rs_set(&a->pay_info, t, dcur_u32(c));
    rs_set(&a->teleport_info, t, dcur_u32(c));
    rs_set(&a->magic_info, t, dcur_u32(c));

    a->low_level      = (int)dcur_u32(c);
    a->high_level     = (int)dcur_u32(c);
    a->low_vnum       = (int)dcur_u32(c);
    a->high_vnum      = (int)dcur_u32(c);
    a->security       = (int)dcur_u32(c);
    a->version        = (int)dcur_u32(c);
    a->reset_interval = (int)dcur_u32(c);
    a->format         = (diku_format_t)dcur_u32(c);
    (void)dcur_u32(c);   /* counts are authoritative from their sections */
    (void)dcur_u32(c);
    (void)dcur_u32(c);

    if (c->err)
        return SM_DUAF_ERR_TRUNCATED;
    a->arena = region->world;
    return SM_DUAF_OK;
}

/* ------------------------------------------------------------------ */
/* OBJS (decoded before MOBS so inventory links resolve)               */
/* ------------------------------------------------------------------ */

static sm_duaf_err_t read_objs(sm_region_t *region, dcur_t *c,
                               const rstrs_t *t, area_t *a)
{
    uint32_t count, i;
    int j;

    count = dcur_u32(c);
    if (c->err)
        return SM_DUAF_ERR_TRUNCATED;
    if (count > SM_DUAF_MAX_RECORDS)
        return SM_DUAF_ERR_LIMIT;

    a->items = (item_t *)sm_world_alloc_aligned(region,
                 (size_t)count * sizeof(item_t), 64);
    if (count && !a->items)
        return SM_DUAF_ERR_NOMEM;
    if (count)
        memset(a->items, 0, (size_t)count * sizeof(item_t));
    a->item_count = (int)count;

    for (i = 0; i < count; i++) {
        item_t *it = &a->items[i];

        it->vnum = (int)dcur_u32(c);
        rs_set(&it->name, t, dcur_u32(c));
        rs_set(&it->short_desc, t, dcur_u32(c));
        rs_set(&it->long_desc, t, dcur_u32(c));
        rs_set(&it->description, t, dcur_u32(c));
        it->type = (int)dcur_u32(c);
        for (j = 0; j < 5; j++) it->value[j] = (int)dcur_u32(c);
        it->weight = (int)dcur_u32(c);
        it->cost   = (int)dcur_u32(c);
        it->level  = (int)dcur_u32(c);
        it->extra_flags = dcur_u32(c);
        it->wear_flags  = dcur_u32(c);
        rs_set(&it->material, t, dcur_u32(c));

        it->affect_count = (int)dcur_u32(c);
        if ((uint32_t)it->affect_count > SM_DUAF_MAX_RECORDS)
            return SM_DUAF_ERR_LIMIT;
        if (it->affect_count > 0) {
            it->affects = (void *)sm_world_alloc(region,
                (size_t)it->affect_count * sizeof(*it->affects));
            if (!it->affects)
                return SM_DUAF_ERR_NOMEM;
        }
        for (j = 0; j < it->affect_count; j++) {
            it->affects[j].location = (int)dcur_u32(c);
            it->affects[j].modifier = (int)dcur_u32(c);
        }

        it->extra_desc_count = (int)dcur_u32(c);
        if ((uint32_t)it->extra_desc_count > SM_DUAF_MAX_RECORDS)
            return SM_DUAF_ERR_LIMIT;
        if (it->extra_desc_count > 0) {
            it->extra_descs = (void *)sm_world_alloc(region,
                (size_t)it->extra_desc_count * sizeof(*it->extra_descs));
            if (!it->extra_descs)
                return SM_DUAF_ERR_NOMEM;
        }
        for (j = 0; j < it->extra_desc_count; j++) {
            rs_set(&it->extra_descs[j].keywords, t, dcur_u32(c));
            rs_set(&it->extra_descs[j].desc, t, dcur_u32(c));
        }

        it->extra_count = (int)dcur_u32(c);
        if ((uint32_t)it->extra_count > SM_DUAF_MAX_RECORDS)
            return SM_DUAF_ERR_LIMIT;
        if (it->extra_count > 0) {
            it->extra_lines = (char **)sm_world_alloc(region,
                (size_t)it->extra_count * sizeof(char *));
            if (!it->extra_lines)
                return SM_DUAF_ERR_NOMEM;
        }
        for (j = 0; j < it->extra_count; j++)
            it->extra_lines[j] = rs_cstr(t, dcur_u32(c));

        if (c->err)
            return SM_DUAF_ERR_TRUNCATED;
    }
    return SM_DUAF_OK;
}

static item_t *find_item_by_vnum(const area_t *a, int vnum)
{
    int i;
    for (i = 0; i < a->item_count; i++)
        if (a->items[i].vnum == vnum)
            return (item_t *)&a->items[i];
    return NULL;
}

/* ------------------------------------------------------------------ */
/* MOBS                                                                */
/* ------------------------------------------------------------------ */

static sm_duaf_err_t read_mobs(sm_region_t *region, dcur_t *c,
                               const rstrs_t *t, area_t *a)
{
    uint32_t count, i;
    int j;

    count = dcur_u32(c);
    if (c->err)
        return SM_DUAF_ERR_TRUNCATED;
    if (count > SM_DUAF_MAX_RECORDS)
        return SM_DUAF_ERR_LIMIT;

    a->mobiles = (mobile_t *)sm_world_alloc_aligned(region,
                   (size_t)count * sizeof(mobile_t), 64);
    if (count && !a->mobiles)
        return SM_DUAF_ERR_NOMEM;
    if (count)
        memset(a->mobiles, 0, (size_t)count * sizeof(mobile_t));
    a->mobile_count = (int)count;

    for (i = 0; i < count; i++) {
        mobile_t *m = &a->mobiles[i];

        m->vnum = (int)dcur_u32(c);
        rs_set(&m->name, t, dcur_u32(c));
        rs_set(&m->short_desc, t, dcur_u32(c));
        rs_set(&m->long_desc, t, dcur_u32(c));
        rs_set(&m->description, t, dcur_u32(c));
        m->level     = (int)dcur_u32(c);
        m->alignment = (int)dcur_u32(c);
        m->sex       = (int)dcur_u32(c);
        m->race      = (int)dcur_u32(c);
        m->act_flags  = dcur_u32(c);
        m->aff_flags  = dcur_u32(c);
        m->off_flags  = dcur_u32(c);
        m->imm_flags  = dcur_u32(c);
        m->res_flags  = dcur_u32(c);
        m->vuln_flags = dcur_u32(c);
        m->hitroll = (int)dcur_u32(c);
        m->damroll = (int)dcur_u32(c);
        for (j = 0; j < 4; j++) m->ac[j] = (int)dcur_u32(c);
        for (j = 0; j < 3; j++) m->hit[j] = (int)dcur_u32(c);
        for (j = 0; j < 3; j++) m->mana[j] = (int)dcur_u32(c);
        for (j = 0; j < 3; j++) m->damage[j] = (int)dcur_u32(c);
        m->start_pos   = (int)dcur_u32(c);
        m->default_pos = (int)dcur_u32(c);
        m->gold   = (long)dcur_u64(c);
        m->silver = (long)dcur_u64(c);
        m->form  = (int)dcur_u32(c);
        m->parts = (int)dcur_u32(c);
        m->size  = (int)dcur_u32(c);
        rs_set(&m->material, t, dcur_u32(c));

        m->extra_count = (int)dcur_u32(c);
        if ((uint32_t)m->extra_count > SM_DUAF_MAX_RECORDS)
            return SM_DUAF_ERR_LIMIT;
        if (m->extra_count > 0) {
            m->extra_lines = (char **)sm_world_alloc(region,
                (size_t)m->extra_count * sizeof(char *));
            if (!m->extra_lines)
                return SM_DUAF_ERR_NOMEM;
        }
        for (j = 0; j < m->extra_count; j++)
            m->extra_lines[j] = rs_cstr(t, dcur_u32(c));

        m->inventory_count = (int)dcur_u32(c);
        if ((uint32_t)m->inventory_count > SM_DUAF_MAX_RECORDS)
            return SM_DUAF_ERR_LIMIT;
        if (m->inventory_count > 0) {
            m->inventory = (void *)sm_world_alloc(region,
                (size_t)m->inventory_count * sizeof(*m->inventory));
            if (!m->inventory)
                return SM_DUAF_ERR_NOMEM;
        }
        for (j = 0; j < m->inventory_count; j++) {
            int ivnum = (int)dcur_u32(c);
            m->inventory[j].wear_loc = (int)dcur_u32(c);
            m->inventory[j].item = (ivnum >= 0)
                ? find_item_by_vnum(a, ivnum) : NULL;
        }

        if (c->err)
            return SM_DUAF_ERR_TRUNCATED;
    }
    return SM_DUAF_OK;
}

/* ------------------------------------------------------------------ */
/* ROOM                                                                */
/* ------------------------------------------------------------------ */

static sm_duaf_err_t read_rooms(sm_region_t *region, dcur_t *c,
                                const rstrs_t *t, area_t *a)
{
    uint32_t count, i;
    int d, e;

    count = dcur_u32(c);
    if (c->err)
        return SM_DUAF_ERR_TRUNCATED;
    if (count > SM_DUAF_MAX_RECORDS)
        return SM_DUAF_ERR_LIMIT;

    a->rooms = (room_t *)sm_world_alloc_aligned(region,
                 (size_t)count * sizeof(room_t), 64);
    if (count && !a->rooms)
        return SM_DUAF_ERR_NOMEM;
    if (count)
        memset(a->rooms, 0, (size_t)count * sizeof(room_t));
    a->room_count = (int)count;

    for (i = 0; i < count; i++) {
        room_t *r = &a->rooms[i];
        uint32_t mask;

        r->vnum = (int)dcur_u32(c);
        rs_set(&r->name, t, dcur_u32(c));
        rs_set(&r->desc, t, dcur_u32(c));
        r->flags  = (int)dcur_u32(c);
        r->sector = (int)dcur_u32(c);
        r->coord.x = (int)(int32_t)dcur_u32(c);
        r->coord.y = (int)(int32_t)dcur_u32(c);
        r->coord.z = (int)(int32_t)dcur_u32(c);
        r->coord_assigned = (dcur_u32(c) & 1u) != 0u;
        r->extra_desc_count = (int)dcur_u32(c);
        mask = dcur_u32(c);

        if ((uint32_t)r->extra_desc_count > SM_DUAF_MAX_RECORDS)
            return SM_DUAF_ERR_LIMIT;
        if (r->extra_desc_count > 0) {
            r->extra_descs = (void *)sm_world_alloc(region,
                (size_t)r->extra_desc_count * sizeof(*r->extra_descs));
            if (!r->extra_descs)
                return SM_DUAF_ERR_NOMEM;
        }
        for (e = 0; e < r->extra_desc_count; e++) {
            rs_set(&r->extra_descs[e].keywords, t, dcur_u32(c));
            rs_set(&r->extra_descs[e].desc, t, dcur_u32(c));
        }

        for (d = 0; d < DIKU_MAX_EXITS; d++) {
            exit_t *x;
            if (!(mask & (UINT32_C(1) << d)))
                continue;
            x = (exit_t *)sm_world_alloc(region, sizeof(exit_t));
            if (!x)
                return SM_DUAF_ERR_NOMEM;
            memset(x, 0, sizeof(*x));
            x->direction = d;
            x->to_vnum  = (int)(int32_t)dcur_u32(c);
            x->flags    = (int)dcur_u32(c);
            x->key_vnum = (int)(int32_t)dcur_u32(c);
            rs_set(&x->desc, t, dcur_u32(c));
            rs_set(&x->keywords, t, dcur_u32(c));
            r->exits[d] = x;
        }
        if (c->err)
            return SM_DUAF_ERR_TRUNCATED;
    }

    /* rooms_by_vnum + intra-area exit patching */
    if (a->low_vnum <= a->high_vnum && a->low_vnum >= 0 &&
        (uint32_t)(a->high_vnum - a->low_vnum) < (UINT32_C(1) << 20)) {
        uint32_t span = (uint32_t)(a->high_vnum - a->low_vnum) + 1u;
        a->rooms_by_vnum = (room_t **)sm_world_alloc(region,
                             (size_t)span * sizeof(room_t *));
        if (a->rooms_by_vnum) {
            memset(a->rooms_by_vnum, 0, (size_t)span * sizeof(room_t *));
            for (i = 0; i < count; i++) {
                int vn = a->rooms[i].vnum;
                if (vn >= a->low_vnum && vn <= a->high_vnum)
                    a->rooms_by_vnum[vn - a->low_vnum] = &a->rooms[i];
            }
            for (i = 0; i < count; i++) {
                for (d = 0; d < DIKU_MAX_EXITS; d++) {
                    exit_t *x = a->rooms[i].exits[d];
                    if (x && x->to_vnum >= a->low_vnum && x->to_vnum <= a->high_vnum)
                        x->to_room = a->rooms_by_vnum[x->to_vnum - a->low_vnum];
                }
            }
        }
    }
    return SM_DUAF_OK;
}

/* ------------------------------------------------------------------ */
/* raw line sections                                                   */
/* ------------------------------------------------------------------ */

static sm_duaf_err_t read_rawlines(sm_region_t *region, dcur_t *c,
                                   const rstrs_t *t,
                                   char ***lines_out, int *count_out)
{
    uint32_t count, i;
    char **lines;

    count = dcur_u32(c);
    if (c->err)
        return SM_DUAF_ERR_TRUNCATED;
    if (count > SM_DUAF_MAX_RECORDS)
        return SM_DUAF_ERR_LIMIT;

    lines = (char **)sm_world_alloc(region, (size_t)count * sizeof(char *));
    if (count && !lines)
        return SM_DUAF_ERR_NOMEM;
    for (i = 0; i < count; i++)
        lines[i] = rs_cstr(t, dcur_u32(c));
    if (c->err)
        return SM_DUAF_ERR_TRUNCATED;

    *lines_out = lines;
    *count_out = (int)count;
    return SM_DUAF_OK;
}

/* ------------------------------------------------------------------ */
/* XTRA + SCRP                                                         */
/* ------------------------------------------------------------------ */

static sm_duaf_err_t read_xtra(sm_region_t *region, dcur_t *c,
                               const rstrs_t *t, area_t *a)
{
    uint32_t nsec, i;
    int j;

    nsec = dcur_u32(c);
    if (c->err)
        return SM_DUAF_ERR_TRUNCATED;
    if (nsec > 256u)
        return SM_DUAF_ERR_LIMIT;

    a->extra_sections = (void *)sm_world_alloc(region,
                          (size_t)nsec * sizeof(*a->extra_sections));
    if (nsec && !a->extra_sections)
        return SM_DUAF_ERR_NOMEM;
    if (nsec)
        memset(a->extra_sections, 0,
               (size_t)nsec * sizeof(*a->extra_sections));
    a->extra_section_count = (int)nsec;

    for (i = 0; i < nsec; i++) {
        uint32_t nlines;
        rs_set(&a->extra_sections[i].section_name, t, dcur_u32(c));
        nlines = dcur_u32(c);
        if (nlines > SM_DUAF_MAX_RECORDS)
            return SM_DUAF_ERR_LIMIT;
        a->extra_sections[i].line_count = (int)nlines;
        a->extra_sections[i].lines = (char **)sm_world_alloc(region,
                                       (size_t)nlines * sizeof(char *));
        if (nlines && !a->extra_sections[i].lines)
            return SM_DUAF_ERR_NOMEM;
        for (j = 0; j < (int)nlines; j++)
            a->extra_sections[i].lines[j] = rs_cstr(t, dcur_u32(c));
    }
    return c->err ? SM_DUAF_ERR_TRUNCATED : SM_DUAF_OK;
}

static sm_duaf_err_t read_scrp(sm_region_t *region, dcur_t *c,
                               const rstrs_t *t, sm_duaf_scripts_t *out)
{
    uint32_t count, i;

    count = dcur_u32(c);
    if (c->err)
        return SM_DUAF_ERR_TRUNCATED;
    if (count > 4096u)
        return SM_DUAF_ERR_LIMIT;

    out->items = (sm_duaf_script_t *)sm_world_alloc(region,
                   (size_t)count * sizeof(sm_duaf_script_t));
    if (count && !out->items)
        return SM_DUAF_ERR_NOMEM;
    if (count)
        memset(out->items, 0, (size_t)count * sizeof(sm_duaf_script_t));
    out->count = count;

    for (i = 0; i < count; i++) {
        sm_duaf_script_t *s = &out->items[i];
        uint32_t name_sid, slen, src_sid;

        name_sid = dcur_u32(c);
        s->lang  = dcur_u8(c);
        (void)dcur_u8(c);              /* script flags, reserved */
        (void)dcur_u16(c);             /* reserved */
        slen     = dcur_u32(c);
        src_sid  = dcur_u32(c);
        if (c->err)
            return SM_DUAF_ERR_TRUNCATED;
        if (slen > SM_DUAF_MAX_RAWLINE * 1024u)
            return SM_DUAF_ERR_LIMIT;

        s->name       = rs_cstr(t, name_sid);
        s->source     = rs_cstr(t, src_sid);
        s->source_len = slen;
        if (!s->name || !s->source)
            return SM_DUAF_ERR_BOUNDS;
    }
    return SM_DUAF_OK;
}

/* ================================================================== */
/* 7. Container parse + public read API                                */
/* ================================================================== */

#define SM_DUAF_MAX_IMAGE_BYTES (UINT32_C(512) * 1024u * 1024u)

typedef struct dir_ent_t {
    char     fourcc[4];
    uint16_t version;
    uint16_t flags;
    uint32_t offset;
    uint32_t stored;
    uint32_t raw;
    uint32_t crc;
} dir_ent_t;

static int dir_find(const dir_ent_t *d, uint32_t n, const char tag[4])
{
    uint32_t i;
    for (i = 0; i < n; i++)
        if (memcmp(d[i].fourcc, tag, 4) == 0)
            return (int)i;
    return -1;
}

/* Set cursor to section payload, decompressing if needed.
 * On LZ4 path *lz4_buf is set so the caller frees after decode. */
static sm_duaf_err_t section_cursor(const uint8_t *img, size_t img_len,
                                    const dir_ent_t *e, dcur_t *cur,
                                    uint8_t **lz4_buf)
{
    const uint8_t *payload;
    size_t stored;

    *lz4_buf = NULL;
    if (e->version != SM_DUAF_SECTION_VERSION)
        return SM_DUAF_ERR_VERSION;
    if ((uint64_t)e->offset + e->stored > img_len)
        return SM_DUAF_ERR_BOUNDS;

    payload = img + e->offset;
    stored  = e->stored;
    if (crc32c_update(0, payload, stored) != e->crc)
        return SM_DUAF_ERR_CRC;

    if (e->flags & 0x1u) {              /* LZ4-compressed payload */
#if defined(SMAUG_DUAF_LZ4)
        uint8_t *buf;
        int got;

        if (e->raw < e->stored || e->raw > SM_DUAF_MAX_IMAGE_BYTES)
            return SM_DUAF_ERR_BOUNDS;
        buf = (uint8_t *)malloc(e->raw ? e->raw : 1u);
        if (!buf)
            return SM_DUAF_ERR_NOMEM;
        got = LZ4_decompress_safe((const char *)payload, (char *)buf,
                                  (int)stored, (int)e->raw);
        if (got != (int)e->raw) {
            free(buf);
            return SM_DUAF_ERR_LZ4;
        }
        *lz4_buf = buf;
        dcur_init(cur, buf, e->raw);
        return SM_DUAF_OK;
#else
        return SM_DUAF_ERR_LZ4;
#endif
    }

    dcur_init(cur, payload, stored);
    return SM_DUAF_OK;
}

sm_duaf_err_t sm_duaf_read_mem(sm_region_t *region,
                               const uint8_t *img, size_t img_len,
                               area_t **area_out,
                               sm_duaf_scripts_t *scripts_out)
{
    dir_ent_t dir[SM_DUAF_MAX_SECTIONS];
    uint32_t nsec, i;
    sm_duaf_err_t rc = SM_DUAF_OK;
    area_t *area = NULL;
    rstrs_t strs;

    if (!region || !img || !area_out)
        return SM_DUAF_ERR_BADARG;
    *area_out = NULL;
    if (scripts_out) {
        scripts_out->items = NULL;
        scripts_out->count = 0;
    }
    memset(&strs, 0, sizeof strs);

    /* ---- header ---- */
    if (img_len < 16u || img_len > SM_DUAF_MAX_IMAGE_BYTES)
        return SM_DUAF_ERR_TRUNCATED;
    if (memcmp(img, SM_DUAF_MAGIC, 8) != 0)
        return SM_DUAF_ERR_BADMAGIC;
    if (img[8] != SM_DUAF_CONTAINER_VERSION)
        return SM_DUAF_ERR_VERSION;
    nsec = get_u16le(img + 10);
    if (nsec == 0 || nsec > SM_DUAF_MAX_SECTIONS)
        return SM_DUAF_ERR_BOUNDS;
    if (crc32c_update(0, img, 12) != get_u32le(img + 12))
        return SM_DUAF_ERR_CRC;
    if (img_len < 16u + (size_t)nsec * 32u)
        return SM_DUAF_ERR_TRUNCATED;

    /* ---- directory ---- */
    for (i = 0; i < nsec; i++) {
        const uint8_t *ent = img + 16u + (size_t)i * 32u;
        memcpy(dir[i].fourcc, ent, 4);
        dir[i].version = get_u16le(ent + 4);
        dir[i].flags   = get_u16le(ent + 6);
        dir[i].offset  = get_u32le(ent + 8);
        dir[i].stored  = get_u32le(ent + 12);
        dir[i].raw     = get_u32le(ent + 16);
        dir[i].crc     = get_u32le(ent + 20);
    }

    area = (area_t *)sm_world_alloc_aligned(region, sizeof(area_t), 64);
    if (!area)
        return SM_DUAF_ERR_NOMEM;
    memset(area, 0, sizeof(*area));

    /* ---- decode in explicit dependency order:
     * STRT -> AREA -> OBJS -> MOBS (inventory links) -> the rest ---- */
    {
        static const char order[4][4] = {
            { 'S', 'T', 'R', 'T' },
            { 'A', 'R', 'E', 'A' },
            { 'O', 'B', 'J', 'S' },
            { 'M', 'O', 'B', 'S' }
        };
        int k;

        for (k = 0; k < 4 && rc == SM_DUAF_OK; k++) {
            int idx = dir_find(dir, nsec, order[k]);
            dcur_t cur;
            uint8_t *lz4_buf = NULL;

            if (idx < 0) {
                if (k < 2)          /* STRT and AREA are mandatory */
                    rc = SM_DUAF_ERR_BOUNDS;
                continue;
            }
            rc = section_cursor(img, img_len, &dir[idx], &cur, &lz4_buf);
            if (rc == SM_DUAF_OK) {
                switch (k) {
                case 0: rc = read_strt(region, &cur, &strs);           break;
                case 1: rc = read_area_rec(region, &cur, &strs, area); break;
                case 2: rc = read_objs(region, &cur, &strs, area);     break;
                default: rc = read_mobs(region, &cur, &strs, area);    break;
                }
            }
            if (cur.err && rc == SM_DUAF_OK)
                rc = SM_DUAF_ERR_TRUNCATED;
            free(lz4_buf);
        }
    }

    /* ---- remaining sections: ROOM, RSET, SHOP, SPCL, HELP, XTRA, SCRP */
    for (i = 0; i < nsec && rc == SM_DUAF_OK; i++) {
        dcur_t cur;
        uint8_t *lz4_buf = NULL;
        const dir_ent_t *e = &dir[i];
        const char *tag = e->fourcc;

        if (memcmp(tag, "STRT", 4) == 0 || memcmp(tag, "AREA", 4) == 0 ||
            memcmp(tag, "OBJS", 4) == 0 || memcmp(tag, "MOBS", 4) == 0)
            continue;

        rc = section_cursor(img, img_len, e, &cur, &lz4_buf);
        if (rc != SM_DUAF_OK) {
            free(lz4_buf);
            break;
        }

        if (memcmp(tag, "ROOM", 4) == 0)
            rc = read_rooms(region, &cur, &strs, area);
        else if (memcmp(tag, "RSET", 4) == 0)
            rc = read_rawlines(region, &cur, &strs,
                               &area->resets_raw, &area->resets_line_count);
        else if (memcmp(tag, "SHOP", 4) == 0)
            rc = read_rawlines(region, &cur, &strs,
                               &area->shops_raw, &area->shops_line_count);
        else if (memcmp(tag, "SPCL", 4) == 0)
            rc = read_rawlines(region, &cur, &strs,
                               &area->specials_raw, &area->specials_line_count);
        else if (memcmp(tag, "HELP", 4) == 0)
            rc = read_rawlines(region, &cur, &strs,
                               &area->helps_raw, &area->helps_line_count);
        else if (memcmp(tag, "XTRA", 4) == 0)
            rc = read_xtra(region, &cur, &strs, area);
        else if (memcmp(tag, "SCRP", 4) == 0) {
            if (scripts_out)
                rc = read_scrp(region, &cur, &strs, scripts_out);
        }
        /* unknown fourcc: tolerated (forward compatibility) */

        if (cur.err && rc == SM_DUAF_OK)
            rc = SM_DUAF_ERR_TRUNCATED;
        free(lz4_buf);
    }

    if (rc != SM_DUAF_OK)
        return rc;              /* arena memory reclaimed with region */

    *area_out = area;
    return SM_DUAF_OK;
}

bool sm_duaf_probe(const uint8_t *img, size_t img_len)
{
    if (!img || img_len < 16u)
        return false;
    if (memcmp(img, SM_DUAF_MAGIC, 8) != 0)
        return false;
    if (img[8] != SM_DUAF_CONTAINER_VERSION)
        return false;
    return crc32c_update(0, img, 12) == get_u32le(img + 12);
}

sm_duaf_err_t sm_duaf_read_file(sm_region_t *region,
                                const char *path,
                                area_t **area_out,
                                sm_duaf_scripts_t *scripts_out)
{
    FILE *fp;
    long sz;
    uint8_t *buf;
    sm_duaf_err_t rc;

    if (!path)
        return SM_DUAF_ERR_BADARG;
    fp = fopen(path, "rb");
    if (!fp)
        return SM_DUAF_ERR_IO;
    if (fseek(fp, 0, SEEK_END) != 0 || (sz = ftell(fp)) < 0 ||
        fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return SM_DUAF_ERR_IO;
    }
    if ((unsigned long)sz > SM_DUAF_MAX_IMAGE_BYTES) {
        fclose(fp);
        return SM_DUAF_ERR_LIMIT;
    }
    buf = (uint8_t *)malloc((size_t)sz ? (size_t)sz : 1u);
    if (!buf) {
        fclose(fp);
        return SM_DUAF_ERR_NOMEM;
    }
    if (sz > 0 && fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return SM_DUAF_ERR_IO;
    }
    fclose(fp);

    rc = sm_duaf_read_mem(region, buf, (size_t)sz, area_out, scripts_out);
    free(buf);
    return rc;
}

const char *sm_duaf_strerror(sm_duaf_err_t err)
{
    switch (err) {
    case SM_DUAF_OK:            return "ok";
    case SM_DUAF_ERR_IO:        return "i/o error";
    case SM_DUAF_ERR_TRUNCATED: return "truncated container";
    case SM_DUAF_ERR_BADMAGIC:  return "bad magic";
    case SM_DUAF_ERR_VERSION:   return "unsupported version";
    case SM_DUAF_ERR_CRC:       return "crc mismatch";
    case SM_DUAF_ERR_BOUNDS:    return "directory/payload inconsistency";
    case SM_DUAF_ERR_LIMIT:     return "sanity limit exceeded";
    case SM_DUAF_ERR_LZ4:       return "lz4 failure (or unsupported)";
    case SM_DUAF_ERR_NOMEM:     return "out of memory";
    case SM_DUAF_ERR_BADARG:    return "bad argument";
    default:                    return "unknown error";
    }
}
