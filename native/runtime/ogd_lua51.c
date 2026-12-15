/* Native ARM64 PUC-Rio Lua 5.1.5 HLE bridge for 32-bit x86 lua51.dll callers. */
#include "rt.h"

#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#include <ctype.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A(i) rt_arg(ctx, (i))
#define RET(v) (ctx->eax = (uint32_t)(v))

#define MAX_LUA_STATES 64
#define LUA_STR_RING_SLOTS 256
#define OGD_UDATA_MAGIC 0x4F474455u /* 'OGDU' */

typedef struct {
    lua_State *L;
    uint32_t handle;
    uint32_t panic_fn;
} LuaStateEntry;

typedef struct {
    uint32_t magic;
    uint32_t gptr;
    uint32_t sz;
} LuaGuestUdata;

static pthread_mutex_t g_lua_lock = PTHREAD_MUTEX_INITIALIZER;
static LuaStateEntry g_states[MAX_LUA_STATES];
static _Thread_local X86Ctx *g_lua_ctx;

#define LUA_CTX_BEGIN() X86Ctx *prev_ctx_ = g_lua_ctx; X86Ctx saved_ctx_ = *ctx; g_lua_ctx = ctx
#define LUA_CTX_END()   do { *ctx = saved_ctx_; g_lua_ctx = prev_ctx_; } while (0)

static pthread_mutex_t g_str_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_str_ring[LUA_STR_RING_SLOTS];
static uint32_t g_str_pos;

static uint32_t lua_guest_str(const char *s, size_t len)
{
    if (!s) return 0;
    pthread_mutex_lock(&g_str_lock);
    uint32_t slot = g_str_pos++ & (LUA_STR_RING_SLOTS - 1u);
    if (g_str_ring[slot]) {
        rt_heap_free(g_str_ring[slot]);
        g_str_ring[slot] = 0;
    }
    uint32_t p = rt_heap_alloc((uint32_t)(len + 1u), 0);
    if (p) {
        if (len) memcpy(rt_ptr(p), s, len);
        ((char *)rt_ptr(p))[len] = '\0';
        g_str_ring[slot] = p;
    }
    pthread_mutex_unlock(&g_str_lock);
    return p;
}

static uint32_t lua_guest_cstr(const char *s)
{
    return s ? lua_guest_str(s, strlen(s)) : 0;
}

static uint32_t lua_state_handle(lua_State *L)
{
    if (!L) return 0;
    pthread_mutex_lock(&g_lua_lock);
    for (int i = 0; i < MAX_LUA_STATES; i++) {
        if (g_states[i].L == L) {
            uint32_t h = g_states[i].handle;
            pthread_mutex_unlock(&g_lua_lock);
            return h;
        }
    }
    for (int i = 0; i < MAX_LUA_STATES; i++) {
        if (!g_states[i].L) {
            uint32_t h = rt_heap_alloc(16, 1);
            if (!h) {
                pthread_mutex_unlock(&g_lua_lock);
                rt_fatal("ogd_lua51: out of guest state handles");
            }
            st32(h, (uint32_t)i);
            g_states[i].L = L;
            g_states[i].handle = h;
            g_states[i].panic_fn = 0;
            pthread_mutex_unlock(&g_lua_lock);
            return h;
        }
    }
    pthread_mutex_unlock(&g_lua_lock);
    rt_fatal("ogd_lua51: too many lua_State instances");
}

static lua_State *lua_from_handle(uint32_t h)
{
    if (!h) return NULL;
    pthread_mutex_lock(&g_lua_lock);
    for (int i = 0; i < MAX_LUA_STATES; i++) {
        if (g_states[i].handle == h && g_states[i].L) {
            lua_State *L = g_states[i].L;
            pthread_mutex_unlock(&g_lua_lock);
            return L;
        }
    }
    pthread_mutex_unlock(&g_lua_lock);
    return NULL;
}

static void lua_state_remove(lua_State *L)
{
    if (!L) return;
    pthread_mutex_lock(&g_lua_lock);
    for (int i = 0; i < MAX_LUA_STATES; i++) {
        if (g_states[i].L == L) {
            if (g_states[i].handle) rt_heap_free(g_states[i].handle);
            g_states[i].L = NULL;
            g_states[i].handle = 0;
            g_states[i].panic_fn = 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_lua_lock);
}

static int ogd_lua_cfunc_trampoline(lua_State *L)
{
    lua_Debug ar;
    memset(&ar, 0, sizeof(ar));
    if (!lua_getstack(L, 0, &ar) || !lua_getinfo(L, "u", &ar) || ar.nups < 1) {
        return luaL_error(L, "ogd_lua51: missing closure upvalue");
    }
    void *fn_ptr = lua_touserdata(L, lua_upvalueindex(ar.nups));
    uint32_t guest_fn = (uint32_t)(uintptr_t)fn_ptr;
    if (!guest_fn) return 0;

    X86Ctx *ctx = g_lua_ctx;
    if (!ctx) {
        RtThread *th = rt_thread_self();
        ctx = th ? &th->ctx : NULL;
    }
    if (!ctx) rt_fatal("ogd_lua51: no active X86Ctx in CFunction trampoline");

    uint32_t guest_L = lua_state_handle(L);
    X86Ctx saved = *ctx;
    uint32_t rc = rt_call(ctx, guest_fn, 1, &guest_L);
    *ctx = saved;
    return (int)(int32_t)rc;
}

static void push_guest_cclosure(lua_State *L, uint32_t guest_fn, int n)
{
    if (!guest_fn) {
        if (n > 0) lua_pop(L, n);
        lua_pushnil(L);
        return;
    }
    lua_pushlightuserdata(L, (void *)(uintptr_t)guest_fn);
    lua_pushcclosure(L, ogd_lua_cfunc_trampoline, n + 1);
}

static int ogd_lua_panic(lua_State *L)
{
    const char *msg = lua_tostring(L, -1);
    rt_log("LUA PANIC: %s", msg ? msg : "(null)");
    return 0;
}

/* ---- State & Lifecycle ---- */
static void h_lua_newstate(X86Ctx *ctx)
{
    (void)ctx;
    lua_State *L = luaL_newstate();
    if (L) lua_atpanic(L, ogd_lua_panic);
    RET(lua_state_handle(L));
}

static void h_luaL_newstate(X86Ctx *ctx)
{
    (void)ctx;
    lua_State *L = luaL_newstate();
    if (L) lua_atpanic(L, ogd_lua_panic);
    RET(lua_state_handle(L));
}

static void h_lua_close(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) {
        LUA_CTX_BEGIN();
        lua_state_remove(L);
        lua_close(L);
        LUA_CTX_END();
    }
    RET(0);
}

