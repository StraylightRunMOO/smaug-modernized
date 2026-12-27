#define _POSIX_C_SOURCE 200809L
#include "sm_pigeon.h"
#include "sm_game.h"
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <pigeon.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {
    sm_pigeon_config cfg;
    PigeonVM *vm;
    PigeonHandle *closure, *call, *frame_class, *frame_ctor;
    bool structured;
    const sm_verb_call *active;
    uint64_t remaining;
    bool failed;
} pigeon_code;
/* Required default symbol, without Pigeon's second implementation TU. */
void *pigeonDefaultReallocate(void *ptr, size_t n, void *user);
void *pigeonDefaultReallocate(void *ptr, size_t n, void *user)
{
    (void)user;
    if (!n) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, n);
}
bool sm_pigeon_budget_step(PigeonVM *vm);
bool sm_pigeon_budget_step(PigeonVM *vm)
{
    pigeon_code *c = pigeonGetUserData(vm);
    if (!c->remaining) {
        c->failed = true;
        return false;
    }
    c->remaining--;
    return true;
}
static void *allocate(void *ptr, size_t n, void *user)
{
    pigeon_code *c = user;
    if (!n) {
        sm_heap_free(c->cfg.region, ptr);
        return NULL;
    }
    void *out = sm_heap_alloc(c->cfg.region, n);
    if (out && ptr) {
        sm_heap_hdr_t *h = (sm_heap_hdr_t *)((unsigned char *)ptr - sizeof(*h));
        memcpy(out, ptr, h->size < n ? h->size : n);
    }
    if (out)
        sm_heap_free(c->cfg.region, ptr);
    return out;
}

