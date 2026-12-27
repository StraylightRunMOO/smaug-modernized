#define _POSIX_C_SOURCE 200809L
#include "sm_persist.h"
#ifdef SMAUG_PERSIST
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct sm_persist {
    sqlite3 *db;
    int64_t sequence;
};
static const char *schema_sql =
    "PRAGMA journal_mode=WAL;"
    "PRAGMA synchronous=FULL;"
    "CREATE TABLE IF NOT EXISTS world("
    "schema_version INTEGER NOT NULL,"
    "commit_sequence INTEGER NOT NULL,"
    "system_id INTEGER NOT NULL,"
    "next_durable INTEGER NOT NULL,"
    "proto_object INTEGER NOT NULL,"
    "proto_player INTEGER NOT NULL,"
    "proto_room INTEGER NOT NULL,"
    "proto_thing INTEGER NOT NULL,"
    "proto_container INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS object("
    "durable_id INTEGER PRIMARY KEY,"
    "object_version INTEGER NOT NULL,"
    "owner INTEGER NOT NULL,"
    "location INTEGER NOT NULL,"
    "prototype INTEGER NOT NULL,"
    "flags INTEGER NOT NULL,"
    "creation_policy INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS composition("
    "owner_id INTEGER NOT NULL,"
    "ordinal INTEGER NOT NULL,"
    "role TEXT NOT NULL,"
    "target_id INTEGER NOT NULL,"
    "PRIMARY KEY(owner_id,ordinal));"
    "CREATE TABLE IF NOT EXISTS property("
    "object_id INTEGER NOT NULL,"
    "name TEXT NOT NULL,"
    "kind INTEGER NOT NULL,"
    "int_value INTEGER,"
    "real_value REAL,"
    "text_value TEXT,"
    "PRIMARY KEY(object_id,name));"
    "CREATE TABLE IF NOT EXISTS property_list("
    "object_id INTEGER NOT NULL,"
    "name TEXT NOT NULL,"
    "ordinal INTEGER NOT NULL,"
    "item_id INTEGER NOT NULL,"
    "PRIMARY KEY(object_id,name,ordinal));"
    "CREATE TABLE IF NOT EXISTS creator_grant("
    "factory_id INTEGER NOT NULL,"
    "ordinal INTEGER NOT NULL,"
    "creator_id INTEGER NOT NULL,"
    "PRIMARY KEY(factory_id,ordinal));"
    "CREATE TABLE IF NOT EXISTS script("
    "target_id INTEGER NOT NULL,"
    "module TEXT NOT NULL,"
    "class_name TEXT NOT NULL,"
    "source TEXT NOT NULL,"
    "PRIMARY KEY(target_id,module,class_name));"
    "CREATE TABLE IF NOT EXISTS commit_log("
    "sequence INTEGER PRIMARY KEY,"
    "request_id TEXT NOT NULL UNIQUE,"
    "actor_id INTEGER NOT NULL,"
    "format_version INTEGER NOT NULL,"
    "payload BLOB NOT NULL);";

sm_persist *sm_persist_open(const char *path)
{
    if (!path || !*path)
        return NULL;
    sm_persist *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    if (sqlite3_open_v2(path, &p->db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) !=
        SQLITE_OK) {
        sqlite3_close(p->db);
        free(p);
        return NULL;
    }
    sqlite3_busy_timeout(p->db, 1000);
    char *err = NULL;
    if (sqlite3_exec(p->db, schema_sql, NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
        sqlite3_close(p->db);
        free(p);
        return NULL;
    }
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db, "SELECT commit_sequence FROM world LIMIT 1",
                           -1, &st, NULL) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        p->sequence = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return p;
}
void sm_persist_close(sm_persist *p)
{
    if (!p)
        return;
    sqlite3_close(p->db);
    free(p);
}
int64_t sm_persist_sequence(const sm_persist *p) { return p ? p->sequence : 0; }

