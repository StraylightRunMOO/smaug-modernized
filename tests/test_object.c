#include "sm_alloc.h"
#include "sm_object.h"
#include "sm_object_legacy.h"
#include <greatest.h>
#ifdef SMAUG_PIGEON
#include "sm_pigeon.h"
#endif
#include <stdlib.h>
#include <string.h>
static sm_objects *W;
static sm_object_id make(void)
{
    sm_object_id id = 0;
    (void)sm_object_create(W, &id);
    return id;
}
static sm_value integer(int64_t n)
{
    sm_value v = {.kind = SM_VALUE_INT, .as.integer = n};
    return v;
}
static void setup(void *u)
{
    (void)u;
    W = sm_objects_create();
}
static void teardown(void *u)
{
    (void)u;
    (void)sm_objects_destroy(W);
}
static sm_object_id order[16];
static size_t depths[16], seen;
static bool collect(sm_object_id id, size_t depth, void *u)
{
    (void)u;
    order[seen] = id;
    depths[seen++] = depth;
    return true;
}
TEST breadth_first_graph(void)
{
    sm_object_id root = make(), a = make(), b = make(), deep = make(),
                 shared = make();
    ASSERT(root && a && b && deep && shared);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, root, "behavior", a));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, root, "behavior", b));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, root, "equipment", a));
    ASSERT_EQ(SM_OBJECT_EXISTS, sm_object_attach(W, root, "behavior", a));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, a, "child", deep));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, a, "shared", shared));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, b, "shared", shared));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, shared, "cycle", root));
    seen = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_walk(W, root, collect, NULL));
    ASSERT_EQ(5, seen);
    ASSERT_EQ(root, order[0]);
    ASSERT_EQ(a, order[1]);
    ASSERT_EQ(b, order[2]);
    ASSERT_EQ(deep, order[3]);
    ASSERT_EQ(shared, order[4]);
    ASSERT_EQ(0, depths[0]);
    ASSERT_EQ(1, depths[2]);
    ASSERT_EQ(2, depths[4]);
    sm_value d = integer(1), near = integer(2), out = {0};
    sm_object_id definer = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, deep, "answer", &d));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, b, "answer", &near));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, root, "answer", &out, &definer));
    ASSERT_EQ(2, out.as.integer);
    ASSERT_EQ(b, definer);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, a, "answer", &d));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, root, "answer", &out, &definer));
    ASSERT_EQ(a, definer);
    sm_value nil = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, root, "answer", &nil));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, root, "answer", &out, &definer));
    ASSERT_EQ(SM_VALUE_NIL, out.kind);
    ASSERT_EQ(root, definer);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_remove_property(W, root, "answer"));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_detach(W, root, "behavior", a));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, root, "answer", &out, &definer));
    ASSERT_EQ(b, definer);
    sm_value_clear(&out);
    PASS();
}
TEST durable_ids_are_stable_and_never_reused(void)
{
    sm_object_id a = make(), b = make();
    ASSERT_EQ(1, sm_object_durable(W, a));
    ASSERT_EQ(2, sm_object_durable(W, b));
    ASSERT_EQ(a, sm_object_from_durable(W, 1));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(W, a));
    sm_object_id c = make();
    ASSERT_EQ(3, sm_object_durable(W, c));
    ASSERT_EQ(0, sm_object_from_durable(W, 1));
    ASSERT_EQ(SM_OBJECT_OK, sm_objects_advance_durable(W, 10));
    sm_object_id d = make();
    ASSERT_EQ(10, sm_object_durable(W, d));
    PASS();
}
TEST owned_values_and_stale_ids(void)
{
    sm_object_id id = make();
    char text[] = "original";
    sm_value value = {.kind = SM_VALUE_STRING, .as.string = text}, out = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, id, "name", &value));
    text[0] = 'X';
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, id, "name", &out, NULL));
    ASSERT_STR_EQ("original", out.as.string);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(W, id));
    sm_object_id next = make();
    ASSERT(id != next);
    ASSERT(!sm_object_alive(W, id));
    ASSERT_EQ(SM_OBJECT_NOT_FOUND, sm_object_get(W, id, "name", &value, NULL));
    ASSERT_STR_EQ("original", out.as.string);
    sm_value_clear(&out);
    PASS();
}
static sm_object_status native(void *ctx, const sm_verb_call *call,
                               sm_value *out)
{
    (void)call;
    *out = integer(*(int *)ctx);
    return SM_OBJECT_OK;
}
TEST verb_resolution_is_breadth_first(void)
{
    int deep_value = 1, near_value = 2;
    sm_object_id root = make(), a = make(), b = make(), deep = make();
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, root, "first", a));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, root, "second", b));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, a, "nested", deep));
    sm_verb_patch p = {"verb", {native, &deep_value, NULL}};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, deep, &p, 1));
    p.code.code = &near_value;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, b, &p, 1));
    sm_value out = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, root, 0, "verb", NULL, 0, &out));
    ASSERT_EQ(2, out.as.integer);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_remove_verb(W, b, "verb"));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, root, 0, "verb", NULL, 0, &out));
    ASSERT_EQ(1, out.as.integer);
    /* Remove bindings before stack-backed callback contexts leave scope. */
    ASSERT_EQ(SM_OBJECT_OK, sm_object_remove_verb(W, deep, "verb"));
    sm_value_clear(&out);
    PASS();
}
static int dropped, old_number = 10, new_number = 20;
static void drop_old(void *ctx)
{
    (void)ctx;
    dropped++;
}
static sm_object_status patch_during_call(void *ctx, const sm_verb_call *call,
                                          sm_value *out)
{
    (void)ctx;
    sm_verb_patch p = {"test", {native, &new_number, NULL}};
    if (sm_object_patch(call->objects, call->definer, &p, 1) != SM_OBJECT_OK ||
        dropped)
        return SM_OBJECT_CALL_ERROR;
    sm_value nested = {0};
    sm_object_status rc = sm_object_call(call->objects, call->receiver,
                                         call->actor, "test", NULL, 0, &nested);
    if (rc != SM_OBJECT_OK || nested.as.integer != 20 ||
        call->receiver == call->definer)
        return SM_OBJECT_CALL_ERROR;
    if (sm_objects_destroy(call->objects) != SM_OBJECT_BUSY)
        return SM_OBJECT_CALL_ERROR;
    *out = integer(10);
    return SM_OBJECT_OK;
}
TEST active_code_survives_patch(void)
{
    sm_object_id receiver = make(), part = make();
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, receiver, "behavior", part));
    sm_verb_patch p = {"test", {patch_during_call, &old_number, drop_old}};
    dropped = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, part, &p, 1));
    sm_value out = {0};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_call(W, receiver, 0, "test", NULL, 0, &out));
    ASSERT_EQ(10, out.as.integer);
    ASSERT_EQ(1, dropped);
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_call(W, receiver, 0, "test", NULL, 0, &out));
    ASSERT_EQ(20, out.as.integer);
    ASSERT_EQ(2, sm_objects_revision(W));
    sm_value_clear(&out);
    PASS();
}
static sm_object_status delete_own_code(void *ctx, const sm_verb_call *call,
                                        sm_value *out)
{
    (void)ctx;
    if (sm_object_delete(call->objects, call->definer) != SM_OBJECT_OK)
        return SM_OBJECT_CALL_ERROR;
    if (dropped)
        return SM_OBJECT_CALL_ERROR;
    out->kind = SM_VALUE_OBJECT;
    out->as.object = call->receiver;
    return SM_OBJECT_OK;
}
TEST deletion_keeps_active_code_alive(void)
{
    sm_object_id receiver = make(), part = make();
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, receiver, "behavior", part));
    sm_verb_patch p = {"delete", {delete_own_code, NULL, drop_old}};
    dropped = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, part, &p, 1));
    sm_value out = {0};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_call(W, receiver, 0, "delete", NULL, 0, &out));
    ASSERT_EQ(1, dropped);
    ASSERT_EQ(receiver, out.as.object);
    ASSERT(!sm_object_alive(W, part));
    ASSERT_EQ(SM_OBJECT_NOT_FOUND,
              sm_object_call(W, receiver, 0, "delete", NULL, 0, &out));
    sm_value_clear(&out);
    PASS();
}
static sm_object_id retiring;
static bool safe_retirement;
static void check_retirement(void *ctx)
{
    (void)ctx;
    sm_value out = {0};
    safe_retirement =
        sm_object_get(W, retiring, "name", &out, NULL) == SM_OBJECT_NOT_FOUND &&
        sm_objects_destroy(W) == SM_OBJECT_BUSY;
    sm_value_clear(&out);
}
TEST release_hooks_cannot_read_destroyed_properties(void)
{
    retiring = make();
    safe_retirement = false;
    sm_value name = {.kind = SM_VALUE_STRING, .as.string = "owned"};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, retiring, "name", &name));
    sm_verb_patch p = {"test", {native, &old_number, check_retirement}};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, retiring, &p, 1));
    ASSERT_EQ(SM_OBJECT_OK, sm_objects_destroy(W));
    W = NULL;
    ASSERT(safe_retirement);
    PASS();
}
static int prepared_drops;
static void prepared_drop(void *ctx)
{
    free(ctx);
    prepared_drops++;
}
static sm_object_status compile_mock(void *user, const char *module,
                                     const char *source, const char *entry,
                                     sm_verb_code *out)
{
    (void)user;
    (void)module;
    (void)entry;
    int *n = malloc(sizeof(*n));
    if (!n)
        return SM_OBJECT_NOMEM;
    *n = 42;
    *out = (sm_verb_code){native, n, prepared_drop};
    return !strcmp(source, "broken") ? SM_OBJECT_COMPILE_ERROR : SM_OBJECT_OK;
}
TEST transactional_reload(void)
{
    sm_object_id id = make();
    sm_verb_patch old[] = {{"one", {native, &old_number, NULL}},
                           {"two", {native, &old_number, NULL}}};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, id, old, 2));
    uint64_t revision = sm_objects_revision(W);
    sm_value state = integer(77), out = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, id, "state", &state));
    sm_script_backend backend = {NULL, compile_mock};
    sm_script_patch scripts[] = {{"one", "m", "good", "call"},
                                 {"two", "m", "broken", "call"}};
    prepared_drops = 0;
    ASSERT_EQ(SM_OBJECT_COMPILE_ERROR,
              sm_object_reload(W, id, &backend, scripts, 2));
    ASSERT_EQ(2, prepared_drops);
    ASSERT_EQ(revision, sm_objects_revision(W));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, id, 0, "one", NULL, 0, &out));
    ASSERT_EQ(10, out.as.integer);
    scripts[1].source = "good";
    ASSERT_EQ(SM_OBJECT_OK, sm_object_reload(W, id, &backend, scripts, 2));
    ASSERT_EQ(revision + 1, sm_objects_revision(W));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, id, 0, "one", NULL, 0, &out));
    ASSERT_EQ(42, out.as.integer);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, id, "state", &out, NULL));
    ASSERT_EQ(77, out.as.integer);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(W, id));
    ASSERT_EQ(4, prepared_drops);
    sm_value_clear(&out);
    PASS();
}
static bool blocked_mutation;
static bool mutate_walk(sm_object_id id, size_t depth, void *user)
{
    (void)depth;
    (void)user;
    blocked_mutation = sm_object_delete(W, id) == SM_OBJECT_BUSY;
    return false;
}
TEST traversal_protects_structure(void)
{
    sm_object_id id = make();
    blocked_mutation = false;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_walk(W, id, mutate_walk, NULL));
    ASSERT(blocked_mutation);
    ASSERT(sm_object_alive(W, id));
    PASS();
}
static int legacy_actor, legacy_seen;
static void legacy_command(int *actor, char *text)
{
    if (actor == &legacy_actor && !strcmp(text, "hello"))
        legacy_seen++;
    text[0] = 'H';
}
SM_LEGACY_COMMAND_ADAPTER(legacy_wrapper, int, legacy_command)
TEST legacy_mapping_and_command(void)
{
    sm_object_id id = make();
    sm_legacy_objects *a = sm_legacy_objects_create(W);
    ASSERT(a);
    ASSERT_EQ(SM_OBJECT_OK,
              sm_legacy_object_bind(a, SM_LEGACY_CHARACTER, &legacy_actor, id));
    ASSERT_EQ(id, sm_legacy_object_find(a, SM_LEGACY_CHARACTER, &legacy_actor));
    ASSERT_EQ(SM_OBJECT_OK,
              sm_legacy_object_command(a, id, "old", legacy_wrapper));
    sm_value arg = {.kind = SM_VALUE_STRING, .as.string = "hello"}, out = {0};
    legacy_seen = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, id, id, "old", &arg, 1, &out));
    ASSERT_EQ(1, legacy_seen);
    ASSERT_STR_EQ("hello", arg.as.string);
    ASSERT_EQ(SM_OBJECT_OK,
              sm_legacy_object_unbind(a, SM_LEGACY_CHARACTER, &legacy_actor));
    ASSERT_EQ(SM_OBJECT_NOT_FOUND,
              sm_object_call(W, id, id, "old", &arg, 1, &out));
    sm_legacy_objects_destroy(a);
    ASSERT_EQ(SM_OBJECT_NOT_FOUND,
              sm_object_call(W, id, id, "old", &arg, 1, &out));
    sm_value_clear(&out);
    PASS();
}
#ifdef SMAUG_PIGEON
TEST pigeon_live_reload(void)
{
    sm_region_t *r = sm_region_create(65536, 4096);
    ASSERT(r);
    sm_pigeon_config cfg = {.region=r,.instruction_limit=10000};
    sm_script_backend backend;
    ASSERT_EQ(SM_OBJECT_OK, sm_pigeon_backend(&backend, &cfg));
    sm_object_id id = make();
    sm_value state = integer(9), out = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, id, "count", &state));
    sm_script_patch body = {"tick", "game",
                            "Host.set(\"count\", Host.get(\"count\") + "
                            "1)\nreturn Host.get(\"count\")",
                            "call"};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_reload(W, id, &backend, &body, 1));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, id, id, "tick", NULL, 0, &out));
    ASSERT_EQ(10.0, out.as.number);
    body.source = "return Host.get(\"count\") + 100";
    ASSERT_EQ(SM_OBJECT_OK, sm_object_reload(W, id, &backend, &body, 1));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, id, id, "tick", NULL, 0, &out));
    ASSERT_EQ(110.0, out.as.number);
    body.source = "return (";
    ASSERT_EQ(SM_OBJECT_COMPILE_ERROR,
              sm_object_reload(W, id, &backend, &body, 1));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, id, id, "tick", NULL, 0, &out));
    ASSERT_EQ(110.0, out.as.number);
    body.source = "while (true) {}";
    ASSERT_EQ(SM_OBJECT_OK, sm_object_reload(W, id, &backend, &body, 1));
    ASSERT_EQ(SM_OBJECT_CALL_ERROR,
              sm_object_call(W, id, id, "tick", NULL, 0, &out));
    ASSERT_EQ(SM_OBJECT_CALL_ERROR,
              sm_object_call(W, id, id, "tick", NULL, 0, &out));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(W, id));
    sm_value_clear(&out);
    sm_region_destroy(r);
    PASS();
}
#endif
#ifdef SMAUG_TEST_WRAP_ALLOC
static size_t fail_nth;
void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void *__wrap_malloc(size_t);
void *__wrap_calloc(size_t, size_t);
void *__wrap_realloc(void *, size_t);
static bool fail_now(void) { return fail_nth && --fail_nth == 0; }
void *__wrap_malloc(size_t n) { return fail_now() ? NULL : __real_malloc(n); }
void *__wrap_calloc(size_t n, size_t z)
{
    return fail_now() ? NULL : __real_calloc(n, z);
}
void *__wrap_realloc(void *p, size_t n)
{
    return fail_now() ? NULL : __real_realloc(p, n);
}
TEST allocation_failure_preserves_old_code(void)
{
    sm_object_id id = make();
    sm_verb_patch old = {"one", {native, &old_number, NULL}};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, id, &old, 1));
    uint64_t revision = sm_objects_revision(W);
    bool succeeded = false;
    sm_value out = {0};
    sm_verb_patch patch[] = {{"one", {native, &new_number, NULL}},
                             {"two", {native, &new_number, NULL}}};
    for (size_t nth = 1; nth < 40; nth++) {
        fail_nth = nth;
        sm_object_status rc = sm_object_patch(W, id, patch, 2);
        fail_nth = 0;
        if (rc == SM_OBJECT_OK) {
            succeeded = true;
            break;
        }
        ASSERT_EQ(SM_OBJECT_NOMEM, rc);
        ASSERT_EQ(revision, sm_objects_revision(W));
        ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, id, 0, "one", NULL, 0, &out));
        ASSERT_EQ(10, out.as.integer);
        ASSERT_EQ(SM_OBJECT_NOT_FOUND,
                  sm_object_call(W, id, 0, "two", NULL, 0, &out));
    }
    ASSERT(succeeded);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_call(W, id, 0, "one", NULL, 0, &out));
    ASSERT_EQ(20, out.as.integer);
    sm_value_clear(&out);
    PASS();
}
#endif

SUITE(objects)
{
    GREATEST_SET_SETUP_CB(setup, NULL);
    GREATEST_SET_TEARDOWN_CB(teardown, NULL);
#ifdef SMAUG_TEST_WRAP_ALLOC
    RUN_TEST(allocation_failure_preserves_old_code);
#endif
    RUN_TEST(breadth_first_graph);
    RUN_TEST(durable_ids_are_stable_and_never_reused);
    RUN_TEST(owned_values_and_stale_ids);
    RUN_TEST(verb_resolution_is_breadth_first);
    RUN_TEST(active_code_survives_patch);
    RUN_TEST(deletion_keeps_active_code_alive);
    RUN_TEST(release_hooks_cannot_read_destroyed_properties);
    RUN_TEST(transactional_reload);
    RUN_TEST(traversal_protects_structure);
    RUN_TEST(legacy_mapping_and_command);
#ifdef SMAUG_PIGEON
    RUN_TEST(pigeon_live_reload);
#endif
}
GREATEST_MAIN_DEFS();
int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    RUN_SUITE(objects);
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
