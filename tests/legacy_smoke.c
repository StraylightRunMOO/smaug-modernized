/* legacy_smoke: end-to-end test of the legacy bridge (no sockets).
 *
 * Boots the full legacy world via shim_boot() (boot_db over the fetched
 * upstream data tree) and drives a scripted player session directly
 * through shim_connect/shim_input, asserting on the captured output:
 *
 *   connect -> name -> (nanny-lite) CON_PLAYING -> look/aliases/doors ->
 *   inventory/equipment/say/who -> save -> quit
 *
 * Commands are synchronous, so no pulses are needed. Slow (~tens of
 * seconds on small boards) because boot_db parses all areas; registered
 * with ctest like loop_smoke and likewise skipped under ASan.
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "legacy_shim.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, \
    "legacy_smoke: CHECK failed: %s (line %d)\n", #x, __LINE__); \
    exit(1); } } while (0)

static char g_buf[1 << 20];
static size_t g_len;
static int g_closed;

static void cap_out(uint32_t cid, const char *txt, size_t len)
{
    (void)cid;
    if (g_len + len < sizeof(g_buf) - 1) {
        memcpy(g_buf + g_len, txt, len);
        g_len += len;
        g_buf[g_len] = '\0';
    }
}

static void cap_close(uint32_t cid)
{
    (void)cid;
    g_closed = 1;
}

/* send a command and check the accumulated output for needle */
static void say_expect(uint32_t cid, const char *cmd, const char *needle)
{
    size_t before = g_len;
    char lower[64];

    shim_input(cid, cmd);
    /* search only the NEW output, case-insensitively */
    snprintf(lower, sizeof(lower), "%s", needle);
    for (char *p = lower; *p; p++)
        if (*p >= 'A' && *p <= 'Z')
            *p = (char)(*p - 'A' + 'a');
    const char *hay = g_buf + before;
    size_t hn = g_len - before, ln = strlen(lower);
    int found = 0;
    for (size_t i = 0; i + ln <= hn && !found; i++) {
        size_t j;
        for (j = 0; j < ln; j++) {
            char c = hay[i + j];
            if (c >= 'A' && c <= 'Z')
                c = (char)(c - 'A' + 'a');
            if (c != lower[j])
                break;
        }
        if (j == ln)
            found = 1;
    }
    if (!found) {
        fprintf(stderr, "legacy_smoke: '%s' -> expected '%s' in output:\n%.*s\n",
                cmd, needle, (int)(hn > 400 ? 400 : hn), hay);
        exit(1);
    }
}

int main(void)
{
    const uint32_t cid = 1;

    shim_set_callbacks(cap_out, cap_close);

    fprintf(stderr, "legacy_smoke: booting legacy world (slow)...\n");
    CHECK(shim_boot("en") == 0);
    fprintf(stderr, "legacy_smoke: booted\n");

    shim_connect(cid);
    CHECK(strstr(g_buf, "wish to be known") != NULL);

    /* nanny-lite: fresh name -> straight into the game at the Academy */
    say_expect(cid, "Smoketester", "Welcome to Realms of Despair");
    CHECK(strstr(g_buf, "Darkhaven Academy") != NULL);   /* do_look auto */

    /* aliases: l = look */
    say_expect(cid, "l", "Darkhaven Academy");

    /* exits listing */
    say_expect(cid, "exits", "north");

    /* movement alias n + level gate (stock academy behavior at level 1) */
    say_expect(cid, "n", "level 2");

    /* door to the arena: open + walk through */
    say_expect(cid, "open s", "You open the door");
    say_expect(cid, "s", "North-West Corner");

    /* inventory + equipment (adventurer's guide from char creation) */
    say_expect(cid, "i", "carrying");
    say_expect(cid, "eq", "Adventurer");

    /* unhold -> inventory lists via the buffered pager path (color.c
     * write_to_pager): the shim must flush it after each command. */
    say_expect(cid, "remove guide", "stop using");
    say_expect(cid, "i", "Adventurer");

    /* communication + information */
    say_expect(cid, "say hello there", "You say");
    say_expect(cid, "who", "player");
    say_expect(cid, "help summary", "MOVEMENT");

    /* save is level-gated (>= 2) in stock SMAUG and this char never got
     * leveled by the advancer prog (no pulses in this test) - verify the
     * gate instead of the write (pfile save+reconnect verified manually). */
    say_expect(cid, "save", "second level");

    /* quit -> farewell + connection close request */
    say_expect(cid, "quit", "await your return");
    CHECK(g_closed == 1);

    shim_disconnect(cid);

    printf("LEGACY SMOKE PASSED\n");
    return 0;
}
