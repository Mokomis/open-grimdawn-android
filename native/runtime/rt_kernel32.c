/* HLE of KERNEL32 functions used by the CRT start-up and the game (stdcall; arguments are read
   from the guest stack, the dispatcher pops them). The guest sees Windows XP SP3. */
#include "rt.h"
#define OA_SSE_PROFILE_DEFINE
#include "sse_profile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#ifdef __ANDROID__
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#define ARG(i) rt_arg(ctx, i)
#define RET(v) (ctx->eax = (uint32_t)(v))

/* Guest-visible paths: the game sees itself installed here. */
#define GUEST_EXE_PATH "C:\\GrimDawn\\Grim Dawn.exe"
#define GUEST_CMDLINE "\"" GUEST_EXE_PATH "\""

static void set_last_error(uint32_t e) { st32(rt_thread_self()->teb + 0x34, e); }

/* Guest copies of constant strings, allocated once. */
static uint32_t guest_cstr(const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1, p = rt_heap_alloc(n, 0);
    memcpy(rt_ptr(p), s, n);
    return p;
}

static uint32_t guest_wstr(const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1, p = rt_heap_alloc(2 * n, 0);
    for (uint32_t i = 0; i < n; i++) st16(p + 2 * i, (uint8_t)s[i]);
    return p;
}

/* ---- version ---- */
static void k_GetVersion(X86Ctx *ctx) { RET((2600u << 16) | (1u << 8) | 5u); }

static void k_GetVersionExA(X86Ctx *ctx)
{
    uint32_t p = ARG(0);
    st32(p + 4, 5); st32(p + 8, 1); st32(p + 12, 2600); st32(p + 16, 2);
    memset(rt_ptr(p + 20), 0, 128);
    strcpy((char *)rt_ptr(p + 20), "Service Pack 3");
    if (ld32(p) >= 156) { st16(p + 148, 3); st16(p + 150, 0); st16(p + 152, 0x100); st16(p + 154, 1); }
    RET(1);
}

static void k_GetVersionExW(X86Ctx *ctx)
{
    uint32_t p = ARG(0);
    st32(p + 4, 5); st32(p + 8, 1); st32(p + 12, 2600); st32(p + 16, 2);
    memset(rt_ptr(p + 20), 0, 256);
    const char *sp = "Service Pack 3";
    for (int i = 0; sp[i]; i++) st16(p + 20 + 2 * i, (uint8_t)sp[i]);
    RET(1);
}

/* ---- heaps: every heap shares the runtime allocator ---- */
#define HEAP_ZERO 0x8u
static void k_GetProcessHeap(X86Ctx *ctx) { RET(0x00150000u); }
static void k_HeapCreate(X86Ctx *ctx) { RET(0x00160000u); }
static void k_HeapDestroy(X86Ctx *ctx) { RET(1); }
static void k_HeapAlloc(X86Ctx *ctx) { RET(rt_heap_alloc(ARG(2), (ARG(1) & HEAP_ZERO) != 0)); }
static void k_HeapFree(X86Ctx *ctx) { rt_heap_free(ARG(2)); RET(1); }
static void k_HeapReAlloc(X86Ctx *ctx) { RET(rt_heap_realloc(ARG(2), ARG(3), (ARG(1) & HEAP_ZERO) != 0)); }
static void k_HeapSize(X86Ctx *ctx) { RET(rt_heap_size(ARG(2))); }
static void k_HeapValidate(X86Ctx *ctx) { RET(1); }
static void k_HeapCompact(X86Ctx *ctx) { RET(0x100000); }
static void k_HeapSetInformation(X86Ctx *ctx) { RET(1); }

/* ---- virtual memory ---- */
#define MEM_COMMIT 0x1000u
#define MEM_RESERVE 0x2000u
#define MEM_DECOMMIT 0x4000u
#define MEM_RELEASE 0x8000u

static void k_VirtualAlloc(X86Ctx *ctx)
{
    uint32_t addr = ARG(0), size = ARG(1), type = ARG(2);
    if (addr && !(type & MEM_RESERVE)) { /* commit inside an existing reservation */
        RET(rt_vm_commit(addr & ~(RT_PAGE - 1), size + (addr & (RT_PAGE - 1))) ? (addr & ~(RT_PAGE - 1)) : 0);
        return;
    }
    uint32_t r = rt_vm_reserve(addr & ~(RT_GRANULE - 1), size);
    if (r && (type & MEM_COMMIT) && !rt_vm_commit(r, size)) r = 0;
    if (!r) set_last_error(8); /* ERROR_NOT_ENOUGH_MEMORY */
    RET(r);
}

static void k_VirtualFree(X86Ctx *ctx)
{
    uint32_t type = ARG(2);
    RET(type & MEM_RELEASE ? rt_vm_release(ARG(0)) : 1); /* decommit: pages stay (harmless) */
}

static void k_VirtualQuery(X86Ctx *ctx)
{
    uint32_t addr = ARG(0), info = ARG(1), base;
    int committed;
    uint32_t size = rt_vm_region_size(addr, &base, &committed);
    memset(rt_ptr(info), 0, 28);
    st32(info + 0, addr & ~(RT_PAGE - 1));
    st32(info + 4, size ? base : 0);
    st32(info + 8, size ? 4 : 0);
    st32(info + 12, size ? base + size - (addr & ~(RT_PAGE - 1)) : RT_GRANULE);
    st32(info + 16, !size ? 0x10000u : committed ? MEM_COMMIT : MEM_RESERVE);
    st32(info + 20, committed ? 4 : 0); /* PAGE_READWRITE */
    st32(info + 24, size ? 0x20000u : 0); /* MEM_PRIVATE */
    RET(28);
}

static void k_VirtualProtect(X86Ctx *ctx)
{
    if (ARG(3)) st32(ARG(3), 4);
    RET(1);
}

/* ---- TLS, errors, ids ---- */
static void k_TlsAlloc(X86Ctx *ctx) { RET(rt_tls_alloc()); }
static void k_TlsFree(X86Ctx *ctx) { RET(rt_tls_free(ARG(0))); }
static void k_TlsGetValue(X86Ctx *ctx) { set_last_error(0); RET(rt_tls_get(ARG(0))); }
static void k_TlsSetValue(X86Ctx *ctx) { RET(rt_tls_set(ARG(0), ARG(1))); }
static void k_GetLastError(X86Ctx *ctx) { RET(ld32(rt_thread_self()->teb + 0x34)); }
static void k_SetLastError(X86Ctx *ctx) { set_last_error(ARG(0)); }
static void k_GetCurrentThreadId(X86Ctx *ctx) { RET(rt_thread_self()->id); }
static void k_GetCurrentProcessId(X86Ctx *ctx) { RET(1); }
static void k_GetCurrentThread(X86Ctx *ctx) { RET(0xFFFFFFFEu); }
static void k_GetCurrentProcess(X86Ctx *ctx) { RET(0xFFFFFFFFu); }

/* ---- critical sections: lock-free uncontended futex (Android) / HostMutex (fallback),
   index stored in the LockSemaphore field (+16) ---- */
#ifdef __ANDROID__
typedef struct {
    uint32_t state;
    uint32_t owner;
    uint32_t depth;
} CsSlot;

#define CS_MAX_SLOTS 65536u
static CsSlot cs_slots[CS_MAX_SLOTS];
static uint32_t cs_free_q[CS_MAX_SLOTS];
static uint32_t cs_free_head, cs_free_tail, cs_free_count;
static uint32_t cs_count;
static HostMutex *cs_global;

static inline CsSlot *cs_slot_get(uint32_t cs)
{
    uint32_t idx = lds32(cs + 16) - 0xC5000000u;
    if (__builtin_expect(idx < cs_count, 1)) return &cs_slots[idx];
    if (!cs_global) cs_global = host_mutex_new();
    host_lock(cs_global);
    idx = lds32(cs + 16) - 0xC5000000u;
    if (!(idx < cs_count)) {
        if (cs_free_count > 0u) {
            idx = cs_free_q[cs_free_head];
            cs_free_head = (cs_free_head + 1u) & (CS_MAX_SLOTS - 1u);
            cs_free_count--;
        } else {
            if (cs_count >= CS_MAX_SLOTS) rt_fatal("CRITICAL_SECTION slot table full");
            idx = cs_count++;
        }
        cs_slots[idx].state = 0;
        cs_slots[idx].owner = 0;
        cs_slots[idx].depth = 0;
        sts32(cs + 16, 0xC5000000u + idx);
    }
    host_unlock(cs_global);
    return &cs_slots[idx];
}

static void k_InitializeCriticalSection(X86Ctx *ctx)
{
    uint32_t cs = ARG(0);
    memset(rt_ptr(cs), 0, 24);
    st32(cs + 4, 0xFFFFFFFFu);
    cs_slot_get(cs);
}

static void k_InitializeCriticalSectionAndSpinCount(X86Ctx *ctx) { k_InitializeCriticalSection(ctx); RET(1); }
static void k_DeleteCriticalSection(X86Ctx *ctx)
{
    uint32_t cs = ARG(0);
    if (!cs) return;
    if ((lds32(cs + 16) - 0xC5000000u) >= CS_MAX_SLOTS) return;
    if (!cs_global) cs_global = host_mutex_new();
    host_lock(cs_global);
    uint32_t idx = lds32(cs + 16) - 0xC5000000u;
    if (idx < cs_count) {
        sts32(cs + 16, 0);
        if (__atomic_load_n(&cs_slots[idx].state, __ATOMIC_ACQUIRE) == 0u && cs_free_count < CS_MAX_SLOTS) {
            cs_slots[idx].owner = 0;
            cs_slots[idx].depth = 0;
            cs_free_q[cs_free_tail] = idx;
            cs_free_tail = (cs_free_tail + 1u) & (CS_MAX_SLOTS - 1u);
            cs_free_count++;
        }
    }
    host_unlock(cs_global);
}

