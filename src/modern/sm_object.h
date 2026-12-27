/*
 * sm_object.h - MOO-style state and verbs over an ordered composition graph.
 * All operations belong to one game thread. Objects have parts, never bases.
 * Lookup is breadth-first (self first; attachment order breaks equal-depth
 * ties), cycle-safe, and visits each object once. Values returned by get/call
 * are owned copies: initialize output to zero, release with sm_value_clear.
 * Native and VM-backed verbs share reference-counted code versions; replacing
 * code does not change properties or invalidate an executing version.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef SM_OBJECT_H
#define SM_OBJECT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint64_t sm_object_id;
typedef int64_t sm_durable_id;
#define SM_OBJECT_NONE UINT64_C(0)
#define SM_DURABLE_NONE INT64_C(0)
typedef struct sm_objects sm_objects;
typedef enum {
    SM_OBJECT_OK,
    SM_OBJECT_INVALID,
    SM_OBJECT_NOT_FOUND,
    SM_OBJECT_NOMEM,
    SM_OBJECT_EXISTS,
    SM_OBJECT_BUSY,
    SM_OBJECT_COMPILE_ERROR,
    SM_OBJECT_CALL_ERROR,
    SM_OBJECT_STALE,
    SM_OBJECT_DENIED,
    SM_OBJECT_CYCLE
} sm_object_status;
typedef enum {
    SM_VALUE_NIL,
    SM_VALUE_BOOL,
    SM_VALUE_INT,
    SM_VALUE_NUMBER,
    SM_VALUE_STRING,
    SM_VALUE_OBJECT,
    SM_VALUE_OBJECTS
} sm_value_kind;
typedef struct sm_value {
    sm_value_kind kind;
    union {
        bool boolean;
        int64_t integer;
        double number;
        char *string;
        sm_object_id object;
        struct {
            sm_object_id *items;
            size_t count;
        } objects;
    } as;
} sm_value;
void sm_value_clear(sm_value *value);
/* Copies strings. Destination must be zero-initialized or a valid owned value.
 */
sm_object_status sm_value_copy(sm_value *out, const sm_value *value);

typedef struct sm_verb_call {
    sm_objects *objects;
    sm_object_id receiver; /* original target, even for a part's verb */
    sm_object_id definer;  /* part on which this verb was found */
    sm_object_id actor;    /* identity supplied by trusted host */
    const char *name;
    const sm_value *args;
    size_t argc;
    uint64_t revision;
    const char *const *arg_names; /* NULL for positional legacy calls */
    const char *raw;
    const char *form; /* matched grammar, NULL for direct calls */
} sm_verb_call;
typedef sm_object_status (*sm_verb_fn)(void *code, const sm_verb_call *call,
                                       sm_value *result);
typedef void (*sm_code_release_fn)(void *code);
typedef struct sm_verb_code {
    sm_verb_fn invoke;
    void *code;
    sm_code_release_fn release;
} sm_verb_code;

sm_objects *sm_objects_create(void);
/* BUSY during invocation/traversal/compile/release hooks; never frees on BUSY.
 */
sm_object_status sm_objects_destroy(sm_objects *objects);
sm_object_status sm_object_create(sm_objects *objects, sm_object_id *out);
/* Restore a previously saved durable ID. IDs are positive int64 and never reused. */
sm_object_status sm_object_create_durable(sm_objects *objects, sm_durable_id,
                                          sm_object_id *out);
sm_object_status sm_object_delete(sm_objects *objects, sm_object_id object);
bool sm_object_alive(const sm_objects *objects, sm_object_id object);
sm_durable_id sm_object_durable(const sm_objects *, sm_object_id);
sm_object_id sm_object_from_durable(const sm_objects *, sm_durable_id);
/* Next ID that sm_object_create will allocate. Never decreases. */
sm_durable_id sm_objects_next_durable(const sm_objects *);
/* Raise the allocator so restored worlds do not reuse deleted IDs. */
sm_object_status sm_objects_advance_durable(sm_objects *, sm_durable_id next);
typedef bool (*sm_object_visit_fn)(sm_object_id object, size_t depth,
                                   void *user);
