/*
 * sm_command.h - Immutable command schemas and bounded, read-only intent
 * binding. Patterns contain named captures and literal alternatives. Resolution
 * consumes an explicit host scene, never executes game code, and never guesses
 * among ambiguous singular objects. Scene ownership/visibility is
 * authoritative. All composition lookup remains in sm_object's breadth-first
 * dispatcher. Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef SM_COMMAND_H
#define SM_COMMAND_H
#include "sm_object.h"
#define SM_COMMAND_ARGS 8u
#define SM_COMMAND_FORMS 8u
#define SM_COMMAND_ALIASES 8u
#define SM_COMMAND_TARGETS 128u
#define SM_COMMAND_WORD 64u
#define SM_COMMAND_FORM 256u
#define SM_COMMAND_INPUT 2048u

typedef enum { SM_ARG_OBJECT, SM_ARG_OBJECTS, SM_ARG_TEXT } sm_argument_kind;
typedef enum { SM_SCOPE_VISIBLE, SM_SCOPE_INVENTORY } sm_argument_scope;
typedef struct sm_argument_spec {
    char name[SM_COMMAND_WORD];
    sm_argument_kind kind;
    sm_argument_scope scope;
    char within[SM_COMMAND_WORD]; /* named single-object argument dependency */
    char
        requires[
            SM_COMMAND_WORD]; /* host capability, not a class/base */
    bool receiver;
} sm_argument_spec;
typedef struct sm_command_spec {
    char id[SM_COMMAND_WORD];
    char aliases[SM_COMMAND_ALIASES][SM_COMMAND_WORD];
    size_t alias_count;
    char forms[SM_COMMAND_FORMS][SM_COMMAND_FORM];
    size_t form_count;
    sm_argument_spec args[SM_COMMAND_ARGS];
    size_t arg_count;
} sm_command_spec;
typedef struct sm_command_schema sm_command_schema;
sm_object_status sm_command_schema_create(const sm_command_spec *,
                                          sm_command_schema **);
void sm_command_schema_retain(const sm_command_schema *);
void sm_command_schema_release(const sm_command_schema *);
const sm_command_spec *sm_command_schema_spec(const sm_command_schema *);

/* Each phrase matches explicit noun/plural aliases and adjective vocabulary.
 * Lists contain single words except the exact display name, which can be
 * quoted. contained_by is immediate containment, separate from behavior
 * composition. No implicit recursive search through closed/nested containers is
 * performed. */
typedef struct sm_command_entity {
    sm_object_id id, contained_by, owner;
    const char *name;
    const char *const *nouns;
    size_t noun_count;
    const char *const *plurals;
    size_t plural_count;
    const char *const *adjectives;
    size_t adjective_count;
    const char *const *capabilities;
    size_t capability_count;
    bool visible;
} sm_command_entity;
typedef struct sm_command_scene {
    const sm_command_entity *entities;
    size_t count;
    uint64_t
        revision; /* host must change this when relevant world state changes */
} sm_command_scene;
typedef enum {
    SM_COMMAND_OK,
    SM_COMMAND_NO_MATCH,
    SM_COMMAND_SYNTAX,
    SM_COMMAND_NOT_FOUND,
    SM_COMMAND_AMBIGUOUS,
    SM_COMMAND_LIMIT,
    SM_COMMAND_INVALID,
    SM_COMMAND_NOMEM,
    SM_COMMAND_STALE
} sm_command_status;
typedef struct sm_command_diagnostic {
    char argument[SM_COMMAND_WORD];
    sm_object_id candidates[SM_COMMAND_TARGETS];
    size_t candidate_count;
} sm_command_diagnostic;
typedef struct sm_command_intent {
    char verb[SM_COMMAND_WORD];
    sm_object_id actor, receiver;
    uint64_t code_revision, scene_revision;
    char names[SM_COMMAND_ARGS][SM_COMMAND_WORD];
    sm_value values[SM_COMMAND_ARGS];
    size_t argc;
    char raw[SM_COMMAND_INPUT];
    char form[SM_COMMAND_FORM];
    size_t form_index;
} sm_command_intent;
/* Intents must start zero-initialized; clear before reuse. Failed bind leaves
 * them unchanged. Diagnostic candidate IDs are ephemeral, not authorization.
 * SM_COMMAND_OK is an interpretation only, never permission to act. */
void sm_command_intent_clear(sm_command_intent *);
sm_command_status sm_command_bind(const sm_command_schema *, sm_objects *,
                                  sm_object_id receiver, sm_object_id actor,
                                  uint64_t code_revision, const char *input,
                                  const sm_command_scene *, sm_command_intent *,
                                  sm_command_diagnostic *);
/* Discover command providers with BFS, prefer exact aliases over abbreviations,
 * and reject ambiguous competing interpretations. At most 128 schemas
 * inspected. */
sm_command_status sm_command_interpret(sm_objects *, sm_object_id receiver,
                                       sm_object_id actor, const char *input,
                                       const sm_command_scene *,
                                       sm_command_intent *,
                                       sm_command_diagnostic *);
/* Player-facing clarification. Text is malloc'd on OK. */
sm_command_status sm_command_describe(sm_objects *, const sm_command_scene *,
                                      const sm_command_diagnostic *,
                                      char **text);
/* Rebind/revalidate after clarification or world/code changes. No legacy
 * fallback on parse/authorization errors. Execution requires a host
 * authorization callback; aliases and annotations cannot grant authority. */
typedef bool (*sm_command_authorize_fn)(void *, const sm_command_intent *);
sm_object_status sm_command_execute(sm_objects *, const sm_command_intent *,
                                    const sm_command_scene *,
                                    sm_command_authorize_fn, void *,
                                    sm_value *);
#endif
