#include "sm_connection.h"
#include <stdlib.h>
#include <string.h>
typedef struct {
    uint32_t id;
    sm_object_id object;
    bool used, output;
} connection;
struct sm_connections {
    sm_objects *world;
    sm_object_id system;
    sm_connection_send_fn send;
    void *user;
    size_t dispatching;
    connection entries[SM_CONNECTION_LIMIT];
};
static connection *find(const sm_connections *c, uint32_t id)
{
    if (c)
        for (size_t i = 0; i < SM_CONNECTION_LIMIT; i++)
            if (c->entries[i].used && c->entries[i].id == id)
                return (connection *)&c->entries[i];
    return NULL;
}
sm_connections *sm_connections_create(sm_objects *world, sm_object_id system,
                                      sm_connection_send_fn send, void *user)
{
    if (!world || !send || (system && !sm_object_alive(world, system)))
        return NULL;
    sm_connections *c = calloc(1, sizeof *c);
    if (c) {
        c->world = world;
        c->system = system;
        c->send = send;
        c->user = user;
    }
    return c;
}
sm_object_status sm_connections_destroy(sm_connections *c)
{
    if (c && c->dispatching)
        return SM_OBJECT_BUSY;
    free(c);
    return SM_OBJECT_OK;
}
sm_object_id sm_connection_object(const sm_connections *c, uint32_t id)
{
    connection *e = find(c, id);
    return e && sm_object_alive(c->world, e->object) ? e->object : 0;
}
static sm_object_status event(sm_connections *c, connection *e,
                              const char *name, const char *text, sm_value *out)
{
    if (!sm_object_alive(c->world, e->object))
        return SM_OBJECT_NOT_FOUND;
    sm_value args[3] = {
        {.kind = SM_VALUE_INT, .as.integer = e->id},
        {.kind = SM_VALUE_OBJECT, .as.object = e->object},
        {.kind = SM_VALUE_STRING, .as.string = (char *)(text ? text : "")}};
    const char *names[] = {"connection", "object", "text"};
    c->dispatching++;
    uint64_t revision = 0;
    sm_object_id receiver = e->object;
    sm_object_status rc =
        sm_object_verb_revision(c->world, receiver, name, &revision);
    if (rc == SM_OBJECT_NOT_FOUND && c->system && c->system != receiver) {
        receiver = c->system;
        rc = sm_object_verb_revision(c->world, receiver, name, &revision);
    }
    if (rc == SM_OBJECT_NOT_FOUND)
        rc = SM_OBJECT_OK;
    else if (rc == SM_OBJECT_OK)
        rc = sm_object_call_named(c->world, receiver, e->object, name, names,
                                  args, 3, text, NULL, revision, out);
    c->dispatching--;
    return rc;
}
sm_object_status sm_connection_bind(sm_connections *c, uint32_t id,
                                    sm_object_id object)
{
    if (!c || !sm_object_alive(c->world, object))
        return SM_OBJECT_NOT_FOUND;
    if (c->dispatching)
        return SM_OBJECT_BUSY;
    connection *e = find(c, id);
    if (e)
        return e->object == object ? SM_OBJECT_OK : SM_OBJECT_EXISTS;
    for (size_t i = 0; i < SM_CONNECTION_LIMIT; i++)
        if (!c->entries[i].used) {
            e = &c->entries[i];
            break;
        }
    if (!e)
        return SM_OBJECT_NOMEM;
    *e = (connection){.id = id, .object = object, .used = true};
    sm_value out = {0};
    sm_object_status rc = event(c, e, "connection.open", NULL, &out);
    sm_value_clear(&out);
    if (rc != SM_OBJECT_OK || !sm_object_alive(c->world, object)) {
        memset(e, 0, sizeof *e);
        return rc == SM_OBJECT_OK ? SM_OBJECT_NOT_FOUND : rc;
    }
    return rc;
}
sm_object_status sm_connection_unbind(sm_connections *c, uint32_t id)
{
    connection *e = find(c, id);
    if (!e)
        return SM_OBJECT_NOT_FOUND;
    if (c->dispatching)
        return SM_OBJECT_BUSY;
    sm_value out = {0};
    sm_object_status rc = sm_object_alive(c->world, e->object)
                              ? event(c, e, "connection.close", NULL, &out)
                              : SM_OBJECT_OK;
    sm_value_clear(&out);
    memset(e, 0, sizeof *e);
    return rc;
}
static sm_object_status filter(sm_connections *c, connection *e,
                               const char *name, const char *text,
                               char **replacement, bool *consumed)
{
    *replacement = NULL;
    *consumed = false;
    sm_value out = {0};
    sm_object_status rc = event(c, e, name, text, &out);
    if (rc == SM_OBJECT_OK) {
        if (!sm_object_alive(c->world, e->object))
            rc = SM_OBJECT_NOT_FOUND;
        else if (out.kind == SM_VALUE_STRING) {
            if (!out.as.string ||
                strlen(out.as.string) > SM_CONNECTION_TEXT_LIMIT)
                rc = SM_OBJECT_INVALID;
            else {
                *replacement = out.as.string;
                out.kind = SM_VALUE_NIL;
            }
        } else if (out.kind == SM_VALUE_BOOL)
            *consumed = out.as.boolean;
        else if (out.kind != SM_VALUE_NIL)
            rc = SM_OBJECT_INVALID;
    }
    sm_value_clear(&out);
    return rc;
}
sm_object_status sm_connection_input(sm_connections *c, uint32_t id,
                                     const char *text, char **replacement,
                                     bool *consumed)
{
    if (!text || !replacement || !consumed ||
        strlen(text) > SM_CONNECTION_TEXT_LIMIT)
        return SM_OBJECT_INVALID;
    *replacement = NULL;
    *consumed = false;
    connection *e = find(c, id);
    if (!e)
        return SM_OBJECT_NOT_FOUND;
    if (c->dispatching)
        return SM_OBJECT_BUSY;
    return filter(c, e, "connection.input", text, replacement, consumed);
}
sm_object_status sm_connection_output(sm_connections *c, uint32_t id,
                                      const char *text, size_t length)
{
    if (!text || length > SM_CONNECTION_TEXT_LIMIT || memchr(text, 0, length))
        return SM_OBJECT_INVALID;
    connection *e = find(c, id);
    if (!e)
        return SM_OBJECT_NOT_FOUND;
    if (e->output)
        return SM_OBJECT_BUSY;
    char *copy = malloc(length + 1);
    if (!copy)
        return SM_OBJECT_NOMEM;
    memcpy(copy, text, length);
    copy[length] = 0;
    e->output = true;
    char *replacement = NULL;
    bool consumed = false;
    sm_object_status rc =
        filter(c, e, "connection.output", copy, &replacement, &consumed);
    if (rc == SM_OBJECT_OK && !consumed) {
        const char *out = replacement ? replacement : copy;
        c->dispatching++;
        if (c->send(c->user, id, out, strlen(out)))
            rc = SM_OBJECT_CALL_ERROR;
        c->dispatching--;
    }
    free(replacement);
    free(copy);
    e->output = false;
    return rc;
}
bool sm_connection_bound(const sm_connections *c, sm_object_id object)
{
    if (!c || !object)
        return false;
    for (size_t i = 0; i < SM_CONNECTION_LIMIT; i++)
        if (c->entries[i].used && c->entries[i].object == object)
            return true;
    return false;
}
sm_object_status sm_connections_each(const sm_connections *c,
                                     sm_connection_visit_fn visit, void *user)
{
    if (!c || !visit)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < SM_CONNECTION_LIMIT; i++)
        if (c->entries[i].used &&
            !visit(c->entries[i].id, c->entries[i].object, user))
            return SM_OBJECT_OK;
    return SM_OBJECT_OK;
}
sm_object_status sm_connections_notify(sm_connections *c, sm_object_id object,
                                       const char *text)
{
    if (!c || !text || !sm_object_alive(c->world, object))
        return SM_OBJECT_NOT_FOUND;
    sm_object_status rc = SM_OBJECT_NOT_FOUND;
    for (size_t i = 0; i < SM_CONNECTION_LIMIT; i++)
        if (c->entries[i].used && c->entries[i].object == object) {
            sm_object_status next =
                sm_connection_output(c, c->entries[i].id, text, strlen(text));
            if (next != SM_OBJECT_OK)
                return next;
            rc = next;
        }
    return rc;
}
sm_object_status sm_connections_forget(sm_connections *c, sm_object_id object)
{
    if (!c)
        return SM_OBJECT_INVALID;
    if (c->dispatching)
        return SM_OBJECT_BUSY;
    for (size_t i = 0; i < SM_CONNECTION_LIMIT; i++)
        if (c->entries[i].used && c->entries[i].object == object)
            (void)sm_connection_unbind(c, c->entries[i].id);
    return SM_OBJECT_OK;
}
