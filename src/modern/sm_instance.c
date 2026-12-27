/*
 * sm_instance.c - MUD instance lifecycle: boot, suspend, wake, run
 *
 * See sm_instance.h for the cold-start model. This TU is pure C11 +
 * POSIX.1-2008 (dirent/stat) and stays clean under
 *   -std=c11 -pedantic -Wall -Wextra -Werror -fsanitize=address,undefined
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "sm_instance.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

/* ------------------------------------------------------------------ */
/* Small utilities                                                     */
/* ------------------------------------------------------------------ */

#define SM_INST_PATH_MAX 1024u

static int path_join(char *out, size_t cap, const char *dir, const char *leaf)
{
    int n = snprintf(out, cap, "%s/%s", dir, leaf);
    if (n < 0 || (size_t)n >= cap)
        return -1;
    return 0;
}

/* Grow the parallel areas/scripts arrays (heap-allocated; the areas and
 * script payloads themselves live in the world arena). */
static int inst_grow(sm_instance_t *inst)
{
    size_t ncap, bytes;
    area_t **na;
    sm_duaf_scripts_t **ns;

    if (inst->area_count < inst->area_cap)
        return 0;
    ncap = inst->area_cap ? inst->area_cap * 2u : 8u;
    if (sm_size_mul_overflow(ncap, sizeof(*na), &bytes))
        return -1;
    na = (area_t **)sm_heap_alloc(inst->region, bytes);
    ns = (sm_duaf_scripts_t **)sm_heap_alloc(inst->region, bytes);
    if (!na || !ns) {
        sm_heap_free(inst->region, na);
        sm_heap_free(inst->region, ns);
        return -1;
    }
    if (inst->areas) {
        memcpy(na, inst->areas, inst->area_count * sizeof(*na));
        memcpy(ns, inst->scripts, inst->area_count * sizeof(*ns));
    }
    sm_heap_free(inst->region, inst->areas);
    sm_heap_free(inst->region, inst->scripts);
    inst->areas = na;
    inst->scripts = ns;
    inst->area_cap = ncap;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

sm_instance_t *sm_instance_create(size_t world_hint, size_t frame_hint)
{
    sm_region_t *region = sm_region_create(world_hint, frame_hint);
    sm_instance_t *inst;

    if (!region)
        return NULL;
    inst = (sm_instance_t *)sm_heap_alloc(region, sizeof(*inst));
    if (!inst) {
        sm_region_destroy(region);
        return NULL;
    }
    memset(inst, 0, sizeof(*inst));
    inst->region = region;
    inst->objects = sm_objects_create();
    if (!inst->objects) {
        sm_heap_free(region, inst);
        sm_region_destroy(region);
        return NULL;
    }
    return inst;
}

void sm_instance_destroy(sm_instance_t *inst)
{
    sm_region_t *region;

    if (!inst)
        return;
    region = inst->region;
    if (sm_objects_destroy(inst->objects) != SM_OBJECT_OK)
        return; /* Active object calls/hooks still own this instance region. */
    if (inst->lua)
        sm_lua_destroy(inst->lua);   /* Lua bytes came from this heap */
    if (inst->loop)
        sm_loop_destroy(inst->loop);
    sm_heap_free(region, inst->areas);
    sm_heap_free(region, inst->scripts);
    sm_heap_free(region, inst);
    sm_region_destroy(region);       /* world+frame arenas die here */
}

/* ------------------------------------------------------------------ */
/* Area loading                                                        */
/* ------------------------------------------------------------------ */

int sm_instance_load_area(sm_instance_t *inst, const char *path)
{
    area_t *area = NULL;
    sm_duaf_scripts_t *scripts;
    sm_duaf_err_t rc;

    if (!inst || !path)
        return -1;
    if (inst_grow(inst) != 0)
        return -1;

    scripts = (sm_duaf_scripts_t *)sm_world_alloc(inst->region,
                                                  sizeof(*scripts));
    if (!scripts)
        return -1;
    memset(scripts, 0, sizeof(*scripts));

    rc = sm_duaf_read_file(inst->region, path, &area, scripts);
    if (rc != SM_DUAF_OK || !area) {
        fprintf(stderr, "sm_instance: %s: %s\n", path, sm_duaf_strerror(rc));
        return -1;
    }
    inst->areas[inst->area_count] = area;
    inst->scripts[inst->area_count] = scripts;
    inst->area_count++;
    return 0;
}

/* --- boot_world: manifest or directory scan ----------------------- */

static int cmp_strp(const void *a, const void *b)
{
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

static bool has_duaf_ext(const char *name)
{
    size_t n = strlen(name);
    return n > 5u && strcmp(name + n - 5u, ".duaf") == 0;
}

/* Load areas listed (one relative filename per line; '#' comments and
 * blank lines ignored) from a manifest file. Returns count or <0. */
static int boot_from_manifest(sm_instance_t *inst, const char *mpath,
                              const char *dir)
{
    FILE *fp = fopen(mpath, "r");
    char line[512];
    int loaded = 0;

    if (!fp)
        return -1;
    while (fgets(line, sizeof(line), fp)) {
        char *s = line;
        char path[SM_INST_PATH_MAX];
        size_t len;

        while (*s == ' ' || *s == '\t')
            s++;
        len = strlen(s);
        while (len > 0u && (s[len - 1u] == '\n' || s[len - 1u] == '\r' ||
                            s[len - 1u] == ' '  || s[len - 1u] == '\t'))
            s[--len] = '\0';
        if (len == 0u || s[0] == '#')
            continue;
        if (path_join(path, sizeof(path), dir, s) != 0 ||
            sm_instance_load_area(inst, path) != 0) {
            fclose(fp);
            return -1;
        }
        loaded++;
    }
    fclose(fp);
    return loaded;
}

/* Scan a directory for *.duaf, load in sorted (deterministic) order. */
static int boot_from_scan(sm_instance_t *inst, const char *dir)
{
    DIR *dp = opendir(dir);
    struct dirent *de;
    char **names = NULL;
    size_t count = 0u, cap = 0u;
    int loaded = 0;
    int rc = -1;

    if (!dp)
        return -1;
    while ((de = readdir(dp)) != NULL) {
        if (!has_duaf_ext(de->d_name))
            continue;
        if (count == cap) {
            size_t ncap = cap ? cap * 2u : 16u;
            size_t bytes;
            char **nn;
            if (sm_size_mul_overflow(ncap, sizeof(*nn), &bytes))
                goto out;
            nn = (char **)sm_heap_alloc(inst->region, bytes);
            if (!nn)
                goto out;
            if (names) {
                memcpy(nn, names, count * sizeof(*nn));
                sm_heap_free(inst->region, names);
            }
            names = nn;
            cap = ncap;
        }
        names[count] = sm_heap_strdup(inst->region, de->d_name);
        if (!names[count])
            goto out;
        count++;
    }
    qsort(names, count, sizeof(*names), cmp_strp);
    for (size_t i = 0u; i < count; i++) {
        char path[SM_INST_PATH_MAX];
        if (path_join(path, sizeof(path), dir, names[i]) != 0 ||
            sm_instance_load_area(inst, path) != 0)
            goto out;
        loaded++;
    }
    rc = loaded;
out:
    for (size_t i = 0u; i < count; i++)
        sm_heap_free(inst->region, names[i]);
    sm_heap_free(inst->region, names);
    closedir(dp);
    return rc;
}

int sm_instance_boot_world(sm_instance_t *inst, const char *dir)
{
    char mpath[SM_INST_PATH_MAX];

    if (!inst || !dir)
        return -1;
    if (path_join(mpath, sizeof(mpath), dir, "manifest") != 0)
        return -1;

    /* Manifest wins when present; otherwise load every *.duaf found. */
    {
        FILE *probe = fopen(mpath, "r");
        if (probe) {
            fclose(probe);
            return boot_from_manifest(inst, mpath, dir);
        }
    }
    return boot_from_scan(inst, dir);
}

/* ------------------------------------------------------------------ */
/* Suspend (world -> DUAF snapshot directory)                          */
/* ------------------------------------------------------------------ */

/* Derive a filesystem-safe base name: basename of area->filename with
 * the extension stripped, or "area_<idx>" for anonymous areas. */
static void area_base_name(const area_t *a, size_t idx,
                           char *out, size_t cap)
{
    const char *fn = (a->filename.str && a->filename.str[0])
                         ? a->filename.str : NULL;
    const char *base;
    char *dot;

    if (!fn) {
        (void)snprintf(out, cap, "area_%zu", idx);
        return;
    }
    base = strrchr(fn, '/');
    base = base ? base + 1 : fn;
    {
        const char *bs = strrchr(base, '\\');
        if (bs)
            base = bs + 1;
    }
    (void)snprintf(out, cap, "%s", base);
    dot = strrchr(out, '.');
    if (dot)
        *dot = '\0';
}

int sm_instance_suspend(sm_instance_t *inst, const char *dir)
{
    char mpath[SM_INST_PATH_MAX];
    FILE *manifest;
    sm_duaf_write_opts_t opts = { false, true }; /* lz4 off, keep raw */

    if (!inst || !dir)
        return -1;
    if (mkdir(dir, 0755) != 0 && errno != EEXIST)
        return -1;
    if (path_join(mpath, sizeof(mpath), dir, "manifest") != 0)
        return -1;
    manifest = fopen(mpath, "w");
    if (!manifest)
        return -1;
    fprintf(manifest, "# sm_instance_suspend snapshot (%zu areas)\n",
            inst->area_count);

    for (size_t i = 0u; i < inst->area_count; i++) {
        char base[256];
        char leaf[320];
        char path[SM_INST_PATH_MAX];
        sm_duaf_err_t rc;

        area_base_name(inst->areas[i], i, base, sizeof(base));
        (void)snprintf(leaf, sizeof(leaf), "%s.duaf", base);
        if (path_join(path, sizeof(path), dir, leaf) != 0) {
            fclose(manifest);
            return -1;
        }
        rc = sm_duaf_write_file(inst->region, inst->areas[i],
                                inst->scripts[i], &opts, path);
        if (rc != SM_DUAF_OK) {
            fprintf(stderr, "sm_instance: suspend %s: %s\n",
                    path, sm_duaf_strerror(rc));
            fclose(manifest);
            return -1;
        }
        fprintf(manifest, "%s\n", leaf);
    }
    if (fclose(manifest) != 0)
        return -1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Lua + loop                                                          */
/* ------------------------------------------------------------------ */

int sm_instance_init_lua(sm_instance_t *inst, const sm_lua_config_t *cfg)
{
    sm_lua_config_t zero;

    if (!inst)
        return -1;
    if (inst->lua)
        return 0;                    /* already up */
    if (!cfg) {
        memset(&zero, 0, sizeof(zero));
        cfg = &zero;
    }
    inst->lua = sm_lua_create(inst->region, cfg);
    if (!inst->lua)
        return -1;

    for (size_t i = 0u; i < inst->area_count; i++) {
        const sm_duaf_scripts_t *sc = inst->scripts[i];
        if (sc && sc->count > 0u) {
            if (sm_lua_load_scripts(inst->lua, inst->areas[i]->low_vnum,
                                    sc) != 0)
                return -1;
        }
    }
    return 0;
}

int sm_instance_run(sm_instance_t *inst, const sm_loop_config_t *cfg)
{
    int rc;

    if (!inst || !cfg)
        return -1;
    if (inst->loop)
        return -1;                   /* one loop per instance */
    inst->loop = sm_loop_create(inst->region, cfg);
    if (!inst->loop)
        return -1;
    rc = sm_loop_run(inst->loop);    /* blocks until sm_loop_stop() */
    return rc;
}

void sm_instance_stop(sm_instance_t *inst)
{
    if (inst && inst->loop)
        sm_loop_stop(inst->loop);
}

/* ------------------------------------------------------------------ */
/* Stats                                                               */
/* ------------------------------------------------------------------ */

void sm_instance_stats(const sm_instance_t *inst, sm_instance_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!inst)
        return;
    sm_alloc_stats(inst->region, &out->alloc);
    out->areas = inst->area_count;
    for (size_t i = 0u; i < inst->area_count; i++) {
        const area_t *a = inst->areas[i];
        out->rooms   += (size_t)a->room_count;
        out->mobiles += (size_t)a->mobile_count;
        out->items   += (size_t)a->item_count;
        if (inst->scripts[i])
            out->scripts += inst->scripts[i]->count;
    }
}