static void abort_call(PigeonVM *vm, const char *error)
{
    pigeonSetSlotString(vm, 0, error);
    pigeonAbortFiber(vm, 0);
}
static bool representable(const sm_value *v)
{
    if (v->kind < SM_VALUE_NIL || v->kind > SM_VALUE_OBJECTS)
        return false;
    if (v->kind == SM_VALUE_STRING && !v->as.string)
        return false;
    if (v->kind == SM_VALUE_NUMBER && !isfinite(v->as.number))
        return false;
    if (v->kind == SM_VALUE_INT && (v->as.integer > INT64_C(9007199254740991) ||
                                    v->as.integer < -INT64_C(9007199254740991)))
        return false;
    if (v->kind == SM_VALUE_OBJECTS &&
        (v->as.objects.count > SM_COMMAND_TARGETS ||
         (v->as.objects.count && !v->as.objects.items)))
        return false;
    return true;
}
static void set_slot(PigeonVM *vm, int slot, const sm_value *v)
{
    char id[32];
    switch (v->kind) {
    case SM_VALUE_NIL:
        pigeonSetSlotNull(vm, slot);
        break;
    case SM_VALUE_BOOL:
        pigeonSetSlotBool(vm, slot, v->as.boolean);
        break;
    case SM_VALUE_INT:
        pigeonSetSlotDouble(vm, slot, (double)v->as.integer);
        break;
    case SM_VALUE_NUMBER:
        pigeonSetSlotDouble(vm, slot, v->as.number);
        break;
    case SM_VALUE_STRING:
        pigeonSetSlotString(vm, slot, v->as.string);
        break;
    case SM_VALUE_OBJECTS: {
        int temp = pigeonGetSlotCount(vm);
        pigeonEnsureSlots(vm, temp + 1);
        pigeonSetSlotNewList(vm, slot);
        for (size_t i = 0; i < v->as.objects.count; i++) {
            snprintf(id, sizeof id, "%llu",
                     (unsigned long long)v->as.objects.items[i]);
            pigeonSetSlotString(vm, temp, id);
            pigeonInsertInList(vm, slot, -1, temp);
        }
        break;
    }
    case SM_VALUE_OBJECT:
        snprintf(id, sizeof id, "%llu", (unsigned long long)v->as.object);
        pigeonSetSlotString(vm, slot, id);
        break;
    }
}
static bool slot_id(PigeonVM *vm, int slot, sm_object_id *out)
{
    if (pigeonGetSlotType(vm, slot) != PIGEON_TYPE_STRING)
        return false;
    int len;
    const char *s = pigeonGetSlotBytes(vm, slot, &len);
    if (len <= 0 || len > 20)
        return false;
    uint64_t id = 0;
    for (int i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9' ||
            id > (UINT64_MAX - (unsigned)(s[i] - '0')) / 10)
            return false;
        id = id * 10 + (unsigned)(s[i] - '0');
    }
    *out = id;
    return true;
}
static sm_object_status get_slot(PigeonVM *vm, int slot, sm_value *out)
{
    switch (pigeonGetSlotType(vm, slot)) {
    case PIGEON_TYPE_NULL:
        out->kind = SM_VALUE_NIL;
        return SM_OBJECT_OK;
    case PIGEON_TYPE_BOOL:
        out->kind = SM_VALUE_BOOL;
        out->as.boolean = pigeonGetSlotBool(vm, slot);
        return SM_OBJECT_OK;
    case PIGEON_TYPE_NUM:
        out->kind = SM_VALUE_NUMBER;
        out->as.number = pigeonGetSlotDouble(vm, slot);
        return isfinite(out->as.number) ? SM_OBJECT_OK : SM_OBJECT_INVALID;
    case PIGEON_TYPE_LIST: {
        int count = pigeonGetListCount(vm, slot);
        if (count < 0 || count > (int)SM_COMMAND_TARGETS)
            return SM_OBJECT_INVALID;
        sm_value v = {.kind = SM_VALUE_OBJECTS};
        v.as.objects.count = (size_t)count;
        if (count) {
            v.as.objects.items = calloc((size_t)count, sizeof(sm_object_id));
            if (!v.as.objects.items)
                return SM_OBJECT_NOMEM;
        }
        int temp = pigeonGetSlotCount(vm);
        pigeonEnsureSlots(vm, temp + 1);
        for (int i = 0; i < count; i++) {
            pigeonGetListElement(vm, slot, i, temp);
            if (!slot_id(vm, temp, &v.as.objects.items[i])) {
                sm_value_clear(&v);
                return SM_OBJECT_INVALID;
            }
        }
        *out = v;
        return SM_OBJECT_OK;
    }
    case PIGEON_TYPE_STRING: {
        int length;
        const char *s = pigeonGetSlotBytes(vm, slot, &length);
        if (length < 0 || memchr(s, 0, (size_t)length))
            return SM_OBJECT_INVALID;
        sm_value borrowed = {.kind = SM_VALUE_STRING, .as.string = (char *)s};
        return sm_value_copy(out, &borrowed);
    }
    default:
        return SM_OBJECT_INVALID;
    }
}
static void host_get(PigeonVM *vm)
{
    pigeon_code *c = pigeonGetUserData(vm);
    if (!c->active || pigeonGetSlotType(vm, 1) != PIGEON_TYPE_STRING) {
        abort_call(vm,
                   "Host.get requires an active receiver and property name");
        return;
    }
    sm_value value = {0};
    sm_object_status rc =
        c->cfg.game ? sm_game_read(c->cfg.game, c->active->receiver,
                                   pigeonGetSlotString(vm, 1), &value)
                    : sm_object_get(c->active->objects, c->active->receiver,
                                    pigeonGetSlotString(vm, 1), &value, NULL);
    if (rc != SM_OBJECT_OK || !representable(&value)) {
        sm_value_clear(&value);
        abort_call(vm, "Property not found or not representable");
        return;
    }
    set_slot(vm, 0, &value);
    sm_value_clear(&value);
}
static void host_set(PigeonVM *vm)
{
    pigeon_code *c = pigeonGetUserData(vm);
    sm_value value = {0};
    if (!c->active || pigeonGetSlotType(vm, 1) != PIGEON_TYPE_STRING ||
        get_slot(vm, 2, &value) != SM_OBJECT_OK) {
        abort_call(vm, "Invalid property assignment");
        return;
    }
    sm_object_status rc =
        c->cfg.game
            ? sm_game_write(c->cfg.game, c->active->actor, c->active->receiver,
                            pigeonGetSlotString(vm, 1), &value)
            : sm_object_set(c->active->objects, c->active->receiver,
                            pigeonGetSlotString(vm, 1), &value);
    sm_value_clear(&value);
    if (rc != SM_OBJECT_OK) {
        abort_call(vm, "Property assignment rejected");
        return;
    }
    pigeonSetSlotNull(vm, 0);
}
static pigeon_code *game_context(PigeonVM *vm)
{
    pigeon_code *c = pigeonGetUserData(vm);
    if (!c->active || !c->cfg.game) {
        abort_call(vm, "Game operation requires an active game call");
        return NULL;
    }
    return c;
}
static void game_get(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_object_id id;
    sm_value v = {0};
    if (!slot_id(vm, 1, &id) ||
        pigeonGetSlotType(vm, 2) != PIGEON_TYPE_STRING) {
        abort_call(vm, "Invalid game property read");
        return;
    }
    {
        sm_object_status rc =
            sm_game_read(c->cfg.game, id, pigeonGetSlotString(vm, 2), &v);
        if (rc == SM_OBJECT_NOT_FOUND) {
            pigeonSetSlotNull(vm, 0);
            return;
        }
        if (rc != SM_OBJECT_OK || !representable(&v)) {
            sm_value_clear(&v);
            abort_call(vm, "Invalid game property read");
            return;
        }
    }
    set_slot(vm, 0, &v);
    sm_value_clear(&v);
}
static void game_set(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_object_id id;
    sm_value v = {0};
    if (!slot_id(vm, 1, &id) ||
        pigeonGetSlotType(vm, 2) != PIGEON_TYPE_STRING ||
        get_slot(vm, 3, &v) != SM_OBJECT_OK) {
        abort_call(vm, "Invalid game property assignment");
        return;
    }
    sm_object_status rc = sm_game_write(c->cfg.game, c->active->actor, id,
                                        pigeonGetSlotString(vm, 2), &v);
    sm_value_clear(&v);
    if (rc != SM_OBJECT_OK) {
        abort_call(vm, "Game property assignment denied");
        return;
    }
    pigeonSetSlotNull(vm, 0);
}
static void game_move(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_object_id dest;
    sm_value items = {0};
    if (!slot_id(vm, 2, &dest) || get_slot(vm, 1, &items) != SM_OBJECT_OK ||
        items.kind != SM_VALUE_OBJECTS) {
        sm_value_clear(&items);
        abort_call(vm, "Move requires an object-ID list and destination");
        return;
    }
    sm_object_status rc =
        sm_game_move(c->cfg.game, c->active->actor, items.as.objects.items,
                     items.as.objects.count, dest);
    sm_value_clear(&items);
    if (rc != SM_OBJECT_OK) {
        abort_call(vm, "Move rejected");
        return;
    }
    pigeonSetSlotNull(vm, 0);
}
static void game_create(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_object_id proto, id;
    if (!slot_id(vm, 1, &proto) ||
        pigeonGetSlotType(vm, 2) != PIGEON_TYPE_STRING ||
        sm_game_instantiate(c->cfg.game, c->active->actor, proto,
                            pigeonGetSlotString(vm, 2), &id) != SM_OBJECT_OK) {
        abort_call(vm, "Instance creation denied");
        return;
    }
    sm_value v = {.kind = SM_VALUE_OBJECT, .as.object = id};
    set_slot(vm, 0, &v);
}
static void game_prototype(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    if (pigeonGetSlotType(vm, 1) != PIGEON_TYPE_STRING) {
        abort_call(vm, "Prototype name required");
        return;
    }
    const char *names[] = {"Object", "Player", "Room", "Thing", "Container"};
    const char *name = pigeonGetSlotString(vm, 1);
    for (int i = 0; i < SM_GAME_TYPES; i++)
        if (!strcmp(names[i], name)) {
            sm_value v = {.kind = SM_VALUE_OBJECT,
                          .as.object =
                              sm_game_prototype(c->cfg.game, (sm_game_type)i)};
            set_slot(vm, 0, &v);
            return;
        }
    if (!strcmp(name, "Exit")) {
        sm_value v = {0};
        if (sm_game_read(c->cfg.game, sm_game_system(c->cfg.game), "Exit",
                         &v) != SM_OBJECT_OK ||
            v.kind != SM_VALUE_OBJECT) {
            sm_value_clear(&v);
            abort_call(vm, "Unknown prototype");
            return;
        }
        set_slot(vm, 0, &v);
        sm_value_clear(&v);
        return;
    }
    abort_call(vm, "Unknown prototype");
}
static void game_system(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_value id = {.kind = SM_VALUE_OBJECT,
                   .as.object = sm_game_system(c->cfg.game)};
    set_slot(vm, 0, &id);
}
static void game_notify(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_object_id target;
    if (!slot_id(vm, 1, &target) ||
        pigeonGetSlotType(vm, 2) != PIGEON_TYPE_STRING) {
        abort_call(vm, "notify requires an object ID and text");
        return;
    }
    int length;
    const char *text = pigeonGetSlotBytes(vm, 2, &length);
    if (length < 0 || memchr(text, 0, (size_t)length) ||
        sm_game_notify(c->cfg.game, c->active->actor, target, text) !=
            SM_OBJECT_OK) {
        abort_call(vm, "notification rejected");
        return;
    }
    pigeonSetSlotNull(vm, 0);
}
static void game_travel(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    if (pigeonGetSlotType(vm, 1) != PIGEON_TYPE_STRING) {
        abort_call(vm, "travel requires a direction");
        return;
    }
    sm_object_status rc =
        sm_game_travel(c->cfg.game, c->active->actor, pigeonGetSlotString(vm, 1));
    if (rc != SM_OBJECT_OK) {
        abort_call(vm, "You cannot go that way");
        return;
    }
    pigeonSetSlotString(vm, 0, "You leave.");
}
static sm_object_status call_arg_from_slot(PigeonVM *vm, int slot, sm_value *out)
{
    if (pigeonGetSlotType(vm, slot) == PIGEON_TYPE_STRING) {
        sm_object_id id;
        if (slot_id(vm, slot, &id)) {
            out->kind = SM_VALUE_OBJECT;
            out->as.object = id;
            return SM_OBJECT_OK;
        }
    }
    return get_slot(vm, slot, out);
}
static void game_call(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_object_id receiver;
    if (!slot_id(vm, 1, &receiver) ||
        pigeonGetSlotType(vm, 2) != PIGEON_TYPE_STRING) {
        abort_call(vm, "call requires an object ID and verb name");
        return;
    }
    if (pigeonGetSlotType(vm, 3) != PIGEON_TYPE_LIST) {
        abort_call(vm, "call arguments must be a list");
        return;
    }
    int n = pigeonGetListCount(vm, 3);
    if (n < 0 || n > 32) {
        abort_call(vm, "call argument list too long");
        return;
    }
    sm_value args[32];
    memset(args, 0, sizeof args);
    int temp = pigeonGetSlotCount(vm);
    pigeonEnsureSlots(vm, temp + 1);
    sm_object_status rc = SM_OBJECT_OK;
    for (int i = 0; i < n; i++) {
        pigeonGetListElement(vm, 3, i, temp);
        rc = call_arg_from_slot(vm, temp, &args[i]);
        if (rc != SM_OBJECT_OK)
            break;
    }
    sm_value result = {0};
    if (rc == SM_OBJECT_OK)
        rc = sm_game_call(c->cfg.game, c->active->actor, receiver,
                          pigeonGetSlotString(vm, 2), args, (size_t)n, &result);
    for (int i = 0; i < n; i++)
        sm_value_clear(&args[i]);
    if (rc != SM_OBJECT_OK || !representable(&result)) {
        sm_value_clear(&result);
        abort_call(vm, "verb call failed");
        return;
    }
    set_slot(vm, 0, &result);
    sm_value_clear(&result);
}
static void game_random(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    pigeonSetSlotDouble(vm, 0, sm_game_random(c->cfg.game));
}
static void game_dice(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    if (pigeonGetSlotType(vm, 1) != PIGEON_TYPE_NUM ||
        pigeonGetSlotType(vm, 2) != PIGEON_TYPE_NUM) {
        abort_call(vm, "dice requires integer n and sides");
        return;
    }
    double n = pigeonGetSlotDouble(vm, 1), sides = pigeonGetSlotDouble(vm, 2);
    if (!isfinite(n) || !isfinite(sides) || n != floor(n) ||
        sides != floor(sides)) {
        abort_call(vm, "dice requires integer n and sides");
        return;
    }
    int64_t sum = sm_game_dice(c->cfg.game, (int64_t)n, (int64_t)sides);
    if (sum < 0) {
        abort_call(vm, "dice range is 1..100 dice of 1..1000 sides");
        return;
    }
    pigeonSetSlotDouble(vm, 0, (double)sum);
}
static void game_connected(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_value v = {0};
    if (sm_game_connected(c->cfg.game, &v) != SM_OBJECT_OK ||
        !representable(&v)) {
        sm_value_clear(&v);
        abort_call(vm, "connected list unavailable");
        return;
    }
    set_slot(vm, 0, &v);
    sm_value_clear(&v);
}
static void game_attach(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_object_id id, part;
    if (!slot_id(vm, 1, &id) || pigeonGetSlotType(vm, 2) != PIGEON_TYPE_STRING ||
        !slot_id(vm, 3, &part)) {
        abort_call(vm, "attach requires id, role, and part id");
        return;
    }
    if (sm_game_attach(c->cfg.game, c->active->actor, id,
                       pigeonGetSlotString(vm, 2), part) != SM_OBJECT_OK) {
        abort_call(vm, "attach denied");
        return;
    }
    pigeonSetSlotNull(vm, 0);
}
static void game_detach(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_object_id id, part;
    if (!slot_id(vm, 1, &id) || pigeonGetSlotType(vm, 2) != PIGEON_TYPE_STRING ||
        !slot_id(vm, 3, &part)) {
        abort_call(vm, "detach requires id, role, and part id");
        return;
    }
    if (sm_game_detach(c->cfg.game, c->active->actor, id,
                       pigeonGetSlotString(vm, 2), part) != SM_OBJECT_OK) {
        abort_call(vm, "detach denied");
        return;
    }
    pigeonSetSlotNull(vm, 0);
}
static void game_destroy(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    sm_object_id id;
    if (!slot_id(vm, 1, &id)) {
        abort_call(vm, "destroy requires an object ID");
        return;
    }
    if (sm_game_recycle(c->cfg.game, c->active->actor, id) != SM_OBJECT_OK) {
        abort_call(vm, "destroy denied");
        return;
    }
    pigeonSetSlotNull(vm, 0);
}
static void game_time(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    pigeonSetSlotDouble(vm, 0, (double)sm_game_time());
}
static void game_pulses(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    if (!c)
        return;
    pigeonSetSlotDouble(vm, 0, (double)sm_game_pulses(c->cfg.game));
}
static void game_plain(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    char buf[4096];
    bool oneline = false;
    if (!c)
        return;
    if (pigeonGetSlotType(vm, 1) == PIGEON_TYPE_NULL) {
        pigeonSetSlotString(vm, 0, "");
        return;
    }
    if (pigeonGetSlotType(vm, 1) != PIGEON_TYPE_STRING) {
        abort_call(vm, "plain requires a string");
        return;
    }
    if (pigeonGetSlotCount(vm) > 2 &&
        pigeonGetSlotType(vm, 2) == PIGEON_TYPE_BOOL)
        oneline = pigeonGetSlotBool(vm, 2);
    sm_game_plain(buf, sizeof buf, pigeonGetSlotString(vm, 1), oneline);
    pigeonSetSlotString(vm, 0, buf);
}
static void game_bitand(PigeonVM *vm)
{
    pigeon_code *c = game_context(vm);
    double a, b;
    if (!c)
        return;
    if (pigeonGetSlotType(vm, 1) != PIGEON_TYPE_NUM ||
        pigeonGetSlotType(vm, 2) != PIGEON_TYPE_NUM) {
        abort_call(vm, "bitand requires two numbers");
        return;
    }
    a = pigeonGetSlotDouble(vm, 1);
    b = pigeonGetSlotDouble(vm, 2);
    if (!isfinite(a) || !isfinite(b) || a < 0 || b < 0 || a != floor(a) ||
        b != floor(b) || a > 9007199254740991.0 || b > 9007199254740991.0) {
        abort_call(vm, "bitand requires non-negative integers");
        return;
    }
    pigeonSetSlotDouble(vm, 0,
                        (double)((uint64_t)a & (uint64_t)b));
}
static PigeonForeignMethodFn bind(PigeonVM *vm, const char *module,
                                  const char *cls, bool is_static,
                                  const char *sig)
{
    (void)vm;
    (void)module;
    if (is_static && !strcmp(cls, "Game")) {
        if (!strcmp(sig, "system"))
            return game_system;
        if (!strcmp(sig, "notify(_,_)"))
            return game_notify;
        if (!strcmp(sig, "get(_,_)"))
            return game_get;
        if (!strcmp(sig, "set(_,_,_)"))
            return game_set;
        if (!strcmp(sig, "move(_,_)"))
            return game_move;
        if (!strcmp(sig, "create(_,_)"))
            return game_create;
        if (!strcmp(sig, "prototype(_)"))
            return game_prototype;
        if (!strcmp(sig, "travel(_)"))
            return game_travel;
        if (!strcmp(sig, "call(_,_,_)"))
            return game_call;
        if (!strcmp(sig, "random"))
            return game_random;
        if (!strcmp(sig, "dice(_,_)"))
            return game_dice;
        if (!strcmp(sig, "connected"))
            return game_connected;
        if (!strcmp(sig, "attach(_,_,_)"))
            return game_attach;
        if (!strcmp(sig, "detach(_,_,_)"))
            return game_detach;
        if (!strcmp(sig, "destroy(_)"))
            return game_destroy;
        if (!strcmp(sig, "time"))
            return game_time;
        if (!strcmp(sig, "pulses"))
            return game_pulses;
        if (!strcmp(sig, "plain(_,_)"))
            return game_plain;
        if (!strcmp(sig, "bitand(_,_)"))
            return game_bitand;
        return NULL;
    }
    if (!is_static || strcmp(cls, "Host"))
        return NULL;
    if (!strcmp(sig, "get(_)"))
        return host_get;
    if (!strcmp(sig, "set(_,_)"))
        return host_set;
    return NULL;
}
static void release(void *user)
{
    pigeon_code *c = user;
    if (c->vm) {
        if (c->frame_class)
            pigeonReleaseHandle(c->vm, c->frame_class);
        if (c->frame_ctor)
            pigeonReleaseHandle(c->vm, c->frame_ctor);
        if (c->closure)
            pigeonReleaseHandle(c->vm, c->closure);
        if (c->call)
            pigeonReleaseHandle(c->vm, c->call);
        pigeonFreeVM(c->vm);
    }
    free(c);
}
static sm_object_status invoke(void *user, const sm_verb_call *call,
                               sm_value *out)
{
    pigeon_code *c = user;
    if (c->failed || c->active)
        return SM_OBJECT_CALL_ERROR;
    if (call->argc > (size_t)INT_MAX)
        return SM_OBJECT_INVALID;
    for (size_t i = 0; i < call->argc; i++) {
        const sm_value *v = &call->args[i];
        if (!representable(v))
            return SM_OBJECT_INVALID;
        /* Avoid silently rounding exact large integers into VM doubles. */
        if (v->kind == SM_VALUE_INT &&
            (v->as.integer > INT64_C(9007199254740991) ||
             v->as.integer < -INT64_C(9007199254740991)))
            return SM_OBJECT_INVALID;
    }
    pigeonEnsureSlots(c->vm, 12);
    pigeonSetSlotHandle(c->vm, 0, c->structured ? c->frame_class : c->closure);
    sm_value id = {.kind = SM_VALUE_OBJECT, .as.object = call->receiver};
    set_slot(c->vm, 1, &id);
    id.as.object = call->definer;
    set_slot(c->vm, 2, &id);
    id.as.object = call->actor;
    set_slot(c->vm, 3, &id);
    if (c->structured) {
        if (call->arg_names) {
            pigeonSetSlotNewMap(c->vm, 4);
            for (size_t i = 0; i < call->argc; i++) {
                if (!call->arg_names[i])
                    return SM_OBJECT_INVALID;
                pigeonSetSlotString(c->vm, 6, call->arg_names[i]);
                set_slot(c->vm, 5, &call->args[i]);
                pigeonSetMapValue(c->vm, 4, 6, 5);
            }
        } else {
            pigeonSetSlotNewList(c->vm, 4);
            for (size_t i = 0; i < call->argc; i++) {
                set_slot(c->vm, 5, &call->args[i]);
                pigeonInsertInList(c->vm, 4, -1, 5);
            }
        }
        pigeonSetSlotString(c->vm, 5, call->raw ? call->raw : "");
        id.as.object = call->revision;
        set_slot(c->vm, 6, &id);
        pigeonSetSlotString(c->vm, 7, call->form ? call->form : "");
    } else {
        pigeonSetSlotNewList(c->vm, 4);
        for (size_t i = 0; i < call->argc; i++) {
            set_slot(c->vm, 5, &call->args[i]);
            pigeonInsertInList(c->vm, 4, -1, 5);
        }
    }
    c->active = call;
    c->remaining = c->cfg.instruction_limit;
    PigeonInterpretResult rc;
    if (c->structured) {
        rc = pigeonCall(c->vm, c->frame_ctor);
        if (rc == PIGEON_RESULT_SUCCESS && !c->failed) {
            PigeonHandle *frame = pigeonGetSlotHandle(c->vm, 0);
            pigeonSetSlotHandle(c->vm, 0, c->closure);
            pigeonSetSlotHandle(c->vm, 1, frame);
            rc = pigeonCall(c->vm, c->call);
            pigeonReleaseHandle(c->vm, frame);
        }
    } else
        rc = pigeonCall(c->vm, c->call);
    c->active = NULL;
    if (rc != PIGEON_RESULT_SUCCESS || c->failed) {
        c->failed = true;
        return SM_OBJECT_CALL_ERROR;
    }
    return get_slot(c->vm, 0, out);
}
static sm_object_status prepare(void *user, const char *module,
                                const char *source, const char *entry,
                                sm_verb_code *out)
{
    const sm_pigeon_config *cfg = user;
    if (strcmp(entry, "call") || strlen(source) > 65536u)
        return SM_OBJECT_INVALID;
    pigeon_code *c = calloc(1, sizeof(*c));
    if (!c)
        return SM_OBJECT_NOMEM;
    c->cfg = *cfg;
    if (!c->cfg.instruction_limit)
        c->cfg.instruction_limit = 1000000u;
    c->remaining = 1000000u; /* Core bootstrap has no user code. */
    PigeonConfiguration config;
    pigeonInitConfiguration(&config);
    config.reallocateFn = allocate;
    config.userData = c;
    config.bindForeignMethodFn = bind;
    c->vm = pigeonNewVM(&config);
    if (!c->vm || c->failed) {
        release(c);
        return SM_OBJECT_COMPILE_ERROR;
    }
    const char *prefix =
        "class Host {\nforeign static get(name)\nforeign static set(name, "
        "value)\n}\nvar SmaugVerb = fn(receiver, definer, actor, args) {\n";
    size_t n = strlen(prefix) + strlen(source) + 4;
    char *wrapped = malloc(n);
    if (!wrapped) {
        release(c);
        return SM_OBJECT_NOMEM;
    }
    snprintf(wrapped, n, "%s%s\n}\n", prefix, source);
    c->remaining = c->cfg.instruction_limit;
    PigeonInterpretResult rc = pigeonInterpret(c->vm, module, wrapped);
    free(wrapped);
    if (rc != PIGEON_RESULT_SUCCESS || c->failed ||
        !pigeonHasVariable(c->vm, module, "SmaugVerb")) {
        release(c);
        return SM_OBJECT_COMPILE_ERROR;
    }
    pigeonEnsureSlots(c->vm, 1);
    pigeonGetVariable(c->vm, module, "SmaugVerb", 0);
    c->closure = pigeonGetSlotHandle(c->vm, 0);
    c->call = pigeonMakeCallHandle(c->vm, "call(_,_,_,_)");
    if (!c->closure || !c->call) {
        release(c);
        return SM_OBJECT_COMPILE_ERROR;
    }
    *out = (sm_verb_code){invoke, c, release};
    return SM_OBJECT_OK;
}
sm_object_status sm_pigeon_backend(sm_script_backend *out,
                                   const sm_pigeon_config *config)
{
    if (!out || !config || !config->region)
        return SM_OBJECT_INVALID;
    *out = (sm_script_backend){(void *)config, prepare};
    return SM_OBJECT_OK;
}

