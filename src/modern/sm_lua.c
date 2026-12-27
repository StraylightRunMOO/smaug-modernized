/*
 * sm_lua.c - Embedded Lua VM (implementation)
 *
 * Lua's allocator contract: void *(*lua_Alloc)(ud, ptr, osize, nsize)
 *   - ptr NULL, nsize != 0  : allocate nsize bytes
 *   - nsize == 0            : free ptr (osize bytes old)
 *   - otherwise             : resize ptr from osize to nsize
 * osize is exact, so memento's size-requiring free works without any
 * extra header games beyond sm_heap itself.
 */
#include "sm_lua.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>

struct sm_lua_t {
    sm_region_t    *region;
    lua_State      *L;
    sm_lua_config_t cfg;
    uint32_t        instr_left;
    bool            instr_tripped;
};

/* ------------------------------------------------------------------ */
/* Allocator                                                           */
/* ------------------------------------------------------------------ */

static void *sm_lua_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    sm_region_t *r = (sm_region_t *)ud;

    if (nsize == 0) {
        if (ptr)
            sm_heap_free(r, ptr);
        return NULL;
    }
    if (!ptr)
        return sm_heap_alloc_tag(r, nsize, SM_TAG_GENERIC);

    /* realloc path: alloc + copy + free (osize is exact) */
    {
        void *np = sm_heap_alloc_tag(r, nsize, SM_TAG_GENERIC);
        if (!np)
            return NULL;
        memcpy(np, ptr, osize < nsize ? osize : nsize);
        sm_heap_free(r, ptr);
        return np;
    }
}

/* ------------------------------------------------------------------ */
/* Instruction hook                                                    */
/* ------------------------------------------------------------------ */

#define SM_LUA_HOOK_COUNT 1000   /* check every N instructions */

