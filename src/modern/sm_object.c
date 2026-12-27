/* Ordered composition storage and transactional verb publication.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#include "sm_object.h"
#include "sm_command.h"
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *role;
    sm_object_id target;
} edge;
typedef struct {
    char *name;
    sm_value value;
} property;
typedef struct binding {
    size_t refs;
    uint64_t revision;
    sm_verb_code code;
    const sm_command_schema *schema;
} binding;
typedef struct {
    char *name;
    binding *body;
} verb;
typedef struct {
    char *module, *class_name, *source;
} script_pkg;
typedef struct {
    uint32_t generation;
    bool alive;
    sm_durable_id durable;
    sm_object_info info;
    sm_object_id *creators;
    size_t creator_count;
    edge *parts;
    size_t part_count;
    property *props;
    size_t prop_count;
    verb *verbs;
    size_t verb_count;
    script_pkg *scripts;
    size_t script_count;
} object;
struct sm_objects {
    object *slots;
    size_t count;
    uint64_t revision, state_revision;
    sm_durable_id next_durable;
    size_t walking, calling, hooks;
};
static bool builtin(const char *s)
{
    return s && (!strcmp(s, "owner") || !strcmp(s, "location") ||
                 !strcmp(s, "_location") || !strcmp(s, "contents") ||
                 !strcmp(s, "flags") || !strcmp(s, "creation_policy") ||
                 !strcmp(s, "creators") || !strcmp(s, "prototype"));
}
static bool named(const char *s) { return s && *s && strlen(s) <= 255; }
static char *copy_string(const char *s)
{
    size_t n = strlen(s);
    if (n == SIZE_MAX)
        return NULL;
    char *p = malloc(n + 1);
    if (p)
        memcpy(p, s, n + 1);
    return p;
}
static void *array_alloc(size_t count, size_t size)
{
    return count && count <= SIZE_MAX / size ? calloc(count, size) : NULL;
}
static object *find(const sm_objects *w, sm_object_id id)
{
    uint32_t slot = (uint32_t)id;
    if (!w || !slot || (size_t)slot > w->count)
        return NULL;
    object *o = &w->slots[slot - 1];
    return o->alive && o->generation == (uint32_t)(id >> 32) ? o : NULL;
}
static sm_object_id identity(const sm_objects *w, size_t i)
{
    return ((uint64_t)w->slots[i].generation << 32) | (uint32_t)(i + 1);
}
static bool busy(const sm_objects *w) { return w->walking || w->hooks; }
void sm_value_clear(sm_value *v)
{
    if (v) {
        if (v->kind == SM_VALUE_STRING)
            free(v->as.string);
        if (v->kind == SM_VALUE_OBJECTS)
            free(v->as.objects.items);
        memset(v, 0, sizeof(*v));
    }
}
sm_object_status sm_value_copy(sm_value *out, const sm_value *v)
{
    if (!out || !v || v->kind < SM_VALUE_NIL || v->kind > SM_VALUE_OBJECTS ||
        (v->kind == SM_VALUE_STRING && !v->as.string))
        return SM_OBJECT_INVALID;
    sm_value tmp = *v;
    if (v->kind == SM_VALUE_STRING &&
        !(tmp.as.string = copy_string(v->as.string)))
        return SM_OBJECT_NOMEM;
    if (v->kind == SM_VALUE_OBJECTS) {
        if (v->as.objects.count > SIZE_MAX / sizeof(sm_object_id) ||
            (v->as.objects.count && !v->as.objects.items))
            return SM_OBJECT_INVALID;
        tmp.as.objects.items = NULL;
        if (v->as.objects.count) {
            tmp.as.objects.items =
                malloc(v->as.objects.count * sizeof(sm_object_id));
            if (!tmp.as.objects.items)
                return SM_OBJECT_NOMEM;
            memcpy(tmp.as.objects.items, v->as.objects.items,
                   v->as.objects.count * sizeof(sm_object_id));
        }
    }
    sm_value_clear(out);
    *out = tmp;
    return SM_OBJECT_OK;
}
sm_objects *sm_objects_create(void)
{
    sm_objects *w = calloc(1, sizeof(*w));
    if (w) {
        w->state_revision = 1;
        w->next_durable = 1;
    }
    return w;
}
bool sm_object_alive(const sm_objects *w, sm_object_id id)
{
    return find(w, id) != NULL;
}
static void release_code(sm_objects *w, sm_verb_code *code)
{
    w->hooks++;
    if (code->release)
        code->release(code->code);
    w->hooks--;
}
static void unref(sm_objects *w, binding *b)
{
    if (b && --b->refs == 0) {
        release_code(w, &b->code);
        sm_command_schema_release(b->schema);
        free(b);
    }
}
static void clear_object(sm_objects *w, object *o)
{
    for (size_t i = 0; i < o->part_count; i++)
        free(o->parts[i].role);
    for (size_t i = 0; i < o->prop_count; i++) {
        free(o->props[i].name);
        sm_value_clear(&o->props[i].value);
    }
    for (size_t i = 0; i < o->verb_count; i++) {
        free(o->verbs[i].name);
        unref(w, o->verbs[i].body);
    }
    free(o->creators);
    o->creators = NULL;
    o->creator_count = 0;
    for (size_t i = 0; i < o->script_count; i++) {
        free(o->scripts[i].module);
        free(o->scripts[i].class_name);
        free(o->scripts[i].source);
    }
    free(o->scripts);
    free(o->parts);
    free(o->props);
    free(o->verbs);
    o->parts = NULL;
    o->props = NULL;
    o->verbs = NULL;
    o->scripts = NULL;
    o->part_count = o->prop_count = o->verb_count = o->script_count = 0;
    o->durable = 0;
}
sm_object_status sm_objects_destroy(sm_objects *w)
{
    if (!w)
        return SM_OBJECT_OK;
    if (busy(w) || w->calling)
        return SM_OBJECT_BUSY;
    for (size_t i = 0; i < w->count; i++)
        w->slots[i].alive = false;
    for (size_t i = 0; i < w->count; i++)
        clear_object(w, &w->slots[i]);
    free(w->slots);
    free(w);
    return SM_OBJECT_OK;
}
static sm_object_status alloc_slot(sm_objects *w, sm_durable_id durable,
                                   sm_object_id *out)
{
    if (!w || !out)
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX || durable <= 0)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < w->count; i++)
        if (w->slots[i].alive && w->slots[i].durable == durable)
            return SM_OBJECT_EXISTS;
    size_t i;
    for (i = 0; i < w->count; i++)
        if (!w->slots[i].alive && w->slots[i].generation < UINT32_MAX)
            break;
    if (i == w->count) {
        if (w->count == UINT32_MAX || w->count >= SIZE_MAX / sizeof(object) - 1)
            return SM_OBJECT_NOMEM;
        object *slots = realloc(w->slots, (w->count + 1) * sizeof(*slots));
        if (!slots)
            return SM_OBJECT_NOMEM;
        w->slots = slots;
        memset(&slots[w->count++], 0, sizeof(*slots));
    }
    uint32_t gen = w->slots[i].generation + 1;
    memset(&w->slots[i], 0, sizeof(w->slots[i]));
    w->slots[i].generation = gen;
    w->slots[i].alive = true;
    w->slots[i].durable = durable;
    if (durable >= w->next_durable) {
        if (durable == INT64_MAX)
            w->next_durable = INT64_MAX;
        else
            w->next_durable = durable + 1;
    }
    w->state_revision++;
    *out = identity(w, i);
    return SM_OBJECT_OK;
}
sm_object_status sm_object_create(sm_objects *w, sm_object_id *out)
{
    if (!w)
        return SM_OBJECT_INVALID;
    if (w->next_durable == INT64_MAX)
        return SM_OBJECT_INVALID;
    return alloc_slot(w, w->next_durable, out);
}
sm_object_status sm_object_create_durable(sm_objects *w, sm_durable_id durable,
                                          sm_object_id *out)
{
    return alloc_slot(w, durable, out);
}
sm_durable_id sm_object_durable(const sm_objects *w, sm_object_id id)
{
    object *o = find(w, id);
    return o ? o->durable : 0;
}
sm_object_id sm_object_from_durable(const sm_objects *w, sm_durable_id durable)
{
    if (!w || durable <= 0)
        return 0;
    for (size_t i = 0; i < w->count; i++)
        if (w->slots[i].alive && w->slots[i].durable == durable)
            return identity(w, i);
    return 0;
}
sm_durable_id sm_objects_next_durable(const sm_objects *w)
{
    return w ? w->next_durable : 0;
}
sm_object_status sm_objects_advance_durable(sm_objects *w, sm_durable_id next)
{
    if (!w || next <= 0)
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (next > w->next_durable)
        w->next_durable = next;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_delete(sm_objects *w, sm_object_id id)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < w->count; i++)
        if (w->slots[i].alive && w->slots[i].info.location == id)
            return SM_OBJECT_BUSY;
    o->alive = false;
    clear_object(w, o);
    w->state_revision++;
    /* Remove incoming edges so stale targets never accumulate. */
    for (size_t i = 0; i < w->count; i++) {
        object *s = &w->slots[i];
        if (s->info.owner == id)
            s->info.owner = 0;
        if (s->info.prototype == id)
            s->info.prototype = 0;
        size_t n = 0;
        for (size_t j = 0; j < s->part_count; j++) {
            if (s->parts[j].target == id)
                free(s->parts[j].role);
            else
                s->parts[n++] = s->parts[j];
        }
        s->part_count = n;
    }
    return SM_OBJECT_OK;
}
sm_object_status sm_object_attach(sm_objects *w, sm_object_id owner,
                                  const char *role, sm_object_id part)
{
    object *o = find(w, owner);
    if (!o || !find(w, part))
        return SM_OBJECT_NOT_FOUND;
    if (!named(role))
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < o->part_count; i++)
        if (o->parts[i].target == part && !strcmp(o->parts[i].role, role))
            return SM_OBJECT_EXISTS;
    if (o->part_count >= SIZE_MAX / sizeof(edge) - 1)
        return SM_OBJECT_NOMEM;
    char *name = copy_string(role);
    if (!name)
        return SM_OBJECT_NOMEM;
    edge *p = realloc(o->parts, (o->part_count + 1) * sizeof(*p));
    if (!p) {
        free(name);
        return SM_OBJECT_NOMEM;
    }
    o->parts = p;
    o->parts[o->part_count++] = (edge){name, part};
    w->state_revision++;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_detach(sm_objects *w, sm_object_id owner,
                                  const char *role, sm_object_id part)
{
    object *o = find(w, owner);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (!named(role))
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < o->part_count; i++)
        if (o->parts[i].target == part && !strcmp(o->parts[i].role, role)) {
            free(o->parts[i].role);
            memmove(o->parts + i, o->parts + i + 1,
                    (o->part_count - i - 1) * sizeof(edge));
            o->part_count--;
            if (!strcmp(role, "prototype") && o->info.prototype == part)
                o->info.prototype = 0;
            w->state_revision++;
            return SM_OBJECT_OK;
        }
    return SM_OBJECT_NOT_FOUND;
}
typedef struct {
    sm_object_id id;
    size_t depth;
} visit_item;
sm_object_status sm_object_walk(sm_objects *w, sm_object_id root,
                                sm_object_visit_fn visit, void *user)
{
    if (!find(w, root))
        return SM_OBJECT_NOT_FOUND;
    if (!visit)
        return SM_OBJECT_INVALID;
    visit_item *queue = array_alloc(w->count, sizeof(*queue));
    bool *seen = array_alloc(w->count, sizeof(*seen));
    if (!queue || !seen) {
        free(queue);
        free(seen);
        return SM_OBJECT_NOMEM;
    }
    size_t head = 0, tail = 1;
    queue[0] = (visit_item){root, 0};
    seen[(uint32_t)root - 1] = true;
    w->walking++;
    while (head < tail) {
        visit_item item = queue[head++];
        object *o = find(w, item.id);
        if (!visit(item.id, item.depth, user))
            break;
        for (size_t i = 0; i < o->part_count; i++) {
            sm_object_id id = o->parts[i].target;
            size_t slot = (uint32_t)id - 1;
            if (find(w, id) && !seen[slot]) {
                seen[slot] = true;
                queue[tail++] = (visit_item){id, item.depth + 1};
            }
        }
    }
    w->walking--;
    free(queue);
    free(seen);
    return SM_OBJECT_OK;
}
sm_object_status sm_object_set(sm_objects *w, sm_object_id id, const char *name,
                               const sm_value *value)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (builtin(name))
        return SM_OBJECT_DENIED;
    if (!named(name) || !value)
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < o->prop_count; i++)
        if (!strcmp(o->props[i].name, name)) {
            sm_object_status rc = sm_value_copy(&o->props[i].value, value);
            if (rc == SM_OBJECT_OK)
                w->state_revision++;
            return rc;
        }
    if (o->prop_count >= SIZE_MAX / sizeof(property) - 1)
        return SM_OBJECT_NOMEM;
    property p = {0};
    p.name = copy_string(name);
    if (!p.name)
        return SM_OBJECT_NOMEM;
    sm_object_status rc = sm_value_copy(&p.value, value);
    if (rc != SM_OBJECT_OK) {
        free(p.name);
        return rc;
    }
    property *props = realloc(o->props, (o->prop_count + 1) * sizeof(*props));
    if (!props) {
        free(p.name);
        sm_value_clear(&p.value);
        return SM_OBJECT_NOMEM;
    }
    o->props = props;
    o->props[o->prop_count++] = p;
    w->state_revision++;
    return SM_OBJECT_OK;
}
typedef struct {
    sm_objects *w;
    const char *name;
    sm_object_id definer;
    property *prop;
    binding *body;
} lookup;
static bool lookup_property(sm_object_id id, size_t depth, void *user)
{
    lookup *l = user;
    object *o = find(l->w, id);
    (void)depth;
    for (size_t i = 0; i < o->prop_count; i++)
        if (!strcmp(o->props[i].name, l->name)) {
            l->prop = &o->props[i];
            l->definer = id;
            return false;
        }
    return true;
}
static bool lookup_verb(sm_object_id id, size_t depth, void *user)
{
    lookup *l = user;
    object *o = find(l->w, id);
    (void)depth;
    for (size_t i = 0; i < o->verb_count; i++)
        if (!strcmp(o->verbs[i].name, l->name)) {
            l->body = o->verbs[i].body;
            l->definer = id;
            return false;
        }
    return true;
}
sm_object_status sm_object_get(sm_objects *w, sm_object_id id, const char *name,
                               sm_value *out, sm_object_id *definer)
{
    if (!named(name) || !out)
        return SM_OBJECT_INVALID;
    if (builtin(name)) {
        object *o = find(w, id);
        if (!o)
            return SM_OBJECT_NOT_FOUND;
        sm_value v = {0};
        sm_object_status rc;
        if (!strcmp(name, "contents"))
            rc = sm_object_contents(w, id, &v);
        else if (!strcmp(name, "creators")) {
            v.kind = SM_VALUE_OBJECTS;
            v.as.objects.items = o->creators;
            v.as.objects.count = o->creator_count;
            rc = sm_value_copy(out, &v);
            if (rc == SM_OBJECT_OK && definer)
                *definer = id;
            return rc;
        } else {
            if (!strcmp(name, "flags")) {
                v.kind = SM_VALUE_INT;
                v.as.integer = (int64_t)o->info.flags;
            } else if (!strcmp(name, "creation_policy")) {
                v.kind = SM_VALUE_INT;
                v.as.integer = o->info.creation_policy;
            } else {
                v.kind = SM_VALUE_OBJECT;
                v.as.object = !strcmp(name, "owner")       ? o->info.owner
                              : !strcmp(name, "prototype") ? o->info.prototype
                                                           : o->info.location;
            }
            rc = SM_OBJECT_OK;
        }
        if (rc == SM_OBJECT_OK) {
            sm_value_clear(out);
            *out = v;
            if (definer)
                *definer = id;
        }
        return rc;
    }
    lookup l = {0};
    l.w = w;
    l.name = name;
    sm_object_status rc = sm_object_walk(w, id, lookup_property, &l);
    if (rc != SM_OBJECT_OK)
        return rc;
    if (!l.prop)
        return SM_OBJECT_NOT_FOUND;
    rc = sm_value_copy(out, &l.prop->value);
    if (rc == SM_OBJECT_OK && definer)
        *definer = l.definer;
    return rc;
}
sm_object_status sm_object_remove_property(sm_objects *w, sm_object_id id,
                                           const char *name)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (builtin(name))
        return SM_OBJECT_DENIED;
    if (!named(name))
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < o->prop_count; i++)
        if (!strcmp(o->props[i].name, name)) {
            free(o->props[i].name);
            sm_value_clear(&o->props[i].value);
            memmove(o->props + i, o->props + i + 1,
                    (o->prop_count - i - 1) * sizeof(property));
            o->prop_count--;
            w->state_revision++;
            return SM_OBJECT_OK;
        }
    return SM_OBJECT_NOT_FOUND;
}
static void discard_verbs(sm_objects *w, verb *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(v[i].name);
        unref(w, v[i].body);
    }
    free(v);
}
sm_object_status
sm_object_patch_commands(sm_objects *w, sm_object_id id,
                         const sm_verb_patch *patch,
                         const sm_command_schema *const *schemas, size_t count)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (!patch || !count)
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    if (w->revision == UINT64_MAX || count > SIZE_MAX - o->verb_count)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < count; i++) {
        if (!named(patch[i].name) || !patch[i].code.invoke ||
            (schemas && schemas[i] &&
             strcmp(sm_command_schema_spec(schemas[i])->id, patch[i].name)))
            return SM_OBJECT_INVALID;
        for (size_t j = 0; j < i; j++)
            if (!strcmp(patch[i].name, patch[j].name))
                return SM_OBJECT_EXISTS;
    }
    size_t n = o->verb_count;
    verb *next = array_alloc(n + count, sizeof(*next));
    if (!next)
        return SM_OBJECT_NOMEM;
    /* Build a complete replacement table before publishing anything. */
    for (size_t i = 0; i < n; i++) {
        next[i].name = copy_string(o->verbs[i].name);
        next[i].body = o->verbs[i].body;
        next[i].body->refs++;
        if (!next[i].name) {
            discard_verbs(w, next, i + 1);
            return SM_OBJECT_NOMEM;
        }
    }
    sm_object_status rc = SM_OBJECT_OK;
    for (size_t i = 0; i < count; i++) {
        size_t slot = 0;
        while (slot < n && strcmp(next[slot].name, patch[i].name))
            slot++;
        binding *b = calloc(1, sizeof(*b));
        char *name = copy_string(patch[i].name);
        if (!b || !name) {
            free(b);
            free(name);
            rc = SM_OBJECT_NOMEM;
            break;
        }
        b->schema = schemas ? schemas[i] : NULL;
        sm_command_schema_retain(b->schema);
        b->refs = 1;
        b->revision = w->revision + 1;
        /* Context ownership transfers only after the entire table exists. */
        if (slot < n) {
            free(next[slot].name);
            unref(w, next[slot].body);
        } else
            n++;
        next[slot] = (verb){name, b};
    }
    if (rc != SM_OBJECT_OK) {
        discard_verbs(w, next, n);
        return rc;
    }
    for (size_t i = 0; i < count; i++)
        for (size_t j = 0; j < n; j++)
            if (!strcmp(next[j].name, patch[i].name))
                next[j].body->code = patch[i].code;
    verb *old = o->verbs;
    size_t old_count = o->verb_count;
    o->verbs = next;
    o->verb_count = n;
    w->revision++;
    discard_verbs(w, old, old_count);
    return SM_OBJECT_OK;
}
sm_object_status sm_object_patch(sm_objects *w, sm_object_id id,
                                 const sm_verb_patch *patch, size_t count)
{
    return sm_object_patch_commands(w, id, patch, NULL, count);
}
sm_object_status sm_object_remove_verb(sm_objects *w, sm_object_id id,
                                       const char *name)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (!named(name))
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    if (w->revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < o->verb_count; i++)
        if (!strcmp(o->verbs[i].name, name)) {
            verb old = o->verbs[i];
            memmove(o->verbs + i, o->verbs + i + 1,
                    (o->verb_count - i - 1) * sizeof(verb));
            o->verb_count--;
            w->revision++;
            free(old.name);
            unref(w, old.body);
            return SM_OBJECT_OK;
        }
    return SM_OBJECT_NOT_FOUND;
}
sm_object_status sm_object_verb_revision(sm_objects *w, sm_object_id receiver,
                                         const char *name, uint64_t *revision)
{
    if (!w || !named(name) || !revision)
        return SM_OBJECT_INVALID;
    lookup l = {0};
    l.w = w;
    l.name = name;
    sm_object_status rc = sm_object_walk(w, receiver, lookup_verb, &l);
    if (rc != SM_OBJECT_OK)
        return rc;
    if (!l.body)
        return SM_OBJECT_NOT_FOUND;
    *revision = l.body->revision;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_call_named(sm_objects *w, sm_object_id receiver,
                                      sm_object_id actor, const char *name,
                                      const char *const *arg_names,
                                      const sm_value *args, size_t argc,
                                      const char *raw, const char *form,
                                      uint64_t expected_revision,
                                      sm_value *result)
{
    if (!named(name) || (!args && argc) || !result)
        return SM_OBJECT_INVALID;
    if (!w)
        return SM_OBJECT_INVALID;
    if (w->hooks)
        return SM_OBJECT_BUSY;
    lookup l = {0};
    l.w = w;
    l.name = name;
    sm_object_status rc = sm_object_walk(w, receiver, lookup_verb, &l);
    if (rc != SM_OBJECT_OK)
        return rc;
    if (!l.body)
        return SM_OBJECT_NOT_FOUND;
    if (expected_revision && expected_revision != l.body->revision)
        return SM_OBJECT_STALE;
    /* Copy the name: callers may have passed a string from live storage. */
    char *call_name = copy_string(name);
    if (!call_name)
        return SM_OBJECT_NOMEM;
    binding *b = l.body;
    b->refs++;
    w->calling++;
    sm_verb_call call = {w,    receiver,    l.definer, actor, call_name, args,
                         argc, b->revision, arg_names, raw,   form};
    sm_value value = {0};
    rc = b->code.invoke(b->code.code, &call, &value);
    w->calling--;
    unref(w, b);
    free(call_name);
    if (rc == SM_OBJECT_OK) {
        sm_value_clear(result);
        *result = value;
    } else
        sm_value_clear(&value);
    return rc;
}
sm_object_status sm_object_call(sm_objects *w, sm_object_id receiver,
                                sm_object_id actor, const char *name,
                                const sm_value *args, size_t argc,
                                sm_value *result)
{
    return sm_object_call_named(w, receiver, actor, name, NULL, args, argc,
                                NULL, NULL, 0, result);
}

typedef struct {
    sm_objects *w;
    sm_command_visit_fn visit;
    void *user;
    const char **names;
    size_t count;
} command_walk;
static bool visit_commands(sm_object_id id, size_t depth, void *user)
{
    command_walk *v = user;
    object *o = find(v->w, id);
    (void)depth;
    for (size_t i = 0; i < o->verb_count; i++) {
        verb *entry = &o->verbs[i];
        bool seen = false;
        for (size_t j = 0; j < v->count; j++)
            if (!strcmp(v->names[j], entry->name)) {
                seen = true;
                break;
            }
        if (seen)
            continue;
        v->names[v->count++] = entry->name;
        if (entry->body->schema &&
            !v->visit(entry->body->schema, id, entry->body->revision, v->user))
            return false;
    }
    return true;
}
sm_object_status sm_object_commands(sm_objects *w, sm_object_id receiver,
                                    sm_command_visit_fn visit, void *user)
{
    if (!w || !visit)
        return SM_OBJECT_INVALID;
    size_t total = 0;
    for (size_t i = 0; i < w->count; i++) {
        if (w->slots[i].verb_count > SIZE_MAX - total)
            return SM_OBJECT_NOMEM;
        total += w->slots[i].verb_count;
    }
    const char **names = total ? array_alloc(total, sizeof(*names)) : NULL;
    if (total && !names)
        return SM_OBJECT_NOMEM;
    command_walk ctx = {w, visit, user, names, 0};
    sm_object_status rc = sm_object_walk(w, receiver, visit_commands, &ctx);
    free(names);
    return rc;
}
uint64_t sm_objects_revision(const sm_objects *w)
{
    return w ? w->revision : 0;
}
sm_object_status sm_object_reload(sm_objects *w, sm_object_id id,
                                  const sm_script_backend *backend,
                                  const sm_script_patch *sources, size_t count)
{
    if (!find(w, id))
        return SM_OBJECT_NOT_FOUND;
    if (!backend || !backend->prepare || !sources || !count)
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    sm_verb_patch *prepared = array_alloc(count, sizeof(*prepared));
    if (!prepared)
        return SM_OBJECT_NOMEM;
    sm_object_status rc = SM_OBJECT_OK;
    for (size_t i = 0; i < count; i++) {
        if (!named(sources[i].name) || !sources[i].module ||
            !sources[i].source || !sources[i].entry) {
            rc = SM_OBJECT_INVALID;
            break;
        }
        prepared[i].name = sources[i].name;
        w->hooks++;
        rc = backend->prepare(backend->user, sources[i].module,
                              sources[i].source, sources[i].entry,
                              &prepared[i].code);
        w->hooks--;
        if (rc != SM_OBJECT_OK)
            break;
    }
    if (rc == SM_OBJECT_OK)
        rc = sm_object_patch(w, id, prepared, count);
    if (rc != SM_OBJECT_OK)
        for (size_t i = 0; i < count; i++)
            release_code(w, &prepared[i].code);
    free(prepared);
    return rc;
}

sm_object_status sm_objects_commands(sm_objects *w, sm_command_visit_fn visit,
                                     void *user)
{
    if (!w || !visit)
        return SM_OBJECT_INVALID;
    w->walking++;
    bool keep = true;
    for (size_t i = 0; i < w->count && keep; i++)
        if (w->slots[i].alive)
            for (size_t j = 0; j < w->slots[i].verb_count && keep; j++) {
                binding *b = w->slots[i].verbs[j].body;
                if (b->schema)
                    keep = visit(b->schema, identity(w, i), b->revision, user);
            }
    w->walking--;
    return SM_OBJECT_OK;
}
uint64_t sm_objects_state_revision(const sm_objects *w)
{
    return w ? w->state_revision : 0;
}
sm_object_status sm_object_info_get(const sm_objects *w, sm_object_id id,
                                    sm_object_info *out)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (!out)
        return SM_OBJECT_INVALID;
    *out = o->info;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_owner_set(sm_objects *w, sm_object_id id,
                                     sm_object_id owner)
{
    object *o = find(w, id);
    if (!o || (owner && !find(w, owner)))
        return SM_OBJECT_NOT_FOUND;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    if (o->info.owner != owner) {
        o->info.owner = owner;
        w->state_revision++;
    }
    return SM_OBJECT_OK;
}
sm_object_status sm_object_flags_set(sm_objects *w, sm_object_id id,
                                     uint64_t flags)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX || flags > INT64_MAX)
        return SM_OBJECT_INVALID;
    if (!(flags & SM_OBJECT_CONTAINER))
        for (size_t i = 0; i < w->count; i++)
            if (w->slots[i].alive && w->slots[i].info.location == id)
                return SM_OBJECT_BUSY;
    if (o->info.flags != flags) {
        o->info.flags = flags;
        w->state_revision++;
    }
    return SM_OBJECT_OK;
}
sm_object_status sm_object_creation_set(sm_objects *w, sm_object_id id,
                                        sm_creation_policy policy,
                                        const sm_object_id *creators,
                                        size_t count)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (policy < SM_CREATE_OWNER || policy > SM_CREATE_CLOSED || count > 128 ||
        (count && !creators) || w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < count; i++)
        if (!find(w, creators[i]))
            return SM_OBJECT_NOT_FOUND;
    sm_object_id *copy = count ? array_alloc(count, sizeof(*copy)) : NULL;
    if (count && !copy)
        return SM_OBJECT_NOMEM;
    if (count)
        memcpy(copy, creators, count * sizeof(*copy));
    free(o->creators);
    o->creators = copy;
    o->creator_count = count;
    o->info.creation_policy = policy;
    w->state_revision++;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_contents(sm_objects *w, sm_object_id id,
                                    sm_value *out)
{
    if (!find(w, id))
        return SM_OBJECT_NOT_FOUND;
    if (!out)
        return SM_OBJECT_INVALID;
    size_t count = 0;
    for (size_t i = 0; i < w->count; i++)
        if (w->slots[i].alive && w->slots[i].info.location == id)
            count++;
    sm_value v = {.kind = SM_VALUE_OBJECTS};
    v.as.objects.count = count;
    if (count) {
        v.as.objects.items = array_alloc(count, sizeof(sm_object_id));
        if (!v.as.objects.items)
            return SM_OBJECT_NOMEM;
        size_t n = 0;
        for (size_t i = 0; i < w->count; i++)
            if (w->slots[i].alive && w->slots[i].info.location == id)
                v.as.objects.items[n++] = identity(w, i);
    }
    sm_value_clear(out);
    *out = v;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_can_move_many(sm_objects *w, const sm_object_id *ids,
                                         size_t count, sm_object_id destination)
{
    if (!w || !ids || !count || count > 128)
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    object *dest = destination ? find(w, destination) : NULL;
    if (destination && !dest)
        return SM_OBJECT_NOT_FOUND;
    if (dest && !(dest->info.flags & SM_OBJECT_CONTAINER))
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < count; i++) {
        if (!find(w, ids[i]))
            return SM_OBJECT_NOT_FOUND;
        for (size_t j = 0; j < i; j++)
            if (ids[j] == ids[i])
                return SM_OBJECT_INVALID;
        /* With one location edge, the ancestor walk is a degenerate BFS. */
        sm_object_id next = destination;
        size_t steps = 0;
        while (next) {
            if (next == ids[i])
                return SM_OBJECT_CYCLE;
            object *o = find(w, next);
            if (!o)
                return SM_OBJECT_NOT_FOUND;
            next = o->info.location;
            if (++steps > w->count)
                return SM_OBJECT_CYCLE;
        }
    }
    return SM_OBJECT_OK;
}
sm_object_status sm_object_move_many(sm_objects *w, const sm_object_id *ids,
                                     size_t count, sm_object_id destination)
{
    sm_object_status rc = sm_object_can_move_many(w, ids, count, destination);
    if (rc != SM_OBJECT_OK)
        return rc;
    bool changed = false;
    for (size_t i = 0; i < count; i++) {
        object *o = find(w, ids[i]);
        if (o->info.location != destination) {
            o->info.location = destination;
            changed = true;
        }
    }
    if (changed)
        w->state_revision++;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_move(sm_objects *w, sm_object_id id,
                                sm_object_id destination)
{
    return sm_object_move_many(w, &id, 1, destination);
}
sm_object_status sm_object_instantiate(sm_objects *w, sm_object_id prototype,
                                       sm_object_id creator, sm_object_id *out)
{
    object *p = find(w, prototype);
    if (!p || !find(w, creator))
        return SM_OBJECT_NOT_FOUND;
    if (!out)
        return SM_OBJECT_INVALID;
    bool allowed = p->info.creation_policy == SM_CREATE_PUBLIC ||
                   (p->info.creation_policy == SM_CREATE_OWNER &&
                    p->info.owner == creator);
    if (p->info.creation_policy == SM_CREATE_ALLOWLIST)
        for (size_t i = 0; i < p->creator_count; i++)
            if (p->creators[i] == creator)
                allowed = true;
    if (!allowed)
        return SM_OBJECT_DENIED;
    uint64_t flags = p->info.flags & ~(SM_OBJECT_PROTOTYPE | SM_OBJECT_PLAYER |
                                       SM_OBJECT_HIDDEN);
    sm_object_id id = 0;
    sm_object_status rc = sm_object_create(w, &id);
    if (rc != SM_OBJECT_OK)
        return rc;
    rc = sm_object_attach(w, id, "prototype", prototype);
    if (rc != SM_OBJECT_OK) {
        (void)sm_object_delete(w, id);
        return rc;
    }
    object *o = find(w, id);
    o->info.owner = creator;
    o->info.prototype = prototype;
    o->info.flags = flags;
    *out = id;
    return SM_OBJECT_OK;
}
sm_object_status sm_objects_each(sm_objects *w, sm_object_visit_fn visit,
                                 void *user)
{
    if (!w || !visit)
        return SM_OBJECT_INVALID;
    w->walking++;
    for (size_t i = 0; i < w->count; i++)
        if (w->slots[i].alive && !visit(identity(w, i), 0, user))
            break;
    w->walking--;
    return SM_OBJECT_OK;
}

sm_object_status sm_object_prototype_set(sm_objects *w, sm_object_id id,
                                         sm_object_id prototype)
{
    object *o = find(w, id);
    if (!o || (prototype && !find(w, prototype)))
        return SM_OBJECT_NOT_FOUND;
    if (busy(w))
        return SM_OBJECT_BUSY;
    if (w->state_revision == UINT64_MAX)
        return SM_OBJECT_INVALID;
    sm_object_id old = o->info.prototype;
    if (old == prototype)
        return SM_OBJECT_OK;
    if (prototype) {
        sm_object_status rc = sm_object_attach(w, id, "prototype", prototype);
        if (rc != SM_OBJECT_OK && rc != SM_OBJECT_EXISTS)
            return rc;
    }
    if (old)
        (void)sm_object_detach(w, id, "prototype", old);
    o = find(w, id);
    o->info.prototype = prototype;
    w->state_revision++;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_parts(sm_objects *w, sm_object_id id,
                                 sm_object_edge_fn visit, void *user)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (!visit)
        return SM_OBJECT_INVALID;
    w->walking++;
    for (size_t i = 0; i < o->part_count; i++)
        if (!visit(o->parts[i].role, o->parts[i].target, i, user))
            break;
    w->walking--;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_properties(sm_objects *w, sm_object_id id,
                                      sm_object_prop_fn visit, void *user)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (!visit)
        return SM_OBJECT_INVALID;
    w->walking++;
    for (size_t i = 0; i < o->prop_count; i++)
        if (!visit(o->props[i].name, &o->props[i].value, user))
            break;
    w->walking--;
    return SM_OBJECT_OK;
}
sm_object_status sm_object_script_store(sm_objects *w, sm_object_id id,
                                        const char *module,
                                        const char *class_name,
                                        const char *source)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (!named(module) || !named(class_name) || !source ||
        strlen(source) > 65536)
        return SM_OBJECT_INVALID;
    if (busy(w))
        return SM_OBJECT_BUSY;
    char *mod = copy_string(module), *cls = copy_string(class_name),
         *src = copy_string(source);
    if (!mod || !cls || !src) {
        free(mod);
        free(cls);
        free(src);
        return SM_OBJECT_NOMEM;
    }
    for (size_t i = 0; i < o->script_count; i++)
        if (!strcmp(o->scripts[i].module, module) &&
            !strcmp(o->scripts[i].class_name, class_name)) {
            free(o->scripts[i].module);
            free(o->scripts[i].class_name);
            free(o->scripts[i].source);
            o->scripts[i] = (script_pkg){mod, cls, src};
            return SM_OBJECT_OK;
        }
    script_pkg *next =
        realloc(o->scripts, (o->script_count + 1) * sizeof(*next));
    if (!next) {
        free(mod);
        free(cls);
        free(src);
        return SM_OBJECT_NOMEM;
    }
    o->scripts = next;
    o->scripts[o->script_count++] = (script_pkg){mod, cls, src};
    return SM_OBJECT_OK;
}
sm_object_status sm_object_scripts(sm_objects *w, sm_object_id id,
                                   sm_object_script_fn visit, void *user)
{
    object *o = find(w, id);
    if (!o)
        return SM_OBJECT_NOT_FOUND;
    if (!visit)
        return SM_OBJECT_INVALID;
    w->walking++;
    for (size_t i = 0; i < o->script_count; i++)
        if (!visit(o->scripts[i].module, o->scripts[i].class_name,
                   o->scripts[i].source, user))
            break;
    w->walking--;
    return SM_OBJECT_OK;
}