typedef struct {
    sqlite3 *db;
    sm_objects *w;
    sm_object_id id;
    sm_persist_status rc;
} dump;
static bool dump_edge(const char *role, sm_object_id target, size_t ordinal,
                      void *user)
{
    dump *d = user;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(d->db,
                           "INSERT INTO composition VALUES(?,?,?,?)", -1, &st,
                           NULL) != SQLITE_OK) {
        d->rc = SM_PERSIST_IO;
        return false;
    }
    sqlite3_bind_int64(st, 1, sm_object_durable(d->w, d->id));
    sqlite3_bind_int64(st, 2, (sqlite3_int64)ordinal);
    sqlite3_bind_text(st, 3, role, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, sm_object_durable(d->w, target));
    if (sqlite3_step(st) != SQLITE_DONE)
        d->rc = SM_PERSIST_IO;
    sqlite3_finalize(st);
    return d->rc == SM_PERSIST_OK;
}
static bool dump_prop(const char *name, const sm_value *v, void *user)
{
    dump *d = user;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(
            d->db,
            "INSERT INTO property(object_id,name,kind,int_value,real_value,"
            "text_value) VALUES(?,?,?,?,?,?)",
            -1, &st, NULL) != SQLITE_OK) {
        d->rc = SM_PERSIST_IO;
        return false;
    }
    sqlite3_bind_int64(st, 1, sm_object_durable(d->w, d->id));
    sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 3, (int)v->kind);
    sqlite3_bind_null(st, 4);
    sqlite3_bind_null(st, 5);
    sqlite3_bind_null(st, 6);
    if (v->kind == SM_VALUE_BOOL || v->kind == SM_VALUE_INT)
        sqlite3_bind_int64(st, 4,
                           v->kind == SM_VALUE_BOOL ? (int)v->as.boolean
                                                    : v->as.integer);
    else if (v->kind == SM_VALUE_NUMBER)
        sqlite3_bind_double(st, 5, v->as.number);
    else if (v->kind == SM_VALUE_STRING)
        sqlite3_bind_text(st, 6, v->as.string, -1, SQLITE_TRANSIENT);
    else if (v->kind == SM_VALUE_OBJECT)
        sqlite3_bind_int64(st, 4, sm_object_durable(d->w, v->as.object));
    if (sqlite3_step(st) != SQLITE_DONE)
        d->rc = SM_PERSIST_IO;
    sqlite3_finalize(st);
    if (d->rc != SM_PERSIST_OK)
        return false;
    if (v->kind == SM_VALUE_OBJECTS)
        for (size_t i = 0; i < v->as.objects.count; i++) {
            if (sqlite3_prepare_v2(d->db,
                                   "INSERT INTO property_list VALUES(?,?,?,?)",
                                   -1, &st, NULL) != SQLITE_OK) {
                d->rc = SM_PERSIST_IO;
                return false;
            }
            sqlite3_bind_int64(st, 1, sm_object_durable(d->w, d->id));
            sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 3, (sqlite3_int64)i);
            sqlite3_bind_int64(st, 4,
                               sm_object_durable(d->w, v->as.objects.items[i]));
            if (sqlite3_step(st) != SQLITE_DONE)
                d->rc = SM_PERSIST_IO;
            sqlite3_finalize(st);
            if (d->rc != SM_PERSIST_OK)
                return false;
        }
    return true;
}
static bool dump_script(const char *module, const char *class_name,
                        const char *source, void *user)
{
    dump *d = user;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(d->db, "INSERT INTO script VALUES(?,?,?,?)", -1, &st,
                           NULL) != SQLITE_OK) {
        d->rc = SM_PERSIST_IO;
        return false;
    }
    sqlite3_bind_int64(st, 1, sm_object_durable(d->w, d->id));
    sqlite3_bind_text(st, 2, module, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, class_name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, source, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_DONE)
        d->rc = SM_PERSIST_IO;
    sqlite3_finalize(st);
    return d->rc == SM_PERSIST_OK;
}
static bool dump_object(sm_object_id id, size_t depth, void *user)
{
    (void)depth;
    dump *d = user;
    sm_object_info info;
    if (sm_object_info_get(d->w, id, &info) != SM_OBJECT_OK) {
        d->rc = SM_PERSIST_IO;
        return false;
    }
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(d->db, "INSERT INTO object VALUES(?,?,?,?,?,?,?)",
                           -1, &st, NULL) != SQLITE_OK) {
        d->rc = SM_PERSIST_IO;
        return false;
    }
    sqlite3_bind_int64(st, 1, sm_object_durable(d->w, id));
    sqlite3_bind_int64(st, 2, (sqlite3_int64)sm_objects_state_revision(d->w));
    sqlite3_bind_int64(st, 3, sm_object_durable(d->w, info.owner));
    sqlite3_bind_int64(st, 4, sm_object_durable(d->w, info.location));
    sqlite3_bind_int64(st, 5, sm_object_durable(d->w, info.prototype));
    sqlite3_bind_int64(st, 6, (sqlite3_int64)info.flags);
    sqlite3_bind_int(st, 7, (int)info.creation_policy);
    if (sqlite3_step(st) != SQLITE_DONE)
        d->rc = SM_PERSIST_IO;
    sqlite3_finalize(st);
    if (d->rc != SM_PERSIST_OK)
        return false;
    sm_value creators = {0};
    if (sm_object_get(d->w, id, "creators", &creators, NULL) == SM_OBJECT_OK) {
        for (size_t i = 0; i < creators.as.objects.count; i++) {
            if (sqlite3_prepare_v2(d->db,
                                   "INSERT INTO creator_grant VALUES(?,?,?)",
                                   -1, &st, NULL) != SQLITE_OK) {
                d->rc = SM_PERSIST_IO;
                break;
            }
            sqlite3_bind_int64(st, 1, sm_object_durable(d->w, id));
            sqlite3_bind_int64(st, 2, (sqlite3_int64)i);
            sqlite3_bind_int64(
                st, 3, sm_object_durable(d->w, creators.as.objects.items[i]));
            if (sqlite3_step(st) != SQLITE_DONE)
                d->rc = SM_PERSIST_IO;
            sqlite3_finalize(st);
        }
    }
    sm_value_clear(&creators);
    d->id = id;
    if (d->rc == SM_PERSIST_OK)
        (void)sm_object_parts(d->w, id, dump_edge, d);
    if (d->rc == SM_PERSIST_OK)
        (void)sm_object_properties(d->w, id, dump_prop, d);
    if (d->rc == SM_PERSIST_OK)
        (void)sm_object_scripts(d->w, id, dump_script, d);
    return d->rc == SM_PERSIST_OK;
}

