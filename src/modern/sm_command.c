#define _POSIX_C_SOURCE 200809L
#include "sm_command.h"
#include <ctype.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TOKENS 64u
#define STEPS 4096u
#define OPS 24u
typedef struct {
    int capture;
    char literal[SM_COMMAND_WORD];
} op;
typedef struct {
    op items[OPS];
    size_t count;
} form;
struct sm_command_schema {
    size_t refs;
    sm_command_spec spec;
    form forms[SM_COMMAND_FORMS];
};
static bool bounded(const char *s, size_t cap)
{
    return memchr(s, 0, cap) != NULL;
}
static bool word(const char *s)
{
    if (!*s)
        return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '_' && *s != '.' && *s != '-')
            return false;
    return true;
}
static int arg_index(const sm_command_spec *s, const char *name)
{
    for (size_t i = 0; i < s->arg_count; i++)
        if (!strcmp(s->args[i].name, name))
            return (int)i;
    return -1;
}
static bool literal_valid(const char *s)
{
    if (!*s || s[0] == '|' || s[strlen(s) - 1] == '|')
        return false;
    for (size_t i = 0; s[i]; i++)
        if ((s[i] == '|' && s[i + 1] == '|') ||
            (!isalnum((unsigned char)s[i]) && s[i] != '|' && s[i] != '_' &&
             s[i] != '-'))
            return false;
    return true;
}
static bool compile_form(const sm_command_spec *s, const char *input, form *f)
{
    bool seen[SM_COMMAND_ARGS] = {0};
    const char *p = input;
    while (*p) {
        while (isspace((unsigned char)*p))
            p++;
        if (!*p)
            break;
        if (f->count == OPS)
            return false;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p))
            p++;
        size_t n = (size_t)(p - start);
        if (!n || n >= SM_COMMAND_WORD)
            return false;
        char text[SM_COMMAND_WORD];
        memcpy(text, start, n);
        text[n] = 0;
        op *o = &f->items[f->count++];
        o->capture = -1;
        if (text[0] == '{' && n >= 3 && text[n - 1] == '}') {
            text[n - 1] = 0;
            int idx = arg_index(s, text + 1);
            if (idx < 0 || seen[idx])
                return false;
            seen[idx] = true;
            o->capture = idx;
        } else {
            char *lit = text;
            if (text[0] == '(' && n >= 3 && text[n - 1] == ')') {
                text[n - 1] = 0;
                lit++;
            }
            if (!literal_valid(lit))
                return false;
            strcpy(o->literal, lit);
        }
    }
    for (size_t i = 0; i < s->arg_count; i++)
        if (!seen[i])
            return false;
    return true;
}
sm_object_status sm_command_schema_create(const sm_command_spec *s,
                                          sm_command_schema **out)
{
    if (!s || !out || !bounded(s->id, sizeof s->id) || !word(s->id) ||
        !s->alias_count || s->alias_count > SM_COMMAND_ALIASES ||
        !s->form_count || s->form_count > SM_COMMAND_FORMS ||
        s->arg_count > SM_COMMAND_ARGS)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < s->alias_count; i++) {
        if (!bounded(s->aliases[i], SM_COMMAND_WORD))
            return SM_OBJECT_INVALID;
        char alias[SM_COMMAND_WORD];
        strcpy(alias, s->aliases[i]);
        char *star = strchr(alias, '*');
        if (star) {
            if (star == alias || strchr(star + 1, '*'))
                return SM_OBJECT_INVALID;
            memmove(star, star + 1, strlen(star));
        }
        if (!word(alias))
            return SM_OBJECT_INVALID;
    }
    for (size_t i = 0; i < s->arg_count; i++) {
        const sm_argument_spec *a = &s->args[i];
        if (!bounded(a->name, sizeof a->name) || !word(a->name) ||
            !bounded(a->within, sizeof a->within) ||
            !bounded(a->requires, sizeof a->requires) ||
            a->kind > SM_ARG_TEXT || a->kind < SM_ARG_OBJECT ||
            a->scope > SM_SCOPE_INVENTORY || a->scope < SM_SCOPE_VISIBLE)
            return SM_OBJECT_INVALID;
        for (size_t j = 0; j < i; j++)
            if (!strcmp(a->name, s->args[j].name))
                return SM_OBJECT_INVALID;
        if (a->receiver && a->kind != SM_ARG_OBJECT)
            return SM_OBJECT_INVALID;
        if (a->kind == SM_ARG_TEXT &&
            (*a->within || *a->requires || a->receiver ||
             a->scope != SM_SCOPE_VISIBLE))
            return SM_OBJECT_INVALID;
        if (*a->within && a->scope != SM_SCOPE_VISIBLE)
            return SM_OBJECT_INVALID;
        int dep = *a->within ? arg_index(s, a->within) : -1;
        if (*a->within &&
            (dep < 0 || dep == (int)i || s->args[dep].kind != SM_ARG_OBJECT))
            return SM_OBJECT_INVALID;
    }
    /* A dependency must resolve in finite topological passes. */
    bool ready[SM_COMMAND_ARGS] = {0};
    size_t resolved = 0;
    for (size_t pass = 0; pass < s->arg_count; pass++)
        for (size_t i = 0; i < s->arg_count; i++)
            if (!ready[i]) {
                int dep =
                    *s->args[i].within ? arg_index(s, s->args[i].within) : -1;
                if (dep < 0 || ready[dep]) {
                    ready[i] = true;
                    resolved++;
                }
            }
    if (resolved != s->arg_count)
        return SM_OBJECT_INVALID;
    sm_command_schema *c = calloc(1, sizeof(*c));
    if (!c)
        return SM_OBJECT_NOMEM;
    c->refs = 1;
    c->spec = *s;
    for (size_t i = 0; i < s->form_count; i++)
        if (!bounded(s->forms[i], SM_COMMAND_FORM) ||
            !compile_form(s, s->forms[i], &c->forms[i])) {
            free(c);
            return SM_OBJECT_INVALID;
        }
    *out = c;
    return SM_OBJECT_OK;
}
void sm_command_schema_retain(const sm_command_schema *s)
{
    if (s)
        ((sm_command_schema *)s)->refs++;
}
void sm_command_schema_release(const sm_command_schema *s)
{
    if (s && !--((sm_command_schema *)s)->refs)
        free((void *)s);
}
const sm_command_spec *sm_command_schema_spec(const sm_command_schema *s)
{
    return s ? &s->spec : NULL;
}
void sm_command_intent_clear(sm_command_intent *i)
{
    if (i) {
        for (size_t n = 0; n < SM_COMMAND_ARGS; n++)
            sm_value_clear(&i->values[n]);
        memset(i, 0, sizeof(*i));
    }
}
typedef struct {
    char text[SM_COMMAND_WORD];
    bool quoted;
} token;
static sm_command_status tokenize(const char *input, token *tokens,
                                  size_t *count)
{
    const char *p = input;
    *count = 0;
    while (*p) {
        while (isspace((unsigned char)*p))
            p++;
        if (!*p)
            break;
        if (*count == TOKENS)
            return SM_COMMAND_LIMIT;
        token *t = &tokens[(*count)++];
        size_t n = 0;
        char quote = 0;
        if (*p == '"' || *p == '\'') {
            quote = *p++;
            t->quoted = true;
        }
        while (*p && (quote ? *p != quote : !isspace((unsigned char)*p))) {
            if (n + 1 == sizeof t->text)
                return SM_COMMAND_LIMIT;
            if (*p == '\\' && p[1])
                p++;
            t->text[n++] = *p++;
        }
        t->text[n] = 0;
        if (quote) {
            if (*p != quote)
                return SM_COMMAND_SYNTAX;
            p++;
            if (*p && !isspace((unsigned char)*p))
                return SM_COMMAND_SYNTAX;
        }
    }
    return SM_COMMAND_OK;
}
static bool equal(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a++) != tolower((unsigned char)*b++))
            return false;
    }
    return !*a && !*b;
}
static bool vocabulary(const char *word_, const char *const *v, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (v[i] && equal(word_, v[i]))
            return true;
    return false;
}
static bool literal(const char *choices, const char *w)
{
    char copy[SM_COMMAND_WORD];
    strcpy(copy, choices);
    char *p = copy;
    for (;;) {
        char *end = strchr(p, '|');
        if (end)
            *end = 0;
        if (equal(p, w))
            return true;
        if (!end)
            break;
        p = end + 1;
    }
    return false;
}
static bool alias_match(const sm_command_spec *s, const char *w)
{
    for (size_t i = 0; i < s->alias_count; i++) {
        char text[SM_COMMAND_WORD];
        strcpy(text, s->aliases[i]);
        char *star = strchr(text, '*');
        size_t min = star ? (size_t)(star - text) : strlen(text);
        if (star)
            memmove(star, star + 1, strlen(star));
        size_t n = strlen(w);
        if (n < min || n > strlen(text))
            continue;
        bool match = true;
        for (size_t j = 0; j < n; j++)
            if (tolower((unsigned char)text[j]) != tolower((unsigned char)w[j]))
                match = false;
        if (match)
            return true;
    }
    return false;
}
typedef struct {
    size_t begin, end;
} span;
typedef struct {
    const sm_command_schema *schema;
    sm_objects *objects;
    const sm_command_scene *scene;
    sm_object_id receiver, actor;
    uint64_t revision;
    const char *raw;
    token tokens[TOKENS];
    size_t count, steps, solutions, active_form;
    span spans[SM_COMMAND_ARGS];
    sm_command_intent chosen;
    sm_command_status error;
    sm_command_diagnostic diagnostic, error_diagnostic;
} parse;
static bool same_intent(const sm_command_intent *a, const sm_command_intent *b)
{
    if (strcmp(a->form, b->form))
        return false;
    for (size_t i = 0; i < a->argc; i++) {
        const sm_value *x = &a->values[i], *y = &b->values[i];
        if (x->kind != y->kind)
            return false;
        if (x->kind == SM_VALUE_OBJECT && x->as.object != y->as.object)
            return false;
        if (x->kind == SM_VALUE_STRING && strcmp(x->as.string, y->as.string))
            return false;
        if (x->kind == SM_VALUE_OBJECTS &&
            (x->as.objects.count != y->as.objects.count ||
             memcmp(x->as.objects.items, y->as.objects.items,
                    x->as.objects.count * sizeof(sm_object_id))))
            return false;
    }
    return true;
}
static sm_command_status resolve_arg(parse *p, size_t idx,
                                     sm_command_intent *out)
{
    const sm_argument_spec *a = &p->schema->spec.args[idx];
    span s = p->spans[idx];
    strcpy(p->diagnostic.argument, a->name);
    p->diagnostic.candidate_count = 0;
    if (a->kind == SM_ARG_TEXT) {
        size_t bytes = 1;
        for (size_t n = s.begin; n < s.end; n++)
            bytes += strlen(p->tokens[n].text) + 1;
        char *text = calloc(bytes, 1);
        if (!text)
            return SM_COMMAND_NOMEM;
        for (size_t n = s.begin; n < s.end; n++) {
            if (n > s.begin)
                strcat(text, " ");
            strcat(text, p->tokens[n].text);
        }
        out->values[idx].kind = SM_VALUE_STRING;
        out->values[idx].as.string = text;
        return SM_COMMAND_OK;
    }
    bool all = false, my = false;
    size_t quantity = 0;
    while (s.begin < s.end && !p->tokens[s.begin].quoted) {
        const char *w = p->tokens[s.begin].text;
        if (equal(w, "all")) {
            if (all || quantity)
                return SM_COMMAND_SYNTAX;
            all = true;
        } else if (equal(w, "my")) {
            if (my)
                return SM_COMMAND_SYNTAX;
            my = true;
        } else if (equal(w, "the") || equal(w, "a") || equal(w, "an")) {
        } else if (isdigit((unsigned char)*w)) {
            if (all || quantity)
                return SM_COMMAND_SYNTAX;
            for (const char *q = w; *q; q++) {
                if (!isdigit((unsigned char)*q))
                    return SM_COMMAND_SYNTAX;
                if (quantity > SM_COMMAND_TARGETS / 10u)
                    return SM_COMMAND_LIMIT;
                quantity = quantity * 10u + (unsigned)(*q - '0');
            }
            if (!quantity || quantity > SM_COMMAND_TARGETS)
                return SM_COMMAND_LIMIT;
        } else
            break;
        s.begin++;
    }
    if (s.begin == s.end)
        return SM_COMMAND_SYNTAX;
    if (a->kind == SM_ARG_OBJECT && (all || quantity > 1))
        return SM_COMMAND_SYNTAX;
    sm_object_id container = 0;
    if (*a->within)
        container =
            out->values[arg_index(&p->schema->spec, a->within)].as.object;
    sm_object_id matches[SM_COMMAND_TARGETS];
    size_t count = 0;
    bool plural = false;
    for (size_t i = 0; i < p->scene->count; i++) {
        if (++p->steps > STEPS)
            return SM_COMMAND_LIMIT;
        const sm_command_entity *e = &p->scene->entities[i];
        if (!e->visible || !sm_object_alive(p->objects, e->id) ||
            (my && e->owner != p->actor))
            continue;
        if ((*a->within && e->contained_by != container) ||
            (!*a->within && a->scope == SM_SCOPE_INVENTORY &&
             e->contained_by != p->actor))
            continue;
        if (*a->requires &&
            !vocabulary(a->requires, e->capabilities, e->capability_count))
            continue;
        bool match = true, noun = false, match_plural = false;
        if (s.end - s.begin == 1 && p->tokens[s.begin].quoted) {
            match = e->name && equal(e->name, p->tokens[s.begin].text);
            noun = match;
        } else if (s.end - s.begin == 1 && p->tokens[s.begin].text[0] == '#' &&
                   p->tokens[s.begin].text[1]) {
            const char *digits = p->tokens[s.begin].text + 1;
            bool ok = true;
            sm_durable_id durable = 0;
            for (const char *q = digits; *q; q++) {
                if (!isdigit((unsigned char)*q) ||
                    durable > (INT64_MAX - (*q - '0')) / 10) {
                    ok = false;
                    break;
                }
                durable = durable * 10 + (*q - '0');
            }
            match = ok && durable &&
                    sm_object_from_durable(p->objects, durable) == e->id;
            noun = match;
        } else
            for (size_t n = s.begin; n < s.end; n++) {
                const char *w = p->tokens[n].text;
                if (vocabulary(w, e->nouns, e->noun_count)) {
                    noun = true;
                    continue;
                }
                if (vocabulary(w, e->plurals, e->plural_count)) {
                    noun = true;
                    match_plural = true;
                    continue;
                }
                if (!vocabulary(w, e->adjectives, e->adjective_count)) {
                    match = false;
                    break;
                }
            }
        if (!match || !noun)
            continue;
        bool duplicate = false;
        for (size_t j = 0; j < count; j++)
            if (matches[j] == e->id)
                duplicate = true;
        if (duplicate)
            continue;
        if (count == SM_COMMAND_TARGETS)
            return SM_COMMAND_LIMIT;
        matches[count++] = e->id;
        plural |= match_plural;
    }
    if (!count)
        return SM_COMMAND_NOT_FOUND;
    memcpy(p->diagnostic.candidates, matches, count * sizeof(*matches));
    p->diagnostic.candidate_count = count;
    if (a->kind == SM_ARG_OBJECT || (!all && !plural && !quantity)) {
        if (count != 1)
            return SM_COMMAND_AMBIGUOUS;
    }
    /* A quantity cannot choose an arbitrary subset of distinguishable objects.
     */
    if (quantity && count != quantity)
        return count < quantity ? SM_COMMAND_NOT_FOUND : SM_COMMAND_AMBIGUOUS;
    if (a->receiver && matches[0] != p->receiver)
        return SM_COMMAND_NO_MATCH;
    sm_value *v = &out->values[idx];
    if (a->kind == SM_ARG_OBJECT) {
        v->kind = SM_VALUE_OBJECT;
        v->as.object = matches[0];
    } else {
        v->as.objects.items = malloc(count * sizeof(*matches));
        if (!v->as.objects.items)
            return SM_COMMAND_NOMEM;
        memcpy(v->as.objects.items, matches, count * sizeof(*matches));
        v->as.objects.count = count;
        v->kind = SM_VALUE_OBJECTS;
    }
    return SM_COMMAND_OK;
}
static void resolve(parse *p)
{
    sm_command_intent result = {0};
    const sm_command_spec *s = &p->schema->spec;
    strcpy(result.verb, s->id);
    strcpy(result.raw, p->raw);
    strcpy(result.form, s->forms[p->active_form]);
    result.form_index = p->active_form;
    result.actor = p->actor;
    result.receiver = p->receiver;
    result.code_revision = p->revision;
    result.scene_revision = p->scene->revision;
    result.argc = s->arg_count;
    bool done[SM_COMMAND_ARGS] = {0};
    sm_command_status rc = SM_COMMAND_OK;
    for (size_t i = 0; i < s->arg_count; i++)
        strcpy(result.names[i], s->args[i].name);
    for (size_t pass = 0; pass < s->arg_count && rc == SM_COMMAND_OK; pass++)
        for (size_t i = 0; i < s->arg_count; i++)
            if (!done[i]) {
                int dep =
                    *s->args[i].within ? arg_index(s, s->args[i].within) : -1;
                if (dep >= 0 && !done[dep])
                    continue;
                rc = resolve_arg(p, i, &result);
                if (rc != SM_COMMAND_OK)
                    break;
                done[i] = true;
            }
    if (rc == SM_COMMAND_OK) {
        if (!p->solutions) {
            p->chosen = result;
            memset(&result, 0, sizeof result);
            p->solutions = 1;
        } else if (!same_intent(&p->chosen, &result))
            p->solutions = 2;
    } else if (rc == SM_COMMAND_LIMIT || rc == SM_COMMAND_NOMEM ||
               p->error == SM_COMMAND_SYNTAX || rc == SM_COMMAND_AMBIGUOUS) {
        p->error = rc;
        p->error_diagnostic = p->diagnostic;
    }
    sm_command_intent_clear(&result);
}
static void match(parse *p, const form *f, size_t op_index, size_t tok)
{
    if (++p->steps > STEPS) {
        p->error = SM_COMMAND_LIMIT;
        return;
    }
    if (op_index == f->count) {
        if (tok == p->count)
            resolve(p);
        return;
    }
    if (tok == p->count)
        return;
    const op *o = &f->items[op_index];
    if (o->capture < 0) {
        if (!p->tokens[tok].quoted && literal(o->literal, p->tokens[tok].text))
            match(p, f, op_index + 1, tok + 1);
        return;
    }
    for (size_t end = tok + 1; end <= p->count; end++) {
        p->spans[o->capture] = (span){tok, end};
        match(p, f, op_index + 1, end);
        if (p->error == SM_COMMAND_LIMIT || p->error == SM_COMMAND_NOMEM)
            return;
    }
}
sm_command_status
sm_command_bind(const sm_command_schema *s, sm_objects *objects,
                sm_object_id receiver, sm_object_id actor, uint64_t revision,
                const char *input, const sm_command_scene *scene,
                sm_command_intent *out, sm_command_diagnostic *diagnostic)
{
    if (!s || !objects || !input || !scene || !out ||
        (scene->count && !scene->entities) ||
        !sm_object_alive(objects, receiver) || !sm_object_alive(objects, actor))
        return SM_COMMAND_INVALID;
    if (strnlen(input, SM_COMMAND_INPUT) == SM_COMMAND_INPUT)
        return SM_COMMAND_LIMIT;
    if (scene->count > STEPS)
        return SM_COMMAND_LIMIT;
    parse *p = calloc(1, sizeof(*p));
    if (!p)
        return SM_COMMAND_NOMEM;
    p->schema = s;
    p->objects = objects;
    p->scene = scene;
    p->receiver = receiver;
    p->actor = actor;
    p->revision = revision;
    p->raw = input;
    p->error = SM_COMMAND_SYNTAX;
    sm_command_status rc = tokenize(input, p->tokens, &p->count);
    if (rc == SM_COMMAND_OK &&
        (!p->count || !alias_match(&s->spec, p->tokens[0].text)))
        rc = SM_COMMAND_NO_MATCH;
    if (rc == SM_COMMAND_OK) {
        for (size_t i = 0; i < s->spec.form_count; i++) {
            p->active_form = i;
            match(p, &s->forms[i], 0, 1);
            if (p->error == SM_COMMAND_LIMIT || p->error == SM_COMMAND_NOMEM)
                break;
        }
        if (p->error == SM_COMMAND_LIMIT || p->error == SM_COMMAND_NOMEM)
            rc = p->error;
        else if (p->solutions > 1 || p->error == SM_COMMAND_AMBIGUOUS)
            rc = SM_COMMAND_AMBIGUOUS;
        else if (p->solutions == 1) {
            sm_command_intent_clear(out);
            *out = p->chosen;
            memset(&p->chosen, 0, sizeof p->chosen);
            rc = SM_COMMAND_OK;
        } else
            rc = p->error;
    }
    if (diagnostic)
        *diagnostic = rc == SM_COMMAND_OK ? p->diagnostic : p->error_diagnostic;
    sm_command_intent_clear(&p->chosen);
    free(p);
    return rc;
}
sm_object_status sm_command_execute(sm_objects *w,
                                    const sm_command_intent *intent,
                                    const sm_command_scene *scene,
                                    sm_command_authorize_fn authorize,
                                    void *user, sm_value *out)
{
    if (!w || !intent || !scene || !authorize || !out ||
        intent->argc > SM_COMMAND_ARGS || !intent->code_revision ||
        !scene->revision || !intent->scene_revision)
        return SM_OBJECT_INVALID;
    if (scene->revision != intent->scene_revision ||
        !sm_object_alive(w, intent->actor) ||
        !sm_object_alive(w, intent->receiver))
        return SM_OBJECT_STALE;
    for (size_t i = 0; i < intent->argc; i++) {
        const sm_value *v = &intent->values[i];
        if (v->kind == SM_VALUE_OBJECT && !sm_object_alive(w, v->as.object))
            return SM_OBJECT_STALE;
        if (v->kind == SM_VALUE_OBJECTS)
            for (size_t j = 0; j < v->as.objects.count; j++)
                if (!sm_object_alive(w, v->as.objects.items[j]))
                    return SM_OBJECT_STALE;
    }
    if (!authorize(user, intent))
        return SM_OBJECT_INVALID;
    if (scene->revision != intent->scene_revision)
        return SM_OBJECT_STALE;
    const char *names[SM_COMMAND_ARGS];
    for (size_t i = 0; i < intent->argc; i++)
        names[i] = intent->names[i];
    return sm_object_call_named(
        w, intent->receiver, intent->actor, intent->verb, names, intent->values,
        intent->argc, intent->raw, intent->form, intent->code_revision, out);
}