static const char *command_prefix =
    "class Host {\nforeign static get(name)\nforeign static set(name, "
    "value)\n}\n"
    "class Game {\nforeign static get(id,name)\nforeign static "
    "set(id,name,value)\nforeign static move(items,destination)\nforeign "
    "static create(prototype,name)\nforeign static prototype(name)\nforeign "
    "static system\nforeign static notify(object,text)\nforeign static "
    "travel(direction)\nforeign static call(id,verb,args)\nforeign static "
    "random\nforeign static dice(n,sides)\nforeign static connected\nforeign "
    "static attach(id,role,part)\nforeign static detach(id,role,part)\nforeign "
    "static destroy(id)\nforeign static time\nforeign static pulses\nforeign "
    "static plain(text,oneline)\nforeign static bitand(a,b)\n}\n"
    "class WorldObject {\nconstruct new(id) { _id=id }\nid { _id }\nstatic "
    "system { WorldObject.new(Game.system) }\nnotify(text) { "
    "Game.notify(_id,text) }\n"
    "get(name) { Game.get(_id,name) }\nset(name,value) { "
    "Game.set(_id,name,value) }\n"
    "name { Game.get(_id,\"name\") }\nowner {\nvar "
    "id=Game.get(_id,\"owner\")\nreturn id==\"0\" ? null : "
    "WorldObject.new(id)\n}\n"
    "location {\nvar id=Game.get(_id,\"location\")\nreturn id==\"0\" ? null : "
    "WorldObject.new(id)\n}\n"
    "contents {\nvar result=[]\nfor (id in Game.get(_id,\"contents\")) "
    "result.add(WorldObject.new(id))\nreturn result\n}\n"
    "flags { Game.get(_id,\"flags\") }\ncreationPolicy { "
    "Game.get(_id,\"creation_policy\") }\n"
    "name=(value) { Game.set(_id,\"name\",value) }\n"
    "flags=(value) { Game.set(_id,\"flags\",value) }\n"
    "creationPolicy=(value) { Game.set(_id,\"creation_policy\",value) }\n"
    "prototype {\nvar id=Game.get(_id,\"prototype\")\nreturn id==\"0\" ? null "
    ": WorldObject.new(id)\n}\n"
    "creators {\nvar result=[]\nfor (id in Game.get(_id,\"creators\")) "
    "result.add(WorldObject.new(id))\nreturn result\n}\n"
    "creators=(objects) {\nvar ids=[]\nfor (object in objects) "
    "ids.add(object.id)\nGame.set(_id,\"creators\",ids)\n}\n"
    "location=(destination) { Game.set(_id,\"location\",destination.id) }\n"
    "moveTo(destination) { Game.set(_id,\"location\",destination.id) }\n"
    "call(verb,args) {\nvar converted=[]\nfor (a in args) "
    "converted.add(a is WorldObject ? a.id : a)\nreturn "
    "Game.call(_id,verb,converted)\n}\n"
    "attach(role,part) { Game.attach(_id,role,part.id) }\n"
    "detach(role,part) { Game.detach(_id,role,part.id) }\n"
    "destroy() { Game.destroy(_id) }\n}\n"
    "class CreationPolicy {\nstatic owner { 0 }\nstatic public { 1 }\nstatic "
    "allowlist { 2 }\nstatic closed { 3 }\n}\n"
    "class ObjectFlags {\nstatic container { 1 }\nstatic open { 2 }\nstatic "
    "portable { 4 }\nstatic locked { 8 }\nstatic player { 16 }\nstatic room { "
    "32 }\nstatic thing { 64 }\nstatic prototype { 128 }\n}\n"
    "class SmaugCall {\nconstruct new(r,d,a,args,raw,rev,form) {\n"
    "_receiver=r\n_definer=d\n_actor=a\n_args=args\n_raw=raw\n_revision=rev\n_"
    "form=form\n}"
    "\n"
    "receiver { _receiver }\ndefiner { _definer }\nactor { _actor }\n"
    "args { _args }\nraw { _raw }\nrevision { _revision }\nform { _form }\n}\n";