static void k_EnterCriticalSection(X86Ctx *ctx)
{
    uint32_t cs = ARG(0);
    CsSlot *slot = cs_slot_get(cs);
    uint32_t tid = ((RtThread *)ctx)->id;
    if (slot->owner == tid) {
        slot->depth++;
        return;
    }
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&slot->state, &expected, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        slot->owner = tid;
        slot->depth = 1;
        return;
    }
    if (expected != 2u) expected = __atomic_exchange_n(&slot->state, 2u, __ATOMIC_ACQUIRE);
    while (expected != 0u) {
        syscall(SYS_futex, &slot->state, FUTEX_WAIT_PRIVATE, 2u, NULL, NULL, 0);
        expected = __atomic_exchange_n(&slot->state, 2u, __ATOMIC_ACQUIRE);
    }
    slot->owner = tid;
    slot->depth = 1;
}

static void k_LeaveCriticalSection(X86Ctx *ctx)
{
    uint32_t cs = ARG(0);
    CsSlot *slot = cs_slot_get(cs);
    if (--slot->depth > 0) return;
    slot->owner = 0;
    if (__atomic_fetch_sub(&slot->state, 1u, __ATOMIC_RELEASE) != 1u) {
        __atomic_store_n(&slot->state, 0u, __ATOMIC_RELEASE);
        syscall(SYS_futex, &slot->state, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    }
}

static void k_TryEnterCriticalSection(X86Ctx *ctx)
{
    uint32_t cs = ARG(0);
    CsSlot *slot = cs_slot_get(cs);
    uint32_t tid = ((RtThread *)ctx)->id;
    if (slot->owner == tid) {
        slot->depth++;
        RET(1);
        return;
    }
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&slot->state, &expected, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        slot->owner = tid;
        slot->depth = 1;
        RET(1);
        return;
    }
    RET(0);
}
#else
static HostMutex **cs_table;
static uint32_t cs_count, cs_cap;
static HostMutex *cs_global;

static HostMutex *cs_get(uint32_t cs)
{
    uint32_t idx = ld32(cs + 16);
    if (idx >= 0xC5000000u && idx - 0xC5000000u < cs_count) return cs_table[idx - 0xC5000000u];
    if (!cs_global) cs_global = host_mutex_new();
    host_lock(cs_global);
    idx = ld32(cs + 16);
    if (!(idx >= 0xC5000000u && idx - 0xC5000000u < cs_count)) {
        if (cs_count == cs_cap) {
            cs_cap = cs_cap ? cs_cap * 2 : 256;
            cs_table = realloc(cs_table, cs_cap * sizeof *cs_table);
        }
        cs_table[cs_count] = host_mutex_new();
        idx = 0xC5000000u + cs_count++;
        st32(cs + 16, idx);
    }
    host_unlock(cs_global);
    return cs_table[idx - 0xC5000000u];
}

static void k_InitializeCriticalSection(X86Ctx *ctx)
{
    uint32_t cs = ARG(0);
    memset(rt_ptr(cs), 0, 24);
    st32(cs + 4, 0xFFFFFFFFu);
    cs_get(cs);
}

static void k_InitializeCriticalSectionAndSpinCount(X86Ctx *ctx) { k_InitializeCriticalSection(ctx); RET(1); }
static void k_DeleteCriticalSection(X86Ctx *ctx) { (void)ctx; }

static void k_EnterCriticalSection(X86Ctx *ctx)
{
    uint32_t cs = ARG(0);
    host_lock(cs_get(cs));
    st32(cs + 8, ld32(cs + 8) + 1);
    st32(cs + 12, rt_thread_self()->id);
}

static void k_LeaveCriticalSection(X86Ctx *ctx)
{
    uint32_t cs = ARG(0), n = ld32(cs + 8) - 1;
    st32(cs + 8, n);
    if (!n) st32(cs + 12, 0);
    host_unlock(cs_get(cs));
}

static void k_TryEnterCriticalSection(X86Ctx *ctx)
{
    uint32_t cs = ARG(0);
    if (!host_trylock(cs_get(cs))) {
        RET(0);
        return;
    }
    st32(cs + 8, ld32(cs + 8) + 1);
    st32(cs + 12, rt_thread_self()->id);
    RET(1);
}
#endif

/* ---- interlocked ---- */
#define AP(a) ((uint32_t *)rt_ptr(a))
static void k_InterlockedIncrement(X86Ctx *ctx) { RET(__atomic_add_fetch(AP(ARG(0)), 1, __ATOMIC_SEQ_CST)); }
static void k_InterlockedDecrement(X86Ctx *ctx) { RET(__atomic_sub_fetch(AP(ARG(0)), 1, __ATOMIC_SEQ_CST)); }
static void k_InterlockedExchange(X86Ctx *ctx) { RET(__atomic_exchange_n(AP(ARG(0)), ARG(1), __ATOMIC_SEQ_CST)); }
static void k_InterlockedExchangeAdd(X86Ctx *ctx) { RET(__atomic_fetch_add(AP(ARG(0)), ARG(1), __ATOMIC_SEQ_CST)); }

static void k_InterlockedCompareExchange(X86Ctx *ctx)
{
    uint32_t expected = ARG(2);
    __atomic_compare_exchange_n(AP(ARG(0)), &expected, ARG(1), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    RET(expected);
}

/* ---- modules ---- */
/* System DLLs are not loaded; they get pseudo handles so GetProcAddress can serve HLE exports. */
static const char *sys_dlls[] = {"kernel32.dll", "user32.dll", "gdi32.dll", "advapi32.dll", "winmm.dll",
                                 "ole32.dll", "oleaut32.dll", "shell32.dll", "ws2_32.dll", "wsock32.dll",
                                 "ntdll.dll", "d3d9.dll", "dinput8.dll", "xinput1_3.dll", "dbghelp.dll",
                                 "openal32.dll", "msvcrt.dll", "psapi.dll", "iphlpapi.dll", "wininet.dll",
                                 "d3d11.dll", "dxgi.dll", "d3dcompiler_43.dll", "steam_api.dll", "dsound.dll",
                                 "vcruntime140.dll", "msvcp140.dll", "api-ms-win-crt-runtime-l1-1-0.dll", "lua51.dll"};
#define SYS_HANDLE(i) (0xFD000000u + 0x10000u * (uint32_t)(i))

static int sys_index(const char *name)
{
    char l[64];
    size_t i = 0;
    for (; name[i] && i < 60; i++) l[i] = (char)tolower((unsigned char)name[i]);
    l[i] = 0;
    if (!strchr(l, '.')) strcat(l, ".dll");
    const char *base = strrchr(l, '\\') ? strrchr(l, '\\') + 1 : l;
    for (size_t k = 0; k < sizeof sys_dlls / sizeof *sys_dlls; k++)
        if (!strcmp(base, sys_dlls[k])) return (int)k;
    return -1;
}

static uint32_t module_handle(const char *name)
{
    if (!name) return 0x400000;
    const char *base = strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name;
    RtModule *m = rt_find_module(base);
    if (m) return m->base;
    int k = sys_index(base);
    return k >= 0 ? SYS_HANDLE(k) : 0;
}

static void wide_to_ascii(uint32_t w, char *out, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && ld16(w + 2 * (uint32_t)i); i++) out[i] = (char)ld16(w + 2 * (uint32_t)i);
    out[i] = 0;
}

static void k_GetModuleHandleA(X86Ctx *ctx)
{
    uint32_t h = module_handle(rt_str(ARG(0)));
    if (!h) set_last_error(126);
    RET(h);
}

static void k_GetModuleHandleW(X86Ctx *ctx)
{
    char name[260];
    if (!ARG(0)) { RET(0x400000); return; }
    wide_to_ascii(ARG(0), name, sizeof name);
    uint32_t h = module_handle(name);
    if (!h) set_last_error(126);
    RET(h);
}

/* A lifted DLL runs its DllMain on the first load, as on Windows. */
static uint32_t load_library(X86Ctx *ctx, const char *name)
{
    uint32_t h = module_handle(name);
    if (!h) { rt_log("LoadLibrary(%s): not available", name); set_last_error(126); return 0; }
    RtModule *m = rt_module_at(h);
    if (m && !m->initialized) {
        X86Ctx saved = *ctx;
        rt_module_init(m, ctx);
        uint32_t esp = saved.esp;
        *ctx = saved;
        ctx->esp = esp;
    }
    return h;
}

static void k_LoadLibraryA(X86Ctx *ctx) { RET(load_library(ctx, rt_str(ARG(0)))); }

static void k_LoadLibraryW(X86Ctx *ctx)
{
    char name[260];
    wide_to_ascii(ARG(0), name, sizeof name);
    RET(load_library(ctx, name));
}

static void k_LoadLibraryExA(X86Ctx *ctx) { RET(load_library(ctx, rt_str(ARG(0)))); }

static void k_FreeLibrary(X86Ctx *ctx) { RET(1); }
static void k_DisableThreadLibraryCalls(X86Ctx *ctx) { RET(1); }

