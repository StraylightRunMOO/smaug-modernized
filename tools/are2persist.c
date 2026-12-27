/*
 * are2persist - convert a legacy diku-family area file to a MEEP SQLite world
 *
 * libdiku parses the text area; sm_import instantiates rooms plus reset
 * NPC/item instances; sm_persist checkpoints the object graph.
 *
 *   are2persist input.are output.db
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "sm_import.h"
#include "sm_persist.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void usage(const char *argv0)
{
    fprintf(stderr, "usage: %s <input.are> <output.db>\n", argv0);
}
int main(int argc, char **argv)
{
    const char *in = NULL, *out = NULL;
    int rc = 1;
    if (argc != 3) {
        usage(argv[0]);
        return 2;
    }
    in = argv[1];
    out = argv[2];
#ifndef SMAUG_PERSIST
    fprintf(stderr, "are2persist: SMAUG_PERSIST is disabled in this build\n");
    return 1;
#else
    if (!sm_alloc_system_init())
        return 1;
    {
        sm_region_t *region = sm_region_create(8u << 20, 1u << 16);
        sm_objects *world = NULL;
        sm_game *game = NULL;
        sm_persist *db = NULL;
        sm_import_stats st;
        sm_import_status irc;
        memset(&st, 0, sizeof st);
        if (!region)
            goto out;
        world = sm_objects_create();
        if (!world)
            goto out;
        game = sm_game_create(world, region);
        if (!game)
            goto out;
        irc = sm_import_file(game, in, sm_game_system(game), &st);
        if (irc != SM_IMPORT_OK) {
            fprintf(stderr, "are2persist: import %s failed (%d)\n", in,
                    (int)irc);
            goto out;
        }
        printf("are2persist: %s: %u rooms, %u npc instances, %u item "
               "instances, %u exits (%u skipped)\n",
               in, st.rooms, st.mobiles, st.items, st.exits, st.skipped);
        db = sm_persist_open(out);
        if (!db) {
            fprintf(stderr, "are2persist: cannot open %s\n", out);
            goto out;
        }
        if (sm_persist_checkpoint(db, game) != SM_PERSIST_OK) {
            fprintf(stderr, "are2persist: checkpoint %s failed\n", out);
            goto out;
        }
        printf("are2persist: wrote %s (sequence %lld, next durable %lld)\n",
               out, (long long)sm_persist_sequence(db),
               (long long)sm_objects_next_durable(world));
        rc = 0;
    out:
        sm_persist_close(db);
        sm_game_destroy(game);
        if (world)
            (void)sm_objects_destroy(world);
        if (region)
            sm_region_destroy(region);
    }
    sm_alloc_system_shutdown();
    return rc;
#endif
}