static pigeon_code *compile_commands(const sm_pigeon_config *cfg,
                                     const char *module, const char *source,
                                     const char *class_name,
                                     const char *signature, bool inspect)
{
    pigeon_code *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->cfg = *cfg;
    if (!c->cfg.instruction_limit)
        c->cfg.instruction_limit = 1000000;
    c->remaining = 1000000;
    PigeonConfiguration config;
    pigeonInitConfiguration(&config);
    config.reallocateFn = allocate;
    config.userData = c;
    config.bindForeignMethodFn = bind;
    c->vm = pigeonNewVM(&config);
    if (!c->vm || c->failed) {
        release(c);
        return NULL;
    }
    const char *tail =
        inspect ? "\nvar SmaugCommandAttrs = %s.attributes.methods\nvar "
                  "SmaugCommandNames = SmaugCommandAttrs.keys.toList\n"
                : "\n";
    size_t n = strlen(command_prefix) + strlen(source) + strlen(class_name) +
               strlen(tail) + 16;
    char *wrapped = malloc(n);
    if (!wrapped) {
        release(c);
        return NULL;
    }
    size_t used = (size_t)snprintf(wrapped, n, "%s%s", command_prefix, source);
    snprintf(wrapped + used, n - used, tail, class_name);
    c->remaining = c->cfg.instruction_limit;
    PigeonInterpretResult rc = pigeonInterpret(c->vm, module, wrapped);
    free(wrapped);
    if (rc != PIGEON_RESULT_SUCCESS || c->failed ||
        !pigeonHasVariable(c->vm, module, class_name)) {
        release(c);
        return NULL;
    }
    if (signature) {
        pigeonEnsureSlots(c->vm, 1);
        pigeonGetVariable(c->vm, module, class_name, 0);
        c->closure = pigeonGetSlotHandle(c->vm, 0);
        c->call = pigeonMakeCallHandle(c->vm, signature);
        pigeonGetVariable(c->vm, module, "SmaugCall", 0);
        c->frame_class = pigeonGetSlotHandle(c->vm, 0);
        c->frame_ctor = pigeonMakeCallHandle(c->vm, "new(_,_,_,_,_,_,_)");
        c->structured = true;
    }
    return c;
}
static void map_get(PigeonVM *vm, int map, const char *key, int out)
{
    pigeonSetSlotString(vm, 10, key);
    pigeonGetMapValue(vm, map, 10, out);
}
static bool slot_string(PigeonVM *vm, int slot, char *out, size_t cap)
{
    if (pigeonGetSlotType(vm, slot) != PIGEON_TYPE_STRING)
        return false;
    int n;
    const char *s = pigeonGetSlotBytes(vm, slot, &n);
    if (n < 0 || (size_t)n >= cap || memchr(s, 0, (size_t)n))
        return false;
    memcpy(out, s, (size_t)n);
    out[n] = 0;
    return true;
}
/* An absent attribute is optional; an incorrectly typed/multiple scalar fails.
 */