static void k_GetProcAddress(X86Ctx *ctx)
{
    uint32_t h = ARG(0), p = ARG(1);
    char name[512];
    if (p < 0x10000) snprintf(name, sizeof name, "#%u", p);
    else snprintf(name, sizeof name, "%s", rt_str(p));
    RtModule *m = rt_module_at(h);
    if (m) { RET(rt_export(m, name)); return; }
    if (h >= 0xFD000000u && h < 0xFD000000u + 0x10000u * (sizeof sys_dlls / sizeof *sys_dlls)) {
        uint32_t t = rt_hle_thunk(sys_dlls[(h - 0xFD000000u) / 0x10000u], name);
        if (getenv("ME_PC_TRACE_DLL") && !strcmp(getenv("ME_PC_TRACE_DLL"), sys_dlls[(h - 0xFD000000u) / 0x10000u]))
            rt_log("GetProcAddress(%s, %s) -> %#x", sys_dlls[(h - 0xFD000000u) / 0x10000u], name, t);
        /* Report only implemented functions, so the caller takes its fallback for the rest. */
        extern int rt_thunk_implemented(uint32_t);
        if (rt_thunk_implemented(t)) { RET(t); return; }
        rt_log("GetProcAddress(%s, %s): not implemented, returning 0", sys_dlls[(h - 0xFD000000u) / 0x10000u], name);
    }
    set_last_error(127);
    RET(0);
}

static void k_GetModuleFileNameA(X86Ctx *ctx)
{
    uint32_t buf = ARG(1), n = ARG(2);
    const char *path = GUEST_EXE_PATH;
    RtModule *m = ARG(0) ? rt_module_at(ARG(0)) : NULL;
    char tmp[260];
    if (m && m->is_dll) { snprintf(tmp, sizeof tmp, "C:\\GrimDawn\\%s", m->name); path = tmp; }
    uint32_t len = (uint32_t)strlen(path);
    if (!n) { RET(0); return; }
    uint32_t c = len < n - 1 ? len : n - 1;
    memcpy(rt_ptr(buf), path, c);
    st8(buf + c, 0);
    RET(c);
}

static void k_GetModuleFileNameW(X86Ctx *ctx)
{
    uint32_t buf = ARG(1), n = ARG(2);
    const char *path = GUEST_EXE_PATH;
    uint32_t len = (uint32_t)strlen(path);
    if (!n) { RET(0); return; }
    uint32_t c = len < n - 1 ? len : n - 1;
    for (uint32_t i = 0; i < c; i++) st16(buf + 2 * i, (uint8_t)path[i]);
    st16(buf + 2 * c, 0);
    RET(c);
}

/* ---- process environment ---- */
static uint32_t cmdline_a, cmdline_w, env_a, env_w;

static void k_GetCommandLineA(X86Ctx *ctx) { if (!cmdline_a) cmdline_a = guest_cstr(GUEST_CMDLINE); RET(cmdline_a); }
static void k_GetCommandLineW(X86Ctx *ctx) { if (!cmdline_w) cmdline_w = guest_wstr(GUEST_CMDLINE); RET(cmdline_w); }

static const char env_block[] =
    "PATH=C:\\Windows\\system32;C:\\Windows\0"
    "SystemRoot=C:\\Windows\0"
    "WINDIR=C:\\Windows\0"
    "USERPROFILE=C:\\Documents and Settings\\Runner\0"
    "APPDATA=C:\\Documents and Settings\\Runner\\Application Data\0"
    "LOCALAPPDATA=C:\\Documents and Settings\\Runner\\Local Settings\\Application Data\0"
    "TEMP=C:\\Documents and Settings\\Runner\\Local Settings\\Temp\0"
    "TMP=C:\\Documents and Settings\\Runner\\Local Settings\\Temp\0"
    "\0";

static void k_GetEnvironmentStrings(X86Ctx *ctx)
{
    if (!env_a) { env_a = rt_heap_alloc(sizeof env_block, 0); memcpy(rt_ptr(env_a), env_block, sizeof env_block); }
    RET(env_a);
}

static void k_GetEnvironmentStringsW(X86Ctx *ctx)
{
    if (!env_w) {
        env_w = rt_heap_alloc(2 * sizeof env_block, 0);
        for (uint32_t i = 0; i < sizeof env_block; i++) st16(env_w + 2 * i, (uint8_t)env_block[i]);
    }
    RET(env_w);
}

static void k_FreeEnvironmentStrings(X86Ctx *ctx) { RET(1); }

static void k_GetEnvironmentVariableA(X86Ctx *ctx)
{
    set_last_error(203); /* ERROR_ENVVAR_NOT_FOUND */
    RET(0);
}

static void k_GetStartupInfo(X86Ctx *ctx)
{
    uint32_t p = ARG(0);
    memset(rt_ptr(p), 0, 68);
    st32(p, 68);
}

static void k_GetStdHandle(X86Ctx *ctx)
{
    uint32_t n = ARG(0);
    RET(n == 0xFFFFFFF6u ? 0x10 : n == 0xFFFFFFF5u ? 0x11 : n == 0xFFFFFFF4u ? 0x12 : 0xFFFFFFFFu);
}

static void k_GetFileType(X86Ctx *ctx)
{
    uint32_t h = ARG(0);
    RET(h >= 0x10 && h <= 0x12 ? 2 : 1); /* FILE_TYPE_CHAR for the console handles, else disk */
}

static void k_SetHandleCount(X86Ctx *ctx) { RET(ARG(0)); }

/* ---- code pages and strings (UTF-8, Windows-1250 Central European, Windows-1252) ---- */
static const uint16_t k_cp1250_hi[128] = {
    0x20AC,0x0081,0x201A,0x0083,0x201E,0x2026,0x2020,0x2021,0x0088,0x2030,0x0160,0x2039,0x015A,0x0164,0x017D,0x0179,
    0x0090,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x0098,0x2122,0x0161,0x203A,0x015B,0x0165,0x017E,0x017A,
    0x00A0,0x02C7,0x02D8,0x0141,0x00A4,0x0104,0x00A6,0x00A7,0x00A8,0x00A9,0x015E,0x00AB,0x00AC,0x00AD,0x00AE,0x017B,
    0x00B0,0x00B1,0x02DB,0x0142,0x00B4,0x00B5,0x00B6,0x00B7,0x00B8,0x0105,0x015F,0x00BB,0x013D,0x02DD,0x013E,0x017C,
    0x0154,0x00C1,0x00C2,0x0102,0x00C4,0x0139,0x0106,0x00C7,0x010C,0x00C9,0x0118,0x00CB,0x011A,0x00CD,0x00CE,0x010E,
    0x0110,0x0143,0x0147,0x00D3,0x00D4,0x0150,0x00D6,0x00D7,0x0158,0x016E,0x00DA,0x0170,0x00DC,0x00DD,0x0162,0x00DF,
    0x0155,0x00E1,0x00E2,0x0103,0x00E4,0x013A,0x0107,0x00E7,0x010D,0x00E9,0x0119,0x00EB,0x011B,0x00ED,0x00EE,0x010F,
    0x0111,0x0144,0x0148,0x00F3,0x00F4,0x0151,0x00F6,0x00F7,0x0159,0x016F,0x00FA,0x0171,0x00FC,0x00FD,0x0163,0x02D9,
};
static const uint16_t k_cp1252_80_9f[32] = {
    0x20AC,0x0081,0x201A,0x0192,0x201E,0x2026,0x2020,0x2021,0x02C6,0x2030,0x0160,0x2039,0x0152,0x008D,0x017D,0x008F,
    0x0090,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x02DC,0x2122,0x0161,0x203A,0x0153,0x009D,0x017E,0x0178,
};

static uint16_t decode_sbcs(uint32_t cp, uint8_t b)
{
    if (b < 0x80u) return b;
    if (cp == 1250u) return k_cp1250_hi[b - 0x80u];
    if (b < 0xA0u) return k_cp1252_80_9f[b - 0x80u];
    return b;
}

static uint32_t decode_utf8_one(uint32_t src, int32_t i, int32_t len, int32_t *out_adv)
{
    uint8_t b0 = ld8(src + (uint32_t)i);
    if (b0 < 0x80u) { *out_adv = 1; return b0; }
    if ((b0 & 0xE0u) == 0xC0u && i + 1 < len) {
        uint8_t b1 = ld8(src + (uint32_t)(i + 1));
        if ((b1 & 0xC0u) == 0x80u) {
            uint32_t u = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
            if (u >= 0x80u) { *out_adv = 2; return u; }
        }
    } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < len) {
        uint8_t b1 = ld8(src + (uint32_t)(i + 1));
        uint8_t b2 = ld8(src + (uint32_t)(i + 2));
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
            uint32_t u = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
            if (u >= 0x800u && !(u >= 0xD800u && u <= 0xDFFFu)) { *out_adv = 3; return u; }
        }
    } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < len) {
        uint8_t b1 = ld8(src + (uint32_t)(i + 1));
        uint8_t b2 = ld8(src + (uint32_t)(i + 2));
        uint8_t b3 = ld8(src + (uint32_t)(i + 3));
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
            uint32_t u = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(b1 & 0x3Fu) << 12) |
                         ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
            if (u >= 0x10000u && u <= 0x10FFFFu) { *out_adv = 4; return u; }
        }
    }
    *out_adv = 1;
    return 0xFFFDu;
}

static void k_GetACP(X86Ctx *ctx) { RET(1252); }
static void k_GetOEMCP(X86Ctx *ctx) { RET(437); }
static void k_IsValidCodePage(X86Ctx *ctx) { RET(1); }

static void k_GetCPInfo(X86Ctx *ctx)
{
    uint32_t p = ARG(1);
    memset(rt_ptr(p), 0, 20);
    st32(p, 1);       /* MaxCharSize */
    st8(p + 4, '?');  /* DefaultChar */
    RET(1);
}

