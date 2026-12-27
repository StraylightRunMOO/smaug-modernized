#define _POSIX_C_SOURCE 200809L
#include "sm_import.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {
    int vnum;
    sm_object_id id;
} vmap_ent;
typedef struct {
    vmap_ent *items;
    size_t count, cap;
} vmap;
static int vmap_put(vmap *m, int vnum, sm_object_id id)
{
    if (m->count == m->cap) {
        size_t ncap = m->cap ? m->cap * 2u : 64u;
        vmap_ent *ni = (vmap_ent *)realloc(m->items, ncap * sizeof(*ni));
        if (!ni)
            return -1;
        m->items = ni;
        m->cap = ncap;
    }
    m->items[m->count].vnum = vnum;
    m->items[m->count].id = id;
    m->count++;
    return 0;
}
static int vmap_set(vmap *m, int vnum, sm_object_id id)
{
    size_t i;
    for (i = 0; i < m->count; i++)
        if (m->items[i].vnum == vnum) {
            m->items[i].id = id;
            return 0;
        }
    return vmap_put(m, vnum, id);
}
static sm_object_id vmap_get(const vmap *m, int vnum)
{
    size_t i;
    for (i = 0; i < m->count; i++)
        if (m->items[i].vnum == vnum)
            return m->items[i].id;
    return SM_OBJECT_NONE;
}
static void vmap_free(vmap *m)
{
    free(m->items);
    m->items = NULL;
    m->count = m->cap = 0;
}
static void display_name(char *dst, size_t cap, const diku_string_t *short_desc,
                         const diku_string_t *keywords)
{
    const char *src = NULL;
    size_t n = 0;
    if (short_desc && short_desc->str && short_desc->len)
        src = short_desc->str;
    else if (keywords && keywords->str && keywords->len)
        src = keywords->str;
    if (!src) {
        snprintf(dst, cap, "unnamed");
        return;
    }
    while (*src && n + 1u < cap) {
        if (*src == '{' && src[1]) {
            src += 2;
            continue;
        }
        dst[n++] = *src++;
    }
    while (n > 0 && isspace((unsigned char)dst[n - 1u]))
        n--;
    dst[n] = '\0';
    if (!dst[0])
        snprintf(dst, cap, "unnamed");
}
static sm_object_status set_text(sm_objects *w, sm_object_id id, const char *n,
                                 const char *text)
{
    sm_value v = {.kind = SM_VALUE_STRING, .as.string = (char *)text};
    return sm_object_set(w, id, n, &v);
}
static sm_object_status set_int(sm_objects *w, sm_object_id id, const char *n,
                                int64_t value)
{
    sm_value v = {.kind = SM_VALUE_INT, .as.integer = value};
    return sm_object_set(w, id, n, &v);
}
static sm_object_status stamp_common(sm_objects *w, sm_object_id id, int vnum,
                                     const char *kind, const diku_string_t *kw,
                                     const diku_string_t *short_desc,
                                     const diku_string_t *long_desc,
                                     const diku_string_t *description)
{
    sm_object_status rc = set_int(w, id, "vnum", vnum);
    if (rc == SM_OBJECT_OK)
        rc = set_text(w, id, "kind", kind);
    if (rc == SM_OBJECT_OK && kw && kw->str && kw->len)
        rc = set_text(w, id, "keywords", kw->str);
    if (rc == SM_OBJECT_OK && short_desc && short_desc->str && short_desc->len)
        rc = set_text(w, id, "short_desc", short_desc->str);
    if (rc == SM_OBJECT_OK && long_desc && long_desc->str && long_desc->len)
        rc = set_text(w, id, "long_desc", long_desc->str);
    if (rc == SM_OBJECT_OK && description && description->str &&
        description->len)
        rc = set_text(w, id, "description", description->str);
    return rc;
}
static sm_object_status spawn_named(sm_game *g, sm_game_type type,
                                    sm_object_id owner, const diku_string_t *a,
                                    const diku_string_t *b, sm_object_id *out)
{
    char name[256];
    display_name(name, sizeof name, a, b);
    return sm_game_spawn(g, type, owner, name, out);
}
static int spawn_count(int n, int arg5)
{
    if (n < 5 || arg5 < 1)
        return 1;
    return arg5;
}
static sm_object_status apply_exits(sm_game *g, const area_t *area,
                                    const vmap *rooms, sm_import_stats *st)
{
    int i, d;
    for (i = 0; i < area->room_count; i++) {
        const room_t *r = &area->rooms[i];
        sm_object_id from = vmap_get(rooms, r->vnum);
        if (!from)
            continue;
        for (d = 0; d < DIKU_MAX_EXITS; d++) {
            const exit_t *x = r->exits[d];
            sm_object_id dest;
            const char *dir;
            if (!x || x->to_vnum <= 0)
                continue;
            dest = vmap_get(rooms, x->to_vnum);
            if (!dest) {
                st->skipped++;
                continue;
            }
            dir = diku_dir_name(d);
            if (sm_game_link_exit(g, from, dir, dest) != SM_OBJECT_OK)
                return SM_OBJECT_NOMEM;
            st->exits++;
        }
    }
    return SM_OBJECT_OK;
}
static sm_object_status spawn_item(sm_game *g, const item_t *it,
                                   sm_object_id owner, sm_object_id dest,
                                   int wear_loc, vmap *last_item,
                                   sm_import_stats *st)
{
    sm_objects *w = sm_game_objects(g);
    sm_game_type type =
        it->type == DIKU_ITEM_CONTAINER ? SM_GAME_CONTAINER : SM_GAME_THING;
    sm_object_id id = SM_OBJECT_NONE;
    sm_object_status rc =
        spawn_named(g, type, owner, &it->short_desc, &it->name, &id);
    if (rc != SM_OBJECT_OK)
        return rc;
    rc = stamp_common(w, id, it->vnum, "item", &it->name, &it->short_desc,
                      &it->long_desc, &it->description);
    if (rc == SM_OBJECT_OK)
        rc = set_int(w, id, "item_type", it->type);
    if (rc == SM_OBJECT_OK)
        rc = set_int(w, id, "weight", it->weight);
    if (rc == SM_OBJECT_OK)
        rc = set_int(w, id, "cost", it->cost);
    if (rc == SM_OBJECT_OK && it->level)
        rc = set_int(w, id, "level", it->level);
    if (rc == SM_OBJECT_OK && wear_loc >= 0)
        rc = set_int(w, id, "wear_loc", wear_loc);
    if (rc == SM_OBJECT_OK && dest)
        rc = sm_object_move(w, id, dest);
    if (rc != SM_OBJECT_OK || vmap_set(last_item, it->vnum, id) != 0) {
        (void)sm_object_delete(w, id);
        return rc != SM_OBJECT_OK ? rc : SM_OBJECT_NOMEM;
    }
    st->items++;
    return SM_OBJECT_OK;
}
static sm_object_status spawn_npc(sm_game *g, const mobile_t *m,
                                  sm_object_id owner, sm_object_id room,
                                  sm_object_id *out, sm_import_stats *st)
{
    sm_objects *w = sm_game_objects(g);
    sm_object_id id = SM_OBJECT_NONE;
    sm_object_status rc =
        spawn_named(g, SM_GAME_CONTAINER, owner, &m->short_desc, &m->name, &id);
    if (rc != SM_OBJECT_OK)
        return rc;
    rc = stamp_common(w, id, m->vnum, "npc", &m->name, &m->short_desc,
                      &m->long_desc, &m->description);
    if (rc == SM_OBJECT_OK)
        rc = set_int(w, id, "level", m->level);
    if (rc == SM_OBJECT_OK)
        rc = set_int(w, id, "gold", m->gold);
    if (rc == SM_OBJECT_OK)
        rc = set_int(w, id, "silver", m->silver);
    if (rc == SM_OBJECT_OK)
        rc = set_int(w, id, "copper", 0);
    if (rc == SM_OBJECT_OK && room)
        rc = sm_object_move(w, id, room);
    if (rc != SM_OBJECT_OK) {
        (void)sm_object_delete(w, id);
        return rc;
    }
    st->mobiles++;
    *out = id;
    return SM_OBJECT_OK;
}
static sm_object_status apply_resets(sm_game *g, const area_t *area,
                                     sm_object_id owner, const vmap *rooms,
                                     sm_import_stats *st)
{
    sm_object_id last_mob = SM_OBJECT_NONE;
    vmap last_item;
    int i;
    memset(&last_item, 0, sizeof last_item);
    if (!area->resets_raw || area->resets_line_count <= 0)
        return SM_OBJECT_OK;
    for (i = 0; i < area->resets_line_count; i++) {
        char cmd;
        int arg1 = 0, arg2 = 0, arg3 = 0, arg4 = 0, arg5 = 0, n;
        const char *line = area->resets_raw[i];
        if (!line || !line[0] || line[0] == '*' || line[0] == 'S' ||
            line[0] == 's')
            continue;
        n = sscanf(line, " %c %d %d %d %d %d", &cmd, &arg1, &arg2, &arg3, &arg4,
                   &arg5);
        (void)arg1;
        (void)arg3;
        if (n < 2)
            continue;
        switch (cmd) {
        case 'M':
        case 'm': {
            mobile_t *mob;
            sm_object_id room;
            int copies, c;
            if (n < 5) {
                st->skipped++;
                break;
            }
            mob = diku_find_mobile((area_t *)area, arg2);
            room = vmap_get(rooms, arg4);
            if (!mob || !room) {
                st->skipped++;
                last_mob = SM_OBJECT_NONE;
                break;
            }
            copies = spawn_count(n, arg5);
            last_mob = SM_OBJECT_NONE;
            for (c = 0; c < copies; c++) {
                sm_object_id id = SM_OBJECT_NONE;
                sm_object_status rc =
                    spawn_npc(g, mob, owner, room, &id, st);
                if (rc != SM_OBJECT_OK) {
                    vmap_free(&last_item);
                    return rc;
                }
                last_mob = id;
            }
            break;
        }
        case 'O':
        case 'o': {
            item_t *it;
            sm_object_id room;
            sm_object_status rc;
            if (n < 5) {
                st->skipped++;
                break;
            }
            it = diku_find_item((area_t *)area, arg2);
            room = vmap_get(rooms, arg4);
            if (!it || !room) {
                st->skipped++;
                break;
            }
            rc = spawn_item(g, it, owner, room, -1, &last_item, st);
            if (rc != SM_OBJECT_OK) {
                vmap_free(&last_item);
                return rc;
            }
            break;
        }
        case 'G':
        case 'g': {
            item_t *it;
            sm_object_status rc;
            if (n < 3 || !last_mob) {
                st->skipped++;
                break;
            }
            it = diku_find_item((area_t *)area, arg2);
            if (!it) {
                st->skipped++;
                break;
            }
            rc = spawn_item(g, it, owner, last_mob, -1, &last_item, st);
            if (rc != SM_OBJECT_OK) {
                vmap_free(&last_item);
                return rc;
            }
            break;
        }
        case 'E':
        case 'e': {
            item_t *it;
            sm_object_status rc;
            int wear = n >= 5 ? arg4 : -1;
            if (n < 3 || !last_mob) {
                st->skipped++;
                break;
            }
            it = diku_find_item((area_t *)area, arg2);
            if (!it) {
                st->skipped++;
                break;
            }
            rc = spawn_item(g, it, owner, last_mob, wear, &last_item, st);
            if (rc != SM_OBJECT_OK) {
                vmap_free(&last_item);
                return rc;
            }
            break;
        }
        case 'P':
        case 'p': {
            item_t *it;
            sm_object_id dest;
            int copies, c;
            if (n < 5) {
                st->skipped++;
                break;
            }
            it = diku_find_item((area_t *)area, arg2);
            dest = vmap_get(&last_item, arg4);
            if (!it || !dest) {
                st->skipped++;
                break;
            }
            copies = spawn_count(n, arg5);
            for (c = 0; c < copies; c++) {
                sm_object_status rc =
                    spawn_item(g, it, owner, dest, -1, &last_item, st);
                if (rc != SM_OBJECT_OK) {
                    vmap_free(&last_item);
                    return rc;
                }
            }
            break;
        }
        default:
            break;
        }
    }
    vmap_free(&last_item);
    return SM_OBJECT_OK;
}
sm_import_status sm_import_area(sm_game *g, const area_t *area,
                                sm_object_id owner, sm_import_stats *stats)
{
    sm_objects *w;
    vmap rooms;
    sm_import_stats local;
    int i;
    if (!stats)
        stats = &local;
    memset(stats, 0, sizeof *stats);
    if (!g || !area)
        return SM_IMPORT_INVALID;
    w = sm_game_objects(g);
    if (!w)
        return SM_IMPORT_INVALID;
    if (owner && !sm_object_alive(w, owner))
        return SM_IMPORT_INVALID;
    memset(&rooms, 0, sizeof rooms);
    for (i = 0; i < area->room_count; i++) {
        const room_t *r = &area->rooms[i];
        sm_object_id id = SM_OBJECT_NONE;
        sm_object_status rc =
            spawn_named(g, SM_GAME_ROOM, owner, &r->name, &r->name, &id);
        if (rc != SM_OBJECT_OK) {
            vmap_free(&rooms);
            return rc == SM_OBJECT_NOMEM ? SM_IMPORT_NOMEM : SM_IMPORT_INVALID;
        }
        rc = stamp_common(w, id, r->vnum, "room", NULL, &r->name, NULL,
                          &r->desc);
        if (rc == SM_OBJECT_OK)
            rc = set_int(w, id, "sector", r->sector);
        if (rc != SM_OBJECT_OK || vmap_put(&rooms, r->vnum, id) != 0) {
            (void)sm_object_delete(w, id);
            vmap_free(&rooms);
            return SM_IMPORT_NOMEM;
        }
        stats->rooms++;
    }
    {
        sm_object_status rc = apply_exits(g, area, &rooms, stats);
        if (rc != SM_OBJECT_OK) {
            vmap_free(&rooms);
            return rc == SM_OBJECT_NOMEM ? SM_IMPORT_NOMEM : SM_IMPORT_INVALID;
        }
        rc = apply_resets(g, area, owner, &rooms, stats);
        vmap_free(&rooms);
        if (rc != SM_OBJECT_OK)
            return rc == SM_OBJECT_NOMEM ? SM_IMPORT_NOMEM : SM_IMPORT_INVALID;
    }
    return SM_IMPORT_OK;
}
void sm_import_free_area(area_t *area)
{
    if (!area)
        return;
    free(area->helps_raw);
    free(area->resets_raw);
    free(area->shops_raw);
    free(area->specials_raw);
    free(area->objfuns_raw);
    area->helps_raw = area->resets_raw = area->shops_raw = area->specials_raw =
        area->objfuns_raw = NULL;
    diku_free_area(area);
}
sm_import_status sm_import_file(sm_game *g, const char *path, sm_object_id owner,
                                sm_import_stats *stats)
{
    diku_context_t *ctx;
    area_t *area;
    sm_import_status rc;
    if (!g || !path || !path[0])
        return SM_IMPORT_INVALID;
    ctx = diku_context_create();
    if (!ctx)
        return SM_IMPORT_NOMEM;
    area = diku_parse_file(ctx, path);
    if (!area) {
        diku_context_destroy(ctx);
        return SM_IMPORT_PARSE;
    }
    rc = sm_import_area(g, area, owner, stats);
    sm_import_free_area(area);
    diku_context_destroy(ctx);
    return rc;
}
