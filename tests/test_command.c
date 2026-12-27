#include "sm_alloc.h"
#include "sm_command.h"
#include <greatest.h>
#include <inttypes.h>
#include <stdio.h>
#ifdef SMAUG_PIGEON
#include "sm_pigeon.h"
#endif
#include <stdlib.h>
#include <string.h>
static sm_objects *W;
static sm_object_id actor, jar, bag, other_bag, balls[3];
static sm_command_entity entities[6];
static const char *ball_nouns[] = {"ball"}, *ball_plurals[] = {"balls"},
                  *red[] = {"red"}, *blue[] = {"blue"};
static const char *jar_nouns[] = {"jar"}, *bag_nouns[] = {"backpack", "bag"},
                  *container[] = {"container"};
static sm_command_scene scene;
static sm_object_id make(void)
{
    sm_object_id id = 0;
    (void)sm_object_create(W, &id);
    return id;
}
static void setup(void *u)
{
    (void)u;
    W = sm_objects_create();
    actor = make();
    jar = make();
    bag = make();
    other_bag = make();
    for (size_t i = 0; i < 3; i++)
        balls[i] = make();
    memset(entities, 0, sizeof entities);
    entities[0] = (sm_command_entity){.id = jar,
                                      .name = "jar",
                                      .nouns = jar_nouns,
                                      .noun_count = 1,
                                      .capabilities = container,
                                      .capability_count = 1,
                                      .visible = true};
    entities[1] = (sm_command_entity){.id = bag,
                                      .owner = actor,
                                      .name = "backpack",
                                      .nouns = bag_nouns,
                                      .noun_count = 2,
                                      .capabilities = container,
                                      .capability_count = 1,
                                      .visible = true};
    entities[2] = (sm_command_entity){.id = other_bag,
                                      .name = "backpack",
                                      .nouns = bag_nouns,
                                      .noun_count = 2,
                                      .capabilities = container,
                                      .capability_count = 1,
                                      .visible = true};
    for (size_t i = 0; i < 3; i++)
        entities[i + 3] =
            (sm_command_entity){.id = balls[i],
                                .contained_by = jar,
                                .name = i < 2 ? "red ball" : "blue ball",
                                .nouns = ball_nouns,
                                .noun_count = 1,
                                .plurals = ball_plurals,
                                .plural_count = 1,
                                .adjectives = i < 2 ? red : blue,
                                .adjective_count = 1,
                                .visible = true};
    scene = (sm_command_scene){entities, 6, 1};
}
static void teardown(void *u)
{
    (void)u;
    (void)sm_objects_destroy(W);
}
static sm_command_spec get_spec(void)
{
    sm_command_spec s = {
        .id = "inventory.get",
        .aliases = {"g*et", "take"},
        .alias_count = 2,
        .forms = {"{items} from {source}"},
        .form_count = 1,
        .arg_count = 2,
        .args = {{.name = "items", .kind = SM_ARG_OBJECTS, .within = "source"},
                 {.name = "source",
                  .kind = SM_ARG_OBJECT,
                  .requires = "container"}}};
    return s;
}
TEST plural_scoped_targets(void)
{
    sm_command_spec spec = get_spec();
    sm_command_schema *s = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &s));
    sm_command_intent intent = {0};
    sm_command_diagnostic d = {0};
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_bind(s, W, actor, actor, 1, "get red balls from jar",
                              &scene, &intent, &d));
    ASSERT_EQ(2, intent.argc);
    ASSERT_EQ(SM_VALUE_OBJECTS, intent.values[0].kind);
    ASSERT_EQ(2, intent.values[0].as.objects.count);
    ASSERT_EQ(balls[0], intent.values[0].as.objects.items[0]);
    ASSERT_EQ(balls[1], intent.values[0].as.objects.items[1]);
    ASSERT_EQ(jar, intent.values[1].as.object);
    ASSERT_STR_EQ("items", intent.names[0]);
    ASSERT_STR_EQ(spec.forms[0], intent.form);
    ASSERT_EQ(0, intent.form_index);
    ASSERT_STR_EQ("get red balls from jar", intent.raw);
    sm_command_intent_clear(&intent);
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_bind(s, W, actor, actor, 1, "g all balls from jar",
                              &scene, &intent, &d));
    ASSERT_EQ(3, intent.values[0].as.objects.count);
    sm_command_intent_clear(&intent);
    sm_command_schema_release(s);
    PASS();
}
TEST durable_selector_and_describe(void)
{
    sm_command_spec spec = get_spec();
    sm_command_schema *s = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &s));
    sm_command_intent intent = {0};
    sm_command_diagnostic d = {0};
    sm_durable_id id = sm_object_durable(W, balls[0]);
    char line[64];
    snprintf(line, sizeof line, "get #%" PRId64 " from jar", id);
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_bind(s, W, actor, actor, 1, line, &scene, &intent, &d));
    ASSERT_EQ(1, intent.values[0].as.objects.count);
    ASSERT_EQ(balls[0], intent.values[0].as.objects.items[0]);
    sm_command_intent_clear(&intent);
    ASSERT_EQ(SM_COMMAND_AMBIGUOUS,
              sm_command_bind(s, W, actor, actor, 1, "get red ball from jar",
                              &scene, &intent, &d));
    char *text = NULL;
    ASSERT_EQ(SM_COMMAND_OK, sm_command_describe(W, &scene, &d, &text));
    ASSERT(text && strstr(text, "Which items?"));
    ASSERT(strstr(text, "red ball"));
    ASSERT(strstr(text, "Type a number or #id."));
    char needle[32];
    snprintf(needle, sizeof needle, "#%" PRId64, sm_object_durable(W, balls[0]));
    ASSERT(strstr(text, needle));
    free(text);
    sm_command_schema_release(s);
    PASS();
}
TEST singular_ambiguity_and_quantities(void)
{
    sm_command_spec spec = get_spec();
    sm_command_schema *s = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &s));
    sm_command_intent intent = {0};
    sm_command_diagnostic d = {0};
    ASSERT_EQ(SM_COMMAND_AMBIGUOUS,
              sm_command_bind(s, W, actor, actor, 1, "get red ball from jar",
                              &scene, &intent, &d));
    ASSERT_STR_EQ("items", d.argument);
    ASSERT_EQ(2, d.candidate_count);
    ASSERT_EQ(0, intent.argc);
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_bind(s, W, actor, actor, 1, "get 2 red balls from jar",
                              &scene, &intent, &d));
    ASSERT_EQ(2, intent.values[0].as.objects.count);
    sm_command_intent_clear(&intent);
    ASSERT_EQ(SM_COMMAND_AMBIGUOUS,
              sm_command_bind(s, W, actor, actor, 1, "get 1 red ball from jar",
                              &scene, &intent, &d));
    ASSERT_EQ(SM_COMMAND_NOT_FOUND,
              sm_command_bind(s, W, actor, actor, 1, "get 3 red balls from jar",
                              &scene, &intent, &d));
    sm_command_schema_release(s);
    PASS();
}
TEST ownership_and_inventory(void)
{
    sm_command_spec spec = {.id = "container.put",
                            .aliases = {"put"},
                            .alias_count = 1,
                            .forms = {"{items} (in|into|inside) {destination}"},
                            .form_count = 1,
                            .arg_count = 2,
                            .args = {{.name = "items",
                                      .kind = SM_ARG_OBJECTS,
                                      .scope = SM_SCOPE_INVENTORY},
                                     {.name = "destination",
                                      .kind = SM_ARG_OBJECT,
                                      .requires = "container",
                                      .receiver = true}}};
    for (size_t i = 3; i < 6; i++)
        entities[i].contained_by = actor;
    sm_command_schema *s = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &s));
    sm_command_intent intent = {0};
    sm_command_diagnostic d = {0};
    ASSERT_EQ(SM_COMMAND_OK, sm_command_bind(s, W, bag, actor, 2,
                                             "put all balls in my backpack",
                                             &scene, &intent, &d));
    ASSERT_EQ(3, intent.values[0].as.objects.count);
    ASSERT_EQ(bag, intent.values[1].as.object);
    sm_command_intent_clear(&intent);
    ASSERT_EQ(SM_COMMAND_AMBIGUOUS,
              sm_command_bind(s, W, bag, actor, 2,
                              "put all balls into backpack", &scene, &intent,
                              &d));
    entities[1].visible = false;
    ASSERT_EQ(SM_COMMAND_NOT_FOUND,
              sm_command_bind(s, W, bag, actor, 2,
                              "put all balls in my backpack", &scene, &intent,
                              &d));
    sm_command_schema_release(s);
    PASS();
}
TEST quoted_names_and_schema_validation(void)
{
    sm_command_spec spec = get_spec();
    sm_command_schema *s = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &s));
    entities[0].name = "jar from the cellar";
    sm_command_intent intent = {0};
    sm_command_diagnostic d = {0};
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_bind(s, W, actor, actor, 1,
                              "get blue ball from \"jar from the cellar\"",
                              &scene, &intent, &d));
    ASSERT_EQ(1, intent.values[0].as.objects.count);
    sm_command_intent_clear(&intent);
    ASSERT_EQ(SM_COMMAND_SYNTAX,
              sm_command_bind(s, W, actor, actor, 1, "get ball from \"jar",
                              &scene, &intent, &d));
    sm_command_schema_release(s);
    s = NULL;
    strcpy(spec.args[1].within, "items");
    ASSERT_EQ(SM_OBJECT_INVALID, sm_command_schema_create(&spec, &s));
    ASSERT(!s);
    spec = get_spec();
    strcpy(spec.forms[0], "{items} from {unknown}");
    ASSERT_EQ(SM_OBJECT_INVALID, sm_command_schema_create(&spec, &s));
    PASS();
}
static const sm_command_schema *found;
static uint64_t revision;
static size_t visited;
static bool capture(const sm_command_schema *s, sm_object_id definer,
                    uint64_t rev, void *u)
{
    (void)definer;
    (void)u;
    visited++;
    if (!found) {
        found = s;
        revision = rev;
        sm_command_schema_retain(s);
    }
    return true;
}
static bool allow(void *u, const sm_command_intent *i)
{
    (void)u;
    (void)i;
    return true;
}
static bool deny(void *u, const sm_command_intent *i)
{
    (void)u;
    (void)i;
    return false;
}
static sm_object_status count_native(void *u, const sm_verb_call *call,
                                     sm_value *out)
{
    (void)u;
    out->kind = SM_VALUE_INT;
    out->as.integer = (int64_t)call->args[0].as.objects.count;
    return SM_OBJECT_OK;
}
TEST metadata_and_code_versions(void)
{
    sm_command_spec spec = get_spec();
    sm_command_schema *schema = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &schema));
    const sm_command_schema *schemas[] = {schema};
    sm_verb_patch patch = {spec.id, {count_native, NULL, NULL}};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_patch_commands(W, actor, &patch, schemas, 1));
    sm_command_schema_release(schema);
    found = NULL;
    visited = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_commands(W, actor, capture, NULL));
    ASSERT_EQ(1, visited);
    ASSERT(found);
    sm_command_intent intent = {0};
    sm_command_diagnostic d = {0};
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_bind(found, W, actor, actor, revision,
                              "get red balls from jar", &scene, &intent, &d));
    sm_value out = {0};
    ASSERT_EQ(SM_OBJECT_INVALID,
              sm_command_execute(W, &intent, &scene, deny, NULL, &out));
    ASSERT_EQ(SM_OBJECT_OK,
              sm_command_execute(W, &intent, &scene, allow, NULL, &out));
    ASSERT_EQ(2, out.as.integer);
    scene.revision++;
    ASSERT_EQ(SM_OBJECT_STALE,
              sm_command_execute(W, &intent, &scene, allow, NULL, &out));
    scene.revision--;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, actor, &patch, 1));
    ASSERT_EQ(SM_OBJECT_STALE,
              sm_command_execute(W, &intent, &scene, allow, NULL, &out));
    sm_command_intent_clear(&intent);
    sm_value_clear(&out);
    sm_command_schema_release(found);
    found = NULL;
    PASS();
}
TEST competing_aliases_require_clarification(void)
{
    sm_command_spec a = get_spec(), b = get_spec();
    strcpy(b.id, "inventory.give");
    strcpy(b.aliases[0], "g*ive");
    b.alias_count = 1;
    sm_command_schema *sa = NULL, *sb = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&a, &sa));
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&b, &sb));
    const sm_command_schema *schemas[] = {sa, sb};
    sm_verb_patch patches[] = {{a.id, {count_native, NULL, NULL}},
                               {b.id, {count_native, NULL, NULL}}};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_patch_commands(W, actor, patches, schemas, 2));
    sm_command_intent intent = {0};
    ASSERT_EQ(SM_COMMAND_AMBIGUOUS,
              sm_command_interpret(W, actor, actor, "g red balls from jar",
                                   &scene, &intent, NULL));
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_interpret(W, actor, actor, "get red balls from jar",
                                   &scene, &intent, NULL));
    ASSERT_STR_EQ(a.id, intent.verb);
    sm_command_intent_clear(&intent);
    sm_command_schema_release(sa);
    sm_command_schema_release(sb);
    PASS();
}
TEST metadata_shadowing_is_breadth_first(void)
{
    sm_object_id a = make(), b = make(), deep = make();
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, actor, "a", a));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, actor, "b", b));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, a, "deep", deep));
    sm_command_spec spec = get_spec();
    sm_command_schema *schema = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &schema));
    const sm_command_schema *schemas[] = {schema};
    sm_verb_patch patch = {spec.id, {count_native, NULL, NULL}};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_patch_commands(W, deep, &patch, schemas, 1));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_patch(W, b, &patch, 1));
    found = NULL;
    visited = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_commands(W, actor, capture, NULL));
    ASSERT_EQ(0, visited);
    ASSERT(!found);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_remove_verb(W, b, spec.id));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_commands(W, actor, capture, NULL));
    ASSERT_EQ(1, visited);
    sm_command_schema_release(found);
    found = NULL;
    sm_command_schema_release(schema);
    PASS();
}
TEST bounded_parsing_and_target_lifetimes(void)
{
    sm_command_spec spec = get_spec();
    sm_command_schema *schema = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &schema));
    sm_command_intent intent = {0};
    char long_input[SM_COMMAND_INPUT + 1];
    memset(long_input, 'x', sizeof long_input - 1);
    long_input[sizeof long_input - 1] = 0;
    ASSERT_EQ(SM_COMMAND_LIMIT,
              sm_command_bind(schema, W, actor, actor, 1, long_input, &scene,
                              &intent, NULL));
    ASSERT_EQ(SM_COMMAND_NOT_FOUND,
              sm_command_bind(schema, W, actor, actor, 1,
                              "get invisible balls from jar", &scene, &intent,
                              NULL));
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_bind(schema, W, actor, actor, 1,
                              "get red balls from jar", &scene, &intent, NULL));
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(W, balls[0]));
    sm_value out = {0};
    ASSERT_EQ(SM_OBJECT_STALE,
              sm_command_execute(W, &intent, &scene, allow, NULL, &out));
    sm_command_intent_clear(&intent);
    sm_command_schema_release(schema);
    PASS();
}
TEST no_arguments_and_bounded_alternatives(void)
{
    sm_command_spec spec = {.id = "room.look",
                            .aliases = {"look"},
                            .alias_count = 1,
                            .forms = {""},
                            .form_count = 1};
    sm_command_schema *schema = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &schema));
    sm_command_intent intent = {0};
    ASSERT_EQ(SM_COMMAND_OK, sm_command_bind(schema, W, actor, actor, 1, "look",
                                             &scene, &intent, NULL));
    ASSERT_EQ(0, intent.argc);
    sm_command_intent_clear(&intent);
    sm_command_schema_release(schema);
    spec = (sm_command_spec){.id = "text.split",
                             .aliases = {"split"},
                             .alias_count = 1,
                             .forms = {"{a} {b} {c} {d}"},
                             .form_count = 1,
                             .arg_count = 4,
                             .args = {{.name = "a", .kind = SM_ARG_TEXT},
                                      {.name = "b", .kind = SM_ARG_TEXT},
                                      {.name = "c", .kind = SM_ARG_TEXT},
                                      {.name = "d", .kind = SM_ARG_TEXT}}};
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&spec, &schema));
    ASSERT_EQ(SM_COMMAND_LIMIT,
              sm_command_bind(
                  schema, W, actor, actor, 1,
                  "split a b c d e f g h i j k l m n o p q r s t u v w x y z",
                  &scene, &intent, NULL));
    ASSERT_EQ(0, intent.argc);
    sm_command_schema_release(schema);
    PASS();
}
TEST owned_target_collections(void)
{
    sm_object_id ids[] = {balls[0], balls[1]};
    sm_value v = {.kind = SM_VALUE_OBJECTS, .as.objects = {ids, 2}}, out = {0};
    ASSERT_EQ(SM_OBJECT_OK, sm_object_set(W, actor, "targets", &v));
    ids[0] = jar;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, actor, "targets", &out, NULL));
    ASSERT_EQ(balls[0], out.as.objects.items[0]);
    out.as.objects.items[0] = bag;
    sm_value_clear(&out);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_get(W, actor, "targets", &out, NULL));
    ASSERT_EQ(balls[0], out.as.objects.items[0]);
    sm_value_clear(&out);
    PASS();
}
#ifdef SM_COMMAND_FAULTS
static size_t fail_nth;
void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__wrap_malloc(size_t);
void *__wrap_calloc(size_t, size_t);
static bool fail_now(void) { return fail_nth && !--fail_nth; }
void *__wrap_malloc(size_t n) { return fail_now() ? NULL : __real_malloc(n); }
void *__wrap_calloc(size_t n, size_t size)
{
    return fail_now() ? NULL : __real_calloc(n, size);
}
TEST failed_schema_publication_keeps_old_grammar(void)
{
    sm_command_spec first = get_spec(), next = get_spec();
    strcpy(next.aliases[0], "fetch");
    next.alias_count = 1;
    sm_command_schema *old = NULL, *new_ = NULL;
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&first, &old));
    ASSERT_EQ(SM_OBJECT_OK, sm_command_schema_create(&next, &new_));
    sm_verb_patch patch = {first.id, {count_native, NULL, NULL}};
    const sm_command_schema *schemas[] = {old};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_object_patch_commands(W, actor, &patch, schemas, 1));
    uint64_t rev = sm_objects_revision(W);
    schemas[0] = new_;
    bool succeeded = false;
    for (size_t n = 1; n < 32; n++) {
        fail_nth = n;
        sm_object_status rc =
            sm_object_patch_commands(W, actor, &patch, schemas, 1);
        fail_nth = 0;
        if (rc == SM_OBJECT_OK) {
            succeeded = true;
            break;
        }
        ASSERT_EQ(SM_OBJECT_NOMEM, rc);
        ASSERT_EQ(rev, sm_objects_revision(W));
        sm_command_intent intent = {0};
        ASSERT_EQ(SM_COMMAND_OK, sm_command_interpret(W, actor, actor,
                                                      "get red balls from jar",
                                                      &scene, &intent, NULL));
        sm_command_intent_clear(&intent);
    }
    ASSERT(succeeded);
    sm_command_intent intent = {0};
    ASSERT_EQ(SM_COMMAND_NO_MATCH,
              sm_command_interpret(W, actor, actor, "get red balls from jar",
                                   &scene, &intent, NULL));
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_interpret(W, actor, actor, "fetch red balls from jar",
                                   &scene, &intent, NULL));
    sm_command_intent_clear(&intent);
    sm_command_schema_release(old);
    sm_command_schema_release(new_);
    PASS();
}
#endif
#ifdef SMAUG_PIGEON
TEST annotated_pigeon_command(void)
{
    sm_region_t *r = sm_region_create(65536, 4096);
    ASSERT(r);
    sm_pigeon_config cfg = {.region = r};
    const char *source =
        "class Commands {\n#!verb(id=\"inventory.get\", alias=\"get\", "
        "alias=\"take\")\n"
        "#!form = \"{items} from {source}\"\n"
        "#!arg_items(type=\"objects\", within=\"source\")\n"
        "#!arg_source(type=\"object\", requires=\"container\")\n"
        "static take(call) {\nif (call.form != \"{items} from {source}\") "
        "Fiber.abort(\"wrong form\")\nreturn "
        "call.args[\"items\"].count\n}\n}\n";
    ASSERT_EQ(SM_OBJECT_OK, sm_pigeon_install_commands(W, actor, &cfg, "game",
                                                       source, "Commands"));
    found = NULL;
    visited = 0;
    ASSERT_EQ(SM_OBJECT_OK, sm_object_commands(W, actor, capture, NULL));
    ASSERT(found);
    ASSERT_EQ(1, visited);
    sm_command_intent intent = {0};
    ASSERT_EQ(SM_COMMAND_OK,
              sm_command_bind(found, W, actor, actor, revision,
                              "get red balls from jar", &scene, &intent, NULL));
    sm_value out = {0};
    ASSERT_EQ(SM_OBJECT_OK,
              sm_command_execute(W, &intent, &scene, allow, NULL, &out));
    ASSERT_EQ(2.0, out.as.number);
    uint64_t old = sm_objects_revision(W);
    const char *bad = "class Commands "
                      "{\n#!verb(id=\"inventory.get\",alias=\"get\")\n#!form="
                      "\"{missing}\"\nstatic take(call) {}\n}\n";
    ASSERT_EQ(
        SM_OBJECT_COMPILE_ERROR,
        sm_pigeon_install_commands(W, actor, &cfg, "game", bad, "Commands"));
    ASSERT_EQ(old, sm_objects_revision(W));
    ASSERT_EQ(SM_OBJECT_OK,
              sm_command_execute(W, &intent, &scene, allow, NULL, &out));
    ASSERT_EQ(2.0, out.as.number);
    ASSERT_EQ(SM_OBJECT_OK, sm_pigeon_install_commands(W, actor, &cfg, "game",
                                                       source, "Commands"));
    ASSERT_EQ(SM_OBJECT_STALE,
              sm_command_execute(W, &intent, &scene, allow, NULL, &out));
    sm_command_intent_clear(&intent);
    sm_command_schema_release(found);
    found = NULL;
    sm_value_clear(&out);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(W, actor));
    sm_region_destroy(r);
    PASS();
}
TEST pigeon_put_with_named_receiver(void)
{
    sm_object_id part = make();
    ASSERT_EQ(SM_OBJECT_OK, sm_object_attach(W, bag, "container", part));
    sm_region_t *r = sm_region_create(65536, 4096);
    ASSERT(r);
    sm_pigeon_config cfg = {.region = r};
    const char *source =
        "class Containers {\n"
        "#!verb(id=\"container.put\",alias=\"put\")\n"
        "#!form=\"{items} (in|into|inside) {destination}\"\n"
        "#!arg_items(type=\"objects\",scope=\"inventory\")\n"
        "#!arg_destination(type=\"object\",requires=\"container\",bind="
        "\"receiver\")\n"
        "static put(call) {\nif (call.receiver != call.args[\"destination\"]) "
        "Fiber.abort(\"wrong receiver\")\n"
        "if (call.receiver == call.definer) Fiber.abort(\"missing "
        "part\")\nreturn call.args[\"items\"].count\n}\n}\n";
    ASSERT_EQ(SM_OBJECT_OK,
              sm_pigeon_install_commands(W, part, &cfg, "containers", source,
                                         "Containers"));
    for (size_t i = 3; i < 6; i++)
        entities[i].contained_by = actor;
    sm_command_intent intent = {0};
    sm_value out = {0};
    ASSERT_EQ(SM_COMMAND_OK, sm_command_interpret(
                                 W, bag, actor, "put all balls in my backpack",
                                 &scene, &intent, NULL));
    ASSERT_EQ(SM_OBJECT_OK,
              sm_command_execute(W, &intent, &scene, allow, NULL, &out));
    ASSERT_EQ(3.0, out.as.number);
    sm_command_intent_clear(&intent);
    sm_value_clear(&out);
    ASSERT_EQ(SM_OBJECT_OK, sm_object_delete(W, part));
    sm_region_destroy(r);
    PASS();
}
#endif
SUITE(commands)
{
    GREATEST_SET_SETUP_CB(setup, NULL);
    GREATEST_SET_TEARDOWN_CB(teardown, NULL);
    RUN_TEST(no_arguments_and_bounded_alternatives);
    RUN_TEST(owned_target_collections);
#ifdef SM_COMMAND_FAULTS
    RUN_TEST(failed_schema_publication_keeps_old_grammar);
#endif
    RUN_TEST(competing_aliases_require_clarification);
    RUN_TEST(metadata_shadowing_is_breadth_first);
    RUN_TEST(bounded_parsing_and_target_lifetimes);
    RUN_TEST(plural_scoped_targets);
    RUN_TEST(durable_selector_and_describe);
    RUN_TEST(singular_ambiguity_and_quantities);
    RUN_TEST(ownership_and_inventory);
    RUN_TEST(quoted_names_and_schema_validation);
    RUN_TEST(metadata_and_code_versions);
#ifdef SMAUG_PIGEON
    RUN_TEST(annotated_pigeon_command);
    RUN_TEST(pigeon_put_with_named_receiver);
#endif
}
GREATEST_MAIN_DEFS();
int main(int argc, char **argv)
{
    GREATEST_MAIN_BEGIN();
    sm_alloc_system_init();
    RUN_SUITE(commands);
    sm_alloc_system_shutdown();
    GREATEST_MAIN_END();
}