static void h_lua_newthread(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    lua_State *L1 = L ? lua_newthread(L) : NULL;
    RET(lua_state_handle(L1));
}

static void h_lua_atpanic(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t fn = A(1);
    uint32_t prev = 0;
    if (L) {
        pthread_mutex_lock(&g_lua_lock);
        for (int i = 0; i < MAX_LUA_STATES; i++) {
            if (g_states[i].L == L) {
                prev = g_states[i].panic_fn;
                g_states[i].panic_fn = fn;
                break;
            }
        }
        pthread_mutex_unlock(&g_lua_lock);
        lua_atpanic(L, ogd_lua_panic);
    }
    RET(prev);
}

static void h_luaJIT_setmode(X86Ctx *ctx) { (void)ctx; RET(1); }
static void h_luaJIT_version(X86Ctx *ctx) { (void)ctx; RET(0); }

/* ---- Basic Stack Manipulation ---- */
static void h_lua_gettop(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_gettop(L) : 0u);
}

static void h_lua_settop(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_settop(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_lua_pushvalue(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_pushvalue(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_lua_remove(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_remove(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_lua_insert(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_insert(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_lua_replace(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_replace(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_lua_checkstack(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_checkstack(L, (int)(int32_t)A(1)) : 0u);
}

static void h_lua_xmove(X86Ctx *ctx)
{
    lua_State *from = lua_from_handle(A(0));
    lua_State *to = lua_from_handle(A(1));
    if (from && to) lua_xmove(from, to, (int)(int32_t)A(2));
    RET(0);
}

/* ---- Access Functions ---- */
static void h_lua_type(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_type(L, (int)(int32_t)A(1)) : (uint32_t)LUA_TNONE);
}

static void h_lua_typename(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *s = L ? lua_typename(L, (int)(int32_t)A(1)) : "none";
    RET(lua_guest_cstr(s));
}

static void h_lua_iscfunction(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_iscfunction(L, (int)(int32_t)A(1)) : 0u);
}

static void h_lua_isnumber(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_isnumber(L, (int)(int32_t)A(1)) : 0u);
}

static void h_lua_isstring(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_isstring(L, (int)(int32_t)A(1)) : 0u);
}

static void h_lua_isuserdata(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_isuserdata(L, (int)(int32_t)A(1)) : 0u);
}

static void h_lua_equal(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    int r = 0;
    if (L) {
        int a = (int)(int32_t)A(1), b = (int)(int32_t)A(2);
        LUA_CTX_BEGIN();
        r = lua_equal(L, a, b);
        LUA_CTX_END();
    }
    RET((uint32_t)r);
}

static void h_lua_rawequal(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_rawequal(L, (int)(int32_t)A(1), (int)(int32_t)A(2)) : 0u);
}

static void h_lua_lessthan(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    int r = 0;
    if (L) {
        int a = (int)(int32_t)A(1), b = (int)(int32_t)A(2);
        LUA_CTX_BEGIN();
        r = lua_lessthan(L, a, b);
        LUA_CTX_END();
    }
    RET((uint32_t)r);
}

static void h_lua_compare(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(0); return; }
    int a = (int)(int32_t)A(1), b = (int)(int32_t)A(2), op = (int)(int32_t)A(3);
    int r = 0;
    if (op == 0) r = lua_equal(L, a, b);
    else if (op == 1) r = lua_lessthan(L, a, b);
    else if (op == 2) r = lua_lessthan(L, a, b) || lua_equal(L, a, b);
    RET((uint32_t)r);
}

static void h_lua_tonumber(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    double v = L ? lua_tonumber(L, (int)(int32_t)A(1)) : 0.0;
    x87_push(ctx, v);
}

static void h_lua_tonumberx(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    int idx = (int)(int32_t)A(1);
    uint32_t isnum_p = A(2);
    int ok = L ? lua_isnumber(L, idx) : 0;
    double v = ok ? lua_tonumber(L, idx) : 0.0;
    if (isnum_p) st32(isnum_p, (uint32_t)ok);
    x87_push(ctx, v);
}

static void h_lua_tointeger(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    lua_Integer v = L ? lua_tointeger(L, (int)(int32_t)A(1)) : 0;
    RET((uint32_t)(int32_t)v);
}

static void h_lua_tointegerx(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    int idx = (int)(int32_t)A(1);
    uint32_t isnum_p = A(2);
    int ok = L ? lua_isnumber(L, idx) : 0;
    lua_Integer v = ok ? lua_tointeger(L, idx) : 0;
    if (isnum_p) st32(isnum_p, (uint32_t)ok);
    RET((uint32_t)(int32_t)v);
}

static void h_lua_toboolean(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_toboolean(L, (int)(int32_t)A(1)) : 0u);
}

static void h_lua_tolstring(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t len_p = A(2);
    if (!L) {
        if (len_p) st32(len_p, 0);
        RET(0);
        return;
    }
    int idx = (int)(int32_t)A(1);
    size_t len = 0;
    LUA_CTX_BEGIN();
    const char *s = lua_tolstring(L, idx, &len);
    LUA_CTX_END();
    if (len_p) st32(len_p, (uint32_t)len);
    RET(s ? lua_guest_str(s, len) : 0u);
}

static void h_lua_objlen(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(0); return; }
    int idx = (int)(int32_t)A(1);
    if (lua_type(L, idx) == LUA_TUSERDATA) {
        const LuaGuestUdata *u = (const LuaGuestUdata *)lua_touserdata(L, idx);
        if (u && u->magic == OGD_UDATA_MAGIC) {
            RET(u->sz);
            return;
        }
    }
    RET((uint32_t)lua_objlen(L, idx));
}