static void k_MultiByteToWideChar(X86Ctx *ctx)
{
    uint32_t cp = ARG(0), src = ARG(2), dst = ARG(4);
    int32_t len = (int32_t)ARG(3), cap = (int32_t)ARG(5);
    if (!src || len == 0) { RET(0); return; }
    if (len < 0) len = (int32_t)strlen(rt_str(src)) + 1;

    if (cp == 65001u /* CP_UTF8 */) {
        int32_t need = 0;
        for (int32_t i = 0; i < len; ) {
            int32_t adv = 1;
            uint32_t u = decode_utf8_one(src, i, len, &adv);
            need += (u > 0xFFFFu) ? 2 : 1;
            i += adv;
        }
        if (!cap) { RET((uint32_t)need); return; }
        if (cap < need) { set_last_error(122); RET(0); return; }
        int32_t out = 0;
        for (int32_t i = 0; i < len; ) {
            int32_t adv = 1;
            uint32_t u = decode_utf8_one(src, i, len, &adv);
            if (u > 0xFFFFu) {
                u -= 0x10000u;
                st16(dst + 2u * (uint32_t)out++, (uint16_t)(0xD800u | (u >> 10)));
                st16(dst + 2u * (uint32_t)out++, (uint16_t)(0xDC00u | (u & 0x3FFu)));
            } else {
                st16(dst + 2u * (uint32_t)out++, (uint16_t)u);
            }
            i += adv;
        }
        RET((uint32_t)out);
        return;
    }

    if (!cap) { RET((uint32_t)len); return; }
    if (cap < len) { set_last_error(122); RET(0); return; }
    for (int32_t i = 0; i < len; i++) {
        st16(dst + 2u * (uint32_t)i, decode_sbcs(cp, ld8(src + (uint32_t)i)));
    }
    RET((uint32_t)len);
}

static void k_WideCharToMultiByte(X86Ctx *ctx)
{
    uint32_t cp = ARG(0), src = ARG(2), dst = ARG(4), used = ARG(7);
    int32_t len = (int32_t)ARG(3), cap = (int32_t)ARG(5);
    if (!src || len == 0) { RET(0); return; }
    if (len < 0) { len = 0; while (ld16(src + 2u * (uint32_t)len)) len++; len++; }
    if (used) st32(used, 0);

    if (cp == 65001u /* CP_UTF8 */) {
        int32_t need = 0;
        for (int32_t i = 0; i < len; i++) {
            uint32_t u = ld16(src + 2u * (uint32_t)i);
            if (u >= 0xD800u && u <= 0xDBFFu && i + 1 < len) {
                uint32_t lo = ld16(src + 2u * (uint32_t)(i + 1));
                if (lo >= 0xDC00u && lo <= 0xDFFFu) { need += 4; i++; continue; }
            }
            need += (u < 0x80u) ? 1 : ((u < 0x800u) ? 2 : 3);
        }
        if (!cap) { RET((uint32_t)need); return; }
        if (cap < need) { set_last_error(122); RET(0); return; }
        int32_t out = 0;
        for (int32_t i = 0; i < len; i++) {
            uint32_t u = ld16(src + 2u * (uint32_t)i);
            if (u >= 0xD800u && u <= 0xDBFFu && i + 1 < len) {
                uint32_t lo = ld16(src + 2u * (uint32_t)(i + 1));
                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                    u = 0x10000u + (((u - 0xD800u) << 10) | (lo - 0xDC00u));
                    i++;
                }
            }
            if (u < 0x80u) {
                st8(dst + (uint32_t)out++, (uint8_t)u);
            } else if (u < 0x800u) {
                st8(dst + (uint32_t)out++, (uint8_t)(0xC0u | (u >> 6)));
                st8(dst + (uint32_t)out++, (uint8_t)(0x80u | (u & 0x3Fu)));
            } else if (u < 0x10000u) {
                st8(dst + (uint32_t)out++, (uint8_t)(0xE0u | (u >> 12)));
                st8(dst + (uint32_t)out++, (uint8_t)(0x80u | ((u >> 6) & 0x3Fu)));
                st8(dst + (uint32_t)out++, (uint8_t)(0x80u | (u & 0x3Fu)));
            } else {
                st8(dst + (uint32_t)out++, (uint8_t)(0xF0u | (u >> 18)));
                st8(dst + (uint32_t)out++, (uint8_t)(0x80u | ((u >> 12) & 0x3Fu)));
                st8(dst + (uint32_t)out++, (uint8_t)(0x80u | ((u >> 6) & 0x3Fu)));
                st8(dst + (uint32_t)out++, (uint8_t)(0x80u | (u & 0x3Fu)));
            }
        }
        RET((uint32_t)out);
        return;
    }

    if (!cap) { RET((uint32_t)len); return; }
    if (cap < len) { set_last_error(122); RET(0); return; }
    for (int32_t i = 0; i < len; i++) {
        uint16_t c = ld16(src + 2u * (uint32_t)i);
        uint8_t out_b = '?';
        if (c < 0x80u) {
            out_b = (uint8_t)c;
        } else if (cp == 1250u) {
            int found = 0;
            for (uint32_t j = 0; j < 128u; j++) {
                if (k_cp1250_hi[j] == c) { out_b = (uint8_t)(0x80u + j); found = 1; break; }
            }
            if (!found && used) st32(used, 1);
        } else if (c >= 0xA0u && c <= 0xFFu) {
            out_b = (uint8_t)c;
        } else {
            int found = 0;
            for (uint32_t j = 0; j < 32u; j++) {
                if (k_cp1252_80_9f[j] == c) { out_b = (uint8_t)(0x80u + j); found = 1; break; }
            }
            if (!found && used) st32(used, 1);
        }
        st8(dst + (uint32_t)i, out_b);
    }
    RET((uint32_t)len);
}

static uint16_t ctype1(unsigned c)
{
    uint16_t t = 0;
    if (c < 0x80) {
        if (isupper((int)c)) t |= 0x1;
        if (islower((int)c)) t |= 0x2;
        if (isdigit((int)c)) t |= 0x4;
        if (isspace((int)c)) t |= 0x8;
        if (ispunct((int)c)) t |= 0x10;
        if (iscntrl((int)c)) t |= 0x20;
        if (c == ' ' || c == '\t') t |= 0x40;
        if (isxdigit((int)c)) t |= 0x80;
        if (isalpha((int)c)) t |= 0x100;
    } else if (c >= 0xC0 && c != 0xD7 && c != 0xF7) {
        t |= 0x100 | (c < 0xDF ? 0x1 : 0x2);
    } else if (c >= 0xA0) {
        t |= 0x10;
    } else {
        t |= 0x20;
    }
    return t;
}

static void k_GetStringTypeW(X86Ctx *ctx)
{
    uint32_t src = ARG(1), out = ARG(3);
    int32_t len = (int32_t)ARG(2);
    if (len < 0) { len = 0; while (ld16(src + 2u * (uint32_t)len)) len++; len++; }
    for (int32_t i = 0; i < len; i++) st16(out + 2u * (uint32_t)i, ctype1(ld16(src + 2u * (uint32_t)i)));
    RET(1);
}

static void k_GetStringTypeA(X86Ctx *ctx)
{
    uint32_t src = ARG(2), out = ARG(4);
    int32_t len = (int32_t)ARG(3);
    if (len < 0) len = (int32_t)strlen(rt_str(src)) + 1;
    for (int32_t i = 0; i < len; i++) st16(out + 2u * (uint32_t)i, ctype1(ld8(src + (uint32_t)i)));
    RET(1);
}

static unsigned map_case(unsigned c, uint32_t flags)
{
    if (flags & 0x100) return c < 0x80 ? (unsigned)tolower((int)c) : (c >= 0xC0 && c < 0xDF && c != 0xD7) ? c + 0x20 : c;
    if (flags & 0x200) return c < 0x80 ? (unsigned)toupper((int)c) : (c >= 0xE0 && c < 0xFF && c != 0xF7) ? c - 0x20 : c;
    return c;
}

static void k_LCMapStringW(X86Ctx *ctx)
{
    uint32_t flags = ARG(1), src = ARG(2), dst = ARG(4);
    int32_t len = (int32_t)ARG(3), cap = (int32_t)ARG(5);
    if (len < 0) { len = 0; while (ld16(src + 2u * (uint32_t)len)) len++; len++; }
    if (!cap) { RET(len); return; }
    if (cap < len) { set_last_error(122); RET(0); return; }
    for (int32_t i = 0; i < len; i++) st16(dst + 2u * (uint32_t)i, (uint16_t)map_case(ld16(src + 2u * (uint32_t)i), flags));
    RET(len);
}

static void k_LCMapStringA(X86Ctx *ctx)
{
    uint32_t flags = ARG(1), src = ARG(2), dst = ARG(4);
    int32_t len = (int32_t)ARG(3), cap = (int32_t)ARG(5);
    if (len < 0) len = (int32_t)strlen(rt_str(src)) + 1;
    if (!cap) { RET(len); return; }
    if (cap < len) { set_last_error(122); RET(0); return; }
    for (int32_t i = 0; i < len; i++) st8(dst + (uint32_t)i, (uint8_t)map_case(ld8(src + (uint32_t)i), flags));
    RET(len);
}

static void k_GetLocaleInfoA(X86Ctx *ctx)
{
    rt_log("GetLocaleInfoA(lcid %#x, type %#x): not implemented, returning 0", ARG(0), ARG(1));
    set_last_error(87);
    RET(0);
}

static void k_GetUserDefaultLCID(X86Ctx *ctx) { RET(0x0409); }

/* ---- time ---- */
static void k_QueryPerformanceFrequency(X86Ctx *ctx) { st32(ARG(0), 10000000); st32(ARG(0) + 4, 0); RET(1); }

static void k_QueryPerformanceCounter(X86Ctx *ctx)
{
    uint64_t t = host_ticks_ns() / 100;
    st32(ARG(0), (uint32_t)t);
    st32(ARG(0) + 4, (uint32_t)(t >> 32));
    RET(1);
}

