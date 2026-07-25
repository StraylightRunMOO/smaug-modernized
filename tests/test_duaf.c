/* greatest suite: DUAF container roundtrip, integrity, fuzz guards */
#include <greatest.h>
#include "sm_duaf.h"

#include <stdlib.h>
#include <string.h>

static sm_region_t *WR;   /* writer temps */
static sm_region_t *RR;   /* reader arena  */

static diku_string_t S(const char *s)
{
    diku_string_t d;
    d.str = (char *)s;
    d.len = strlen(s);
    return d;
}

/* Build the canonical synthetic test area (caller frees with free_area). */
static void build_area(area_t *a)
{
    memset(a, 0, sizeof(*a));
    a->name = S("Test Realm"); a->filename = S("test.are");
    a->builders = S("Kevin"); a->credits = S("The Constructors");
    a->low_level = 1; a->high_level = 60;
    a->low_vnum = 100; a->high_vnum = 199;
    a->security = 9; a->version = 1; a->reset_interval = 15;
    a->format = DIKU_FMT_SMAUG;
    a->room_count = 3;
    a->rooms = calloc(3, sizeof(room_t));
    {
        const char *rnames[3] = { "The Void", "North Road", "South Road" };
        for (int i = 0; i < 3; i++) {
            a->rooms[i].vnum = 100 + i;
            a->rooms[i].name = S(rnames[i]);
            a->rooms[i].desc = S("A shared description string.");
            a->rooms[i].flags = 2;
            a->rooms[i].sector = 1;
            a->rooms[i].coord.x = i * 10;
            a->rooms[i].coord_assigned = true;
        }
        for (int i = 0; i < 3; i++) {
            exit_t *x = calloc(1, sizeof(exit_t));
            x->direction = (i < 2) ? 0 : 1;
            x->to_vnum = (i < 2) ? 101 + i : 100;
            x->key_vnum = -1;
            x->desc = S("A door.");
            x->keywords = S("door");
            a->rooms[i].exits[x->direction] = x;
        }
        a->rooms[0].extra_desc_count = 1;
        a->rooms[0].extra_descs = calloc(1, sizeof(*a->rooms[0].extra_descs));
        a->rooms[0].extra_descs[0].keywords = S("runes glyphs");
        a->rooms[0].extra_descs[0].desc = S("The runes glow faintly.");
    }
    a->item_count = 1;
    a->items = calloc(1, sizeof(item_t));
    a->items[0].vnum = 150;
    a->items[0].name = S("sword steel");
    a->items[0].short_desc = S("a steel sword");
    a->items[0].type = 5;
    a->items[0].value[1] = 3; a->items[0].value[2] = 6;
    a->items[0].weight = 12; a->items[0].cost = 900;
    a->items[0].wear_flags = 8192;
    a->items[0].material = S("steel");
    a->items[0].affect_count = 1;
    a->items[0].affects = calloc(1, sizeof(*a->items[0].affects));
    a->items[0].affects[0].location = 18;
    a->items[0].affects[0].modifier = 2;

    a->mobile_count = 1;
    a->mobiles = calloc(1, sizeof(mobile_t));
    a->mobiles[0].vnum = 120;
    a->mobiles[0].name = S("gatekeeper");
    a->mobiles[0].short_desc = S("the Gatekeeper");
    a->mobiles[0].level = 30;
    a->mobiles[0].act_flags = 0x41;
    a->mobiles[0].hitroll = 12; a->mobiles[0].damroll = 4;
    a->mobiles[0].gold = 1234567890123L; a->mobiles[0].silver = 77;
    a->mobiles[0].material = S("flesh");
    a->mobiles[0].inventory_count = 1;
    a->mobiles[0].inventory = calloc(1, sizeof(*a->mobiles[0].inventory));
    a->mobiles[0].inventory[0].item = &a->items[0];
    a->mobiles[0].inventory[0].wear_loc = 15;

    {
        static char *rset[] = { "M 0 120 1 100", "G 0 150 1",
                                "E 0 150 1 15", "S" };
        a->resets_raw = rset;
        a->resets_line_count = 4;
    }
}

static void free_area(area_t *a)
{
    free(a->rooms[0].extra_descs);
    for (int i = 0; i < 3; i++)
        free(a->rooms[i].exits[i < 2 ? 0 : 1]);
    free(a->rooms);
    free(a->items[0].affects);
    free(a->items);
    free(a->mobiles[0].inventory);
    free(a->mobiles);
}

static sm_duaf_err_t write_with_scripts(const area_t *a, uint8_t **img,
                                        size_t *img_len)
{
    char *src = "mud.say('Welcome!')\n";
    sm_duaf_script_t one = { (char *)"gatekeeper/on_enter",
                             SM_DUAF_LANG_LUA, src, strlen(src) };
    sm_duaf_scripts_t sc = { &one, 1 };
    sm_duaf_write_opts_t opts = { false, true };
    return sm_duaf_write_mem(WR, a, &sc, &opts, img, img_len);
}

