#define _POSIX_C_SOURCE 200809L
#include "legacy_shim.h"
#include "sm_game_legacy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            fprintf(stderr, "legacy_game_smoke:%d %s\n", __LINE__, #x);        \
            exit(1);                                                           \
        }                                                                      \
    } while (0)
void legacy_game_fixture(void *, void **, void **, void **, void **);
int legacy_game_at(void *, void *);
void legacy_game_extract(void *);
static char buffer[1 << 20];
static size_t length;
static void *raw_actor;
static void capture(uint32_t cid, const char *text, size_t len)
{
    (void)cid;
    if (length + len < sizeof buffer) {
        memcpy(buffer + length, text, len);
        length += len;
        buffer[length] = 0;
    }
}
static void closed(uint32_t cid) { (void)cid; }
static int actor_view(const shim_entity_view *v, void *user)
{
    (void)user;
    if (v->kind == SHIM_ENTITY_CHARACTER && v->owned)
        raw_actor = (void *)v->pointer;
    return 1;
}
static void expect(const char *command, const char *needle)
{
    length = 0;
    buffer[0] = 0;
    shim_input(1, command);
    if (!strstr(buffer, needle)) {
        fprintf(stderr, "%s -> %s\n", command, buffer);
        CHECK(0);
    }
}
int main(void)
{
    CHECK(sm_alloc_system_init());
    sm_objects *w = sm_objects_create();
    sm_region_t *r = sm_region_create(65536, 4096);
    sm_game *g = sm_game_create(w, r);
    CHECK(g);
    CHECK(sm_game_install(g, sm_game_core_source()) == SM_OBJECT_OK);
    sm_game_legacy *bridge = sm_game_legacy_create(g);
    CHECK(bridge);
    shim_set_callbacks(capture, closed);
    CHECK(shim_boot("en") == 0);
    shim_connect(1);
    expect("Pigeontester", "Welcome to");
    CHECK(shim_world_snapshot(1, actor_view, NULL) == 0);
    CHECK(raw_actor);
    void *jar, *bag, *a, *b;
    legacy_game_fixture(raw_actor, &jar, &bag, &a, &b);
    expect("get red balls from jar", "You get 2");
    CHECK(legacy_game_at(a, raw_actor) && legacy_game_at(b, raw_actor));
    expect("put all balls in my backpack", "You put 2");
    CHECK(legacy_game_at(a, bag) && legacy_game_at(b, bag));
    expect("inventory", "backpack");
    expect("examine jar", "jar");
    expect("say compatibility", "You say");
    sm_object_id player = sm_game_legacy_actor(bridge, 1);
    CHECK(player);
    sm_pigeon_config cfg = {.region = r, .game = g};
    const char *hooks =
        "class Hooks {\n#!event(id=\"connection.input\")\nstatic input(call) "
        "{\nif (call.args[\"text\"]==\"secret\") "
        "{\nWorldObject.new(call.actor).notify(\"intercepted\")\nreturn "
        "true\n}\nif (call.args[\"text\"]==\"translated\") return \"say "
        "rewritten\"\nreturn "
        "null\n}\n#!event(id=\"connection.output\")\nstatic output(call) "
        "{\nreturn "
        "call.args[\"text\"].replace(\"rewritten\",\"filtered\")\n}\n}\n";
    CHECK(sm_pigeon_install_commands(w, player, &cfg, "test/hooks", hooks,
                                     "Hooks") == SM_OBJECT_OK);
    expect("secret", "intercepted");
    expect("translated", "You say");
    CHECK(strstr(buffer, "filtered"));
    CHECK(!strstr(buffer, "rewritten"));
    /* Legacy extraction invalidates the modern generation before raw reuse. */
    sm_value contents = {0};
    sm_command_scene scene;
    CHECK(sm_game_scene(g, player, &scene) == SM_COMMAND_OK);
    sm_object_id ball = 0;
    for (size_t i = 0; i < scene.count; i++)
        if (!strcmp(scene.entities[i].name, "red ball")) {
            ball = scene.entities[i].id;
            break;
        }
    CHECK(ball);
    legacy_game_extract(a);
    legacy_game_extract(b);
    CHECK(!sm_object_alive(w, ball));
    CHECK(sm_object_contents(w, player, &contents) == SM_OBJECT_OK);
    sm_value_clear(&contents);
    shim_disconnect(1);
    sm_game_legacy_destroy(bridge);
    CHECK(sm_objects_destroy(w) == SM_OBJECT_OK);
    sm_game_destroy(g);
    sm_region_destroy(r);
    sm_alloc_system_shutdown();
    puts("PIGEON LEGACY GAME SMOKE PASSED");
    return 0;
}