static void k_GetTickCount(X86Ctx *ctx) { RET((uint32_t)(host_ticks_ns() / 1000000)); }

static void k_GetSystemTimeAsFileTime(X86Ctx *ctx)
{
    uint64_t t = host_filetime();
    st32(ARG(0), (uint32_t)t);
    st32(ARG(0) + 4, (uint32_t)(t >> 32));
}

#ifdef __ANDROID__
#include <unistd.h>
/* The game's threads wait for each other in loops around Sleep(0): 540 000 calls a second, two big cores
   at full clock doing nothing. Once a thread keeps calling it with next to nothing in between it is
   waiting, not yielding once: it really sleeps, for less than a millisecond. */
static void sleep_zero(void)
{
    static __thread uint64_t last;
    static __thread uint32_t run;
    uint64_t now = host_ticks_ns();
    run = now - last < 300000u ? run + 1 : 0;
    if (run >= 16) usleep(150);
    else host_sleep_ms(0);
    last = host_ticks_ns();
}
#else
static void sleep_zero(void) { host_sleep_ms(0); }
#endif

static void k_Sleep(X86Ctx *ctx)
{
    if (ARG(0)) host_sleep_ms(ARG(0));
    else sleep_zero();
}

static void k_GetTimeZoneInformation(X86Ctx *ctx) { memset(rt_ptr(ARG(0)), 0, 172); RET(0); }

/* ---- system ---- */
/* Processors the guest sees (ME_PC_CPUS, 1..8). UE3 starts its rendering thread only with more
   than one (in the tutorial level +45% frames on the PC). Its command queue between the game and
   rendering threads relies on x86 memory ordering: an x86-64 host keeps it, an ARM64 host does
   not without barriers in the lifted code, so Android defaults to 1 until that is done. */
static uint32_t guest_cpus(void)
{
    static uint32_t n;
    if (!n) {
        const char *e = getenv("ME_PC_CPUS");
#ifdef __ANDROID__
        n = e ? (uint32_t)atoi(e) : 1;
#else
        n = e ? (uint32_t)atoi(e) : 4;
#endif
        if (n < 1) n = 1;
        if (n > 8) n = 8;
    }
    return n;
}

static void k_GetSystemInfo(X86Ctx *ctx)
{
    uint32_t p = ARG(0);
    memset(rt_ptr(p), 0, 36);
    st32(p + 4, RT_PAGE);
    st32(p + 8, 0x10000);
    st32(p + 12, 0x7FFEFFFF);
    st32(p + 16, (1u << guest_cpus()) - 1); /* active processor mask */
    st32(p + 20, guest_cpus());             /* number of processors */
    st32(p + 24, 586);       /* PROCESSOR_INTEL_PENTIUM */
    st32(p + 28, RT_GRANULE);
    st16(p + 32, 6);         /* processor level */
}

static void k_IsProcessorFeaturePresent(X86Ctx *ctx)
{
    uint32_t f = ARG(0);
    RET(f == 6 /* SSE */ || f == 3 /* MMX */ || f == 2 /* CMPXCHG8B */ ? 1 : 0);
}

static void k_IsDebuggerPresent(X86Ctx *ctx) { RET(0); }
static void k_SetUnhandledExceptionFilter(X86Ctx *ctx) { RET(0); }
static void k_UnhandledExceptionFilter(X86Ctx *ctx) { RET(0); }
static void k_SetConsoleCtrlHandler(X86Ctx *ctx) { RET(1); }
static void k_EncodePointer(X86Ctx *ctx) { RET(ARG(0)); }
static void k_SetErrorMode(X86Ctx *ctx) { RET(0); }

static void k_OutputDebugStringA(X86Ctx *ctx) { rt_log("guest debug: %s", rt_str(ARG(0))); }

static void k_ExitProcess(X86Ctx *ctx)
{
    rt_log("guest ExitProcess(%u)", ARG(0));
    exit((int)ARG(0));
}

static void k_TerminateProcess(X86Ctx *ctx)
{
    rt_log("guest TerminateProcess(%u)", ARG(1));
    exit((int)ARG(1));
}

/* ---- structured exceptions: the x86 fs:[0] chain of EXCEPTION_REGISTRATION {next, handler}.
   The handlers are guest code (msvcr80's __CxxFrameHandler3 / _except_handler4); a handler that
   takes the exception does not return: it unwinds (RtlUnwind) and jumps to the continuation,
   which the runtime turns into a longjmp to the frame's resume point (x86_resume_* in rt_core). */
#define SEH_CHAIN_END 0xFFFFFFFFu

typedef struct { uint32_t esp, ebx, esi, edi, ebp; } SehSaved;

/* Exception and context records below the guest stack pointer; handlers run below them. */
static uint32_t seh_records(X86Ctx *ctx, SehSaved *sv, uint32_t eip, uint32_t esp_after)
{
    *sv = (SehSaved){ctx->esp, ctx->ebx, ctx->esi, ctx->edi, ctx->ebp};
    uint32_t base = (ctx->esp - 0x400u) & ~15u;
    memset(rt_ptr(base), 0, 0x400);
    uint32_t cr = base + 0x60; /* CONTEXT (x86, 0x2CC bytes) */
    st32(cr, 0x10007u);        /* CONTEXT_FULL */
    st32(cr + 0x90, 0x3B); st32(cr + 0x94, 0x23); st32(cr + 0x98, 0x23); st32(cr + 0xBC, 0x1B); st32(cr + 0xC8, 0x23);
    st32(cr + 0x9C, ctx->edi); st32(cr + 0xA0, ctx->esi); st32(cr + 0xA4, ctx->ebx); st32(cr + 0xA8, ctx->edx);
    st32(cr + 0xAC, ctx->ecx); st32(cr + 0xB0, ctx->eax); st32(cr + 0xB4, ctx->ebp); st32(cr + 0xB8, eip);
    st32(cr + 0xC0, 0x202); st32(cr + 0xC4, esp_after);
    ctx->esp = base - 16;
    return base;
}

static void seh_restore(X86Ctx *ctx, const SehSaved *sv)
{
    ctx->esp = sv->esp; ctx->ebx = sv->ebx; ctx->esi = sv->esi; ctx->edi = sv->edi; ctx->ebp = sv->ebp;
}

static int seh_frame_ok(uint32_t reg)
{
    extern RtThread *rt_thread_self(void);
    RtThread *t = rt_thread_self();
    return reg && reg != SEH_CHAIN_END && !(reg & 3) && reg >= t->stack_base && reg + 8 <= t->stack_base + t->stack_size;
}

static uint32_t seh_call(X86Ctx *ctx, uint32_t reg, uint32_t er, uint32_t cr, uint32_t disp)
{
    uint32_t args[4] = {er, reg, cr, disp};
    return rt_call(ctx, ld32(reg + 4), 4, args);
}

/* RaiseException: offers the exception to each registered handler, innermost first. */
static void seh_dispatch(X86Ctx *ctx, uint32_t code, uint32_t flags, uint32_t nparams, uint32_t params)
{
    uint32_t ret = ld32(ctx->esp);
    SehSaved sv;
    uint32_t base = seh_records(ctx, &sv, ret, ctx->esp + 4 + 16);
    uint32_t er = base, cr = base + 0x60, disp = base + 0x340;
    if (nparams > 15) nparams = 15;
    st32(er, code); st32(er + 4, flags); st32(er + 12, ret); st32(er + 16, nparams);
    for (uint32_t i = 0; i < nparams; i++) st32(er + 20 + 4 * i, ld32(params + 4 * i));
    uint32_t reg = ld32(ctx->fs_base);
    for (; seh_frame_ok(reg); reg = ld32(reg)) {
        uint32_t r = seh_call(ctx, reg, er, cr, disp);
        if (r == 0) { /* ExceptionContinueExecution */
            if (flags & 1) rt_fatal("handler %#x continued a noncontinuable exception %#x", ld32(reg + 4), code);
            seh_restore(ctx, &sv);
            return;
        }
        /* ExceptionContinueSearch (1) or ExceptionNestedException (2): next frame. */
    }
    seh_restore(ctx, &sv);
    rt_fatal("unhandled guest exception %#x (flags %#x, %u params, raised from %#x; chain ended at %#x)",
             code, flags, nparams, ret, reg);
}

/* RtlUnwind(TargetFrame, TargetIp, ExceptionRecord, ReturnValue): calls the handlers of the frames
   above TargetFrame with EXCEPTION_UNWINDING and unlinks them; returns to the caller. */
static void seh_unwind(X86Ctx *ctx, uint32_t target, uint32_t er_in)
{
    uint32_t ret = ld32(ctx->esp);
    SehSaved sv;
    uint32_t base = seh_records(ctx, &sv, ret, ctx->esp + 4 + 16);
    uint32_t er = er_in ? er_in : base, cr = base + 0x60, disp = base + 0x340;
    if (!er_in) st32(er, 0xC0000027u); /* STATUS_UNWIND */
    st32(er + 4, ld32(er + 4) | 2u | (target ? 0u : 4u)); /* EXCEPTION_UNWINDING, EXIT_UNWIND */
    uint32_t reg = ld32(ctx->fs_base);
    while (seh_frame_ok(reg) && reg != target) {
        seh_call(ctx, reg, er, cr, disp);
        reg = ld32(reg);
        st32(ctx->fs_base, reg);
    }
    seh_restore(ctx, &sv);
}