static void sm_lua_hook(lua_State *L, lua_Debug *ar)
{
    sm_lua_t *vm;
    (void)ar;

    lua_getfield(L, LUA_REGISTRYINDEX, "sm_lua.vm");
    vm = (sm_lua_t *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    if (!vm)
        return;

    if (vm->instr_left > SM_LUA_HOOK_COUNT) {
        vm->instr_left -= SM_LUA_HOOK_COUNT;
    } else {
        vm->instr_tripped = true;
        luaL_error(L, "script instruction limit exceeded");
    }
}

/* ------------------------------------------------------------------ */
/* mud.* host API                                                      */
/* ------------------------------------------------------------------ */

static sm_lua_t *vm_from_state(lua_State *L)
{
    sm_lua_t *vm;
    lua_getfield(L, LUA_REGISTRYINDEX, "sm_lua.vm");
    vm = (sm_lua_t *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    return vm;
}

static int l_mud_say(lua_State *L)
{
    sm_lua_t *vm = vm_from_state(L);
    const char *text = luaL_checkstring(L, 1);
    if (vm && vm->cfg.on_say && text)
        vm->cfg.on_say(vm->cfg.user, text);
    return 0;
}

static int l_mud_log(lua_State *L)
{
    const char *text = luaL_checkstring(L, 1);
    if (text)
        fprintf(stderr, "[lua] %s\n", text);
    return 0;
}

static int l_mud_pulse(lua_State *L)
{
    /* wired to the real pulse counter by the loop glue layer */
    lua_getfield(L, LUA_REGISTRYINDEX, "sm_lua.pulse");
    lua_Integer p = lua_tointeger(L, -1);
    lua_pushinteger(L, p);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Library setup (restricted)                                          */
/* ------------------------------------------------------------------ */

static void open_limited_libs(lua_State *L)
{
    static const struct {
        const char   *name;
        lua_CFunction fn;
    } libs[] = {
        { LUA_GNAME,       luaopen_base   },
        { LUA_STRLIBNAME,  luaopen_string },
        { LUA_TABLIBNAME,  luaopen_table  },
        { LUA_MATHLIBNAME, luaopen_math   },
        { LUA_UTF8LIBNAME, luaopen_utf8   },
    };
    size_t i;

    for (i = 0; i < sizeof libs / sizeof libs[0]; i++) {
        luaL_requiref(L, libs[i].name, libs[i].fn, 1);
        lua_pop(L, 1);
    }

    /* strip the dangerous bits of base */
    lua_pushnil(L); lua_setglobal(L, "dofile");
    lua_pushnil(L); lua_setglobal(L, "loadfile");
    lua_pushnil(L); lua_setglobal(L, "require");
    lua_pushnil(L); lua_setglobal(L, "collectgarbage");

    /* mud namespace */
    lua_newtable(L);
    lua_pushcfunction(L, l_mud_say);   lua_setfield(L, -2, "say");
    lua_pushcfunction(L, l_mud_log);   lua_setfield(L, -2, "log");
    lua_pushcfunction(L, l_mud_pulse); lua_setfield(L, -2, "pulse");
    lua_newtable(L);                   /* verb registry */
    lua_setfield(L, -2, "verb");
    lua_setglobal(L, "mud");
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

sm_lua_t *sm_lua_create(sm_region_t *region, const sm_lua_config_t *cfg)
{
    sm_lua_t *vm;

    if (!region)
        return NULL;
    vm = (sm_lua_t *)sm_heap_calloc_tag(region, 1, sizeof(*vm),
                                        SM_TAG_GENERIC);
    if (!vm)
        return NULL;
    vm->region = region;
    if (cfg)
        vm->cfg = *cfg;
    if (vm->cfg.instruction_limit == 0)
        vm->cfg.instruction_limit = SM_LUA_DEFAULT_INSTR_LIMIT;

    vm->L = lua_newstate(sm_lua_alloc, region);
    if (!vm->L) {
        sm_heap_free(region, vm);
        return NULL;
    }

    /* self-reference for hooks and host functions */
    lua_pushlightuserdata(vm->L, vm);
    lua_setfield(vm->L, LUA_REGISTRYINDEX, "sm_lua.vm");
    lua_pushinteger(vm->L, 0);
    lua_setfield(vm->L, LUA_REGISTRYINDEX, "sm_lua.pulse");

    open_limited_libs(vm->L);
    return vm;
}

void sm_lua_destroy(sm_lua_t *vm)
{
    if (!vm)
        return;
    if (vm->L)
        lua_close(vm->L);       /* frees every Lua byte via our alloc */
    sm_heap_free(vm->region, vm);
}

int sm_lua_load_scripts(sm_lua_t *vm, int area_vnum,
                        const sm_duaf_scripts_t *scripts)
{
    uint32_t i;
    int rc = 0;

    if (!vm || !scripts)
        return 0;
    for (i = 0; i < scripts->count; i++) {
        const sm_duaf_script_t *s = &scripts->items[i];
        char key[256];
        char chunk[300];
        static const char wrap_pre[] = "return function(actor, arg)\n";
        static const char wrap_post[] = "\nend\n";
        char *wrapped;
        size_t wlen;

        if (s->lang != SM_DUAF_LANG_LUA)
            continue;
        snprintf(key, sizeof key, "%d:%s", area_vnum,
                 s->name ? s->name : "anon");
        snprintf(chunk, sizeof chunk, "@%s", key);

        /* MOO convention: the script source IS the verb body, with
         * (actor, arg) in scope. Wrap, load, execute the wrapper once to
         * obtain the verb function, register it in mud.verb. */
        wlen = (sizeof wrap_pre - 1) + s->source_len + (sizeof wrap_post - 1);
        wrapped = (char *)sm_world_alloc(vm->region, wlen + 1);
        if (!wrapped)
            return -1;
        memcpy(wrapped, wrap_pre, sizeof wrap_pre - 1);
        memcpy(wrapped + sizeof wrap_pre - 1, s->source, s->source_len);
        memcpy(wrapped + sizeof wrap_pre - 1 + s->source_len,
               wrap_post, sizeof wrap_post - 1);
        wrapped[wlen] = '\0';

        if (luaL_loadbufferx(vm->L, wrapped, wlen, chunk, "t") != LUA_OK) {
            fprintf(stderr, "[lua] compile %s: %s\n", key,
                    lua_tostring(vm->L, -1));
            lua_pop(vm->L, 1);
            rc = -1;
            continue;
        }
        if (lua_pcall(vm->L, 0, 1, 0) != LUA_OK) {  /* run wrapper -> fn */
            fprintf(stderr, "[lua] load %s: %s\n", key,
                    lua_tostring(vm->L, -1));
            lua_pop(vm->L, 1);
            rc = -1;
            continue;
        }

        /* stack: verb_fn. Register as mud.verb[key]. */
        lua_getglobal(vm->L, "mud");
        lua_getfield(vm->L, -1, "verb");
        lua_pushvalue(vm->L, -3);      /* verb_fn copy */
        lua_setfield(vm->L, -2, key);
        lua_pop(vm->L, 2);             /* verb table + mud */
        lua_pop(vm->L, 1);             /* verb_fn */
    }
    return rc;
}

int sm_lua_call_verb(sm_lua_t *vm, const char *verb_key,
                     const char *actor, const char *arg)
{
    int base, rc;

    if (!vm || !verb_key)
        return -1;

    base = lua_gettop(vm->L);
    vm->instr_left = vm->cfg.instruction_limit;
    vm->instr_tripped = false;

    lua_getglobal(vm->L, "mud");
    lua_getfield(vm->L, -1, "verb");
    lua_getfield(vm->L, -1, verb_key);
    if (!lua_isfunction(vm->L, -1) && !lua_istable(vm->L, -1)) {
        lua_settop(vm->L, base);
        return -1;
    }

    /* tables convention: { on_enter = fn, ... } -> caller picks .main */
    if (lua_istable(vm->L, -1)) {
        lua_getfield(vm->L, -1, "main");
        if (!lua_isfunction(vm->L, -1)) {
            lua_settop(vm->L, base);
            return -1;
        }
    }

    lua_pushstring(vm->L, actor ? actor : "");
    lua_pushstring(vm->L, arg ? arg : "");

    lua_sethook(vm->L, sm_lua_hook, LUA_MASKCOUNT, SM_LUA_HOOK_COUNT);
    rc = lua_pcall(vm->L, 2, 0, 0);
    lua_sethook(vm->L, NULL, 0, 0);

    if (rc != LUA_OK) {
        fprintf(stderr, "[lua] %s: %s\n", verb_key,
                lua_tostring(vm->L, -1));
        lua_settop(vm->L, base);
        return vm->instr_tripped ? -2 : -1;
    }
    lua_settop(vm->L, base);
    return 0;
}

int sm_lua_call(sm_lua_t *vm, int area_vnum, const char *name,
                const char *actor, const char *arg)
{
    char key[256];

    snprintf(key, sizeof key, "%d:%s", area_vnum, name ? name : "anon");
    return sm_lua_call_verb(vm, key, actor, arg);
}

void sm_lua_each_verb(sm_lua_t *vm, sm_lua_verb_iter_fn cb, void *user)
{
    int base;

    if (!vm || !cb)
        return;
    base = lua_gettop(vm->L);
    lua_getglobal(vm->L, "mud");
    lua_getfield(vm->L, -1, "verb");
    lua_pushnil(vm->L);
    while (lua_next(vm->L, -2) != 0) {
        const char *key = lua_tostring(vm->L, -2);
        if (key) {
            const char *colon = strchr(key, ':');
            if (colon && colon != key) {
                int vnum = atoi(key);
                cb(user, vnum, colon + 1);
            }
        }
        lua_pop(vm->L, 1);   /* value; key stays for lua_next */
    }
    lua_settop(vm->L, base);
}

void sm_lua_gc_step(sm_lua_t *vm)
{
    /* incremental GC isn't exposed via the C API directly; lua_gc is */
    if (vm && vm->L)
        lua_gc(vm->L, LUA_GCSTEP, 0);
}
