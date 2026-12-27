/*
 * sm_connection.h - Owner-thread object bindings and text event interception.
 * Connection handles are opaque transport IDs, never slot indices. Object and
 * System handlers resolve through normal breadth-first composition. Input is
 * protocol-clean text; output hooks run before transport encoding/compression.
 * No locks or foreign-thread VM calls. Destroy before the object world.
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#ifndef SM_CONNECTION_H
#define SM_CONNECTION_H
#include "sm_object.h"
#define SM_CONNECTION_LIMIT 256u
#define SM_CONNECTION_TEXT_LIMIT 65535u
typedef struct sm_connections sm_connections;
typedef int (*sm_connection_send_fn)(void *, uint32_t, const char *, size_t);
sm_connections *sm_connections_create(sm_objects *, sm_object_id system,
                                      sm_connection_send_fn, void *);
/* Returns BUSY during events. Does not dispatch close events at destruction. */
sm_object_status sm_connections_destroy(sm_connections *);
sm_object_status sm_connection_bind(sm_connections *, uint32_t, sm_object_id);
sm_object_status sm_connection_unbind(sm_connections *, uint32_t);
sm_object_id sm_connection_object(const sm_connections *, uint32_t);
/* nil/false pass, string replaces, true consumes. Other values/errors fail
 * closed. Owned replacement must be freed even when consumed. Missing binding
 * returns NOT_FOUND. No parsing or sending occurs in this function. */
sm_object_status sm_connection_input(sm_connections *, uint32_t, const char *,
                                     char **replacement, bool *consumed);
/* Applies the same result contract, then calls the transport. Recursive output
 * on the same binding is rejected rather than bypassing interception. */
sm_object_status sm_connection_output(sm_connections *, uint32_t, const char *,
                                      size_t);
sm_object_status sm_connections_notify(sm_connections *, sm_object_id,
                                       const char *);
bool sm_connection_bound(const sm_connections *, sm_object_id);
typedef bool (*sm_connection_visit_fn)(uint32_t id, sm_object_id, void *);
sm_object_status sm_connections_each(const sm_connections *,
                                     sm_connection_visit_fn, void *);
/* Host lifecycle helper: close all bindings before extracting an object. */
sm_object_status sm_connections_forget(sm_connections *, sm_object_id);
#endif