static void k_RaiseException(X86Ctx *ctx)
{
    /* MS_VC_EXCEPTION: "name this thread" for a debugger, raised inside
       __try/__except(EXCEPTION_CONTINUE_EXECUTION). Returning is what happens without one. */
    if (ARG(0) == 0x406D1388u) {
        uint32_t info = ARG(3);
        if (ARG(2) >= 3 && ld32(info) == 0x1000)
            rt_log("thread %#x named \"%s\"", ld32(info + 8), rt_str(ld32(info + 4)) ? rt_str(ld32(info + 4)) : "");
        if (ARG(2) >= 3 && ld32(info) == 0x1000 && rt_str(ld32(info + 4))) rt_thread_set_name(ld32(info + 8), rt_str(ld32(info + 4)));
        return;
    }
    /* MSVC C++ throw: args are magic 0x19930520, the object, ThrowInfo. Name the thrown type. */
    if (ARG(0) == 0xE06D7363u && ARG(2) >= 3) {
        uint32_t a = ARG(3), object = ld32(a + 4), ti = ld32(a + 8);
        uint32_t cta = ti ? ld32(ti + 12) : 0, n = cta ? ld32(cta) : 0;
        const char *type = n ? rt_str(ld32(ld32(cta + 4) + 4) + 8) : "?";
        if (!strcmp(type, ".PA_W")) { /* const wchar_t*: UE3 appThrowf/appErrorf */
            char msg[1024]; uint32_t w = ld32(object), k = 0;
            for (; w && k < sizeof msg - 1; k++, w += 2) { uint16_t c = ld16(w); if (!c) break; msg[k] = c < 128 ? (char)c : '?'; }
            msg[k] = 0;
            rt_log("C++ throw %s \"%s\" (return %#x)", type, msg, ld32(ctx->esp));
        } else {
            rt_log("C++ throw %s (object %#x, return %#x)", type, object, ld32(ctx->esp));
        }
    }
    seh_dispatch(ctx, ARG(0), ARG(1) & 1, ARG(2), ARG(3));
}

static void k_RtlUnwind(X86Ctx *ctx) { seh_unwind(ctx, ARG(0), ARG(2)); RET(ARG(3)); }

/* ---- simple batch: spin counts, strings, Global/Local memory, time, affinity, console ---- */
static void k_SetCriticalSectionSpinCount(X86Ctx *ctx) { RET(ld32(ARG(0) + 20)); st32(ARG(0) + 20, ARG(1)); }
static void k_lstrlenA(X86Ctx *ctx) { RET(ARG(0) ? strlen(rt_str(ARG(0))) : 0); }

static void k_lstrlenW(X86Ctx *ctx)
{
    uint32_t p = ARG(0), n = 0;
    if (p) while (ld16(p + 2 * n)) n++;
    RET(n);
}

static void k_GetThreadLocale(X86Ctx *ctx) { RET(0x0409); }
#define GMEM_ZEROINIT 0x40u
static void k_GlobalAlloc(X86Ctx *ctx) { RET(rt_heap_alloc(ARG(1) ? ARG(1) : 1, (ARG(0) & GMEM_ZEROINIT) != 0)); }
static void k_GlobalFree(X86Ctx *ctx) { rt_heap_free(ARG(0)); RET(0); }
static void k_GlobalLock(X86Ctx *ctx) { RET(ARG(0)); }
static void k_GlobalUnlock(X86Ctx *ctx) { RET(1); }
static void k_GlobalSize(X86Ctx *ctx) { RET(rt_heap_size(ARG(0))); }

static void k_GlobalMemoryStatus(X86Ctx *ctx)
{
    uint32_t p = ARG(0);
    st32(p, 32);
    st32(p + 4, 30);                 /* memory load, % */
    st32(p + 8, 0x7FFF0000u);        /* total physical: 2 GB */
    st32(p + 12, 0x60000000u);       /* available physical */
    st32(p + 16, 0x7FFF0000u);       /* page file */
    st32(p + 20, 0x60000000u);
    st32(p + 24, 0xFFFE0000u);       /* virtual: large-address aware */
    st32(p + 28, 0xC0000000u);
}

/* FILETIME (100 ns since 1601, UTC; the guest's time zone is UTC) <-> SYSTEMTIME. */
static void ft_to_st(uint64_t ft100, uint32_t p)
{
    uint64_t ft = ft100 / 10000; /* ms since 1601 */
    uint64_t days = ft / 86400000ull, ms = ft % 86400000ull;
    int64_t z = (int64_t)days - 134774 + 719468; /* days since 1970-01-01, then civil-from-days */
    int64_t era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp + (mp < 10 ? 3 : -9);
    y += m <= 2;
    st16(p, (uint16_t)y); st16(p + 2, (uint16_t)m); st16(p + 4, (uint16_t)((days + 1) % 7)); st16(p + 6, (uint16_t)d);
    st16(p + 8, (uint16_t)(ms / 3600000)); st16(p + 10, (uint16_t)(ms / 60000 % 60));
    st16(p + 12, (uint16_t)(ms / 1000 % 60)); st16(p + 14, (uint16_t)(ms % 1000));
}

static uint64_t st_to_ft(uint32_t p)
{
    int64_t y = ld16(p), m = ld16(p + 2), d = ld16(p + 6);
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468 + 134774; /* days since 1601 */
    uint64_t ms = (uint64_t)days * 86400000ull + ld16(p + 8) * 3600000ull + ld16(p + 10) * 60000ull +
                  ld16(p + 12) * 1000ull + ld16(p + 14);
    return ms * 10000ull;
}

static void k_GetLocalTime(X86Ctx *ctx) { ft_to_st(host_filetime(), ARG(0)); }

static void k_FileTimeToSystemTime(X86Ctx *ctx)
{
    ft_to_st(((uint64_t)ld32(ARG(0) + 4) << 32) | ld32(ARG(0)), ARG(1));
    RET(1);
}

static void k_SystemTimeToFileTime(X86Ctx *ctx)
{
    uint64_t ft = st_to_ft(ARG(0));
    st32(ARG(1), (uint32_t)ft);
    st32(ARG(1) + 4, (uint32_t)(ft >> 32));
    RET(1);
}

static void k_FileTimeCopy(X86Ctx *ctx) /* FileTimeToLocalFileTime / LocalFileTimeToFileTime: UTC */
{
    st32(ARG(1), ld32(ARG(0)));
    st32(ARG(1) + 4, ld32(ARG(0) + 4));
    RET(1);
}

static void k_GetProcessAffinityMask(X86Ctx *ctx) { uint32_t m = (1u << guest_cpus()) - 1; st32(ARG(1), m); st32(ARG(2), m); RET(1); }
static void k_SetThreadAffinityMask(X86Ctx *ctx) { RET((1u << guest_cpus()) - 1); }
static void k_SetProcessAffinityMask(X86Ctx *ctx) { RET(1); }
static void k_SetThreadPriority(X86Ctx *ctx) { RET(1); }
static void k_SetThreadIdealProcessor(X86Ctx *ctx) { RET(0); }
static void k_RetTrue(X86Ctx *ctx) { RET(1); }
static void k_RetZero(X86Ctx *ctx) { RET(0); }

static void k_OutputDebugStringW(X86Ctx *ctx)
{
    char s[1024];
    wide_to_ascii(ARG(0), s, sizeof s);
    rt_log("guest debug: %s", s);
}

static void k_GetCurrentDirectoryA(X86Ctx *ctx)
{
    const char *d = "C:\\GrimDawn";
    uint32_t len = (uint32_t)strlen(d);
    if (ARG(0) <= len) { RET(len + 1); return; }
    memcpy(rt_ptr(ARG(1)), d, len + 1);
    RET(len);
}

static void k_GetCurrentDirectoryW(X86Ctx *ctx)
{
    const char *d = "C:\\GrimDawn";
    uint32_t len = (uint32_t)strlen(d);
    if (ARG(0) <= len) { RET(len + 1); return; }
    for (uint32_t i = 0; i <= len; i++) st16(ARG(1) + 2 * i, (uint8_t)d[i]);
    RET(len);
}

static void k_GetTempPathW(X86Ctx *ctx)
{
    const char *d = "C:\\GrimDawn\\Temp\\";
    uint32_t len = (uint32_t)strlen(d);
    if (ARG(0) <= len) { RET(len + 1); return; }
    for (uint32_t i = 0; i <= len; i++) st16(ARG(1) + 2 * i, (uint8_t)d[i]);
    RET(len);
}

static void k_GetComputerNameW(X86Ctx *ctx)
{
    const char *n = "RUNNER";
    for (uint32_t i = 0; i <= 6; i++) st16(ARG(0) + 2 * i, (uint8_t)n[i]);
    st32(ARG(1), 6);
    RET(1);
}

/* SHELL32 CommandLineToArgvW: split on spaces outside double quotes; one LocalAlloc block
   holding the pointer array followed by the strings, as on Windows. */
static void s_CommandLineToArgvW(X86Ctx *ctx)
{
    uint32_t cmd = ARG(0), pargc = ARG(1);
    uint32_t len = 0;
    while (ld16(cmd + 2 * len)) len++;
    uint32_t args[64], argc = 0, i = 0;
    uint32_t buf = rt_heap_alloc(64 * 4 + 2 * (len + 64), 1), out = buf + 64 * 4;
    while (i < len && argc < 64) {
        while (i < len && ld16(cmd + 2 * i) == ' ') i++;
        if (i >= len) break;
        args[argc++] = out;
        int quoted = 0;
        for (; i < len; i++) {
            uint16_t c = ld16(cmd + 2 * i);
            if (c == '"') { quoted = !quoted; continue; }
            if (c == ' ' && !quoted) break;
            st16(out, c);
            out += 2;
        }
        st16(out, 0);
        out += 2;
    }
    for (uint32_t k = 0; k < argc; k++) st32(buf + 4 * k, args[k]);
    st32(pargc, argc);
    RET(buf);
}