sm_persist_status sm_persist_checkpoint(sm_persist *p, sm_game *g)
{
    if (!p || !p->db || !g)
        return SM_PERSIST_INVALID;
    sm_objects *w = sm_game_objects(g);
    if (!w)
        return SM_PERSIST_INVALID;
    char *err = NULL;
    if (sqlite3_exec(p->db, "BEGIN IMMEDIATE", NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
        return SM_PERSIST_BUSY;
    }
    const char *wipe =
        "DELETE FROM world;DELETE FROM object;DELETE FROM composition;"
        "DELETE FROM property;DELETE FROM property_list;"
        "DELETE FROM creator_grant;DELETE FROM script;";
    if (sqlite3_exec(p->db, wipe, NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
        sqlite3_exec(p->db, "ROLLBACK", NULL, NULL, NULL);
        return SM_PERSIST_IO;
    }
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db, "INSERT INTO world VALUES(?,?,?,?,?,?,?,?,?)",
                           -1, &st, NULL) != SQLITE_OK) {
        sqlite3_exec(p->db, "ROLLBACK", NULL, NULL, NULL);
        return SM_PERSIST_IO;
    }
    int64_t seq = p->sequence + 1;
    sqlite3_bind_int(st, 1, SM_PERSIST_SCHEMA_VERSION);
    sqlite3_bind_int64(st, 2, seq);
    sqlite3_bind_int64(st, 3, sm_object_durable(w, sm_game_system(g)));
    sqlite3_bind_int64(st, 4, sm_objects_next_durable(w));
    for (int i = 0; i < SM_GAME_TYPES; i++)
        sqlite3_bind_int64(st, 5 + i,
                           sm_object_durable(w, sm_game_prototype(g, i)));
    if (sqlite3_step(st) != SQLITE_DONE) {
        sqlite3_finalize(st);
        sqlite3_exec(p->db, "ROLLBACK", NULL, NULL, NULL);
        return SM_PERSIST_IO;
    }
    sqlite3_finalize(st);
    dump d = {.db = p->db, .w = w, .rc = SM_PERSIST_OK};
    (void)sm_objects_each(w, dump_object, &d);
    if (d.rc != SM_PERSIST_OK) {
        sqlite3_exec(p->db, "ROLLBACK", NULL, NULL, NULL);
        return d.rc;
    }
    char req[32];
    snprintf(req, sizeof req, "checkpoint-%lld", (long long)seq);
    if (sqlite3_prepare_v2(p->db, "INSERT INTO commit_log VALUES(?,?,?,?,?)",
                           -1, &st, NULL) != SQLITE_OK) {
        sqlite3_exec(p->db, "ROLLBACK", NULL, NULL, NULL);
        return SM_PERSIST_IO;
    }
    sqlite3_bind_int64(st, 1, seq);
    sqlite3_bind_text(st, 2, req, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, 0);
    sqlite3_bind_int(st, 4, SM_PERSIST_SCHEMA_VERSION);
    sqlite3_bind_blob(st, 5, "checkpoint", 10, SQLITE_STATIC);
    if (sqlite3_step(st) != SQLITE_DONE) {
        sqlite3_finalize(st);
        sqlite3_exec(p->db, "ROLLBACK", NULL, NULL, NULL);
        return SM_PERSIST_IO;
    }
    sqlite3_finalize(st);
    if (sqlite3_exec(p->db, "COMMIT", NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
        sqlite3_exec(p->db, "ROLLBACK", NULL, NULL, NULL);
        return SM_PERSIST_IO;
    }
    p->sequence = seq;
    return SM_PERSIST_OK;
}

typedef struct {
    sm_objects *w;
    sm_pigeon_config *cfg;
    sm_persist_status rc;
} reload;
static int load_scripts(void *user, int cols, char **vals, char **names)
{
    (void)cols;
    (void)names;
    reload *r = user;
    sm_object_id target =
        sm_object_from_durable(r->w, vals[0] ? atoll(vals[0]) : 0);
    if (!target || !vals[1] || !vals[2] || !vals[3]) {
        r->rc = SM_PERSIST_SCHEMA;
        return 1;
    }
#ifdef SMAUG_PIGEON
    if (r->cfg &&
        sm_pigeon_install_commands(r->w, target, r->cfg, vals[1], vals[3],
                                   vals[2]) != SM_OBJECT_OK) {
        r->rc = SM_PERSIST_COMPILE;
        return 1;
    }
#else
    (void)r;
#endif
    return 0;
}

static bool mark_live(sm_object_id id, size_t depth, void *user)
{
    (void)id;
    (void)depth;
    *(bool *)user = true;
    return false;
}
sm_persist_status sm_persist_restore(sm_persist *p, sm_objects *w,
                                     sm_region_t *region, sm_game **out)
{
    if (!p || !p->db || !w || !region || !out)
        return SM_PERSIST_INVALID;
    *out = NULL;
    bool live = false;
    (void)sm_objects_each(w, mark_live, &live);
    if (live)
        return SM_PERSIST_INVALID;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db,
                           "SELECT schema_version,commit_sequence,system_id,"
                           "next_durable,proto_object,proto_player,proto_room,"
                           "proto_thing,proto_container FROM world LIMIT 1",
                           -1, &st, NULL) != SQLITE_OK)
        return SM_PERSIST_IO;
    if (sqlite3_step(st) != SQLITE_ROW) {
        sqlite3_finalize(st);
        return SM_PERSIST_SCHEMA;
    }
    if (sqlite3_column_int(st, 0) != SM_PERSIST_SCHEMA_VERSION) {
        sqlite3_finalize(st);
        return SM_PERSIST_SCHEMA;
    }
    int64_t seq = sqlite3_column_int64(st, 1);
    sm_durable_id sys = sqlite3_column_int64(st, 2);
    sm_durable_id next = sqlite3_column_int64(st, 3);
    sm_durable_id proto[SM_GAME_TYPES];
    for (int i = 0; i < SM_GAME_TYPES; i++)
        proto[i] = sqlite3_column_int64(st, 4 + i);
    sqlite3_finalize(st);
    if (next <= 0)
        return SM_PERSIST_SCHEMA;
    if (sqlite3_prepare_v2(p->db,
                           "SELECT durable_id FROM object ORDER BY durable_id",
                           -1, &st, NULL) != SQLITE_OK)
        return SM_PERSIST_IO;
    while (sqlite3_step(st) == SQLITE_ROW) {
        sm_object_id id = 0;
        sm_object_status rc = sm_object_create_durable(
            w, sqlite3_column_int64(st, 0), &id);
        if (rc != SM_OBJECT_OK) {
            sqlite3_finalize(st);
            return rc == SM_OBJECT_NOMEM ? SM_PERSIST_NOMEM : SM_PERSIST_SCHEMA;
        }
    }
    sqlite3_finalize(st);
    if (sm_objects_advance_durable(w, next) != SM_OBJECT_OK)
        return SM_PERSIST_SCHEMA;
    if (sqlite3_prepare_v2(p->db,
                           "SELECT durable_id,owner,prototype,flags,"
                           "creation_policy FROM object",
                           -1, &st, NULL) != SQLITE_OK)
        return SM_PERSIST_IO;
    while (sqlite3_step(st) == SQLITE_ROW) {
        sm_object_id id =
            sm_object_from_durable(w, sqlite3_column_int64(st, 0));
        sm_object_id owner =
            sm_object_from_durable(w, sqlite3_column_int64(st, 1));
        sm_object_id prototype =
            sm_object_from_durable(w, sqlite3_column_int64(st, 2));
        uint64_t flags = (uint64_t)sqlite3_column_int64(st, 3);
        sm_creation_policy policy =
            (sm_creation_policy)sqlite3_column_int(st, 4);
        if (!id || sm_object_owner_set(w, id, owner) != SM_OBJECT_OK ||
            sm_object_flags_set(w, id, flags) != SM_OBJECT_OK ||
            sm_object_prototype_set(w, id, prototype) != SM_OBJECT_OK ||
            sm_object_creation_set(w, id, policy, NULL, 0) != SM_OBJECT_OK) {
            sqlite3_finalize(st);
            return SM_PERSIST_SCHEMA;
        }
    }
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(p->db, "SELECT durable_id,location FROM object", -1,
                           &st, NULL) != SQLITE_OK)
        return SM_PERSIST_IO;
    while (sqlite3_step(st) == SQLITE_ROW) {
        sm_object_id id =
            sm_object_from_durable(w, sqlite3_column_int64(st, 0));
        sm_object_id loc =
            sm_object_from_durable(w, sqlite3_column_int64(st, 1));
        if (!id || sm_object_move(w, id, loc) != SM_OBJECT_OK) {
            sqlite3_finalize(st);
            return SM_PERSIST_SCHEMA;
        }
    }
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(
            p->db,
            "SELECT owner_id,role,target_id FROM composition ORDER BY "
            "owner_id,ordinal",
            -1, &st, NULL) != SQLITE_OK)
        return SM_PERSIST_IO;
    while (sqlite3_step(st) == SQLITE_ROW) {
        sm_object_id owner =
            sm_object_from_durable(w, sqlite3_column_int64(st, 0));
        const char *role = (const char *)sqlite3_column_text(st, 1);
        sm_object_id target =
            sm_object_from_durable(w, sqlite3_column_int64(st, 2));
        sm_object_status rc = sm_object_attach(w, owner, role, target);
        if (rc != SM_OBJECT_OK && rc != SM_OBJECT_EXISTS) {
            sqlite3_finalize(st);
            return SM_PERSIST_SCHEMA;
        }
    }
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(p->db,
                           "SELECT object_id,name,kind,int_value,real_value,"
                           "text_value FROM property",
                           -1, &st, NULL) != SQLITE_OK)
        return SM_PERSIST_IO;
    while (sqlite3_step(st) == SQLITE_ROW) {
        sm_object_id id =
            sm_object_from_durable(w, sqlite3_column_int64(st, 0));
        const char *name = (const char *)sqlite3_column_text(st, 1);
        sm_value v = {0};
        v.kind = (sm_value_kind)sqlite3_column_int(st, 2);
        if (v.kind == SM_VALUE_BOOL)
            v.as.boolean = sqlite3_column_int64(st, 3) != 0;
        else if (v.kind == SM_VALUE_INT)
            v.as.integer = sqlite3_column_int64(st, 3);
        else if (v.kind == SM_VALUE_NUMBER)
            v.as.number = sqlite3_column_double(st, 4);
        else if (v.kind == SM_VALUE_STRING)
            v.as.string = (char *)sqlite3_column_text(st, 5);
        else if (v.kind == SM_VALUE_OBJECT)
            v.as.object =
                sm_object_from_durable(w, sqlite3_column_int64(st, 3));
        else if (v.kind == SM_VALUE_OBJECTS)
            continue;
        else if (v.kind != SM_VALUE_NIL) {
            sqlite3_finalize(st);
            return SM_PERSIST_SCHEMA;
        }
        if (v.kind != SM_VALUE_OBJECTS &&
            sm_object_set(w, id, name, &v) != SM_OBJECT_OK) {
            sqlite3_finalize(st);
            return SM_PERSIST_SCHEMA;
        }
    }
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(p->db,
                           "SELECT DISTINCT object_id,name FROM property_list",
                           -1, &st, NULL) != SQLITE_OK)
        return SM_PERSIST_IO;
    sqlite3_stmt *items = NULL;
    if (sqlite3_prepare_v2(
            p->db,
            "SELECT item_id FROM property_list WHERE object_id=? AND name=? "
            "ORDER BY ordinal",
            -1, &items, NULL) != SQLITE_OK) {
        sqlite3_finalize(st);
        return SM_PERSIST_IO;
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        sm_durable_id oid = sqlite3_column_int64(st, 0);
        const char *name = (const char *)sqlite3_column_text(st, 1);
        sm_object_id ids[128];
        size_t n = 0;
        sqlite3_reset(items);
        sqlite3_bind_int64(items, 1, oid);
        sqlite3_bind_text(items, 2, name, -1, SQLITE_TRANSIENT);
        while (sqlite3_step(items) == SQLITE_ROW && n < 128)
            ids[n++] =
                sm_object_from_durable(w, sqlite3_column_int64(items, 0));
        sm_value v = {.kind = SM_VALUE_OBJECTS,
                      .as.objects = {ids, n}};
        if (sm_object_set(w, sm_object_from_durable(w, oid), name, &v) !=
            SM_OBJECT_OK) {
            sqlite3_finalize(items);
            sqlite3_finalize(st);
            return SM_PERSIST_SCHEMA;
        }
    }
    sqlite3_finalize(items);
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(
            p->db,
            "SELECT factory_id FROM creator_grant GROUP BY factory_id", -1,
            &st, NULL) != SQLITE_OK)
        return SM_PERSIST_IO;
    sqlite3_stmt *grants = NULL;
    if (sqlite3_prepare_v2(
            p->db,
            "SELECT creator_id FROM creator_grant WHERE factory_id=? ORDER BY "
            "ordinal",
            -1, &grants, NULL) != SQLITE_OK) {
        sqlite3_finalize(st);
        return SM_PERSIST_IO;
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        sm_object_id factory =
            sm_object_from_durable(w, sqlite3_column_int64(st, 0));
        sm_object_info info;
        if (sm_object_info_get(w, factory, &info) != SM_OBJECT_OK) {
            sqlite3_finalize(grants);
            sqlite3_finalize(st);
            return SM_PERSIST_SCHEMA;
        }
        sm_object_id creators[128];
        size_t n = 0;
        sqlite3_reset(grants);
        sqlite3_bind_int64(grants, 1, sqlite3_column_int64(st, 0));
        while (sqlite3_step(grants) == SQLITE_ROW && n < 128)
            creators[n++] =
                sm_object_from_durable(w, sqlite3_column_int64(grants, 0));
        if (sm_object_creation_set(w, factory, info.creation_policy, creators,
                                   n) != SM_OBJECT_OK) {
            sqlite3_finalize(grants);
            sqlite3_finalize(st);
            return SM_PERSIST_SCHEMA;
        }
    }
    sqlite3_finalize(grants);
    sqlite3_finalize(st);
    sm_object_id prototypes[SM_GAME_TYPES];
    for (int i = 0; i < SM_GAME_TYPES; i++) {
        prototypes[i] = sm_object_from_durable(w, proto[i]);
        if (!prototypes[i])
            return SM_PERSIST_SCHEMA;
    }
    sm_object_id system = sm_object_from_durable(w, sys);
    if (!system)
        return SM_PERSIST_SCHEMA;
    sm_game *g = sm_game_bind(w, region, prototypes, system);
    if (!g)
        return SM_PERSIST_NOMEM;
#ifdef SMAUG_PIGEON
    sm_pigeon_config cfg = {.region = region, .game = g};
    reload r = {.w = w, .cfg = &cfg, .rc = SM_PERSIST_OK};
#else
    reload r = {.w = w, .cfg = NULL, .rc = SM_PERSIST_OK};
#endif
    char *err = NULL;
    if (sqlite3_exec(p->db, "SELECT target_id,module,class_name,source FROM script",
                     load_scripts, &r, &err) != SQLITE_OK) {
        sqlite3_free(err);
        sm_game_destroy(g);
        return r.rc != SM_PERSIST_OK ? r.rc : SM_PERSIST_IO;
    }
    p->sequence = seq;
    *out = g;
    return SM_PERSIST_OK;
}
#endif