static void h_lua_tocfunction(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(0); return; }
    int idx = (int)(int32_t)A(1);
    if (lua_tocfunction(L, idx) != ogd_lua_cfunc_trampoline) {
        RET(0);
        return;
    }
    lua_pushvalue(L, idx);
    int found = 0;
    uint32_t fn = 0;
    for (int i = 1; i <= 255; i++) {
        const char *name = lua_getupvalue(L, -1, i);
        if (!name) break;
        if (lua_islightuserdata(L, -1)) {
            fn = (uint32_t)(uintptr_t)lua_touserdata(L, -1);
            found = 1;
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    RET(found ? fn : 0u);
}

static void h_lua_touserdata(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(0); return; }
    int idx = (int)(int32_t)A(1);
    int ty = lua_type(L, idx);
    void *p = lua_touserdata(L, idx);
    if (!p) { RET(0); return; }
    if (ty == LUA_TUSERDATA) {
        const LuaGuestUdata *u = (const LuaGuestUdata *)p;
        if (u->magic == OGD_UDATA_MAGIC) {
            RET(u->gptr);
            return;
        }
    }
    RET((uint32_t)(uintptr_t)p);
}

static void h_lua_tothread(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    lua_State *th = L ? lua_tothread(L, (int)(int32_t)A(1)) : NULL;
    RET(lua_state_handle(th));
}

static void h_lua_topointer(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(0); return; }
    const void *p = lua_topointer(L, (int)(int32_t)A(1));
    RET((uint32_t)(uintptr_t)p);
}

/* ---- Push Functions ---- */
static void h_lua_pushnil(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_pushnil(L);
    RET(0);
}

static void h_lua_pushnumber(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    double n = ldd(ctx->esp + 8);
    if (L) lua_pushnumber(L, n);
    RET(0);
}

static void h_lua_pushinteger(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_pushinteger(L, (lua_Integer)(int32_t)A(1));
    RET(0);
}

static void h_lua_pushlstring(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t sp = A(1), len = A(2);
    if (L) lua_pushlstring(L, sp ? (const char *)rt_ptr(sp) : "", (size_t)len);
    RET(sp);
}

static void h_lua_pushstring(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t sp = A(1);
    if (L) {
        if (sp) lua_pushstring(L, (const char *)rt_ptr(sp));
        else lua_pushnil(L);
    }
    RET(sp);
}

static void h_lua_pushfstring(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *fmt = rt_str(A(1));
    if (!L || !fmt) { RET(0); return; }
    char buf[2048];
    size_t pos = 0;
    int arg_i = 2;
    for (const char *p = fmt; *p && pos + 1 < sizeof(buf); p++) {
        if (*p != '%') { buf[pos++] = *p; continue; }
        p++;
        if (!*p) break;
        if (*p == '%') { buf[pos++] = '%'; continue; }
        if (*p == 's') {
            const char *s = rt_str(A(arg_i++));
            int n = snprintf(buf + pos, sizeof(buf) - pos, "%s", s ? s : "(null)");
            if (n > 0) pos += (size_t)n < sizeof(buf) - pos ? (size_t)n : sizeof(buf) - pos - 1;
        } else if (*p == 'd' || *p == 'i') {
            int n = snprintf(buf + pos, sizeof(buf) - pos, "%d", (int)(int32_t)A(arg_i++));
            if (n > 0) pos += (size_t)n < sizeof(buf) - pos ? (size_t)n : sizeof(buf) - pos - 1;
        } else if (*p == 'u') {
            int n = snprintf(buf + pos, sizeof(buf) - pos, "%u", A(arg_i++));
            if (n > 0) pos += (size_t)n < sizeof(buf) - pos ? (size_t)n : sizeof(buf) - pos - 1;
        } else if (*p == 'x' || *p == 'p') {
            int n = snprintf(buf + pos, sizeof(buf) - pos, "0x%x", A(arg_i++));
            if (n > 0) pos += (size_t)n < sizeof(buf) - pos ? (size_t)n : sizeof(buf) - pos - 1;
        } else if (*p == 'c') {
            buf[pos++] = (char)(A(arg_i++) & 0xFFu);
        } else if (*p == 'f' || *p == 'g') {
            double dv = ldd(ctx->esp + 4u + 4u * (uint32_t)arg_i);
            arg_i += 2;
            int n = snprintf(buf + pos, sizeof(buf) - pos, "%g", dv);
            if (n > 0) pos += (size_t)n < sizeof(buf) - pos ? (size_t)n : sizeof(buf) - pos - 1;
        } else {
            buf[pos++] = '%';
            if (pos + 1 < sizeof(buf)) buf[pos++] = *p;
        }
    }
    buf[pos] = '\0';
    lua_pushlstring(L, buf, pos);
    RET(lua_guest_str(buf, pos));
}