/* Local built-ins cannot be shadowed through composition or generic set.
 * Native metadata setters are trusted host operations, not script authority. */
typedef enum {
    SM_CREATE_OWNER,
    SM_CREATE_PUBLIC,
    SM_CREATE_ALLOWLIST,
    SM_CREATE_CLOSED
} sm_creation_policy;
#define SM_OBJECT_CONTAINER UINT64_C(1)
#define SM_OBJECT_OPEN UINT64_C(2)
#define SM_OBJECT_PORTABLE UINT64_C(4)
#define SM_OBJECT_LOCKED UINT64_C(8)
#define SM_OBJECT_PLAYER UINT64_C(16)
#define SM_OBJECT_ROOM UINT64_C(32)
#define SM_OBJECT_THING UINT64_C(64)
#define SM_OBJECT_PROTOTYPE UINT64_C(128)
#define SM_OBJECT_HIDDEN UINT64_C(256)
#define SM_OBJECT_APP_FLAGS UINT64_C(0xffff0000)
#define SM_OBJECT_USER_FLAGS                                                   \
    (SM_OBJECT_CONTAINER | SM_OBJECT_OPEN | SM_OBJECT_PORTABLE |               \
     SM_OBJECT_LOCKED | SM_OBJECT_APP_FLAGS)
typedef struct sm_object_info {
    sm_object_id owner, location, prototype;
    uint64_t flags;
    sm_creation_policy creation_policy;
} sm_object_info;
sm_object_status sm_object_info_get(const sm_objects *, sm_object_id,
                                    sm_object_info *);
sm_object_status sm_object_prototype_set(sm_objects *, sm_object_id,
                                         sm_object_id prototype);
sm_object_status sm_object_owner_set(sm_objects *, sm_object_id,
                                     sm_object_id owner);
sm_object_status sm_object_flags_set(sm_objects *, sm_object_id,
                                     uint64_t flags);
sm_object_status sm_object_creation_set(sm_objects *, sm_object_id,
                                        sm_creation_policy,
                                        const sm_object_id *creators,
                                        size_t count);
sm_object_status sm_object_instantiate(sm_objects *, sm_object_id prototype,
                                       sm_object_id creator, sm_object_id *out);
sm_object_status sm_object_contents(sm_objects *, sm_object_id, sm_value *out);
sm_object_status sm_object_can_move_many(sm_objects *, const sm_object_id *,
                                         size_t, sm_object_id destination);
sm_object_status sm_object_move_many(sm_objects *, const sm_object_id *, size_t,
                                     sm_object_id destination);
sm_object_status sm_object_move(sm_objects *, sm_object_id,
                                sm_object_id destination);
/* Enumerate all live objects without graph recursion; no mutation in visitors.
 */
sm_object_status sm_objects_each(sm_objects *, sm_object_visit_fn, void *);
uint64_t sm_objects_state_revision(const sm_objects *);

/* A role can have many targets; the same target can appear under many roles.
 * Duplicate (role,target) edges return EXISTS. Cycles are allowed and bounded.
 */
sm_object_status sm_object_attach(sm_objects *, sm_object_id owner,
                                  const char *role, sm_object_id part);
sm_object_status sm_object_detach(sm_objects *, sm_object_id owner,
                                  const char *role, sm_object_id part);

/* Structural mutation is rejected during a walk; false stops successfully. */
sm_object_status sm_object_walk(sm_objects *, sm_object_id root,
                                sm_object_visit_fn visit, void *user);
/* Set/remove affect only the receiver. Get resolves self and parts by BFS. */
sm_object_status sm_object_set(sm_objects *, sm_object_id, const char *,
                               const sm_value *);
sm_object_status sm_object_get(sm_objects *, sm_object_id, const char *,
                               sm_value *, sm_object_id *definer);
sm_object_status sm_object_remove_property(sm_objects *, sm_object_id,
                                           const char *);