TEST roundtrip_preserves_everything(void)
{
    area_t a;
    build_area(&a);
    uint8_t *img;
    size_t img_len;
    ASSERT_EQ(SM_DUAF_OK, write_with_scripts(&a, &img, &img_len));
    ASSERT(sm_duaf_probe(img, img_len));

    area_t *b = NULL;
    sm_duaf_scripts_t sc2 = { 0 };
    ASSERT_EQ(SM_DUAF_OK, sm_duaf_read_mem(RR, img, img_len, &b, &sc2));
    ASSERT(b != NULL);

    ASSERT_EQ(3, b->room_count);
    ASSERT_EQ(1, b->mobile_count);
    ASSERT_EQ(1, b->item_count);
    ASSERT_EQ(100, b->low_vnum);
    ASSERT_EQ(199, b->high_vnum);
    ASSERT_EQ(9, b->security);
    ASSERT_STR_EQ("Test Realm", b->name.str);
    ASSERT_STR_EQ("North Road", b->rooms[1].name.str);
    ASSERT_EQ(1, b->rooms[0].extra_desc_count);
    ASSERT_STR_EQ("runes glyphs", b->rooms[0].extra_descs[0].keywords.str);
    ASSERT(b->rooms[2].exits[1] != NULL);
    ASSERT_EQ(100, b->rooms[2].exits[1]->to_vnum);
    /* exit relink: intra-area vnum -> direct room pointer */
    ASSERT_EQ(&b->rooms[0], b->rooms[2].exits[1]->to_room);
    ASSERT(b->rooms_by_vnum != NULL);
    ASSERT_EQ(&b->rooms[0], b->rooms_by_vnum[0]);
    ASSERT(b->rooms[0].coord_assigned);
    ASSERT_EQ(20, b->rooms[2].coord.x);
    ASSERT_EQ(1234567890123L, b->mobiles[0].gold);
    /* inventory relink: item vnum -> direct pointer into decoded items */
    ASSERT_EQ(&b->items[0], b->mobiles[0].inventory[0].item);
    ASSERT_EQ(15, b->mobiles[0].inventory[0].wear_loc);
    ASSERT_EQ(2, b->items[0].affects[0].modifier);
    ASSERT_EQ(4, b->resets_line_count);
    ASSERT_STR_EQ("G 0 150 1", b->resets_raw[1]);
    ASSERT_EQ(1u, sc2.count);
    ASSERT_EQ(SM_DUAF_LANG_LUA, sc2.items[0].lang);
    ASSERT_STR_EQ("gatekeeper/on_enter", sc2.items[0].name);

    sm_duaf_free_image(WR, img);
    free_area(&a);
    PASS();
}

TEST string_interning_shares_storage(void)
{
    area_t a;
    build_area(&a);
    uint8_t *img;
    size_t img_len;
    ASSERT_EQ(SM_DUAF_OK, write_with_scripts(&a, &img, &img_len));
    area_t *b = NULL;
    ASSERT_EQ(SM_DUAF_OK, sm_duaf_read_mem(RR, img, img_len, &b, NULL));
    /* identical content -> identical pointer (content-keyed interner) */
    ASSERT_EQ(b->rooms[0].desc.str, b->rooms[1].desc.str);
    ASSERT_EQ(b->rooms[1].desc.str, b->rooms[2].desc.str);
    sm_duaf_free_image(WR, img);
    free_area(&a);
    PASS();
}

TEST corruption_is_crc_rejected(void)
{
    area_t a;
    build_area(&a);
    uint8_t *img;
    size_t img_len;
    ASSERT_EQ(SM_DUAF_OK, write_with_scripts(&a, &img, &img_len));
    img[300] ^= 0xFF;               /* inside a section payload */
    area_t *b = NULL;
    sm_duaf_err_t rc = sm_duaf_read_mem(RR, img, img_len, &b, NULL);
    ASSERT(rc != SM_DUAF_OK);
    ASSERT(b == NULL);
    sm_duaf_free_image(WR, img);
    free_area(&a);
    PASS();
}

TEST truncation_is_rejected(void)
{
    area_t a;
    build_area(&a);
    uint8_t *img;
    size_t img_len;
    ASSERT_EQ(SM_DUAF_OK, write_with_scripts(&a, &img, &img_len));
    area_t *b = NULL;
    ASSERT(sm_duaf_read_mem(RR, img, 40, &b, NULL) != SM_DUAF_OK);
    ASSERT(sm_duaf_read_mem(RR, img, img_len / 2u, &b, NULL) != SM_DUAF_OK);
    sm_duaf_free_image(WR, img);
    free_area(&a);
    PASS();
}

TEST bad_magic_is_rejected(void)
{
    area_t a;
    build_area(&a);
    uint8_t *img;
    size_t img_len;
    ASSERT_EQ(SM_DUAF_OK, write_with_scripts(&a, &img, &img_len));
    img[0] = 'X';                   /* header CRC catches it */
    area_t *b = NULL;
    ASSERT(sm_duaf_read_mem(RR, img, img_len, &b, NULL) != SM_DUAF_OK);
    sm_duaf_free_image(WR, img);
    free_area(&a);
    PASS();
}

SUITE(duaf_suite)
{
    RUN_TEST(roundtrip_preserves_everything);
    RUN_TEST(string_interning_shares_storage);
    RUN_TEST(corruption_is_crc_rejected);
    RUN_TEST(truncation_is_rejected);
    RUN_TEST(bad_magic_is_rejected);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    WR = sm_region_create(1u << 20, 1u << 16);
    RR = sm_region_create(1u << 20, 1u << 16);
    RUN_SUITE(duaf_suite);
    sm_region_destroy(WR);
    sm_region_destroy(RR);
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