static void h_lua_pushcclosure(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) push_guest_cclosure(L, A(1), (int)(int32_t)A(2));
    RET(0);
}

static void h_lua_pushboolean(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_pushboolean(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_lua_pushlightuserdata(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_pushlightuserdata(L, (void *)(uintptr_t)A(1));
    RET(0);
}

static void h_lua_pushthread(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_pushthread(L) : 0u);
}

/* ---- Get / Set Functions ---- */
static void h_lua_gettable(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) {
        int idx = (int)(int32_t)A(1);
        LUA_CTX_BEGIN();
        lua_gettable(L, idx);
        LUA_CTX_END();
    }
    RET(0);
}

static void h_lua_getfield(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *k = rt_str(A(2));
    if (L && k) {
        int idx = (int)(int32_t)A(1);
        LUA_CTX_BEGIN();
        lua_getfield(L, idx, k);
        LUA_CTX_END();
    }
    RET(0);
}

static void h_lua_getglobal(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *k = rt_str(A(1));
    if (L && k) lua_getfield(L, LUA_GLOBALSINDEX, k);
    RET(0);
}

static void h_lua_rawget(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_rawget(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_lua_rawgeti(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_rawgeti(L, (int)(int32_t)A(1), (int)(int32_t)A(2));
    RET(0);
}

static void h_lua_createtable(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) {
        int narr = (int)(int32_t)A(1), nrec = (int)(int32_t)A(2);
        LUA_CTX_BEGIN();
        lua_createtable(L, narr, nrec);
        LUA_CTX_END();
    }
    RET(0);
}

static void h_lua_newuserdata(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t sz = A(1);
    if (!L) { RET(0); return; }
    LUA_CTX_BEGIN();
    LuaGuestUdata *u = (LuaGuestUdata *)lua_newuserdata(L, sizeof(LuaGuestUdata));
    LUA_CTX_END();
    u->magic = OGD_UDATA_MAGIC;
    u->sz = sz;
    u->gptr = rt_heap_alloc(sz ? sz : 1u, 1);
    RET(u->gptr);
}

static void h_lua_getmetatable(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_getmetatable(L, (int)(int32_t)A(1)) : 0u);
}

static void h_lua_getfenv(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_getfenv(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_lua_settable(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) {
        int idx = (int)(int32_t)A(1);
        LUA_CTX_BEGIN();
        lua_settable(L, idx);
        LUA_CTX_END();
    }
    RET(0);
}

static void h_lua_setfield(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *k = rt_str(A(2));
    if (L && k) {
        int idx = (int)(int32_t)A(1);
        LUA_CTX_BEGIN();
        lua_setfield(L, idx, k);
        LUA_CTX_END();
    }
    RET(0);
}

static void h_lua_setglobal(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *k = rt_str(A(1));
    if (L && k) lua_setfield(L, LUA_GLOBALSINDEX, k);
    RET(0);
}

static void h_lua_rawset(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_rawset(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_lua_rawseti(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_rawseti(L, (int)(int32_t)A(1), (int)(int32_t)A(2));
    RET(0);
}

static void h_lua_setmetatable(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_setmetatable(L, (int)(int32_t)A(1)) : 0u);
}

static void h_lua_setfenv(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_setfenv(L, (int)(int32_t)A(1)) : 0u);
}

/* ---- Call / Coroutine / GC / Misc ---- */
static void h_lua_call(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(0); return; }
    int nargs = (int)(int32_t)A(1), nres = (int)(int32_t)A(2);
    LUA_CTX_BEGIN();
    lua_call(L, nargs, nres);
    LUA_CTX_END();
    RET(0);
}

static void h_lua_pcall(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(LUA_ERRRUN); return; }
    int nargs = (int)(int32_t)A(1), nres = (int)(int32_t)A(2), errf = (int)(int32_t)A(3);
    LUA_CTX_BEGIN();
    int rc = lua_pcall(L, nargs, nres, errf);
    LUA_CTX_END();
    if (rc != 0) {
        const char *err = lua_isstring(L, -1) ? lua_tostring(L, -1) : "(non-string)";
        rt_log("ogd_lua51: pcall -> %d: %s", rc, err ? err : "(null)");
    }
    RET((uint32_t)rc);
}

static void h_lua_cpcall(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t fn = A(1), ud = A(2);
    if (!L || !fn) { RET(LUA_ERRRUN); return; }
    LUA_CTX_BEGIN();
    push_guest_cclosure(L, fn, 0);
    lua_pushlightuserdata(L, (void *)(uintptr_t)ud);
    int rc = lua_pcall(L, 1, 0, 0);
    LUA_CTX_END();
    RET((uint32_t)rc);
}

static void h_lua_resume(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(LUA_ERRRUN); return; }
    int narg = (int)(int32_t)A(1);
    LUA_CTX_BEGIN();
    int rc = lua_resume(L, narg);
    LUA_CTX_END();
    RET((uint32_t)rc);
}

static void h_lua_yield(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_yield(L, (int)(int32_t)A(1)) : 0u);
}

static void h_lua_status(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)lua_status(L) : 0u);
}

static void h_lua_gc(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(0); return; }
    int what = (int)(int32_t)A(1), data = (int)(int32_t)A(2);
    LUA_CTX_BEGIN();
    int rc = lua_gc(L, what, data);
    LUA_CTX_END();
    RET((uint32_t)rc);
}

static void h_lua_error(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) lua_error(L);
    RET(0);
}