/* A patch is atomic across this object's named verbs. No mutation on failure.
 * Ownership of every code context transfers only on success. Duplicate names
 * are rejected. revision increments once per successful patch, not per verb.
 * Release hooks must not mutate this runtime; attempts return BUSY. */
typedef struct sm_verb_patch {
    const char *name;
    sm_verb_code code;
} sm_verb_patch;
sm_object_status sm_object_patch(sm_objects *, sm_object_id,
                                 const sm_verb_patch *, size_t count);
sm_object_status sm_object_remove_verb(sm_objects *, sm_object_id,
                                       const char *);
sm_object_status sm_object_call(sm_objects *, sm_object_id receiver,
                                sm_object_id actor, const char *name,
                                const sm_value *args, size_t argc,
                                sm_value *result);
/* Lookup without invoking. Returns NOT_FOUND only for a missing binding. */
sm_object_status sm_object_verb_revision(sm_objects *, sm_object_id,
                                         const char *, uint64_t *);
uint64_t sm_objects_revision(const sm_objects *objects);

/* Command schemas and code publish in the same binding transaction. Schemas
 * are retained on success; caller retains its own references on every status.
 */
typedef struct sm_command_schema sm_command_schema;
sm_object_status sm_object_patch_commands(sm_objects *, sm_object_id,
                                          const sm_verb_patch *,
                                          const sm_command_schema *const *,
                                          size_t);
typedef bool (*sm_command_visit_fn)(const sm_command_schema *,
                                    sm_object_id definer, uint64_t revision,
                                    void *user);
/* Enumerate local schemas in the world registry, without graph lookup. */
sm_object_status sm_objects_commands(sm_objects *, sm_command_visit_fn, void *);
sm_object_status sm_object_commands(sm_objects *, sm_object_id receiver,
                                    sm_command_visit_fn, void *);
sm_object_status sm_object_call_named(sm_objects *, sm_object_id receiver,
                                      sm_object_id actor, const char *name,
                                      const char *const *arg_names,
                                      const sm_value *args, size_t argc,
                                      const char *raw, const char *form,
                                      uint64_t expected_revision,
                                      sm_value *result);

/* Wren-fork integration boundary. prepare must compile in isolation: do not
 * execute module initializers or mutate live state. It returns a callable with
 * retained VM/handle ownership. Release all handles/VMs in code.release. Any
 * partially prepared context must be returned even on failure, for cleanup.
 * One VM generation per prepared module is a safe initial implementation.
 * The host is responsible for VM fuel limits, foreign bindings and authority.
 * This interface does not assume stock Wren bytecode or class semantics. */
typedef struct sm_script_backend {
    void *user;
    sm_object_status (*prepare)(void *user, const char *module,
                                const char *source, const char *entry,
                                sm_verb_code *out);
} sm_script_backend;
typedef struct sm_script_patch {
    const char *name, *module, *source, *entry;
} sm_script_patch;
sm_object_status sm_object_reload(sm_objects *, sm_object_id,
                                  const sm_script_backend *,
                                  const sm_script_patch *, size_t count);

typedef bool (*sm_object_edge_fn)(const char *role, sm_object_id target,
                                  size_t ordinal, void *);
sm_object_status sm_object_parts(sm_objects *, sm_object_id, sm_object_edge_fn,
                                 void *);
typedef bool (*sm_object_prop_fn)(const char *name, const sm_value *, void *);
sm_object_status sm_object_properties(sm_objects *, sm_object_id,
                                      sm_object_prop_fn, void *);
/* Retain Pigeon package source for restart. Replaces the same module+class. */
sm_object_status sm_object_script_store(sm_objects *, sm_object_id,
                                        const char *module,
                                        const char *class_name,
                                        const char *source);
typedef bool (*sm_object_script_fn)(const char *module, const char *class_name,
                                    const char *source, void *);
sm_object_status sm_object_scripts(sm_objects *, sm_object_id,
                                   sm_object_script_fn, void *);
#endif
