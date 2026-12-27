#include "sm_game.h"
#include <greatest.h>
#include <stdlib.h>
#include <string.h>
static sm_objects *W;
static sm_region_t *R;
static sm_game *G;
static sm_connections *C;
static sm_object_id player, system_object;
static size_t sent, calls;
static char output[512];
static int mode;
static sm_object_status nested;
static int send_text(void *u, uint32_t id, const char *text, size_t len)
{
    (void)u;
    (void)id;
    sent++;
    if (len >= sizeof output)
        return -1;
    memcpy(output, text, len);
    output[len] = 0;
    return 0;
}
static void setup(void *u)
{
    (void)u;
    W = sm_objects_create();
    R = sm_region_create(65536, 4096);
    G = sm_game_create(W, R);
    system_object = sm_game_system(G);
    (void)sm_game_spawn(G, SM_GAME_PLAYER, 0, "Alice", &player);
    C = sm_connections_create(W, system_object, send_text, NULL);
    sm_game_set_connections(G, C);
    sent = calls = 0;
    mode = 0;
    nested = SM_OBJECT_OK;
    output[0] = 0;
}
static void teardown(void *u)
{
    (void)u;
    sm_game_set_connections(G, NULL);
    (void)sm_connections_destroy(C);
    (void)sm_objects_destroy(W);
    sm_game_destroy(G);
    sm_region_destroy(R);
}
static sm_object_status hook(void *u, const sm_verb_call *call, sm_value *out)
{
    (void)u;
    calls++;
    if (call->argc != 3 || !call->arg_names ||
        strcmp(call->arg_names[2], "text") || call->actor != player)
        return SM_OBJECT_CALL_ERROR;
    if (mode == 1) {
        sm_value v = {.kind = SM_VALUE_STRING, .as.string = "replacement"};
        return sm_value_copy(out, &v);
    }
    if (mode == 2) {
        out->kind = SM_VALUE_BOOL;
        out->as.boolean = true;
    }
    if (mode == 3) {
        out->kind = SM_VALUE_INT;
        out->as.integer = 1;
    }
    if (mode == 4)
        return SM_OBJECT_CALL_ERROR;
    if (mode == 5)
        nested = sm_connection_output(C, (uint32_t)call->args[0].as.integer,
                                      "recursive", 9);
    if (mode == 6)
        nested = sm_connections_destroy(C);
    if (mode == 7)
        return SM_OBJECT_NOT_FOUND;
    return SM_OBJECT_OK;
}
static sm_object_status install(sm_object_id id, const char *name)
{
    sm_verb_patch p = {name, {hook, NULL, NULL}};
    return sm_object_patch(W, id, &p, 1);
}
TEST missing_hooks_and_lifecycle(void)
{
    ASSERT(C && G);
    ASSERT_EQ(SM_OBJECT_OK, install(system_object, "connection.open"));
    ASSERT_EQ(SM_OBJECT_OK, install(player, "connection.close"));
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_bind(C, UINT32_MAX, player));
    ASSERT_EQ(player, sm_connection_object(C, UINT32_MAX));
    ASSERT_EQ(1, calls);
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_bind(C, UINT32_MAX, player));
    ASSERT_EQ(1, calls);
    char *replacement = NULL;
    bool consumed = true;
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_input(C, UINT32_MAX, "look",
                                                &replacement, &consumed));
    ASSERT(!consumed && !replacement);
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_output(C, UINT32_MAX, "hello", 5));
    ASSERT_EQ(1, sent);
    ASSERT_STR_EQ("hello", output);
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_unbind(C, UINT32_MAX));
    ASSERT_EQ(2, calls);
    ASSERT_EQ(0, sm_connection_object(C, UINT32_MAX));
    ASSERT_EQ(SM_OBJECT_NOT_FOUND,
              sm_connection_output(C, UINT32_MAX, "stale", 5));
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_bind(C, 42, player));
    ASSERT_EQ(SM_OBJECT_OK, sm_connections_forget(C, player));
    ASSERT_EQ(0, sm_connection_object(C, 42));
    PASS();
}
TEST interception_failures_and_recursion(void)
{
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_bind(C, 7, player));
    ASSERT_EQ(SM_OBJECT_OK, install(system_object, "connection.output"));
    mode = 1;
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_output(C, 7, "hello", 5));
    ASSERT_STR_EQ("replacement", output);
    mode = 2;
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_output(C, 7, "secret", 6));
    ASSERT_EQ(1, sent);
    mode = 3;
    ASSERT_EQ(SM_OBJECT_INVALID, sm_connection_output(C, 7, "wrong type", 10));
    ASSERT_EQ(1, sent);
    mode = 4;
    ASSERT_EQ(SM_OBJECT_CALL_ERROR, sm_connection_output(C, 7, "failure", 7));
    ASSERT_EQ(1, sent);
    mode = 5;
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_output(C, 7, "outer", 5));
    ASSERT_EQ(SM_OBJECT_BUSY, nested);
    ASSERT_EQ(2, sent);
    mode = 6;
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_output(C, 7, "alive", 5));
    ASSERT_EQ(SM_OBJECT_BUSY, nested);
    ASSERT_EQ(SM_OBJECT_OK, install(player, "connection.output"));
    mode = 7;
    calls = 0;
    ASSERT_EQ(SM_OBJECT_NOT_FOUND, sm_connection_output(C, 7, "error", 5));
    ASSERT_EQ(1, calls);
    ASSERT_EQ(3, sent);
    mode = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(W, player));
    ASSERT_EQ(SM_OBJECT_NOT_FOUND, sm_connection_output(C, 7, "gone", 4));
    ASSERT_EQ(0, sm_connection_object(C, 7));
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_unbind(C, 7));
    PASS();
}
#ifdef SMAUG_PIGEON
TEST pigeon_events_and_hot_reload(void)
{
    ASSERT_EQ(SM_OBJECT_OK, sm_game_install(G, sm_game_core_source()));
    const char *source =
        "class Hooks {\n#!event(id=\"connection.input\")\nstatic input(call) "
        "{\nvar p=WorldObject.new(call.actor)\nif "
        "(call.args[\"text\"]==\"consume\") {\np.notify(\"received\")\nreturn "
        "true\n}\nreturn "
        "\"look\"\n}\n#!event(id=\"connection.output\")\nstatic output(call) "
        "{\nreturn \"[\"+call.args[\"text\"]+\"]\"\n}\n}\n";
    sm_pigeon_config cfg = {.region = R, .game = G};
    ASSERT_EQ(SM_OBJECT_OK, sm_pigeon_install_commands(W, player, &cfg, "hooks",
                                                       source, "Hooks"));
    ASSERT(!sm_game_claims(G, "connection.input"));
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_bind(C, 1, player));
    char *replacement = NULL;
    bool consumed = false;
    ASSERT_EQ(SM_OBJECT_OK,
              sm_connection_input(C, 1, "consume", &replacement, &consumed));
    ASSERT(consumed && !replacement);
    ASSERT_STR_EQ("[received]", output);
    ASSERT_EQ(SM_OBJECT_OK,
              sm_connection_input(C, 1, "rewrite", &replacement, &consumed));
    ASSERT(!consumed);
    ASSERT_STR_EQ("look", replacement);
    free(replacement);
    const char *patch =
        "class Hooks {\n#!event(id=\"connection.output\")\nstatic output(call) "
        "{\nreturn \"patched\"\n}\n}\n";
    ASSERT_EQ(SM_OBJECT_OK, sm_pigeon_install_commands(W, player, &cfg, "hooks",
                                                       patch, "Hooks"));
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_output(C, 1, "original", 8));
    ASSERT_STR_EQ("patched", output);
    const char *bad = "class Hooks {\n#!event(id=\"1bad\")\nstatic "
                      "output(call) { true }\n}\n";
    uint64_t revision = sm_objects_revision(W);
    ASSERT_EQ(
        SM_OBJECT_COMPILE_ERROR,
        sm_pigeon_install_commands(W, player, &cfg, "hooks", bad, "Hooks"));
    ASSERT_EQ(revision, sm_objects_revision(W));
    ASSERT_EQ(SM_OBJECT_OK, sm_connection_output(C, 1, "still", 5));
    ASSERT_STR_EQ("patched", output);
    ASSERT_EQ(SM_OBJECT_DENIED,
              sm_game_notify(G, system_object, player, "unauthorized"));
    PASS();
}
#endif
SUITE(connection)
{
    GREATEST_SET_SETUP_CB(setup, NULL);
    GREATEST_SET_TEARDOWN_CB(teardown, NULL);
    RUN_TEST(missing_hooks_and_lifecycle);
    RUN_TEST(interception_failures_and_recursion);
#ifdef SMAUG_PIGEON
    RUN_TEST(pigeon_events_and_hot_reload);
#endif
}
GREATEST_MAIN_DEFS();
int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    RUN_SUITE(connection);
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