static void h_lua_next(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    int rc = 0;
    if (L) {
        int idx = (int)(int32_t)A(1);
        LUA_CTX_BEGIN();
        rc = lua_next(L, idx);
        LUA_CTX_END();
    }
    RET((uint32_t)rc);
}

static void h_lua_concat(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) {
        int n = (int)(int32_t)A(1);
        LUA_CTX_BEGIN();
        lua_concat(L, n);
        LUA_CTX_END();
    }
    RET(0);
}

/* ---- Debug API (32-bit guest lua_Debug) ---- */
static void h_lua_getstack(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    int level = (int)(int32_t)A(1);
    uint32_t gar = A(2);
    if (!L || !gar) { RET(0); return; }
    lua_Debug ar;
    memset(&ar, 0, sizeof(ar));
    int rc = lua_getstack(L, level, &ar);
    if (rc) {
        memset(rt_ptr(gar), 0, 100);
        st32(gar + 0, (uint32_t)ar.event);
        st32(gar + 96, (uint32_t)ar.i_ci);
    }
    RET((uint32_t)rc);
}

static void h_lua_getinfo(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *what = rt_str(A(1));
    uint32_t gar = A(2);
    if (!L || !what || !gar) { RET(0); return; }
    lua_Debug ar;
    memset(&ar, 0, sizeof(ar));
    ar.event = (int)(int32_t)ld32(gar + 0);
    ar.i_ci = (int)(int32_t)ld32(gar + 96);
    int rc = lua_getinfo(L, what, &ar);
    if (rc) {
        st32(gar + 0, (uint32_t)ar.event);
        st32(gar + 4, lua_guest_cstr(ar.name));
        st32(gar + 8, lua_guest_cstr(ar.namewhat));
        st32(gar + 12, lua_guest_cstr(ar.what));
        st32(gar + 16, lua_guest_cstr(ar.source));
        st32(gar + 20, (uint32_t)ar.currentline);
        st32(gar + 24, (uint32_t)ar.nups);
        st32(gar + 28, (uint32_t)ar.linedefined);
        st32(gar + 32, (uint32_t)ar.lastlinedefined);
        memcpy((uint8_t *)rt_ptr(gar + 36), ar.short_src, 60);
        st32(gar + 96, (uint32_t)ar.i_ci);
    }
    RET((uint32_t)rc);
}

static void h_lua_getlocal(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t gar = A(1);
    int n = (int)(int32_t)A(2);
    if (!L || !gar) { RET(0); return; }
    lua_Debug ar;
    memset(&ar, 0, sizeof(ar));
    ar.i_ci = (int)(int32_t)ld32(gar + 96);
    RET(lua_guest_cstr(lua_getlocal(L, &ar, n)));
}

static void h_lua_setlocal(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t gar = A(1);
    int n = (int)(int32_t)A(2);
    if (!L || !gar) { RET(0); return; }
    lua_Debug ar;
    memset(&ar, 0, sizeof(ar));
    ar.i_ci = (int)(int32_t)ld32(gar + 96);
    RET(lua_guest_cstr(lua_setlocal(L, &ar, n)));
}

static void h_lua_getupvalue(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *s = L ? lua_getupvalue(L, (int)(int32_t)A(1), (int)(int32_t)A(2)) : NULL;
    RET(lua_guest_cstr(s));
}

static void h_lua_setupvalue(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *s = L ? lua_setupvalue(L, (int)(int32_t)A(1), (int)(int32_t)A(2)) : NULL;
    RET(lua_guest_cstr(s));
}

static void h_lua_sethook(X86Ctx *ctx) { (void)ctx; RET(0); }

/* ---- Auxiliary Library (lauxlib) ---- */
static void h_luaL_loadbuffer(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t buf = A(1), sz = A(2);
    const char *name = rt_str(A(3));
    if (!L) { RET(LUA_ERRRUN); return; }
    const char *src = buf ? (const char *)rt_ptr(buf) : "";
    int rc = luaL_loadbuffer(L, src, (size_t)sz, name ? name : "chunk");
    if (rc != 0) {
        rt_log("ogd_lua51: loadbuffer(%s, %u) -> %d: %s",
               name ? name : "", sz, rc, lua_tostring(L, -1));
    }
    RET((uint32_t)rc);
}

static void h_luaL_loadstring(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *s = rt_str(A(1));
    if (!L) { RET(LUA_ERRRUN); return; }
    int rc = luaL_loadstring(L, s ? s : "");
    if (rc != 0) {
        rt_log("ogd_lua51: loadstring -> %d: %s", rc, lua_tostring(L, -1));
    }
    RET((uint32_t)rc);
}

static void h_luaL_loadfile(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *fn = rt_str(A(1));
    if (!L) { RET(LUA_ERRRUN); return; }
    RET((uint32_t)luaL_loadfile(L, fn));
}

static void h_luaL_newmetatable(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *tname = rt_str(A(1));
    RET((L && tname) ? (uint32_t)luaL_newmetatable(L, tname) : 0u);
}

static void h_luaL_ref(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)luaL_ref(L, (int)(int32_t)A(1)) : (uint32_t)LUA_NOREF);
}

static void h_luaL_unref(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) luaL_unref(L, (int)(int32_t)A(1), (int)(int32_t)A(2));
    RET(0);
}

static void h_luaL_openlibs(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) luaL_openlibs(L);
    RET(0);
}