typedef struct {
    sm_objects *w;
    sm_object_id receiver, actor;
    const char *input, *word;
    const sm_command_scene *scene;
    sm_command_intent chosen;
    sm_command_diagnostic diagnostic;
    size_t inspected, solutions;
    int rank;
    sm_command_status error;
} route;
static int alias_rank(const sm_command_spec *s, const char *word_)
{
    if (!alias_match(s, word_))
        return 0;
    for (size_t i = 0; i < s->alias_count; i++) {
        char full[SM_COMMAND_WORD];
        strcpy(full, s->aliases[i]);
        char *star = strchr(full, '*');
        if (star)
            memmove(star, star + 1, strlen(star));
        if (equal(full, word_))
            return 2;
    }
    return 1;
}
static bool route_command(const sm_command_schema *s, sm_object_id definer,
                          uint64_t revision, void *user)
{
    route *r = user;
    (void)definer;
    if (++r->inspected > 128) {
        r->error = SM_COMMAND_LIMIT;
        return false;
    }
    int rank = alias_rank(sm_command_schema_spec(s), r->word);
    if (!rank || rank < r->rank)
        return true;
    if (rank > r->rank) {
        r->rank = rank;
        r->solutions = 0;
        r->error = SM_COMMAND_SYNTAX;
        sm_command_intent_clear(&r->chosen);
        memset(&r->diagnostic, 0, sizeof r->diagnostic);
    }
    sm_command_intent intent = {0};
    sm_command_diagnostic d = {0};
    sm_command_status rc =
        sm_command_bind(s, r->w, r->receiver, r->actor, revision, r->input,
                        r->scene, &intent, &d);
    if (rc == SM_COMMAND_LIMIT || rc == SM_COMMAND_NOMEM) {
        r->error = rc;
        sm_command_intent_clear(&intent);
        return false;
    }
    if (rc == SM_COMMAND_OK) {
        if (!r->solutions) {
            r->chosen = intent;
            memset(&intent, 0, sizeof intent);
            r->solutions = 1;
        } else if (strcmp(r->chosen.verb, intent.verb) ||
                   !same_intent(&r->chosen, &intent))
            r->solutions = 2;
    } else if (r->error == SM_COMMAND_SYNTAX || rc == SM_COMMAND_AMBIGUOUS) {
        r->error = rc;
        r->diagnostic = d;
    }
    sm_command_intent_clear(&intent);
    return true;
}
sm_command_status sm_command_interpret(sm_objects *w, sm_object_id receiver,
                                       sm_object_id actor, const char *input,
                                       const sm_command_scene *scene,
                                       sm_command_intent *out,
                                       sm_command_diagnostic *diagnostic)
{
    if (!w || !input || !scene || !out)
        return SM_COMMAND_INVALID;
    if (strnlen(input, SM_COMMAND_INPUT) == SM_COMMAND_INPUT)
        return SM_COMMAND_LIMIT;
    token tokens[TOKENS] = {0};
    size_t n = 0;
    sm_command_status rc = tokenize(input, tokens, &n);
    if (rc != SM_COMMAND_OK)
        return rc;
    if (!n)
        return SM_COMMAND_NO_MATCH;
    route r = {.w = w,
               .receiver = receiver,
               .actor = actor,
               .input = input,
               .word = tokens[0].text,
               .scene = scene,
               .error = SM_COMMAND_NO_MATCH};
    sm_object_status walked =
        sm_object_commands(w, receiver, route_command, &r);
    if (walked != SM_OBJECT_OK)
        rc = walked == SM_OBJECT_NOMEM ? SM_COMMAND_NOMEM : SM_COMMAND_INVALID;
    else if (r.error == SM_COMMAND_LIMIT || r.error == SM_COMMAND_NOMEM)
        rc = r.error;
    else if (r.solutions > 1 || r.error == SM_COMMAND_AMBIGUOUS)
        rc = SM_COMMAND_AMBIGUOUS;
    else if (r.solutions == 1) {
        sm_command_intent_clear(out);
        *out = r.chosen;
        memset(&r.chosen, 0, sizeof r.chosen);
        rc = SM_COMMAND_OK;
    } else
        rc = r.error;
    if (diagnostic)
        *diagnostic = r.diagnostic;
    sm_command_intent_clear(&r.chosen);
    return rc;
}
sm_command_status sm_command_describe(sm_objects *w, const sm_command_scene *scene,
                                      const sm_command_diagnostic *d,
                                      char **text)
{
    if (!w || !scene || !d || !text || !d->candidate_count)
        return SM_COMMAND_INVALID;
    size_t cap = 256 + d->candidate_count * 160;
    char *out = calloc(cap, 1);
    if (!out)
        return SM_COMMAND_NOMEM;
    int n = snprintf(out, cap, "Which %s?\n",
                     d->argument[0] ? d->argument : "object");
    if (n < 0)
        n = 0;
    for (size_t i = 0; i < d->candidate_count; i++) {
        const char *name = "object", *place = "nearby";
        sm_durable_id durable = sm_object_durable(w, d->candidates[i]);
        for (size_t e = 0; e < scene->count; e++)
            if (scene->entities[e].id == d->candidates[i]) {
                if (scene->entities[e].name)
                    name = scene->entities[e].name;
                for (size_t p = 0; p < scene->count; p++)
                    if (scene->entities[p].id == scene->entities[e].contained_by &&
                        scene->entities[p].name)
                        place = scene->entities[p].name;
                break;
            }
        int wrote =
            snprintf(out + n, cap - (size_t)n, "  %zu. %s (#%" PRId64 ", in %s)\n",
                     i + 1, name, durable, place);
        if (wrote < 0 || (size_t)n + (size_t)wrote >= cap) {
            free(out);
            return SM_COMMAND_LIMIT;
        }
        n += wrote;
    }
    int wrote = snprintf(out + n, cap - (size_t)n, "Type a number or #id.");
    if (wrote < 0) {
        free(out);
        return SM_COMMAND_LIMIT;
    }
    *text = out;
    return SM_COMMAND_OK;
}
