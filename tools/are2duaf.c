/*
 * are2duaf - convert legacy diku-family area files to DUAF
 *
 * libdiku is the primary loader: it auto-detects the fork format
 * (Diku/Merc/ROM/Circle/SMAUG), parses the text area into an area_t,
 * and sm_duaf persists it as a compact, versioned, CRC'd binary image.
 *
 *   are2duaf limbo.are limbo.duaf [--lz4] [--no-raw]
 *                                 [--script name=file.lua]...
 *
 * --script attaches a Lua source as a SCRP entry (MOO-style verb body;
 * see docs/DUAF.md). Repeat it for multiple verbs.
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "sm_duaf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s <input.are> <output.duaf> [--lz4] [--no-raw]\n"
            "          [--script name=file.lua]...\n",
            argv0);
}

/* heap script accumulator (input side of the converter only) */
typedef struct script_acc_t {
    sm_duaf_script_t *items;
    uint32_t          count;
    uint32_t          cap;
} script_acc_t;

static int script_add(sm_region_t *region, script_acc_t *acc,
                      const char *spec)
{
    const char *eq = strchr(spec, '=');
    char name[128];
    char path[512];
    FILE *fp;
    long len;
    char *src;

    if (!eq || eq == spec || !eq[1]) {
        fprintf(stderr, "are2duaf: bad --script '%s' (want name=file)\n",
                spec);
        return -1;
    }
    if ((size_t)(eq - spec) >= sizeof(name) || strlen(eq + 1) >= sizeof(path)) {
        fprintf(stderr, "are2duaf: --script name/path too long\n");
        return -1;
    }
    snprintf(name, sizeof(name), "%.*s", (int)(eq - spec), spec);
    snprintf(path, sizeof(path), "%s", eq + 1);

    fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "are2duaf: cannot open %s\n", path);
        return -1;
    }
    if (fseek(fp, 0, SEEK_END) != 0 || (len = ftell(fp)) < 0 ||
        fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return -1;
    }
    src = (char *)sm_heap_alloc_tag(region, (size_t)len + 1u, SM_TAG_STRING);
    if (!src) {
        fclose(fp);
        return -1;
    }
    if (len > 0 && fread(src, 1, (size_t)len, fp) != (size_t)len) {
        sm_heap_free(region, src);
        fclose(fp);
        return -1;
    }
    fclose(fp);
    src[len] = '\0';

    if (acc->count == acc->cap) {
        uint32_t ncap = acc->cap ? acc->cap * 2u : 8u;
        sm_duaf_script_t *ni = (sm_duaf_script_t *)sm_heap_alloc_tag(
            region, (size_t)ncap * sizeof(*ni), SM_TAG_GENERIC);
        if (!ni) {
            sm_heap_free(region, src);
            return -1;
        }
        if (acc->items) {
            memcpy(ni, acc->items, (size_t)acc->count * sizeof(*ni));
            sm_heap_free(region, acc->items);
        }
        acc->items = ni;
        acc->cap = ncap;
    }
    acc->items[acc->count].name = sm_heap_strdup_tag(region, name,
                                                     SM_TAG_STRING);
    if (!acc->items[acc->count].name) {
        sm_heap_free(region, src);
        return -1;
    }
    acc->items[acc->count].lang = SM_DUAF_LANG_LUA;
    acc->items[acc->count].source = src;
    acc->items[acc->count].source_len = (size_t)len;
    acc->count++;
    return 0;
}

int main(int argc, char **argv)
{
    const char *in = NULL, *out = NULL;
    sm_duaf_write_opts_t opts = { false, true };
    script_acc_t acc;
    int rc = 1;

    memset(&acc, 0, sizeof(acc));
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--lz4") == 0)
            opts.lz4 = true;
        else if (strcmp(argv[i], "--no-raw") == 0)
            opts.keep_raw = false;
        else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc)
            i++;                    /* value consumed in pass two */
        else if (argv[i][0] == '-') {
            usage(argv[0]);
            return 2;
        } else if (!in)
            in = argv[i];
        else if (!out)
            out = argv[i];
        else {
            usage(argv[0]);
            return 2;
        }
    }
    if (!in || !out) {
        usage(argv[0]);
        return 2;
    }

    if (!sm_alloc_system_init())
        return 1;
    {
        sm_region_t *region = sm_region_create(8u << 20, 1u << 16);
        diku_context_t *ctx = NULL;
        area_t *area = NULL;
        sm_duaf_scripts_t scripts;
        sm_duaf_err_t drc;

        if (!region) {
            sm_alloc_system_shutdown();
            return 1;
        }
        /* second pass: collect scripts now that the region exists */
        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) {
                if (script_add(region, &acc, argv[i + 1]) != 0)
                    goto out;
                i++;
            }
        }

        /* libdiku: primary legacy loader */
        ctx = diku_context_create();
        if (!ctx)
            goto out;
        area = diku_parse_file(ctx, in);
        if (!area) {
            fprintf(stderr, "are2duaf: libdiku could not parse %s\n", in);
            goto out;
        }
        printf("are2duaf: %s: %d rooms, %d mobiles, %d items (format %d)\n",
               in, area->room_count, area->mobile_count, area->item_count,
               (int)area->format);

        scripts.items = acc.items;
        scripts.count = acc.count;
        drc = sm_duaf_write_file(region, area,
                                 acc.count ? &scripts : NULL, &opts, out);
        if (drc != SM_DUAF_OK) {
            fprintf(stderr, "are2duaf: write %s: %s\n",
                    out, sm_duaf_strerror(drc));
            goto out;
        }
        {
            FILE *fp = fopen(out, "rb");
            long sz = -1;
            if (fp) {
                if (fseek(fp, 0, SEEK_END) == 0)
                    sz = ftell(fp);
                fclose(fp);
            }
            printf("are2duaf: wrote %s (%ld bytes, %u script(s)%s)\n",
                   out, sz, acc.count, opts.lz4 ? ", lz4" : "");
        }
        rc = 0;
    out:
        if (area) {
            /* libdiku owns the arena/hash, but not these malloc arrays. */
            free(area->helps_raw);
            free(area->resets_raw);
            free(area->shops_raw);
            free(area->specials_raw);
            free(area->objfuns_raw);
            diku_free_area(area);
        }
        if (ctx) diku_context_destroy(ctx);
        for (uint32_t i=0;i<acc.count;i++) {
            sm_heap_free(region,acc.items[i].name);
            sm_heap_free(region,acc.items[i].source);
        }
        sm_heap_free(region,acc.items);
        sm_region_destroy(region);  /* acc payloads are region-owned */
    }
    sm_alloc_system_shutdown();
    return rc;
}