static void h_luaL_openlib(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *libname = rt_str(A(1));
    uint32_t l_guest = A(2);
    int nup = (int)(int32_t)A(3);
    if (!L) { RET(0); return; }
    if (libname) {
        int size = 0;
        if (l_guest) {
            for (uint32_t p = l_guest; ld32(p) != 0; p += 8) size++;
        }
        lua_pushvalue(L, LUA_GLOBALSINDEX);
        const char *msg = luaL_findtable(L, LUA_REGISTRYINDEX, "_LOADED", 1);
        (void)msg;
        lua_getfield(L, -1, libname);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            if (luaL_findtable(L, LUA_GLOBALSINDEX, libname, size) != NULL)
                luaL_error(L, "name conflict for module '%s'", libname);
            lua_pushvalue(L, -1);
            lua_setfield(L, -3, libname);
        }
        lua_remove(L, -2); /* remove _LOADED */
        lua_insert(L, -(nup + 1)); /* move lib table below upvalues */
    }
    if (l_guest) {
        for (uint32_t p = l_guest; ld32(p) != 0; p += 8) {
            const char *fname = rt_str(ld32(p));
            uint32_t faddr = ld32(p + 4);
            for (int i = 0; i < nup; i++) lua_pushvalue(L, -nup);
            push_guest_cclosure(L, faddr, nup);
            if (fname) lua_setfield(L, -(nup + 2), fname);
            else lua_pop(L, 1);
        }
    }
    if (nup > 0) lua_pop(L, nup);
    RET(0);
}

static void h_luaL_register(X86Ctx *ctx)
{
    /* Calls with (L, libname, l) matching luaL_openlib(L, libname, l, 0). */
    lua_State *L = lua_from_handle(A(0));
    const char *libname = rt_str(A(1));
    uint32_t l_guest = A(2);
    if (!L) { RET(0); return; }
    if (libname) {
        int size = 0;
        if (l_guest) {
            for (uint32_t p = l_guest; ld32(p) != 0; p += 8) size++;
        }
        luaL_findtable(L, LUA_REGISTRYINDEX, "_LOADED", 1);
        lua_getfield(L, -1, libname);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            if (luaL_findtable(L, LUA_GLOBALSINDEX, libname, size) != NULL)
                luaL_error(L, "name conflict for module '%s'", libname);
            lua_pushvalue(L, -1);
            lua_setfield(L, -3, libname);
        }
        lua_remove(L, -2);
    }
    if (l_guest) {
        for (uint32_t p = l_guest; ld32(p) != 0; p += 8) {
            const char *fname = rt_str(ld32(p));
            uint32_t faddr = ld32(p + 4);
            push_guest_cclosure(L, faddr, 0);
            if (fname) lua_setfield(L, -2, fname);
            else lua_pop(L, 1);
        }
    }
    RET(0);
}

static void h_luaL_findtable(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *r = L ? luaL_findtable(L, (int)(int32_t)A(1), rt_str(A(2)), (int)(int32_t)A(3)) : NULL;
    RET(lua_guest_cstr(r));
}

static void h_luaL_checkany(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) luaL_checkany(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_luaL_checktype(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) luaL_checktype(L, (int)(int32_t)A(1), (int)(int32_t)A(2));
    RET(0);
}

static void h_luaL_checkinteger(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)(int32_t)luaL_checkinteger(L, (int)(int32_t)A(1)) : 0u);
}

static void h_luaL_optinteger(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)(int32_t)luaL_optinteger(L, (int)(int32_t)A(1), (lua_Integer)(int32_t)A(2)) : A(2));
}

static void h_luaL_checknumber(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    x87_push(ctx, L ? (double)luaL_checknumber(L, (int)(int32_t)A(1)) : 0.0);
}

static void h_luaL_optnumber(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    double def = ldd(ctx->esp + 12);
    x87_push(ctx, L ? (double)luaL_optnumber(L, (int)(int32_t)A(1), def) : def);
}

static void h_luaL_checklstring(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    uint32_t len_p = A(2);
    if (!L) { if (len_p) st32(len_p, 0); RET(0); return; }
    size_t len = 0;
    const char *s = luaL_checklstring(L, (int)(int32_t)A(1), &len);
    if (len_p) st32(len_p, (uint32_t)len);
    RET(lua_guest_str(s, len));
}

static void h_luaL_optlstring(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *def = rt_str(A(2));
    uint32_t len_p = A(3);
    if (!L) { if (len_p) st32(len_p, 0); RET(0); return; }
    size_t len = 0;
    const char *s = luaL_optlstring(L, (int)(int32_t)A(1), def, &len);
    if (len_p) st32(len_p, (uint32_t)len);
    RET(lua_guest_str(s, len));
}

static void h_luaL_checkudata(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *tn = rt_str(A(2));
    if (!L || !tn) { RET(0); return; }
    void *p = luaL_checkudata(L, (int)(int32_t)A(1), tn);
    const LuaGuestUdata *u = (const LuaGuestUdata *)p;
    RET((u && u->magic == OGD_UDATA_MAGIC) ? u->gptr : (uint32_t)(uintptr_t)p);
}

static void h_luaL_checkstack(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) luaL_checkstack(L, (int)(int32_t)A(1), rt_str(A(2)));
    RET(0);
}

static void h_luaL_getmetafield(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    RET(L ? (uint32_t)luaL_getmetafield(L, (int)(int32_t)A(1), rt_str(A(2))) : 0u);
}

static void h_luaL_callmeta(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (!L) { RET(0); return; }
    int obj = (int)(int32_t)A(1);
    const char *ev = rt_str(A(2));
    LUA_CTX_BEGIN();
    int rc = luaL_callmeta(L, obj, ev);
    LUA_CTX_END();
    RET((uint32_t)rc);
}

static void h_luaL_argerror(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) luaL_argerror(L, (int)(int32_t)A(1), rt_str(A(2)));
    RET(0);
}