static bool scalar(PigeonVM *vm, int group, const char *key, char *out,
                   size_t cap, bool required)
{
    map_get(vm, group, key, 8);
    if (pigeonGetSlotType(vm, 8) == PIGEON_TYPE_NULL) {
        out[0] = 0;
        return !required;
    }
    if (pigeonGetSlotType(vm, 8) != PIGEON_TYPE_LIST ||
        pigeonGetListCount(vm, 8) != 1)
        return false;
    pigeonGetListElement(vm, 8, 0, 9);
    return slot_string(vm, 9, out, cap);
}
static bool string_array(PigeonVM *vm, int group, const char *key, char *out,
                         size_t stride, size_t max, size_t *count)
{
    map_get(vm, group, key, 8);
    if (pigeonGetSlotType(vm, 8) != PIGEON_TYPE_LIST)
        return false;
    int n = pigeonGetListCount(vm, 8);
    if (n <= 0 || (size_t)n > max)
        return false;
    *count = (size_t)n;
    for (int i = 0; i < n; i++) {
        pigeonGetListElement(vm, 8, i, 9);
        if (!slot_string(vm, 9, out + (size_t)i * stride, stride))
            return false;
    }
    return true;
}
static bool argument_attributes(PigeonVM *vm, sm_command_spec *s)
{
    /* Capture order is declaration order for the named map; never map iteration
     * order. */
    for (size_t f = 0; f < s->form_count; f++)
        for (const char *p = s->forms[f]; *p; p++)
            if (*p == '{') {
                const char *end = strchr(p + 1, '}');
                if (!end)
                    return false;
                size_t n = (size_t)(end - p - 1);
                if (!n || n >= SM_COMMAND_WORD)
                    return false;
                char name[SM_COMMAND_WORD];
                memcpy(name, p + 1, n);
                name[n] = 0;
                bool exists = false;
                for (size_t i = 0; i < s->arg_count; i++)
                    if (!strcmp(name, s->args[i].name))
                        exists = true;
                if (exists) {
                    p = end;
                    continue;
                }
                if (s->arg_count == SM_COMMAND_ARGS)
                    return false;
                sm_argument_spec *a = &s->args[s->arg_count++];
                strcpy(a->name, name);
                char group[SM_COMMAND_WORD + 8];
                snprintf(group, sizeof group, "arg_%s", name);
                map_get(vm, 3, group, 6);
                if (pigeonGetSlotType(vm, 6) != PIGEON_TYPE_MAP)
                    return false;
                char text[SM_COMMAND_WORD];
                if (!scalar(vm, 6, "type", text, sizeof text, true))
                    return false;
                if (!strcmp(text, "object"))
                    a->kind = SM_ARG_OBJECT;
                else if (!strcmp(text, "objects"))
                    a->kind = SM_ARG_OBJECTS;
                else if (!strcmp(text, "text"))
                    a->kind = SM_ARG_TEXT;
                else
                    return false;
                if (!scalar(vm, 6, "scope", text, sizeof text, false))
                    return false;
                if (!*text || !strcmp(text, "visible"))
                    a->scope = SM_SCOPE_VISIBLE;
                else if (!strcmp(text, "inventory"))
                    a->scope = SM_SCOPE_INVENTORY;
                else
                    return false;
                if (!scalar(vm, 6, "within", a->within, sizeof a->within,
                            false) ||
                    !scalar(vm, 6, "requires", a->requires, sizeof a->requires,
                            false))
                    return false;
                if (!scalar(vm, 6, "bind", text, sizeof text, false))
                    return false;
                if (*text && strcmp(text, "receiver"))
                    return false;
                a->receiver = *text != 0;
                p = end;
            }
    return true;
}
static bool identifier(const char *s)
{
    if (!s || !(isalpha((unsigned char)*s) || *s == '_'))
        return false;
    for (s++; *s; s++)
        if (!(isalnum((unsigned char)*s) || *s == '_'))
            return false;
    return true;
}
sm_object_status
sm_pigeon_install_commands(sm_objects *world, sm_object_id target,
                           const sm_pigeon_config *cfg, const char *module,
                           const char *source, const char *class_name)
{
    if (!world || !cfg || !cfg->region || !module || !source ||
        !identifier(class_name) || strlen(source) > 65536)
        return SM_OBJECT_INVALID;
    if (!sm_object_alive(world, target))
        return SM_OBJECT_NOT_FOUND;
    pigeon_code *inspection =
        compile_commands(cfg, module, source, class_name, NULL, true);
    if (!inspection)
        return SM_OBJECT_COMPILE_ERROR;
    PigeonVM *vm = inspection->vm;
    pigeonEnsureSlots(vm, 12);
    pigeonGetVariable(vm, module, "SmaugCommandNames", 0);
    pigeonGetVariable(vm, module, "SmaugCommandAttrs", 1);
    sm_object_status rc = SM_OBJECT_COMPILE_ERROR;
    size_t count = 0;
    enum { MAX_COMMANDS = 32 };
    sm_verb_patch patches[MAX_COMMANDS] = {0};
    const sm_command_schema *schemas[MAX_COMMANDS] = {0};
    char ids[MAX_COMMANDS][SM_COMMAND_WORD];
    if (pigeonGetSlotType(vm, 0) != PIGEON_TYPE_LIST ||
        pigeonGetSlotType(vm, 1) != PIGEON_TYPE_MAP)
        goto finish;
    int n = pigeonGetListCount(vm, 0);
    if (n > 128)
        goto finish;
    for (int i = 0; i < n; i++) {
        pigeonGetListElement(vm, 0, i, 2);
        char signature[SM_COMMAND_WORD];
        if (!slot_string(vm, 2, signature, sizeof signature))
            goto finish;
        pigeonGetMapValue(vm, 1, 2, 3);
        if (pigeonGetSlotType(vm, 3) != PIGEON_TYPE_MAP)
            goto finish;
        map_get(vm, 3, "verb", 4);
        map_get(vm, 3, "event", 5);
        bool event = pigeonGetSlotType(vm, 5) != PIGEON_TYPE_NULL;
        bool command = pigeonGetSlotType(vm, 4) != PIGEON_TYPE_NULL;
        if (!event && !command)
            continue;
        if ((event && command) || count == MAX_COMMANDS)
            goto finish;
        size_t len = strlen(signature);
        if (strncmp(signature, "static ", 7) || len < 11 ||
            strcmp(signature + len - 3, "(_)"))
            goto finish;
        char method[SM_COMMAND_WORD];
        memcpy(method, signature + 7, len - 10);
        method[len - 10] = 0;
        if (!identifier(method))
            goto finish;
        sm_command_schema *schema = NULL;
        if (event) {
            if (pigeonGetSlotType(vm, 5) != PIGEON_TYPE_MAP ||
                !scalar(vm, 5, "id", ids[count], sizeof ids[count], true))
                goto finish;
            if (!strncmp(ids[count], "connection.", 11)) {
                if (!identifier(ids[count] + 11))
                    goto finish;
            } else if (!identifier(ids[count]))
                goto finish;
        } else {
            if (pigeonGetSlotType(vm, 4) != PIGEON_TYPE_MAP)
                goto finish;
            sm_command_spec *spec = calloc(1, sizeof *spec);
            if (!spec) {
                rc = SM_OBJECT_NOMEM;
                goto finish;
            }
            bool valid = scalar(vm, 4, "id", spec->id, sizeof spec->id, true) &&
                         string_array(vm, 4, "alias", (char *)spec->aliases,
                                      SM_COMMAND_WORD, SM_COMMAND_ALIASES,
                                      &spec->alias_count);
            pigeonSetSlotNull(vm, 10);
            pigeonGetMapValue(vm, 3, 10, 5);
            valid = valid && pigeonGetSlotType(vm, 5) == PIGEON_TYPE_MAP &&
                    string_array(vm, 5, "form", (char *)spec->forms,
                                 SM_COMMAND_FORM, SM_COMMAND_FORMS,
                                 &spec->form_count) &&
                    argument_attributes(vm, spec);
            sm_object_status created =
                valid ? sm_command_schema_create(spec, &schema)
                      : SM_OBJECT_INVALID;
            if (created == SM_OBJECT_OK)
                strcpy(ids[count], spec->id);
            free(spec);
            if (created != SM_OBJECT_OK) {
                if (created == SM_OBJECT_NOMEM)
                    rc = created;
                goto finish;
            }
        }
        pigeon_code *code = compile_commands(cfg, module, source, class_name,
                                             signature + 7, false);
        if (!code) {
            sm_command_schema_release(schema);
            goto finish;
        }
        schemas[count] = schema;
        patches[count] = (sm_verb_patch){ids[count], {invoke, code, release}};
        count++;
    }
    rc = count
             ? sm_object_patch_commands(world, target, patches, schemas, count)
             : SM_OBJECT_OK;
    if (rc == SM_OBJECT_OK)
        rc = sm_object_script_store(world, target, module, class_name, source);
finish:
    if (rc != SM_OBJECT_OK)
        for (size_t i = 0; i < count; i++)
            release(patches[i].code.code);
    for (size_t i = 0; i < count; i++)
        sm_command_schema_release(schemas[i]);
    release(inspection);
    return rc;
}