static void w_timeGetTime(X86Ctx *ctx) { RET((uint32_t)(host_ticks_ns() / 1000000)); }

static const HleDef winmm[] = {
    {"winmm.dll", "timeBeginPeriod", k_RetZero, 1},
    {"winmm.dll", "timeEndPeriod", k_RetZero, 1},
    {"winmm.dll", "timeGetTime", w_timeGetTime, 0},
};

static const HleDef shell32[] = {
    {"shell32.dll", "CommandLineToArgvW", s_CommandLineToArgvW, 2},
};

/* ---- resources: walk the loaded module's .rsrc (type -> name -> first language) ---- */
static int rsrc_match(uint32_t root, uint32_t entry_name, uint32_t want, int wide)
{
    if (want < 0x10000) return !(entry_name & 0x80000000u) && entry_name == want;
    char w[128];
    if (wide) wide_to_ascii(want, w, sizeof w);
    else snprintf(w, sizeof w, "%s", rt_str(want));
    if (w[0] == '#') return !(entry_name & 0x80000000u) && entry_name == (uint32_t)atoi(w + 1);
    if (!(entry_name & 0x80000000u)) return 0;
    uint32_t s = root + (entry_name & 0x7FFFFFFFu);
    uint16_t n = ld16(s);
    if (n != strlen(w)) return 0;
    for (uint16_t i = 0; i < n; i++)
        if (toupper(ld16(s + 2 + 2 * i) & 0xFF) != toupper((unsigned char)w[i])) return 0;
    return 1;
}

static uint32_t rsrc_find(uint32_t dir, uint32_t root, uint32_t want, int wide)
{
    uint32_t n = ld16(dir + 12) + ld16(dir + 14);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t e = dir + 16 + 8 * i;
        if (want == 0xFFFFFFFFu || rsrc_match(root, ld32(e), want, wide)) return ld32(e + 4);
    }
    return 0xFFFFFFFFu;
}

static uint32_t find_resource(uint32_t hmod, uint32_t name, uint32_t type, int wide)
{
    RtModule *m = rt_module_at(hmod ? hmod : 0x400000);
    if (!m) return 0;
    uint32_t pe = ld32(m->base + 0x3C), rva = ld32(m->base + pe + 24 + 96 + 2 * 8);
    if (!rva) return 0;
    uint32_t root = m->base + rva;
    uint32_t t = rsrc_find(root, root, type, wide);
    if (t == 0xFFFFFFFFu || !(t & 0x80000000u)) return 0;
    uint32_t nm = rsrc_find(root + (t & 0x7FFFFFFFu), root, name, wide);
    if (nm == 0xFFFFFFFFu || !(nm & 0x80000000u)) return 0;
    uint32_t lang = rsrc_find(root + (nm & 0x7FFFFFFFu), root, 0xFFFFFFFFu, wide);
    if (lang == 0xFFFFFFFFu || (lang & 0x80000000u)) return 0;
    return root + lang; /* HRSRC: the data entry */
}

static void k_FindResourceW(X86Ctx *ctx)
{
    uint32_t r = find_resource(ARG(0), ARG(1), ARG(2), 1);
    if (!r) st32(rt_thread_self()->teb + 0x34, 1814); /* ERROR_RESOURCE_NAME_NOT_FOUND */
    RET(r);
}

static void k_FindResourceA(X86Ctx *ctx)
{
    uint32_t r = find_resource(ARG(0), ARG(1), ARG(2), 0);
    if (!r) st32(rt_thread_self()->teb + 0x34, 1814);
    RET(r);
}

static void k_LoadResource(X86Ctx *ctx)
{
    RtModule *m = rt_module_at(ARG(0) ? ARG(0) : 0x400000);
    RET(m && ARG(1) ? m->base + ld32(ARG(1)) : 0);
}

static void k_LockResource(X86Ctx *ctx) { RET(ARG(0)); }
static void k_SizeofResource(X86Ctx *ctx) { RET(ARG(1) ? ld32(ARG(1) + 4) : 0); }

static void k_WriteConsoleW(X86Ctx *ctx)
{
    char s[2048];
    uint32_t n = ARG(2), i = 0;
    for (; i < n && i < sizeof s - 1; i++) s[i] = (char)ld16(ARG(1) + 2 * i);
    s[i] = 0;
    rt_log("guest console: %s", s);
    if (ARG(3)) st32(ARG(3), n);
    RET(1);
}

static void k_GetConsoleScreenBufferInfo(X86Ctx *ctx)
{
    uint32_t p = ARG(1);
    memset(rt_ptr(p), 0, 22);
    st16(p, 120); st16(p + 2, 3000);           /* buffer size */
    st16(p + 8, 7);                            /* attributes */
    st16(p + 14, 119); st16(p + 16, 49);       /* window */
    st16(p + 18, 120); st16(p + 20, 3000);     /* maximum window size */
    RET(1);
}