static void h_luaL_typerror(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) luaL_typerror(L, (int)(int32_t)A(1), rt_str(A(2)));
    RET(0);
}

static void h_luaL_where(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) luaL_where(L, (int)(int32_t)A(1));
    RET(0);
}

static void h_luaL_error(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *msg = rt_str(A(1));
    if (L) luaL_error(L, "%s", msg ? msg : "error");
    RET(0);
}

static void h_luaL_gsub(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    const char *r = L ? luaL_gsub(L, rt_str(A(1)), rt_str(A(2)), rt_str(A(3))) : NULL;
    RET(lua_guest_cstr(r));
}

/* ---- Standard Libraries ---- */
#define DEF_LUAOPEN(fn) \
    static void h_##fn(X86Ctx *ctx) { \
        lua_State *L = lua_from_handle(A(0)); \
        RET(L ? (uint32_t)fn(L) : 0u); \
    }

DEF_LUAOPEN(luaopen_base)
DEF_LUAOPEN(luaopen_table)
DEF_LUAOPEN(luaopen_io)
DEF_LUAOPEN(luaopen_os)
DEF_LUAOPEN(luaopen_string)
DEF_LUAOPEN(luaopen_math)
DEF_LUAOPEN(luaopen_debug)
DEF_LUAOPEN(luaopen_package)

static void h_luaopen_stub(X86Ctx *ctx)
{
    lua_State *L = lua_from_handle(A(0));
    if (L) {
        lua_newtable(L);
        RET(1);
        return;
    }
    RET(0);
}