static const HleDef kernel32[] = {
    {"kernel32.dll", "SetStdHandle", k_RetTrue, 2},
    {"kernel32.dll", "FindResourceW", k_FindResourceW, 3},
    {"kernel32.dll", "FindResourceA", k_FindResourceA, 3},
    {"kernel32.dll", "LoadResource", k_LoadResource, 2},
    {"kernel32.dll", "LockResource", k_LockResource, 1},
    {"kernel32.dll", "SizeofResource", k_SizeofResource, 2},
    {"kernel32.dll", "FreeResource", k_RetZero, 1},
    {"kernel32.dll", "WriteConsoleW", k_WriteConsoleW, 5},
    {"kernel32.dll", "GetConsoleScreenBufferInfo", k_GetConsoleScreenBufferInfo, 2},
    {"kernel32.dll", "SetConsoleScreenBufferSize", k_RetTrue, 2},
    {"kernel32.dll", "SetConsoleWindowInfo", k_RetTrue, 3},
    {"kernel32.dll", "GetConsoleMode", k_RetZero, 2},
    {"kernel32.dll", "SetCriticalSectionSpinCount", k_SetCriticalSectionSpinCount, 2},
    {"kernel32.dll", "lstrlenA", k_lstrlenA, 1},
    {"kernel32.dll", "lstrlenW", k_lstrlenW, 1},
    {"kernel32.dll", "GetThreadLocale", k_GetThreadLocale, 0},
    {"kernel32.dll", "GlobalAlloc", k_GlobalAlloc, 2},
    {"kernel32.dll", "GlobalFree", k_GlobalFree, 1},
    {"kernel32.dll", "GlobalLock", k_GlobalLock, 1},
    {"kernel32.dll", "GlobalUnlock", k_GlobalUnlock, 1},
    {"kernel32.dll", "GlobalSize", k_GlobalSize, 1},
    {"kernel32.dll", "LocalAlloc", k_GlobalAlloc, 2},
    {"kernel32.dll", "LocalFree", k_GlobalFree, 1},
    {"kernel32.dll", "GlobalMemoryStatus", k_GlobalMemoryStatus, 1},
    {"kernel32.dll", "GetLocalTime", k_GetLocalTime, 1},
    {"kernel32.dll", "GetSystemTime", k_GetLocalTime, 1},
    {"kernel32.dll", "FileTimeToSystemTime", k_FileTimeToSystemTime, 2},
    {"kernel32.dll", "SystemTimeToFileTime", k_SystemTimeToFileTime, 2},
    {"kernel32.dll", "FileTimeToLocalFileTime", k_FileTimeCopy, 2},
    {"kernel32.dll", "LocalFileTimeToFileTime", k_FileTimeCopy, 2},
    {"kernel32.dll", "GetProcessAffinityMask", k_GetProcessAffinityMask, 3},
    {"kernel32.dll", "SetThreadAffinityMask", k_SetThreadAffinityMask, 2},
    {"kernel32.dll", "SetProcessAffinityMask", k_SetProcessAffinityMask, 2},
    {"kernel32.dll", "SetThreadPriority", k_SetThreadPriority, 2},
    {"kernel32.dll", "SetThreadIdealProcessor", k_SetThreadIdealProcessor, 2},
    {"kernel32.dll", "OutputDebugStringW", k_OutputDebugStringW, 1},
    {"kernel32.dll", "GetCurrentDirectoryA", k_GetCurrentDirectoryA, 2},
    {"kernel32.dll", "GetCurrentDirectoryW", k_GetCurrentDirectoryW, 2},
    {"kernel32.dll", "GetTempPathW", k_GetTempPathW, 2},
    {"kernel32.dll", "GetComputerNameW", k_GetComputerNameW, 2},
    {"kernel32.dll", "SetCurrentDirectoryW", k_RetTrue, 1},
    {"kernel32.dll", "SetCurrentDirectoryA", k_RetTrue, 1},
    {"kernel32.dll", "AllocConsole", k_RetZero, 0},
    {"kernel32.dll", "FreeConsole", k_RetTrue, 0},
    {"kernel32.dll", "GetConsoleWindow", k_RetZero, 0},
    {"kernel32.dll", "SetConsoleTitleW", k_RetTrue, 1},
    {"kernel32.dll", "SetConsoleTextAttribute", k_RetTrue, 2},
    {"kernel32.dll", "GetVersion", k_GetVersion, 0},
    {"kernel32.dll", "GetVersionExA", k_GetVersionExA, 1},
    {"kernel32.dll", "GetVersionExW", k_GetVersionExW, 1},
    {"kernel32.dll", "GetProcessHeap", k_GetProcessHeap, 0},
    {"kernel32.dll", "HeapCreate", k_HeapCreate, 3},
    {"kernel32.dll", "HeapDestroy", k_HeapDestroy, 1},
    {"kernel32.dll", "HeapAlloc", k_HeapAlloc, 3},
    {"kernel32.dll", "HeapFree", k_HeapFree, 3},
    {"kernel32.dll", "HeapReAlloc", k_HeapReAlloc, 4},
    {"kernel32.dll", "HeapSize", k_HeapSize, 3},
    {"kernel32.dll", "HeapValidate", k_HeapValidate, 3},
    {"kernel32.dll", "HeapCompact", k_HeapCompact, 2},
    {"kernel32.dll", "HeapSetInformation", k_HeapSetInformation, 4},
    {"kernel32.dll", "VirtualAlloc", k_VirtualAlloc, 4},
    {"kernel32.dll", "VirtualFree", k_VirtualFree, 3},
    {"kernel32.dll", "VirtualQuery", k_VirtualQuery, 3},
    {"kernel32.dll", "VirtualProtect", k_VirtualProtect, 4},
    {"kernel32.dll", "TlsAlloc", k_TlsAlloc, 0},
    {"kernel32.dll", "TlsFree", k_TlsFree, 1},
    {"kernel32.dll", "TlsGetValue", k_TlsGetValue, 1},
    {"kernel32.dll", "TlsSetValue", k_TlsSetValue, 2},
    {"kernel32.dll", "GetLastError", k_GetLastError, 0},
    {"kernel32.dll", "SetLastError", k_SetLastError, 1},
    {"kernel32.dll", "GetCurrentThreadId", k_GetCurrentThreadId, 0},
    {"kernel32.dll", "GetCurrentProcessId", k_GetCurrentProcessId, 0},
    {"kernel32.dll", "GetCurrentThread", k_GetCurrentThread, 0},
    {"kernel32.dll", "GetCurrentProcess", k_GetCurrentProcess, 0},
    {"kernel32.dll", "InitializeCriticalSection", k_InitializeCriticalSection, 1},
    {"kernel32.dll", "InitializeCriticalSectionAndSpinCount", k_InitializeCriticalSectionAndSpinCount, 2},
    {"kernel32.dll", "DeleteCriticalSection", k_DeleteCriticalSection, 1},
    {"kernel32.dll", "EnterCriticalSection", k_EnterCriticalSection, 1},
    {"kernel32.dll", "LeaveCriticalSection", k_LeaveCriticalSection, 1},
    {"kernel32.dll", "TryEnterCriticalSection", k_TryEnterCriticalSection, 1},
    {"kernel32.dll", "InterlockedIncrement", k_InterlockedIncrement, 1},
    {"kernel32.dll", "InterlockedDecrement", k_InterlockedDecrement, 1},
    {"kernel32.dll", "InterlockedExchange", k_InterlockedExchange, 2},
    {"kernel32.dll", "InterlockedExchangeAdd", k_InterlockedExchangeAdd, 2},
    {"kernel32.dll", "InterlockedCompareExchange", k_InterlockedCompareExchange, 3},
    {"kernel32.dll", "GetModuleHandleA", k_GetModuleHandleA, 1},
    {"kernel32.dll", "GetModuleHandleW", k_GetModuleHandleW, 1},
    {"kernel32.dll", "LoadLibraryA", k_LoadLibraryA, 1},
    {"kernel32.dll", "LoadLibraryW", k_LoadLibraryW, 1},
    {"kernel32.dll", "LoadLibraryExA", k_LoadLibraryExA, 3},
    {"kernel32.dll", "FreeLibrary", k_FreeLibrary, 1},
    {"kernel32.dll", "DisableThreadLibraryCalls", k_DisableThreadLibraryCalls, 1},
    {"kernel32.dll", "GetProcAddress", k_GetProcAddress, 2},
    {"kernel32.dll", "GetModuleFileNameA", k_GetModuleFileNameA, 3},
    {"kernel32.dll", "GetModuleFileNameW", k_GetModuleFileNameW, 3},
    {"kernel32.dll", "GetCommandLineA", k_GetCommandLineA, 0},
    {"kernel32.dll", "GetCommandLineW", k_GetCommandLineW, 0},
    {"kernel32.dll", "GetEnvironmentStrings", k_GetEnvironmentStrings, 0},
    {"kernel32.dll", "GetEnvironmentStringsA", k_GetEnvironmentStrings, 0},
    {"kernel32.dll", "GetEnvironmentStringsW", k_GetEnvironmentStringsW, 0},
    {"kernel32.dll", "FreeEnvironmentStringsA", k_FreeEnvironmentStrings, 1},
    {"kernel32.dll", "FreeEnvironmentStringsW", k_FreeEnvironmentStrings, 1},
    {"kernel32.dll", "GetEnvironmentVariableA", k_GetEnvironmentVariableA, 3},
    {"kernel32.dll", "GetStartupInfoA", k_GetStartupInfo, 1},
    {"kernel32.dll", "GetStartupInfoW", k_GetStartupInfo, 1},
    {"kernel32.dll", "GetStdHandle", k_GetStdHandle, 1},
    {"kernel32.dll", "GetFileType", k_GetFileType, 1},
    {"kernel32.dll", "SetHandleCount", k_SetHandleCount, 1},
    {"kernel32.dll", "GetACP", k_GetACP, 0},
    {"kernel32.dll", "GetOEMCP", k_GetOEMCP, 0},
    {"kernel32.dll", "IsValidCodePage", k_IsValidCodePage, 1},
    {"kernel32.dll", "GetCPInfo", k_GetCPInfo, 2},
    {"kernel32.dll", "MultiByteToWideChar", k_MultiByteToWideChar, 6},
    {"kernel32.dll", "WideCharToMultiByte", k_WideCharToMultiByte, 8},
    {"kernel32.dll", "GetStringTypeA", k_GetStringTypeA, 5},
    {"kernel32.dll", "GetStringTypeW", k_GetStringTypeW, 4},
    {"kernel32.dll", "LCMapStringA", k_LCMapStringA, 6},
    {"kernel32.dll", "LCMapStringW", k_LCMapStringW, 6},
    {"kernel32.dll", "GetLocaleInfoA", k_GetLocaleInfoA, 4},
    {"kernel32.dll", "GetUserDefaultLCID", k_GetUserDefaultLCID, 0},
    {"kernel32.dll", "QueryPerformanceFrequency", k_QueryPerformanceFrequency, 1},
    {"kernel32.dll", "QueryPerformanceCounter", k_QueryPerformanceCounter, 1},
    {"kernel32.dll", "GetTickCount", k_GetTickCount, 0},
    {"kernel32.dll", "GetSystemTimeAsFileTime", k_GetSystemTimeAsFileTime, 1},
    {"kernel32.dll", "Sleep", k_Sleep, 1},
    {"kernel32.dll", "GetTimeZoneInformation", k_GetTimeZoneInformation, 1},
    {"kernel32.dll", "GetSystemInfo", k_GetSystemInfo, 1},
    {"kernel32.dll", "IsProcessorFeaturePresent", k_IsProcessorFeaturePresent, 1},
    {"kernel32.dll", "IsDebuggerPresent", k_IsDebuggerPresent, 0},
    {"kernel32.dll", "SetUnhandledExceptionFilter", k_SetUnhandledExceptionFilter, 1},
    {"kernel32.dll", "UnhandledExceptionFilter", k_UnhandledExceptionFilter, 1},
    {"kernel32.dll", "SetConsoleCtrlHandler", k_SetConsoleCtrlHandler, 2},
    {"kernel32.dll", "EncodePointer", k_EncodePointer, 1},
    {"kernel32.dll", "DecodePointer", k_EncodePointer, 1},
    {"kernel32.dll", "SetErrorMode", k_SetErrorMode, 1},
    {"kernel32.dll", "OutputDebugStringA", k_OutputDebugStringA, 1},
    {"kernel32.dll", "ExitProcess", k_ExitProcess, 1},
    {"kernel32.dll", "TerminateProcess", k_TerminateProcess, 2},
    {"kernel32.dll", "RaiseException", k_RaiseException, 4}, {"kernel32.dll", "RtlUnwind", k_RtlUnwind, 4},
};

void rt_kernel32_register(void)
{
    rt_hle_register(kernel32, sizeof kernel32 / sizeof *kernel32);
    rt_hle_register(shell32, sizeof shell32 / sizeof *shell32);
    rt_hle_register(winmm, sizeof winmm / sizeof *winmm);
}

/* Expose the virtual profile consistently through the CRT environment and APIs.
 * Every profile path remains inside this run's private filesystem overlay. */
static const char*oa_env_value(const char*name){size_t n=strlen(name);for(const char*p=env_block;*p;p+=strlen(p)+1)if(!_strnicmp(p,name,n)&&p[n]=='=')return p+n+1;return NULL;}
static void oa_env_a(X86Ctx*ctx){const char*v=oa_env_value(rt_str(ARG(0)));if(!v){set_last_error(203);RET(0);return;}uint32_t n=strlen(v);if(ARG(2)<=n||!ARG(1)){RET(n+1);return;}memcpy(rt_ptr(ARG(1)),v,n+1);RET(n);}
static void oa_env_w(X86Ctx*ctx){char name[260];wide_to_ascii(ARG(0),name,sizeof name);const char*v=oa_env_value(name);if(!v){set_last_error(203);RET(0);return;}uint32_t n=strlen(v);if(ARG(2)<=n||!ARG(1)){RET(n+1);return;}for(uint32_t i=0;i<=n;i++)st16(ARG(1)+2*i,(uint8_t)v[i]);RET(n);}
static const HleDef oa_env_defs[]={{"kernel32.dll","GetEnvironmentVariableA",oa_env_a,3},{"kernel32.dll","GetEnvironmentVariableW",oa_env_w,3}};
void oa_environment_register(void){rt_hle_register(oa_env_defs,2);}