static const HleDef ogd_lua51_defs[] = {
    {"lua51.dll", "lua_newstate",       h_lua_newstate,       0},
    {"lua51.dll", "luaL_newstate",      h_luaL_newstate,      0},
    {"lua51.dll", "lua_close",          h_lua_close,          0},
    {"lua51.dll", "lua_newthread",      h_lua_newthread,      0},
    {"lua51.dll", "lua_atpanic",        h_lua_atpanic,        0},
    {"lua51.dll", "luaJIT_setmode",     h_luaJIT_setmode,     0},
    {"lua51.dll", "luaJIT_version_2_0_4", h_luaJIT_version,   0},

    {"lua51.dll", "lua_gettop",         h_lua_gettop,         0},
    {"lua51.dll", "lua_settop",         h_lua_settop,         0},
    {"lua51.dll", "lua_pushvalue",      h_lua_pushvalue,      0},
    {"lua51.dll", "lua_remove",         h_lua_remove,         0},
    {"lua51.dll", "lua_insert",         h_lua_insert,         0},
    {"lua51.dll", "lua_replace",        h_lua_replace,        0},
    {"lua51.dll", "lua_checkstack",     h_lua_checkstack,     0},
    {"lua51.dll", "lua_xmove",          h_lua_xmove,          0},

    {"lua51.dll", "lua_type",           h_lua_type,           0},
    {"lua51.dll", "lua_typename",       h_lua_typename,       0},
    {"lua51.dll", "lua_iscfunction",    h_lua_iscfunction,    0},
    {"lua51.dll", "lua_isnumber",       h_lua_isnumber,       0},
    {"lua51.dll", "lua_isstring",       h_lua_isstring,       0},
    {"lua51.dll", "lua_isuserdata",     h_lua_isuserdata,     0},
    {"lua51.dll", "lua_equal",          h_lua_equal,          0},
    {"lua51.dll", "lua_rawequal",       h_lua_rawequal,       0},
    {"lua51.dll", "lua_lessthan",       h_lua_lessthan,       0},
    {"lua51.dll", "lua_tonumber",       h_lua_tonumber,       0},
    {"lua51.dll", "lua_tointeger",      h_lua_tointeger,      0},
    {"lua51.dll", "lua_toboolean",      h_lua_toboolean,      0},
    {"lua51.dll", "lua_tolstring",      h_lua_tolstring,      0},
    {"lua51.dll", "lua_objlen",         h_lua_objlen,         0},
    {"lua51.dll", "lua_tocfunction",    h_lua_tocfunction,    0},
    {"lua51.dll", "lua_touserdata",     h_lua_touserdata,     0},
    {"lua51.dll", "lua_tothread",       h_lua_tothread,       0},
    {"lua51.dll", "lua_topointer",      h_lua_topointer,      0},

    {"lua51.dll", "lua_pushnil",        h_lua_pushnil,        0},
    {"lua51.dll", "lua_pushnumber",     h_lua_pushnumber,     0},
    {"lua51.dll", "lua_pushinteger",    h_lua_pushinteger,    0},
    {"lua51.dll", "lua_pushlstring",    h_lua_pushlstring,    0},
    {"lua51.dll", "lua_pushstring",     h_lua_pushstring,     0},
    {"lua51.dll", "lua_pushfstring",    h_lua_pushfstring,    0},
    {"lua51.dll", "lua_pushcclosure",   h_lua_pushcclosure,   0},
    {"lua51.dll", "lua_pushboolean",    h_lua_pushboolean,    0},
    {"lua51.dll", "lua_pushlightuserdata", h_lua_pushlightuserdata, 0},
    {"lua51.dll", "lua_pushthread",     h_lua_pushthread,     0},

    {"lua51.dll", "lua_gettable",       h_lua_gettable,       0},
    {"lua51.dll", "lua_getfield",       h_lua_getfield,       0},
    {"lua51.dll", "lua_rawget",         h_lua_rawget,         0},
    {"lua51.dll", "lua_rawgeti",        h_lua_rawgeti,        0},
    {"lua51.dll", "lua_createtable",    h_lua_createtable,    0},
    {"lua51.dll", "lua_newuserdata",    h_lua_newuserdata,    0},
    {"lua51.dll", "lua_getmetatable",   h_lua_getmetatable,   0},
    {"lua51.dll", "lua_getfenv",        h_lua_getfenv,        0},
    {"lua51.dll", "lua_settable",       h_lua_settable,       0},
    {"lua51.dll", "lua_setfield",       h_lua_setfield,       0},
    {"lua51.dll", "lua_rawset",         h_lua_rawset,         0},
    {"lua51.dll", "lua_rawseti",        h_lua_rawseti,        0},
    {"lua51.dll", "lua_setmetatable",   h_lua_setmetatable,   0},
    {"lua51.dll", "lua_setfenv",        h_lua_setfenv,        0},

    {"lua51.dll", "lua_call",           h_lua_call,           0},
    {"lua51.dll", "lua_pcall",          h_lua_pcall,          0},
    {"lua51.dll", "lua_cpcall",         h_lua_cpcall,         0},
    {"lua51.dll", "lua_resume",         h_lua_resume,         0},
    {"lua51.dll", "lua_yield",          h_lua_yield,          0},
    {"lua51.dll", "lua_status",         h_lua_status,         0},
    {"lua51.dll", "lua_gc",             h_lua_gc,             0},
    {"lua51.dll", "lua_error",          h_lua_error,          0},
    {"lua51.dll", "lua_next",           h_lua_next,           0},
    {"lua51.dll", "lua_concat",         h_lua_concat,         0},

    {"lua51.dll", "lua_getstack",       h_lua_getstack,       0},
    {"lua51.dll", "lua_getinfo",        h_lua_getinfo,        0},
    {"lua51.dll", "lua_getlocal",       h_lua_getlocal,       0},
    {"lua51.dll", "lua_setlocal",       h_lua_setlocal,       0},
    {"lua51.dll", "lua_getupvalue",     h_lua_getupvalue,     0},
    {"lua51.dll", "lua_setupvalue",     h_lua_setupvalue,     0},
    {"lua51.dll", "lua_sethook",        h_lua_sethook,        0},

    {"lua51.dll", "luaL_loadbuffer",    h_luaL_loadbuffer,    0},
    {"lua51.dll", "luaL_loadbufferx",   h_luaL_loadbuffer,    0},
    {"lua51.dll", "luaL_loadstring",    h_luaL_loadstring,    0},
    {"lua51.dll", "luaL_loadfile",      h_luaL_loadfile,      0},
    {"lua51.dll", "luaL_loadfilex",     h_luaL_loadfile,      0},
    {"lua51.dll", "luaL_newmetatable",  h_luaL_newmetatable,  0},
    {"lua51.dll", "luaL_ref",           h_luaL_ref,           0},
    {"lua51.dll", "luaL_unref",         h_luaL_unref,         0},
    {"lua51.dll", "luaL_openlibs",      h_luaL_openlibs,      0},
    {"lua51.dll", "luaL_openlib",       h_luaL_openlib,       0},
    {"lua51.dll", "luaL_register",      h_luaL_register,      0},
    {"lua51.dll", "luaL_findtable",     h_luaL_findtable,     0},
    {"lua51.dll", "luaL_checkany",      h_luaL_checkany,      0},
    {"lua51.dll", "luaL_checktype",     h_luaL_checktype,     0},
    {"lua51.dll", "luaL_checkinteger",  h_luaL_checkinteger,  0},
    {"lua51.dll", "luaL_optinteger",    h_luaL_optinteger,    0},
    {"lua51.dll", "luaL_checknumber",   h_luaL_checknumber,   0},
    {"lua51.dll", "luaL_optnumber",     h_luaL_optnumber,     0},
    {"lua51.dll", "luaL_checklstring",  h_luaL_checklstring,  0},
    {"lua51.dll", "luaL_optlstring",    h_luaL_optlstring,    0},
    {"lua51.dll", "luaL_checkudata",    h_luaL_checkudata,    0},
    {"lua51.dll", "luaL_checkstack",    h_luaL_checkstack,    0},
    {"lua51.dll", "luaL_getmetafield",  h_luaL_getmetafield,  0},
    {"lua51.dll", "luaL_callmeta",      h_luaL_callmeta,      0},
    {"lua51.dll", "luaL_argerror",      h_luaL_argerror,      0},
    {"lua51.dll", "luaL_typerror",      h_luaL_typerror,      0},
    {"lua51.dll", "luaL_where",         h_luaL_where,         0},
    {"lua51.dll", "luaL_error",         h_luaL_error,         0},
    {"lua51.dll", "luaL_gsub",          h_luaL_gsub,          0},

    {"lua51.dll", "luaopen_base",       h_luaopen_base,       0},
    {"lua51.dll", "luaopen_table",      h_luaopen_table,      0},
    {"lua51.dll", "luaopen_io",         h_luaopen_io,         0},
    {"lua51.dll", "luaopen_os",         h_luaopen_os,         0},
    {"lua51.dll", "luaopen_string",     h_luaopen_string,     0},
    {"lua51.dll", "luaopen_math",       h_luaopen_math,       0},
    {"lua51.dll", "luaopen_debug",      h_luaopen_debug,      0},
    {"lua51.dll", "luaopen_package",    h_luaopen_package,    0},
    {"lua51.dll", "luaopen_bit",        h_luaopen_stub,       0},
    {"lua51.dll", "luaopen_ffi",        h_luaopen_stub,       0},
    {"lua51.dll", "luaopen_jit",        h_luaopen_stub,       0},
};

void ogd_lua51_register(void)
{
    rt_hle_register(ogd_lua51_defs, sizeof(ogd_lua51_defs) / sizeof(*ogd_lua51_defs));
}
