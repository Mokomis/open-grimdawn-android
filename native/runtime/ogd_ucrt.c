/* Grim Dawn MSVC 14 (UCRT / VCRUNTIME140 / MSVCP140) and Win32 gap HLEs. */
#include "rt.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wctype.h>

#define A(i) rt_arg(ctx, (i))
#define RET(v) (ctx->eax = (uint32_t)(v))
#define RET64(v) do { \
    uint64_t r64_ = (uint64_t)(v); \
    ctx->eax = (uint32_t)r64_; \
    ctx->edx = (uint32_t)(r64_ >> 32); \
} while (0)

static uint32_t u_guest_cstr(const char *s)
{
    if (!s) return 0;
    size_t n = strlen(s) + 1;
    uint32_t p = rt_heap_alloc((uint32_t)n, 0);
    if (p) memcpy(rt_ptr(p), s, n);
    return p;
}

static size_t u_wstr_len(uint32_t ws)
{
    if (!ws) return 0;
    size_t n = 0;
    while (ld16(ws + (uint32_t)(n * 2)) != 0) n++;
    return n;
}

static void u_wstr_to_utf8(uint32_t ws, char *out, size_t cap)
{
    if (!cap) return;
    if (!ws) { out[0] = '\0'; return; }
    size_t i = 0;
    while (i + 1 < cap) {
        uint16_t ch = ld16(ws + (uint32_t)(i * 2));
        if (!ch) break;
        out[i++] = (char)(ch & 0xFFu);
    }
    out[i] = '\0';
}

static void u_utf8_to_wstr(const char *s, uint32_t ws, size_t max_chars)
{
    if (!ws || !max_chars) return;
    size_t i = 0;
    if (s) {
        while (s[i] && i + 1 < max_chars) {
            st16(ws + (uint32_t)(i * 2), (uint8_t)s[i]);
            i++;
        }
    }
    st16(ws + (uint32_t)(i * 2), 0);
}

static void u_norm_path(const char *in, char *out, size_t cap)
{
    if (!cap) return;
    if (!in || !*in) { out[0] = '\0'; return; }
    const char *s = in;
    if ((s[0] == 'C' || s[0] == 'c') && s[1] == ':') s += 2;
    while (*s == '\\' || *s == '/') s++;
    if (strncasecmp(s, "GrimDawn\\", 9) == 0 || strncasecmp(s, "GrimDawn/", 9) == 0)
        s += 9;
    const char *root = getenv("OGD_GAME_ROOT");
    size_t pos = 0;
    if (root && *root) {
        int n = snprintf(out, cap, "%s/", root);
        pos = n > 0 && (size_t)n < cap ? (size_t)n : cap - 1;
    }
    for (; *s && pos + 1 < cap; s++)
        out[pos++] = (*s == '\\') ? '/' : *s;
    out[pos] = '\0';
}

/* ---- api-ms-win-crt-heap ---- */
static int u_new_mode;
static void u_malloc(X86Ctx *ctx) { RET(rt_heap_alloc(A(0) ? A(0) : 1u, 0)); }
static void u_free(X86Ctx *ctx) { rt_heap_free(A(0)); }
static void u_calloc(X86Ctx *ctx)
{
    uint64_t tot = (uint64_t)A(0) * (uint64_t)A(1);
    uint32_t sz = tot > 0xFFFFFFFFull ? 0 : (uint32_t)tot;
    uint32_t p = rt_heap_alloc(sz ? sz : 1u, 0);
    if (p && sz) memset(rt_ptr(p), 0, sz);
    RET(p);
}
static void u_realloc(X86Ctx *ctx) { RET(rt_heap_realloc(A(0), A(1), 0)); }
static void u_callnewh(X86Ctx *ctx) { (void)ctx; RET(0); }
static void u_set_new_mode(X86Ctx *ctx)
{
    int old = u_new_mode;
    u_new_mode = (int)A(0);
    RET(old);
}

/* ---- api-ms-win-crt-environment & locale ---- */
static void u_getenv(X86Ctx *ctx)
{
    const char *k = rt_str(A(0));
    const char *v = k ? getenv(k) : NULL;
    RET(v ? u_guest_cstr(v) : 0);
}
static void u_configthreadlocale(X86Ctx *ctx) { (void)ctx; RET(0); }
static void u_create_locale(X86Ctx *ctx) { (void)ctx; RET(0); }
static void u_setlocale(X86Ctx *ctx)
{
    static uint32_t loc_c;
    (void)ctx;
    if (!loc_c) loc_c = u_guest_cstr("C");
    RET(loc_c);
}

/* ---- api-ms-win-crt-runtime ---- */
static uint32_t g_errno_guest, g_argc_guest, g_argv_guest, g_cmdline_guest;
static uint32_t g_commode_guest, g_fmode_guest;

static void u_p___argc(X86Ctx *ctx)
{
    (void)ctx;
    if (!g_argc_guest) {
        g_argc_guest = rt_heap_alloc(4, 1);
        st32(g_argc_guest, 1);
    }
    RET(g_argc_guest);
}

static void u_p___argv(X86Ctx *ctx)
{
    (void)ctx;
    if (!g_argv_guest) {
        uint32_t s = u_guest_cstr("C:\\GrimDawn\\Grim Dawn.exe");
        uint32_t arr = rt_heap_alloc(8, 1);
        st32(arr + 0, s);
        st32(arr + 4, 0);
        g_argv_guest = rt_heap_alloc(4, 1);
        st32(g_argv_guest, arr);
    }
    RET(g_argv_guest);
}

static void u_get_narrow_winmain_command_line(X86Ctx *ctx)
{
    (void)ctx;
    if (!g_cmdline_guest) g_cmdline_guest = u_guest_cstr("");
    RET(g_cmdline_guest);
}

static void u_errno(X86Ctx *ctx)
{
    (void)ctx;
    if (!g_errno_guest) g_errno_guest = rt_heap_alloc(4, 1);
    RET(g_errno_guest);
}

static void u_controlfp_s(X86Ctx *ctx)
{
    uint32_t cur = A(0);
    if (cur) st32(cur, 0x0008001Fu);
    RET(0);
}

static void u_initterm(X86Ctx *ctx)
{
    uint32_t b = A(0), e = A(1);
    if (e < b || e - b > (4u << 20) || (b & 3u) || (e & 3u))
        rt_fatal("_initterm range invalid: %#x..%#x", b, e);
    for (uint32_t p = b; p < e; p += 4) {
        uint32_t fn = ld32(p);
        if (fn) {
            X86Ctx saved = *ctx;
            rt_call(ctx, fn, 0, NULL);
            *ctx = saved;
        }
    }
}

static void u_initterm_e(X86Ctx *ctx)
{
    uint32_t b = A(0), e = A(1);
    if (e < b || e - b > (4u << 20) || (b & 3u) || (e & 3u))
        rt_fatal("_initterm_e range invalid: %#x..%#x", b, e);
    for (uint32_t p = b; p < e; p += 4) {
        uint32_t fn = ld32(p);
        if (fn) {
            X86Ctx saved = *ctx;
            uint32_t rc = rt_call(ctx, fn, 0, NULL);
            *ctx = saved;
            if (rc != 0) {
                RET(rc);
                return;
            }
        }
    }
    RET(0);
}

static uint32_t atexit_fns[1024];
static uint32_t atexit_count;

static void u_initialize_onexit_table(X86Ctx *ctx)
{
    uint32_t tbl = A(0);
    if (tbl) {
        st32(tbl + 0, 0);
        st32(tbl + 4, 0);
        st32(tbl + 8, 0);
    }
    RET(0);
}

static void u_register_onexit_function(X86Ctx *ctx)
{
    uint32_t fn = A(1);
    if (fn && atexit_count < 1024) atexit_fns[atexit_count++] = fn;
    RET(0);
}

static void u_crt_atexit(X86Ctx *ctx)
{
    uint32_t fn = A(0);
    if (fn && atexit_count < 1024) atexit_fns[atexit_count++] = fn;
    RET(0);
}

static void u_ret_zero(X86Ctx *ctx) { (void)ctx; RET(0); }

static void u_exit_guest(X86Ctx *ctx)
{
    uint32_t code = A(0);
    rt_log("guest CRT exit(%u)", code);
    exit((int)code);
}

static void u_strerror(X86Ctx *ctx)
{
    RET(u_guest_cstr(strerror((int)A(0))));
}

static void u_perror(X86Ctx *ctx)
{
    const char *s = rt_str(A(0));
    rt_log("guest perror: %s", s ? s : "(null)");
}

static void u_system(X86Ctx *ctx)
{
    rt_log("guest system(\"%s\") -> -1", A(0) ? rt_str(A(0)) : "");
    RET((uint32_t)-1);
}

static void u_terminate(X86Ctx *ctx)
{
    (void)ctx;
    rt_fatal("guest CRT terminate() called");
}

static void u_invalid_param_noinfo(X86Ctx *ctx)
{
    (void)ctx;
    rt_log("guest CRT _invalid_parameter_noinfo()");
}

static void u_invalid_param(X86Ctx *ctx)
{
    (void)ctx;
    rt_fatal("guest CRT _invalid_parameter_noinfo_noreturn() called");
}

/* ---- api-ms-win-crt-convert ---- */
static void u_atoi(X86Ctx *ctx) { const char *s = rt_str(A(0)); RET((uint32_t)(s ? atoi(s) : 0)); }
static void u_atof(X86Ctx *ctx) { const char *s = rt_str(A(0)); x87_push(ctx, s ? atof(s) : 0.0); }
static void u_wtoi(X86Ctx *ctx)
{
    char b[128];
    u_wstr_to_utf8(A(0), b, sizeof(b));
    RET((uint32_t)atoi(b));
}
static void u_wtof(X86Ctx *ctx)
{
    char b[128];
    u_wstr_to_utf8(A(0), b, sizeof(b));
    x87_push(ctx, atof(b));
}
static void u_strtol(X86Ctx *ctx)
{
    uint32_t sg = A(0), eg = A(1);
    const char *s = rt_str(sg);
    char *end = NULL;
    long v = s ? strtol(s, &end, (int)A(2)) : 0;
    if (eg) st32(eg, (s && end) ? sg + (uint32_t)(end - s) : sg);
    RET((uint32_t)(int32_t)v);
}
static void u_strtod(X86Ctx *ctx)
{
    uint32_t sg = A(0), eg = A(1);
    const char *s = rt_str(sg);
    char *end = NULL;
    double v = s ? strtod(s, &end) : 0.0;
    if (eg) st32(eg, (s && end) ? sg + (uint32_t)(end - s) : sg);
    x87_push(ctx, v);
}
static void u_strtoul(X86Ctx *ctx)
{
    uint32_t sg = A(0), eg = A(1);
    const char *s = rt_str(sg);
    char *end = NULL;
    unsigned long v = s ? strtoul(s, &end, (int)A(2)) : 0;
    if (eg) st32(eg, (s && end) ? sg + (uint32_t)(end - s) : sg);
    RET((uint32_t)v);
}
static void u_strtoui64(X86Ctx *ctx)
{
    uint32_t sg = A(0), eg = A(1);
    const char *s = rt_str(sg);
    char *end = NULL;
    unsigned long long v = s ? strtoull(s, &end, (int)A(2)) : 0;
    if (eg) st32(eg, (s && end) ? sg + (uint32_t)(end - s) : sg);
    RET64(v);
}

static void fmt_int_radix(int32_t val, int radix, char *out, size_t cap)
{
    if (radix == 10) {
        snprintf(out, cap, "%d", val);
    } else if (radix >= 2 && radix <= 36) {
        uint32_t u = (uint32_t)val;
        char rev[40];
        int p = 0;
        do {
            uint32_t d = u % (uint32_t)radix;
            rev[p++] = (char)(d < 10 ? '0' + d : 'a' + (d - 10));
            u /= (uint32_t)radix;
        } while (u && p < 39);
        size_t j = 0;
        while (p > 0 && j + 1 < cap) out[j++] = rev[--p];
        out[j] = '\0';
    } else if (cap) {
        out[0] = '\0';
    }
}

static void u_itoa(X86Ctx *ctx)
{
    char tmp[64];
    fmt_int_radix((int32_t)A(0), (int)A(2), tmp, sizeof(tmp));
    if (A(1)) strcpy((char *)rt_ptr(A(1)), tmp);
    RET(A(1));
}
static void u_itoa_s(X86Ctx *ctx)
{
    char tmp[64];
    uint32_t buf = A(1), sz = A(2);
    fmt_int_radix((int32_t)A(0), (int)A(3), tmp, sizeof(tmp));
    if (!buf || !sz) { RET(22); return; }
    snprintf((char *)rt_ptr(buf), sz, "%s", tmp);
    RET(0);
}
static void u_itow(X86Ctx *ctx)
{
    char tmp[64];
    fmt_int_radix((int32_t)A(0), (int)A(2), tmp, sizeof(tmp));
    u_utf8_to_wstr(tmp, A(1), 64);
    RET(A(1));
}
static void u_itow_s(X86Ctx *ctx)
{
    char tmp[64];
    uint32_t buf = A(1), sz = A(2);
    fmt_int_radix((int32_t)A(0), (int)A(3), tmp, sizeof(tmp));
    if (!buf || !sz) { RET(22); return; }
    u_utf8_to_wstr(tmp, buf, sz);
    RET(0);
}
static void u_gcvt_s(X86Ctx *ctx)
{
    uint32_t buf = A(0), sz = A(1);
    double v = ldd(ctx->esp + 12); /* double after buf(4)+sz(4) -> A(2..3) */
    int digits = (int)A(4);
    if (!buf || !sz) { RET(22); return; }
    snprintf((char *)rt_ptr(buf), sz, "%.*g", digits > 0 ? digits : 6, v);
    RET(0);
}
static void u_mbstowcs(X86Ctx *ctx)
{
    uint32_t dst = A(0), n = A(2);
    const char *src = rt_str(A(1));
    if (!src) { RET((uint32_t)-1); return; }
    size_t len = strlen(src);
    if (!dst) { RET((uint32_t)len); return; }
    size_t i = 0;
    for (; i < n && src[i]; i++) st16(dst + (uint32_t)(i * 2), (uint8_t)src[i]);
    if (i < n) st16(dst + (uint32_t)(i * 2), 0);
    RET((uint32_t)i);
}
static void u_wcstombs(X86Ctx *ctx)
{
    uint32_t dst = A(0), src = A(1), n = A(2);
    if (!src) { RET((uint32_t)-1); return; }
    size_t len = u_wstr_len(src);
    if (!dst) { RET((uint32_t)len); return; }
    size_t i = 0;
    for (; i < n; i++) {
        uint16_t ch = ld16(src + (uint32_t)(i * 2));
        if (!ch) break;
        st8(dst + (uint32_t)i, (uint8_t)(ch & 0xFFu));
    }
    if (i < n) st8(dst + (uint32_t)i, 0);
    RET((uint32_t)i);
}

/* ---- api-ms-win-crt-string ---- */
static void u_strlen(X86Ctx *ctx) { const char *s = rt_str(A(0)); RET(s ? (uint32_t)strlen(s) : 0); }
static void u_strncmp(X86Ctx *ctx) { RET((uint32_t)strncmp(rt_str(A(0)), rt_str(A(1)), A(2))); }
static void u_strncpy(X86Ctx *ctx)
{
    strncpy((char *)rt_ptr(A(0)), rt_str(A(1)), A(2));
    RET(A(0));
}
static void u_strncat(X86Ctx *ctx)
{
    strncat((char *)rt_ptr(A(0)), rt_str(A(1)), A(2));
    RET(A(0));
}
static void u_strcpy_s(X86Ctx *ctx)
{
    uint32_t dst = A(0), sz = A(1), srcg = A(2);
    if (!dst || !sz || !srcg) { RET(22); return; }
    snprintf((char *)rt_ptr(dst), sz, "%s", rt_str(srcg));
    RET(0);
}
static void u_strncpy_s(X86Ctx *ctx)
{
    uint32_t dst = A(0), sz = A(1), srcg = A(2), n = A(3);
    if (!dst || !sz || !srcg) { RET(22); return; }
    const char *src = rt_str(srcg);
    size_t slen = strlen(src);
    size_t copy = (n == 0xFFFFFFFFu) ? slen : (slen < n ? slen : n);
    if (copy >= sz) copy = sz - 1;
    memcpy(rt_ptr(dst), src, copy);
    st8(dst + (uint32_t)copy, 0);
    RET(0);
}
static void u_strcat_s(X86Ctx *ctx)
{
    uint32_t dst = A(0), sz = A(1), srcg = A(2);
    if (!dst || !sz || !srcg) { RET(22); return; }
    char *d = (char *)rt_ptr(dst);
    size_t cur = strnlen(d, sz);
    snprintf(d + cur, sz - cur, "%s", rt_str(srcg));
    RET(0);
}
static void u_strpbrk(X86Ctx *ctx)
{
    uint32_t sg = A(0);
    const char *s = rt_str(sg), *acc = rt_str(A(1));
    const char *p = (s && acc) ? strpbrk(s, acc) : NULL;
    RET(p ? sg + (uint32_t)(p - s) : 0);
}
static void u_strdup(X86Ctx *ctx) { RET(u_guest_cstr(rt_str(A(0)))); }
static void u_stricmp(X86Ctx *ctx) { RET((uint32_t)strcasecmp(rt_str(A(0)), rt_str(A(1)))); }
static void u_strnicmp(X86Ctx *ctx) { RET((uint32_t)strncasecmp(rt_str(A(0)), rt_str(A(1)), A(2))); }
static void u_memicmp(X86Ctx *ctx)
{
    const uint8_t *a = rt_ptr(A(0)), *b = rt_ptr(A(1));
    uint32_t n = A(2);
    for (uint32_t i = 0; i < n; i++) {
        int ca = tolower(a[i]), cb = tolower(b[i]);
        if (ca != cb) { RET((uint32_t)(ca - cb)); return; }
    }
    RET(0);
}
static void u_wcsdup(X86Ctx *ctx)
{
    uint32_t src = A(0);
    if (!src) { RET(0); return; }
    size_t len = u_wstr_len(src) + 1;
    uint32_t dst = rt_heap_alloc((uint32_t)(len * 2), 0);
    if (dst) memcpy(rt_ptr(dst), rt_ptr(src), len * 2);
    RET(dst);
}
static void u_wcsicmp(X86Ctx *ctx)
{
    uint32_t a = A(0), b = A(1);
    for (size_t i = 0;; i++) {
        wint_t ca = towlower((wint_t)ld16(a + (uint32_t)(i * 2)));
        wint_t cb = towlower((wint_t)ld16(b + (uint32_t)(i * 2)));
        if (ca != cb || !ca) { RET((uint32_t)(ca - cb)); return; }
    }
}
static void u_wcsnicmp(X86Ctx *ctx)
{
    uint32_t a = A(0), b = A(1), n = A(2);
    for (uint32_t i = 0; i < n; i++) {
        wint_t ca = towlower((wint_t)ld16(a + i * 2));
        wint_t cb = towlower((wint_t)ld16(b + i * 2));
        if (ca != cb || !ca) { RET((uint32_t)(ca - cb)); return; }
    }
    RET(0);
}
static void u_wcscpy_s(X86Ctx *ctx)
{
    uint32_t dst = A(0), sz = A(1), src = A(2);
    if (!dst || !sz || !src) { RET(22); return; }
    uint32_t i = 0;
    for (; i + 1 < sz; i++) {
        uint16_t ch = ld16(src + i * 2);
        st16(dst + i * 2, ch);
        if (!ch) { RET(0); return; }
    }
    st16(dst + i * 2, 0);
    RET(0);
}
static void u_isalpha(X86Ctx *ctx) { RET((uint32_t)isalpha((unsigned char)A(0))); }
static void u_isdigit(X86Ctx *ctx) { RET((uint32_t)isdigit((unsigned char)A(0))); }
static void u_ispunct(X86Ctx *ctx) { RET((uint32_t)ispunct((unsigned char)A(0))); }
static void u_isspace(X86Ctx *ctx) { RET((uint32_t)isspace((unsigned char)A(0))); }
static void u_isxdigit(X86Ctx *ctx) { RET((uint32_t)isxdigit((unsigned char)A(0))); }
static void u_tolower(X86Ctx *ctx) { RET((uint32_t)tolower((unsigned char)A(0))); }
static void u_toupper(X86Ctx *ctx) { RET((uint32_t)toupper((unsigned char)A(0))); }
static void u_iswalpha(X86Ctx *ctx) { RET((uint32_t)iswalpha((wint_t)A(0))); }
static void u_iswblank(X86Ctx *ctx) { RET((uint32_t)iswblank((wint_t)A(0))); }
static void u_iswdigit(X86Ctx *ctx) { RET((uint32_t)iswdigit((wint_t)A(0))); }
static void u_iswpunct(X86Ctx *ctx) { RET((uint32_t)iswpunct((wint_t)A(0))); }
static void u_towlower(X86Ctx *ctx) { RET((uint32_t)towlower((wint_t)A(0))); }
static void u_towupper(X86Ctx *ctx) { RET((uint32_t)towupper((wint_t)A(0))); }

/* ---- api-ms-win-crt-math ---- */
static void u_libm_sse2_cosf(X86Ctx *ctx) { ctx->xmm[0].f[0] = cosf(ctx->xmm[0].f[0]); }
static void u_libm_sse2_sinf(X86Ctx *ctx) { ctx->xmm[0].f[0] = sinf(ctx->xmm[0].f[0]); }
static void u_libm_sse2_tanf(X86Ctx *ctx) { ctx->xmm[0].f[0] = tanf(ctx->xmm[0].f[0]); }
static void u_libm_sse2_acosf(X86Ctx *ctx) { ctx->xmm[0].f[0] = acosf(ctx->xmm[0].f[0]); }
static void u_libm_sse2_asinf(X86Ctx *ctx) { ctx->xmm[0].f[0] = asinf(ctx->xmm[0].f[0]); }
static void u_libm_sse2_log10f(X86Ctx *ctx) { ctx->xmm[0].f[0] = log10f(ctx->xmm[0].f[0]); }
static void u_libm_sse2_powf(X86Ctx *ctx) { ctx->xmm[0].f[0] = powf(ctx->xmm[0].f[0], ctx->xmm[1].f[0]); }
static void u_libm_sse2_log(X86Ctx *ctx) { ctx->xmm[0].d[0] = log(ctx->xmm[0].d[0]); }
static void u_libm_sse2_atan_p(X86Ctx *ctx) { ctx->xmm[0].d[0] = atan(ctx->xmm[0].d[0]); }
static void u_libm_sse2_cos_p(X86Ctx *ctx) { ctx->xmm[0].d[0] = cos(ctx->xmm[0].d[0]); }
static void u_libm_sse2_exp_p(X86Ctx *ctx) { ctx->xmm[0].d[0] = exp(ctx->xmm[0].d[0]); }
static void u_libm_sse2_log_p(X86Ctx *ctx) { ctx->xmm[0].d[0] = log(ctx->xmm[0].d[0]); }
static void u_libm_sse2_log10_p(X86Ctx *ctx) { ctx->xmm[0].d[0] = log10(ctx->xmm[0].d[0]); }
static void u_libm_sse2_pow_p(X86Ctx *ctx) { ctx->xmm[0].d[0] = pow(ctx->xmm[0].d[0], ctx->xmm[1].d[0]); }
static void u_libm_sse2_sin_p(X86Ctx *ctx) { ctx->xmm[0].d[0] = sin(ctx->xmm[0].d[0]); }
static void u_libm_sse2_sqrt_p(X86Ctx *ctx) { ctx->xmm[0].d[0] = sqrt(ctx->xmm[0].d[0]); }

static void u_ceil(X86Ctx *ctx) { x87_push(ctx, ceil(ldd(ctx->esp + 4))); }
static void u_floor(X86Ctx *ctx) { x87_push(ctx, floor(ldd(ctx->esp + 4))); }
static void u_cosh(X86Ctx *ctx) { x87_push(ctx, cosh(ldd(ctx->esp + 4))); }
static void u_sinh(X86Ctx *ctx) { x87_push(ctx, sinh(ldd(ctx->esp + 4))); }
static void u_tanh(X86Ctx *ctx) { x87_push(ctx, tanh(ldd(ctx->esp + 4))); }
static void u_ldexp(X86Ctx *ctx) { x87_push(ctx, ldexp(ldd(ctx->esp + 4), (int)A(2))); }
static void u_truncf(X86Ctx *ctx) { x87_push(ctx, (double)truncf(ldf(ctx->esp + 4))); }
static void u_finite(X86Ctx *ctx)
{
    uint64_t bits = lds64(ctx->esp + 4);
    RET(((bits & 0x7FF0000000000000ULL) != 0x7FF0000000000000ULL) ? 1u : 0u);
}

static void u_CIcosh(X86Ctx *ctx) { ST(0) = cosh(ST(0)); }
static void u_CIsinh(X86Ctx *ctx) { ST(0) = sinh(ST(0)); }
static void u_CItanh(X86Ctx *ctx) { ST(0) = tanh(ST(0)); }
static void u_CIpow(X86Ctx *ctx)
{
    double b = ST(1), e = ST(0);
    x87_pop(ctx);
    ST(0) = pow(b, e);
}
static void u_CIfmod(X86Ctx *ctx)
{
    double a = ST(1), b = ST(0);
    x87_pop(ctx);
    ST(0) = fmod(a, b);
}

/* ---- api-ms-win-crt-stdio & filesystem ---- */
#define OGD_MAX_FILES 1024
#define OGD_FILE_STRIDE 64u
static pthread_mutex_t u_files_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *u_files[OGD_MAX_FILES];
static uint32_t u_file_table_guest;

static void u_ensure_files_locked(void)
{
    if (u_file_table_guest) return;
    u_file_table_guest = rt_heap_alloc(OGD_MAX_FILES * OGD_FILE_STRIDE, 1);
    u_files[0] = stdin;
    u_files[1] = stdout;
    u_files[2] = stderr;
}

static void u_ensure_files(void)
{
    pthread_mutex_lock(&u_files_lock);
    u_ensure_files_locked();
    pthread_mutex_unlock(&u_files_lock);
}

static int u_file_idx_locked(uint32_t gf)
{
    u_ensure_files_locked();
    if (!gf || gf < u_file_table_guest) return -1;
    uint32_t off = gf - u_file_table_guest;
    if ((off % OGD_FILE_STRIDE) != 0) return -1;
    uint32_t idx = off / OGD_FILE_STRIDE;
    if (idx >= OGD_MAX_FILES || !u_files[idx]) return -1;
    return (int)idx;
}

static int u_file_idx(uint32_t gf)
{
    pthread_mutex_lock(&u_files_lock);
    int r = u_file_idx_locked(gf);
    pthread_mutex_unlock(&u_files_lock);
    return r;
}

static FILE *u_file_host(uint32_t gf)
{
    pthread_mutex_lock(&u_files_lock);
    int i = u_file_idx_locked(gf);
    FILE *fp = i >= 0 ? u_files[i] : NULL;
    pthread_mutex_unlock(&u_files_lock);
    return fp;
}

static uint32_t u_file_alloc(FILE *fp)
{
    if (!fp) return 0;
    pthread_mutex_lock(&u_files_lock);
    u_ensure_files_locked();
    for (int i = 3; i < OGD_MAX_FILES; i++) {
        if (!u_files[i]) {
            u_files[i] = fp;
            uint32_t handle = u_file_table_guest + (uint32_t)i * OGD_FILE_STRIDE;
            pthread_mutex_unlock(&u_files_lock);
            return handle;
        }
    }
    pthread_mutex_unlock(&u_files_lock);
    rt_log("UCRT u_file_alloc FAILED: slots full (max=%d)", OGD_MAX_FILES);
    fclose(fp);
    return 0;
}

static void u_acrt_iob_func(X86Ctx *ctx)
{
    u_ensure_files();
    uint32_t idx = A(0);
    RET(idx < 3 ? u_file_table_guest + idx * OGD_FILE_STRIDE : 0);
}

static void u_p_commode(X86Ctx *ctx)
{
    (void)ctx;
    if (!g_commode_guest) g_commode_guest = rt_heap_alloc(4, 1);
    RET(g_commode_guest);
}

static void u_p_fmode(X86Ctx *ctx)
{
    (void)ctx;
    if (!g_fmode_guest) g_fmode_guest = rt_heap_alloc(4, 1);
    RET(g_fmode_guest);
}

static void u_set_fmode(X86Ctx *ctx)
{
    if (!g_fmode_guest) g_fmode_guest = rt_heap_alloc(4, 1);
    st32(g_fmode_guest, A(0));
    RET(0);
}

static size_t u_vformat(const char *fmt, uint32_t va, char *out, size_t out_cap)
{
    size_t pos = 0;
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            if (pos + 1 < out_cap) out[pos] = *p;
            pos++;
            continue;
        }
        const char *spec_start = p++;
        char spec[64], hspec[68];
        int has_star = 0;
        while (*p && strchr("-+ #0", *p)) p++;
        if (*p == '*') { has_star = 1; (void)ld32(va); va += 4; p++; }
        else { while (isdigit((unsigned char)*p)) p++; }
        if (*p == '.') {
            p++;
            if (*p == '*') { has_star = 1; (void)ld32(va); va += 4; p++; }
            else { while (isdigit((unsigned char)*p)) p++; }
        }
        const char *len_start = p;
        int is_64 = 0, is_long = 0;
        if (*p == 'l' && p[1] == 'l') { is_64 = 1; p += 2; }
        else if (*p == 'I' && p[1] == '6' && p[2] == '4') { is_64 = 1; p += 3; }
        else if (*p == 'l') { is_long = 1; p++; }
        else if (*p == 'h') { p++; if (*p == 'h') p++; }
        else if (*p == 'z') { p++; }
        char conv = *p;
        if (!conv) break;
        size_t slen = (size_t)(p - spec_start + 1);
        if (slen >= sizeof(spec)) slen = sizeof(spec) - 1;
        memcpy(spec, spec_start, slen);
        spec[slen] = '\0';
        size_t plen = (size_t)(len_start - spec_start);
        if (plen + 4 >= sizeof(hspec)) plen = sizeof(hspec) - 5;

        int (*fn)(char *, size_t, const char *, ...) = snprintf;
        char tmp[512];
        int n = 0;
        if (conv == '%') {
            tmp[0] = '%'; tmp[1] = '\0'; n = 1;
        } else if (conv == 's' && !is_long) {
            uint32_t gp = ld32(va); va += 4;
            const char *s = gp ? rt_str(gp) : "(null)";
            if (has_star) {
                n = snprintf(tmp, sizeof(tmp), "%s", s ? s : "(null)");
            } else {
                memcpy(hspec, spec_start, plen);
                hspec[plen] = 's';
                hspec[plen + 1] = '\0';
                n = fn(tmp, sizeof(tmp), hspec, s ? s : "(null)");
            }
        } else if (conv == 's' && is_long) {
            uint32_t gp = ld32(va); va += 4;
            u_wstr_to_utf8(gp, tmp, sizeof(tmp));
            n = (int)strlen(tmp);
        } else if (conv == 'c') {
            int ch = (int)ld32(va); va += 4;
            tmp[0] = (char)ch; tmp[1] = '\0'; n = 1;
        } else if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' ||
                   conv == 'g' || conv == 'G') {
            double dv = ldd(va); va += 8;
            if (has_star)
                n = snprintf(tmp, sizeof(tmp), "%g", dv);
            else
                n = fn(tmp, sizeof(tmp), spec, dv);
        } else if (conv == 'd' || conv == 'i') {
            if (is_64) {
                long long v = (long long)ld64(va); va += 8;
                if (has_star) {
                    n = snprintf(tmp, sizeof(tmp), "%lld", v);
                } else {
                    memcpy(hspec, spec_start, plen);
                    hspec[plen] = 'l'; hspec[plen + 1] = 'l'; hspec[plen + 2] = conv; hspec[plen + 3] = '\0';
                    n = fn(tmp, sizeof(tmp), hspec, v);
                }
            } else {
                int v = (int)ld32(va); va += 4;
                if (has_star) {
                    n = snprintf(tmp, sizeof(tmp), "%d", v);
                } else {
                    memcpy(hspec, spec_start, plen);
                    hspec[plen] = conv; hspec[plen + 1] = '\0';
                    n = fn(tmp, sizeof(tmp), hspec, v);
                }
            }
        } else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o' || conv == 'p') {
            if (is_64) {
                unsigned long long v = (unsigned long long)ld64(va); va += 8;
                if (has_star) {
                    n = snprintf(tmp, sizeof(tmp), conv == 'X' ? "%llX" : conv == 'x' ? "%llx" : conv == 'o' ? "%llo" : "%llu", v);
                } else {
                    memcpy(hspec, spec_start, plen);
                    hspec[plen] = 'l'; hspec[plen + 1] = 'l'; hspec[plen + 2] = (conv == 'p') ? 'X' : conv; hspec[plen + 3] = '\0';
                    n = fn(tmp, sizeof(tmp), hspec, v);
                }
            } else {
                uint32_t v = ld32(va); va += 4;
                if (conv == 'p') {
                    n = snprintf(tmp, sizeof(tmp), "%08X", v);
                } else if (has_star) {
                    n = snprintf(tmp, sizeof(tmp), conv == 'X' ? "%X" : conv == 'x' ? "%x" : conv == 'o' ? "%o" : "%u", v);
                } else {
                    memcpy(hspec, spec_start, plen);
                    hspec[plen] = conv; hspec[plen + 1] = '\0';
                    n = fn(tmp, sizeof(tmp), hspec, v);
                }
            }
        } else {
            tmp[0] = conv; tmp[1] = '\0'; n = 1;
        }
        if (n > 0) {
            size_t copy = (size_t)n;
            if (pos + 1 < out_cap) {
                size_t avail = out_cap - pos - 1;
                memcpy(out + pos, tmp, copy < avail ? copy : avail);
            }
            pos += copy;
        }
    }
    if (out_cap) out[pos < out_cap ? pos : out_cap - 1] = '\0';
    return pos;
}

static void u_stdio_common_vsprintf(X86Ctx *ctx)
{
    uint32_t buf_g = A(2), count = A(3), fmt_g = A(4), va = A(6);
    const char *fmt = rt_str(fmt_g);
    if (!fmt) { RET(-1); return; }
    char out[4096];
    size_t pos = u_vformat(fmt, va, out, sizeof(out));
    if (buf_g && count > 0) {
        size_t w = pos < (size_t)count ? pos : (size_t)count - 1;
        memcpy(rt_ptr(buf_g), out, w);
        st8(buf_g + (uint32_t)w, 0);
    }
    RET((uint32_t)pos);
}

static void u_stdio_common_vswprintf(X86Ctx *ctx)
{
    uint32_t buf_g = A(2), count = A(3), fmt_g = A(4), va = A(6);
    char fmt[1024], out[4096];
    u_wstr_to_utf8(fmt_g, fmt, sizeof(fmt));
    size_t pos = u_vformat(fmt, va, out, sizeof(out));
    if (buf_g && count > 0) u_utf8_to_wstr(out, buf_g, count);
    RET((uint32_t)pos);
}

static int u_vscan(const char *src, size_t max_len, const char *fmt, uint32_t va, int wide_dst)
{
    if (!src || !fmt) return -1;
    size_t pos = 0;
    int matched = 0;
    const char *p = fmt;
    char token[256];
    while (*p) {
        if (isspace((unsigned char)*p)) {
            while (isspace((unsigned char)*p)) p++;
            while (pos < max_len && src[pos] && isspace((unsigned char)src[pos])) pos++;
            continue;
        }
        if (*p != '%') {
            if (pos >= max_len || src[pos] != *p) {
                return (matched == 0 && (pos >= max_len || !src[pos])) ? -1 : matched;
            }
            pos++;
            p++;
            continue;
        }
        p++;
        if (*p == '%') {
            if (pos >= max_len || src[pos] != '%') {
                return (matched == 0 && (pos >= max_len || !src[pos])) ? -1 : matched;
            }
            pos++;
            p++;
            continue;
        }
        int suppress = 0;
        if (*p == '*') { suppress = 1; p++; }
        size_t width = 0;
        int has_width = 0;
        while (*p >= '0' && *p <= '9') {
            has_width = 1;
            width = width * 10u + (size_t)(*p - '0');
            p++;
        }
        char len = 0;
        if (*p == 'h') { len = (p[1] == 'h') ? 'H' : 'h'; p += (len == 'H') ? 2 : 1; }
        else if (*p == 'l') { len = (p[1] == 'l') ? 'L' : 'l'; p += (len == 'L') ? 2 : 1; }
        else if (*p == 'I' && p[1] == '6' && p[2] == '4') { len = 'L'; p += 3; }
        else if (*p == 'z' || *p == 'j' || *p == 't') { p++; }

        char conv = *p ? *p++ : '\0';
        if (!conv) break;

        if (conv == 'n') {
            if (!suppress) {
                uint32_t dst = ld32(va); va += 4;
                if (dst) st32(dst, (uint32_t)pos);
            }
            continue;
        }

        if (conv == 'c') {
            size_t n = has_width ? width : 1u;
            if (n == 0 || pos + n > max_len) return matched ? matched : -1;
            for (size_t i = 0; i < n; i++) {
                if (!src[pos + i]) return matched ? matched : -1;
            }
            if (!suppress) {
                uint32_t dst = ld32(va); va += 4;
                if (dst) {
                    if (wide_dst && len != 'h') {
                        for (size_t i = 0; i < n; i++) st16(dst + (uint32_t)(i * 2u), (uint8_t)src[pos + i]);
                    } else {
                        memcpy(rt_ptr(dst), src + pos, n);
                    }
                }
                matched++;
            }
            pos += n;
            continue;
        }

        if (conv == '[') {
            int neg = 0;
            uint8_t set[256] = {0};
            if (*p == '^') { neg = 1; p++; }
            if (*p == ']') { set[(unsigned char)']'] = 1; p++; }
            while (*p && *p != ']') {
                if (p[1] == '-' && p[2] && p[2] != ']') {
                    unsigned char a = (unsigned char)p[0], b = (unsigned char)p[2];
                    for (unsigned int c = a; c <= b; c++) set[c] = 1;
                    p += 3;
                } else {
                    set[(unsigned char)*p++] = 1;
                }
            }
            if (*p == ']') p++;
            if (pos >= max_len || !src[pos]) return matched ? matched : -1;
            size_t start = pos, lim = has_width ? width : (size_t)-1;
            while (pos < max_len && src[pos] && (size_t)(pos - start) < lim) {
                int in = set[(unsigned char)src[pos]] != 0;
                if (neg ? in : !in) break;
                pos++;
            }
            if (pos == start) return matched;
            if (!suppress) {
                uint32_t dst = ld32(va); va += 4;
                size_t n = pos - start;
                if (dst) {
                    if (wide_dst && len != 'h') {
                        for (size_t i = 0; i < n; i++) st16(dst + (uint32_t)(i * 2u), (uint8_t)src[start + i]);
                        st16(dst + (uint32_t)(n * 2u), 0);
                    } else {
                        memcpy(rt_ptr(dst), src + start, n);
                        st8(dst + (uint32_t)n, 0);
                    }
                }
                matched++;
            }
            continue;
        }

        while (pos < max_len && src[pos] && isspace((unsigned char)src[pos])) pos++;
        if (pos >= max_len || !src[pos]) return matched ? matched : -1;

        if (conv == 's') {
            size_t start = pos, lim = has_width ? width : (size_t)-1;
            while (pos < max_len && src[pos] && !isspace((unsigned char)src[pos]) && (size_t)(pos - start) < lim)
                pos++;
            if (pos == start) return matched ? matched : -1;
            if (!suppress) {
                uint32_t dst = ld32(va); va += 4;
                size_t n = pos - start;
                if (dst) {
                    if (wide_dst && len != 'h') {
                        for (size_t i = 0; i < n; i++) st16(dst + (uint32_t)(i * 2u), (uint8_t)src[start + i]);
                        st16(dst + (uint32_t)(n * 2u), 0);
                    } else {
                        memcpy(rt_ptr(dst), src + start, n);
                        st8(dst + (uint32_t)n, 0);
                    }
                }
                matched++;
            }
            continue;
        }

        size_t avail = max_len - pos;
        size_t copy = avail < sizeof(token) - 1u ? avail : sizeof(token) - 1u;
        if (has_width && width < copy) copy = width;
        if (copy == 0) return matched;
        size_t tlen = 0;
        while (tlen < copy && src[pos + tlen]) {
            token[tlen] = src[pos + tlen];
            tlen++;
        }
        token[tlen] = '\0';

        char *end = NULL;
        if (conv == 'd' || conv == 'i') {
            int base = (conv == 'i') ? 0 : 10;
            long long v = strtoll(token, &end, base);
            if (end == token) return matched;
            pos += (size_t)(end - token);
            if (!suppress) {
                uint32_t dst = ld32(va); va += 4;
                if (dst) {
                    if (len == 'L') st64(dst, (uint64_t)v);
                    else if (len == 'h') st16(dst, (uint16_t)v);
                    else if (len == 'H') st8(dst, (uint8_t)v);
                    else st32(dst, (uint32_t)(int32_t)v);
                }
                matched++;
            }
        } else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
            int base = (conv == 'u') ? 10 : (conv == 'o' ? 8 : 16);
            unsigned long long v = strtoull(token, &end, base);
            if (end == token) return matched;
            pos += (size_t)(end - token);
            if (!suppress) {
                uint32_t dst = ld32(va); va += 4;
                if (dst) {
                    if (len == 'L') st64(dst, (uint64_t)v);
                    else if (len == 'h') st16(dst, (uint16_t)v);
                    else if (len == 'H') st8(dst, (uint8_t)v);
                    else st32(dst, (uint32_t)v);
                }
                matched++;
            }
        } else if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' ||
                   conv == 'g' || conv == 'G') {
            double v = strtod(token, &end);
            if (end == token) return matched;
            pos += (size_t)(end - token);
            if (!suppress) {
                uint32_t dst = ld32(va); va += 4;
                if (dst) {
                    if (len == 'l' || len == 'L') std_(dst, v);
                    else stf(dst, (float)v);
                }
                matched++;
            }
        } else {
            return matched;
        }
    }
    return matched;
}

static void u_stdio_common_vsscanf(X86Ctx *ctx)
{
    uint32_t buf_g = A(2), count = A(3), fmt_g = A(4), va = A(6);
    const char *src = rt_str(buf_g);
    const char *fmt = rt_str(fmt_g);
    size_t max_len = (count == (uint32_t)-1) ? (src ? strlen(src) : 0) : (size_t)count;
    RET((uint32_t)u_vscan(src, max_len, fmt, va, 0));
}

static void u_stdio_common_vswscanf(X86Ctx *ctx)
{
    uint32_t buf_g = A(2), count = A(3), fmt_g = A(4), va = A(6);
    char src[4096], fmt[1024];
    u_wstr_to_utf8(buf_g, src, sizeof(src));
    u_wstr_to_utf8(fmt_g, fmt, sizeof(fmt));
    size_t max_len = (count == (uint32_t)-1) ? strlen(src) : (size_t)count;
    RET((uint32_t)u_vscan(src, max_len, fmt, va, 1));
}

static void u_stdio_common_vfprintf(X86Ctx *ctx)
{
    uint32_t fg = A(2), fmt_g = A(3), va = A(5);
    FILE *fp = u_file_host(fg);
    const char *fmt = rt_str(fmt_g);
    if (!fmt) { RET(-1); return; }
    char out[4096];
    size_t pos = u_vformat(fmt, va, out, sizeof(out));
    if (fp == stdout || fp == stderr) rt_log("guest stdio: %s", out);
    else if (fp) fwrite(out, 1, pos < sizeof(out) ? pos : sizeof(out) - 1, fp);
    RET((uint32_t)pos);
}

static void u_fopen(X86Ctx *ctx)
{
    const char *gpath = rt_str(A(0));
    char path[1024];
    u_norm_path(gpath, path, sizeof(path));
    const char *mode = rt_str(A(1));
    errno = 0;
    FILE *fp = (path[0] && mode) ? fopen(path, mode) : NULL;
    RET(u_file_alloc(fp));
}

static void u_fopen_s(X86Ctx *ctx)
{
    uint32_t outp = A(0);
    const char *gpath = rt_str(A(1));
    char path[1024];
    u_norm_path(gpath, path, sizeof(path));
    const char *mode = rt_str(A(2));
    errno = 0;
    FILE *fp = (path[0] && mode) ? fopen(path, mode) : NULL;
    int err = errno;
    uint32_t gf = u_file_alloc(fp);
    if (outp) st32(outp, gf);
    RET(gf ? 0 : (err ? err : 2));
}

static void u_fclose(X86Ctx *ctx)
{
    pthread_mutex_lock(&u_files_lock);
    int idx = u_file_idx_locked(A(0));
    if (idx < 0) {
        pthread_mutex_unlock(&u_files_lock);
        RET(-1);
        return;
    }
    FILE *fp = u_files[idx];
    if (idx >= 3) u_files[idx] = NULL;
    pthread_mutex_unlock(&u_files_lock);
    int rc = (idx >= 3) ? fclose(fp) : 0;
    RET((uint32_t)rc);
}

static void u_fread(X86Ctx *ctx)
{
    FILE *fp = u_file_host(A(3));
    uint32_t sz = A(1), cnt = A(2);
    RET(fp ? (uint32_t)fread(rt_ptr(A(0)), sz, cnt, fp) : 0);
}
static void u_fwrite(X86Ctx *ctx)
{
    FILE *fp = u_file_host(A(3));
    uint32_t sz = A(1), cnt = A(2);
    if (fp == stdout || fp == stderr) {
        size_t tot = (size_t)sz * cnt;
        char b[512];
        size_t cp = tot < sizeof(b) - 1 ? tot : sizeof(b) - 1;
        memcpy(b, rt_ptr(A(0)), cp);
        b[cp] = '\0';
        rt_log("guest fwrite: %s", b);
        RET(cnt);
        return;
    }
    RET(fp ? (uint32_t)fwrite(rt_ptr(A(0)), sz, cnt, fp) : 0);
}
static void u_fseek(X86Ctx *ctx) { FILE *fp = u_file_host(A(0)); RET(fp ? (uint32_t)fseek(fp, (long)(int32_t)A(1), (int)A(2)) : (uint32_t)-1); }
static void u_ftell(X86Ctx *ctx) { FILE *fp = u_file_host(A(0)); RET(fp ? (uint32_t)ftell(fp) : (uint32_t)-1); }
static void u_fseeki64(X86Ctx *ctx)
{
    FILE *fp = u_file_host(A(0));
    int64_t off = (int64_t)ld64(ctx->esp + 8);
    int whence = (int)A(3);
    RET(fp ? (uint32_t)fseeko(fp, (off_t)off, whence) : (uint32_t)-1);
}
static void u_ftelli64(X86Ctx *ctx)
{
    FILE *fp = u_file_host(A(0));
    int64_t pos = fp ? (int64_t)ftello(fp) : -1;
    RET64((uint64_t)pos);
}
static void u_fflush(X86Ctx *ctx) { FILE *fp = u_file_host(A(0)); RET(fp ? (uint32_t)fflush(fp) : 0); }
static void u_feof(X86Ctx *ctx) { FILE *fp = u_file_host(A(0)); RET(fp ? (uint32_t)feof(fp) : 1); }
static void u_ferror(X86Ctx *ctx) { FILE *fp = u_file_host(A(0)); RET(fp ? (uint32_t)ferror(fp) : 1); }
static void u_clearerr(X86Ctx *ctx) { FILE *fp = u_file_host(A(0)); if (fp) clearerr(fp); }
static void u_fgetc(X86Ctx *ctx) { FILE *fp = u_file_host(A(0)); RET(fp ? (uint32_t)fgetc(fp) : (uint32_t)-1); }
static void u_ungetc(X86Ctx *ctx) { FILE *fp = u_file_host(A(1)); RET(fp ? (uint32_t)ungetc((int)A(0), fp) : (uint32_t)-1); }
static void u_fputc(X86Ctx *ctx) { FILE *fp = u_file_host(A(1)); RET(fp ? (uint32_t)fputc((int)A(0), fp) : (uint32_t)-1); }
static void u_putchar(X86Ctx *ctx) { RET((uint32_t)putchar((int)A(0))); }
static void u_fputs(X86Ctx *ctx) { FILE *fp = u_file_host(A(1)); RET(fp ? (uint32_t)fputs(rt_str(A(0)), fp) : (uint32_t)-1); }
static void u_fgets(X86Ctx *ctx)
{
    FILE *fp = u_file_host(A(2));
    if (!fp) { RET(0); return; }
    char *r = fgets((char *)rt_ptr(A(0)), (int)A(1), fp);
    RET(r ? A(0) : 0);
}
static void u_fgetpos(X86Ctx *ctx)
{
    FILE *fp = u_file_host(A(0));
    uint32_t pg = A(1);
    if (!fp || !pg) { RET(22); return; }
    st64(pg, (uint64_t)ftello(fp));
    RET(0);
}
static void u_fsetpos(X86Ctx *ctx)
{
    FILE *fp = u_file_host(A(0));
    uint32_t pg = A(1);
    if (!fp || !pg) { RET(22); return; }
    RET((uint32_t)fseeko(fp, (off_t)(int64_t)ld64(pg), SEEK_SET));
}
static void u_setvbuf(X86Ctx *ctx) { (void)ctx; RET(0); }
static void u_fileno(X86Ctx *ctx) { FILE *fp = u_file_host(A(0)); RET(fp ? (uint32_t)fileno(fp) : (uint32_t)-1); }
static void u_commit(X86Ctx *ctx) { (void)ctx; RET(0); }
static void u_flushall(X86Ctx *ctx) { (void)ctx; fflush(NULL); RET(0); }
static void u_tmpfile(X86Ctx *ctx) { RET(u_file_alloc(tmpfile())); }
static void u_tmpnam(X86Ctx *ctx)
{
    static int seq;
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "C:\\GrimDawn\\Temp\\gd_tmp_%d", ++seq);
    if (A(0)) { strcpy((char *)rt_ptr(A(0)), tmp); RET(A(0)); }
    else RET(u_guest_cstr(tmp));
}
static void u_popen(X86Ctx *ctx) { (void)ctx; RET(0); }
static void u_pclose(X86Ctx *ctx) { (void)ctx; RET((uint32_t)-1); }
static void u_get_stream_buffer_pointers(X86Ctx *ctx)
{
    uint32_t f = A(0), out_first = A(1), out_next = A(2), out_count = A(3);
    if (f && rt_vm_is_committed(f + 12u)) {
        st32(f + 0u, 0);
        st32(f + 4u, 0);
        st32(f + 8u, 0);
        if (out_first) st32(out_first, f + 0u);
        if (out_next)  st32(out_next,  f + 4u);
        if (out_count) st32(out_count, f + 8u);
    }
    RET(0);
}

static void u_mkdir(X86Ctx *ctx)
{
    char path[1024];
    u_norm_path(rt_str(A(0)), path, sizeof(path));
    RET(path[0] ? (uint32_t)mkdir(path, 0755) : (uint32_t)-1);
}
static void u_chmod(X86Ctx *ctx) { (void)ctx; RET(0); }
static void u_remove(X86Ctx *ctx)
{
    char path[1024];
    u_norm_path(rt_str(A(0)), path, sizeof(path));
    RET(path[0] ? (uint32_t)remove(path) : (uint32_t)-1);
}
static void u_rename(X86Ctx *ctx)
{
    char a[1024], b[1024];
    u_norm_path(rt_str(A(0)), a, sizeof(a));
    u_norm_path(rt_str(A(1)), b, sizeof(b));
    RET((a[0] && b[0]) ? (uint32_t)rename(a, b) : (uint32_t)-1);
}
static void u_fstat64(X86Ctx *ctx)
{
    int fd = (int)A(0);
    uint32_t buf = A(1);
    struct stat st;
    if (fstat(fd, &st) != 0 || !buf) { RET((uint32_t)-1); return; }
    memset(rt_ptr(buf), 0, 56);
    st32(buf + 0, (uint32_t)st.st_dev);
    st16(buf + 4, (uint16_t)st.st_ino);
    st16(buf + 6, (uint16_t)st.st_mode);
    st16(buf + 8, (uint16_t)st.st_nlink);
    st64(buf + 24, (uint64_t)st.st_size);
    st64(buf + 32, (uint64_t)st.st_atime);
    st64(buf + 40, (uint64_t)st.st_mtime);
    st64(buf + 48, (uint64_t)st.st_ctime);
    RET(0);
}
#define U_FIND_MAX 64
typedef struct {
    DIR *dir;
    char dir_path[1024];
    char pattern[256];
    int dot_stage;
} UcrtFind;
static UcrtFind u_find_slots[U_FIND_MAX];
static pthread_mutex_t u_find_lock = PTHREAD_MUTEX_INITIALIZER;

static int u_wildcard_match(const char *pat, const char *str)
{
    if (!pat || !str) return 0;
    if (strcmp(pat, "*.*") == 0 || strcmp(pat, "*") == 0) return 1;
    const char *p = pat, *s = str;
    const char *star_p = NULL, *star_s = NULL;
    while (*s) {
        if (*p == '*') {
            star_p = p++;
            star_s = s;
        } else if (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*s)) {
            p++;
            s++;
        } else if (star_p) {
            p = star_p + 1;
            s = ++star_s;
        } else {
            return 0;
        }
    }
    while (*p == '*') p++;
    return *p == '\0';
}

static void u_fill_finddata(uint32_t dst, const char *dir_path, const char *name)
{
    if (!dst) return;
    memset(rt_ptr(dst), 0, 296);
    char full[1536];
    snprintf(full, sizeof(full), "%s/%s", dir_path, name);
    struct stat st;
    if (stat(full, &st) == 0) {
        st32(dst + 0, S_ISDIR(st.st_mode) ? 0x10u : 0x20u);
        st64(dst + 8, (uint64_t)(int64_t)st.st_ctime);
        st64(dst + 16, (uint64_t)(int64_t)st.st_atime);
        st64(dst + 24, (uint64_t)(int64_t)st.st_mtime);
        st32(dst + 32, S_ISDIR(st.st_mode) ? 0u : (uint32_t)st.st_size);
    } else {
        st32(dst + 0, 0x20u);
    }
    snprintf((char *)rt_ptr(dst + 36), 260, "%s", name);
}

static int u_find_next_match(UcrtFind *f, uint32_t dst)
{
    while (f->dot_stage < 2) {
        const char *dot = (f->dot_stage == 0) ? "." : "..";
        f->dot_stage++;
        if (u_wildcard_match(f->pattern, dot)) {
            u_fill_finddata(dst, f->dir_path, dot);
            return 1;
        }
    }
    struct dirent *de;
    while ((de = readdir(f->dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (!u_wildcard_match(f->pattern, de->d_name)) continue;
        u_fill_finddata(dst, f->dir_path, de->d_name);
        return 1;
    }
    return 0;
}

static void u_findfirst(X86Ctx *ctx)
{
    char norm[1024];
    const char *raw = rt_str(A(0));
    uint32_t dst = A(1);
    u_norm_path(raw, norm, sizeof(norm));
    if (!norm[0]) { RET((uint32_t)-1); return; }

    char dir_path[1024], pat[256];
    const char *slash = strrchr(norm, '/');
    if (slash) {
        size_t dlen = (size_t)(slash - norm);
        if (dlen == 0) {
            snprintf(dir_path, sizeof(dir_path), "/");
        } else {
            if (dlen >= sizeof(dir_path)) dlen = sizeof(dir_path) - 1;
            memcpy(dir_path, norm, dlen);
            dir_path[dlen] = '\0';
        }
        snprintf(pat, sizeof(pat), "%s", slash + 1);
    } else {
        snprintf(dir_path, sizeof(dir_path), ".");
        snprintf(pat, sizeof(pat), "%s", norm);
    }
    if (!pat[0]) snprintf(pat, sizeof(pat), "*");

    DIR *d = opendir(dir_path);
    if (!d) { RET((uint32_t)-1); return; }

    pthread_mutex_lock(&u_find_lock);
    for (int i = 0; i < U_FIND_MAX; i++) {
        if (!u_find_slots[i].dir) {
            u_find_slots[i].dir = d;
            snprintf(u_find_slots[i].dir_path, sizeof(u_find_slots[i].dir_path), "%s", dir_path);
            snprintf(u_find_slots[i].pattern, sizeof(u_find_slots[i].pattern), "%s", pat);
            u_find_slots[i].dot_stage = 0;
            if (!u_find_next_match(&u_find_slots[i], dst)) {
                closedir(u_find_slots[i].dir);
                u_find_slots[i].dir = NULL;
                pthread_mutex_unlock(&u_find_lock);
                RET((uint32_t)-1);
                return;
            }
            pthread_mutex_unlock(&u_find_lock);
            RET((uint32_t)(i + 1));
            return;
        }
    }
    pthread_mutex_unlock(&u_find_lock);
    closedir(d);
    RET((uint32_t)-1);
}

static void u_findnext(X86Ctx *ctx)
{
    uint32_t h = A(0), dst = A(1);
    if (h < 1 || h > U_FIND_MAX) { RET((uint32_t)-1); return; }
    pthread_mutex_lock(&u_find_lock);
    UcrtFind *f = &u_find_slots[h - 1];
    if (!f->dir || !u_find_next_match(f, dst)) {
        pthread_mutex_unlock(&u_find_lock);
        RET((uint32_t)-1);
        return;
    }
    pthread_mutex_unlock(&u_find_lock);
    RET(0);
}

static void u_findclose(X86Ctx *ctx)
{
    uint32_t h = A(0);
    if (h >= 1 && h <= U_FIND_MAX) {
        pthread_mutex_lock(&u_find_lock);
        UcrtFind *f = &u_find_slots[h - 1];
        if (f->dir) {
            closedir(f->dir);
            f->dir = NULL;
        }
        pthread_mutex_unlock(&u_find_lock);
    }
    RET(0);
}
static void u_lock_file(X86Ctx *ctx) { (void)ctx; }

/* ---- api-ms-win-crt-time ---- */
static uint32_t g_tm_guest;
static void write_guest_tm(uint32_t p, const struct tm *t)
{
    st32(p + 0, (uint32_t)t->tm_sec);
    st32(p + 4, (uint32_t)t->tm_min);
    st32(p + 8, (uint32_t)t->tm_hour);
    st32(p + 12, (uint32_t)t->tm_mday);
    st32(p + 16, (uint32_t)t->tm_mon);
    st32(p + 20, (uint32_t)t->tm_year);
    st32(p + 24, (uint32_t)t->tm_wday);
    st32(p + 28, (uint32_t)t->tm_yday);
    st32(p + 32, (uint32_t)t->tm_isdst);
}
static void read_guest_tm(uint32_t p, struct tm *t)
{
    memset(t, 0, sizeof(*t));
    t->tm_sec = (int)ld32(p + 0);
    t->tm_min = (int)ld32(p + 4);
    t->tm_hour = (int)ld32(p + 8);
    t->tm_mday = (int)ld32(p + 12);
    t->tm_mon = (int)ld32(p + 16);
    t->tm_year = (int)ld32(p + 20);
    t->tm_wday = (int)ld32(p + 24);
    t->tm_yday = (int)ld32(p + 28);
    t->tm_isdst = (int)ld32(p + 32);
}

static void u_time64(X86Ctx *ctx)
{
    time_t now = time(NULL);
    uint32_t out = A(0);
    if (out) st64(out, (uint64_t)now);
    RET64((uint64_t)now);
}
static void u_localtime64(X86Ctx *ctx)
{
    uint32_t pg = A(0);
    time_t tv = pg ? (time_t)(int64_t)ld64(pg) : time(NULL);
    struct tm *t = localtime(&tv);
    if (!g_tm_guest) g_tm_guest = rt_heap_alloc(36, 1);
    if (t) write_guest_tm(g_tm_guest, t);
    RET(t ? g_tm_guest : 0);
}
static void u_gmtime64(X86Ctx *ctx)
{
    uint32_t pg = A(0);
    time_t tv = pg ? (time_t)(int64_t)ld64(pg) : time(NULL);
    struct tm *t = gmtime(&tv);
    if (!g_tm_guest) g_tm_guest = rt_heap_alloc(36, 1);
    if (t) write_guest_tm(g_tm_guest, t);
    RET(t ? g_tm_guest : 0);
}
static void u_mktime64(X86Ctx *ctx)
{
    struct tm t;
    if (!A(0)) { RET64((uint64_t)-1); return; }
    read_guest_tm(A(0), &t);
    time_t rv = mktime(&t);
    write_guest_tm(A(0), &t);
    RET64((uint64_t)(int64_t)rv);
}
static void u_difftime64(X86Ctx *ctx)
{
    int64_t t1 = (int64_t)ld64(ctx->esp + 4);
    int64_t t0 = (int64_t)ld64(ctx->esp + 12);
    x87_push(ctx, difftime((time_t)t1, (time_t)t0));
}
static void u_clock(X86Ctx *ctx) { (void)ctx; RET((uint32_t)(host_ticks_ns() / 1000000ULL)); }
static void u_strftime(X86Ctx *ctx)
{
    struct tm t;
    read_guest_tm(A(3), &t);
    size_t n = strftime((char *)rt_ptr(A(0)), A(1), rt_str(A(2)), &t);
    RET((uint32_t)n);
}
static void u_strdate(X86Ctx *ctx)
{
    time_t tv = time(NULL);
    struct tm *t = localtime(&tv);
    if (A(0) && t) snprintf((char *)rt_ptr(A(0)), 16, "%02d/%02d/%02d", t->tm_mon + 1, t->tm_mday, t->tm_year % 100);
    RET(A(0));
}
static void u_strdate_s(X86Ctx *ctx)
{
    time_t tv = time(NULL);
    struct tm *t = localtime(&tv);
    if (!A(0) || A(1) < 9) { RET(22); return; }
    snprintf((char *)rt_ptr(A(0)), A(1), "%02d/%02d/%02d", t->tm_mon + 1, t->tm_mday, t->tm_year % 100);
    RET(0);
}
static void u_strtime_s(X86Ctx *ctx)
{
    time_t tv = time(NULL);
    struct tm *t = localtime(&tv);
    if (!A(0) || A(1) < 9) { RET(22); return; }
    snprintf((char *)rt_ptr(A(0)), A(1), "%02d:%02d:%02d", t->tm_hour, t->tm_min, t->tm_sec);
    RET(0);
}

/* ---- api-ms-win-crt-utility ---- */
static uint32_t u_rand_seed = 1;
static void u_srand(X86Ctx *ctx) { u_rand_seed = A(0); }
static void u_rand(X86Ctx *ctx)
{
    (void)ctx;
    u_rand_seed = u_rand_seed * 214013u + 2531011u;
    RET((u_rand_seed >> 16) & 0x7FFFu);
}
static inline void u_qsort_swap(uint8_t *arr, uint8_t *tmp, uint32_t sz, uint32_t a, uint32_t b)
{
    if (a == b) return;
    uint8_t *pa = arr + (size_t)a * sz;
    uint8_t *pb = arr + (size_t)b * sz;
    memcpy(tmp, pa, sz);
    memcpy(pa, pb, sz);
    memcpy(pb, tmp, sz);
}

static void u_qsort_sift(X86Ctx *ctx, const X86Ctx *saved, uint32_t base, uint8_t *arr,
                         uint8_t *tmp, uint32_t sz, uint32_t cmp, uint32_t root, uint32_t end)
{
    while (root * 2u + 1u < end) {
        uint32_t child = root * 2u + 1u;
        uint32_t swap_idx = root;

        uint32_t args1[2] = { base + swap_idx * sz, base + child * sz };
        int32_t c1 = (int32_t)rt_call(ctx, cmp, 2, args1);
        *ctx = *saved;
        if (c1 < 0) swap_idx = child;

        if (child + 1u < end) {
            uint32_t args2[2] = { base + swap_idx * sz, base + (child + 1u) * sz };
            int32_t c2 = (int32_t)rt_call(ctx, cmp, 2, args2);
            *ctx = *saved;
            if (c2 < 0) swap_idx = child + 1u;
        }
        if (swap_idx == root) return;
        u_qsort_swap(arr, tmp, sz, root, swap_idx);
        root = swap_idx;
    }
}

static void u_qsort(X86Ctx *ctx)
{
    uint32_t base = A(0), num = A(1), sz = A(2), cmp = A(3);
    if (num <= 1 || !sz || !cmp || base < 0x10000u) return;
    if ((uint64_t)num * (uint64_t)sz > 0x80000000ull) return;
    uint8_t *tmp = malloc(sz);
    if (!tmp) return;
    uint8_t *arr = rt_ptr(base);
    X86Ctx saved = *ctx;

    for (uint32_t start = num / 2u; start > 0; start--) {
        u_qsort_sift(ctx, &saved, base, arr, tmp, sz, cmp, start - 1u, num);
    }
    for (uint32_t end = num; end > 1u; end--) {
        u_qsort_swap(arr, tmp, sz, 0u, end - 1u);
        u_qsort_sift(ctx, &saved, base, arr, tmp, sz, cmp, 0u, end - 1u);
    }
    free(tmp);
}

/* ---- VCRUNTIME140 ---- */
static void v_memcpy(X86Ctx *ctx)
{
    uint32_t dst = A(0), src = A(1), n = A(2);
    if (!n) { RET(dst); return; }
    if (!dst || !src) {
        static int s_null_warn = 0;
        if (s_null_warn < 16) {
            s_null_warn++;
            rt_log("OGD_WARN: memcpy NULL ptr dst=%#x src=%#x n=%u ret=%#x",
                   dst, src, n, ctx->esp ? ld32(ctx->esp) : 0u);
        }
        if (dst && !src) memset(rt_ptr(dst), 0, n);
        RET(dst);
        return;
    }
    memcpy(rt_ptr(dst), rt_ptr(src), n);
    RET(dst);
}
static void v_memmove(X86Ctx *ctx)
{
    uint32_t dst = A(0), src = A(1), n = A(2);
    if (!n) { RET(dst); return; }
    if (!dst || !src) {
        static int s_null_warn = 0;
        if (s_null_warn < 16) {
            s_null_warn++;
            rt_log("OGD_WARN: memmove NULL ptr dst=%#x src=%#x n=%u ret=%#x",
                   dst, src, n, ctx->esp ? ld32(ctx->esp) : 0u);
        }
        if (dst && !src) memset(rt_ptr(dst), 0, n);
        RET(dst);
        return;
    }
    memmove(rt_ptr(dst), rt_ptr(src), n);
    RET(dst);
}
static void v_memset(X86Ctx *ctx) { memset(rt_ptr(A(0)), (int)A(1), A(2)); RET(A(0)); }
static void v_memchr(X86Ctx *ctx)
{
    uint32_t bg = A(0);
    const void *b = bg ? rt_ptr(bg) : NULL;
    const void *p = b ? memchr(b, (int)A(1), A(2)) : NULL;
    RET(p ? bg + (uint32_t)((const uint8_t *)p - (const uint8_t *)b) : 0);
}
static void v_strchr(X86Ctx *ctx)
{
    uint32_t sg = A(0);
    const char *s = rt_str(sg);
    const char *p = s ? strchr(s, (int)A(1)) : NULL;
    RET(p ? sg + (uint32_t)(p - s) : 0);
}
static void v_strrchr(X86Ctx *ctx)
{
    uint32_t sg = A(0);
    const char *s = rt_str(sg);
    const char *p = s ? strrchr(s, (int)A(1)) : NULL;
    RET(p ? sg + (uint32_t)(p - s) : 0);
}
static void v_strstr(X86Ctx *ctx)
{
    uint32_t sg = A(0);
    const char *s = rt_str(sg), *sub = rt_str(A(1));
    const char *p = (s && sub) ? strstr(s, sub) : NULL;
    RET(p ? sg + (uint32_t)(p - s) : 0);
}
static void v_wcsrchr(X86Ctx *ctx)
{
    uint32_t sg = A(0);
    uint16_t ch = (uint16_t)A(1);
    uint32_t found = 0;
    if (!sg) { RET(0); return; }
    for (uint32_t p = sg;; p += 2) {
        uint16_t c = ld16(p);
        if (c == ch) found = p;
        if (!c) break;
    }
    RET(found);
}
static void v_purecall(X86Ctx *ctx) { (void)ctx; rt_fatal("guest _purecall invoked"); }
static void v_std_exception_copy(X86Ctx *ctx)
{
    uint32_t src = A(0), dst = A(1);
    if (src && dst) { st32(dst + 0, ld32(src + 0)); st32(dst + 4, ld32(src + 4)); }
}
static void v_std_exception_destroy(X86Ctx *ctx)
{
    uint32_t p = A(0);
    if (p) { st32(p + 0, 0); st32(p + 4, 0); }
}
static void v_std_type_info_name(X86Ctx *ctx)
{
    uint32_t ti = A(0);
    RET(ti ? ti + 8 : 0);
}
static void v_vcrt_InitCSEx(X86Ctx *ctx)
{
    uint32_t cs = A(0);
    if (cs) memset(rt_ptr(cs), 0, 24);
    RET(1);
}
static void v_except_handler4_common(X86Ctx *ctx) { (void)ctx; RET(1); }
static void v_cxx_frame_handler3(X86Ctx *ctx) { (void)ctx; RET(1); }
static void v_cxx_throw_exception(X86Ctx *ctx)
{
    uint32_t obj = A(0), info = A(1);
    RtThread *th = rt_thread_self();
    uint32_t reg = ld32(ctx->fs_base);

    while (th && reg && reg != 0xFFFFFFFFu && !(reg & 3u) &&
           reg >= th->stack_base && reg + 12u <= th->stack_base + th->stack_size) {
        uint32_t next = ld32(reg);
        uint32_t handler = ld32(reg + 4u);
        int32_t trylevel = (int32_t)ld32(reg + 8u);

        if (handler && rt_vm_is_committed(handler) && rt_vm_is_committed(handler + 5u) &&
            ld8(handler) == 0xB8u && ld8(handler + 5u) == 0xE9u) {
            uint32_t fi = ld32(handler + 1u);
            if (fi && rt_vm_is_committed(fi) && rt_vm_is_committed(fi + 20u)) {
                uint32_t magic = ld32(fi) & 0x1FFFFFFFu;
                if (magic == 0x19930520u || magic == 0x19930521u || magic == 0x19930522u) {
                    uint32_t n_try = ld32(fi + 12u);
                    uint32_t p_try = ld32(fi + 16u);
                    if (n_try > 0 && n_try < 256u && p_try && rt_vm_is_committed(p_try)) {
                        for (uint32_t i = 0; i < n_try; i++) {
                            uint32_t tb = p_try + i * 20u;
                            if (!rt_vm_is_committed(tb + 16u)) break;
                            int32_t tlo = (int32_t)ld32(tb + 0u);
                            int32_t thi = (int32_t)ld32(tb + 4u);
                            uint32_t n_cat = ld32(tb + 12u);
                            uint32_t p_cat = ld32(tb + 16u);
                            if (trylevel < tlo || trylevel > thi ||
                                n_cat == 0 || n_cat >= 64u || !p_cat || !rt_vm_is_committed(p_cat))
                                continue;

                            for (uint32_t j = 0; j < n_cat; j++) {
                                uint32_t ht = p_cat + j * 16u;
                                if (!rt_vm_is_committed(ht + 12u)) break;
                                uint32_t adj = ld32(ht + 0u);
                                uint32_t ptype = ld32(ht + 4u);
                                int32_t disp = (int32_t)ld32(ht + 8u);
                                uint32_t addr = ld32(ht + 12u);

                                int matched = (ptype == 0u);
                                uint32_t ct_size = 0;
                                if (!matched && info && rt_vm_is_committed(info + 16u)) {
                                    uint32_t cta = ld32(info + 12u);
                                    const char *ht_name = rt_vm_is_committed(ptype + 8u) ? rt_str(ptype + 8u) : NULL;
                                    if (ht_name && cta && rt_vm_is_committed(cta + 4u)) {
                                        uint32_t n_ct = ld32(cta);
                                        if (n_ct > 64u) n_ct = 64u;
                                        for (uint32_t k = 0; k < n_ct; k++) {
                                            if (!rt_vm_is_committed(cta + 4u + k * 4u)) break;
                                            uint32_t ct = ld32(cta + 4u + k * 4u);
                                            if (!ct || !rt_vm_is_committed(ct + 24u)) continue;
                                            uint32_t ct_type = ld32(ct + 4u);
                                            if (ct_type && rt_vm_is_committed(ct_type + 8u)) {
                                                const char *ct_name = rt_str(ct_type + 8u);
                                                if (ct_name && strcmp(ct_name, ht_name) == 0) {
                                                    ct_size = ld32(ct + 20u);
                                                    matched = 1;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                }

                                if (matched && addr) {
                                    uint32_t frame_ebp = reg + 12u;
                                    uint32_t saved_esp = ld32(reg - 4u);
                                    if (ptype && disp && obj) {
                                        uint32_t dst = frame_ebp + (uint32_t)disp;
                                        if (adj & 8u) {
                                            st32(dst, obj);
                                        } else if (ct_size > 0 && ct_size <= 256u) {
                                            memcpy(rt_ptr(dst), rt_ptr(obj), ct_size);
                                        } else {
                                            st32(dst, ld32(obj));
                                        }
                                    }
                                    rt_log("v_cxx_throw_exception: caught obj=%#x info=%#x -> handler=%#x frame_ebp=%#x saved_esp=%#x",
                                           obj, info, addr, frame_ebp, saved_esp);
                                    st32(reg + 8u, (uint32_t)(thi + 1));
                                    st32(ctx->fs_base, reg);
                                    ctx->ebp = frame_ebp;
                                    ctx->esp = saved_esp - 0x40u;
                                    uint32_t cont = rt_call(ctx, addr, 0, NULL);
                                    if (cont) {
                                        ctx->ebp = frame_ebp;
                                        ctx->esp = saved_esp;
                                        x86_dispatch(ctx, cont);
                                        return;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        if (next <= reg) break;
        reg = next;
    }

    rt_fatal("_CxxThrowException(obj=%#x, info=%#x) unhandled", obj, info);
}

/* ---- MSVCP140 ---- */
static uint32_t g_locale_imp;
static void p_xbad_alloc(X86Ctx *ctx) { (void)ctx; rt_fatal("std::_Xbad_alloc() called"); }
static void p_xlength_error(X86Ctx *ctx) { rt_fatal("std::_Xlength_error(\"%s\") called", A(0) ? rt_str(A(0)) : ""); }
static void p_xout_of_range(X86Ctx *ctx) { rt_fatal("std::_Xout_of_range(\"%s\") called", A(0) ? rt_str(A(0)) : ""); }
static void p_this_ret_this(X86Ctx *ctx) { RET(ctx->ecx); }
static void p_basic_ios_init_mem(uint32_t ios, uint32_t sb)
{
    if (!ios || !rt_vm_is_committed(ios + 0x44u)) return;
    memset(rt_ptr(ios + 4u), 0, 0x40u);
    st32(ios + 0x14u, 0x201u); /* skipws | dec */
    st32(ios + 0x18u, 6u);     /* precision */
    st32(ios + 0x38u, sb);     /* _Mystrbuf */
    st32(ios + 0x3Cu, 0u);     /* _Tiestr */
    st8(ios + 0x40u, ' ');     /* _Fillch */
}
static void p_basic_ios_ctor(X86Ctx *ctx)
{
    p_basic_ios_init_mem(ctx->ecx, 0);
    RET(ctx->ecx);
}
static void p_basic_ios_setstate(X86Ctx *ctx)
{
    uint32_t ios = ctx->ecx;
    uint32_t state = A(0);
    if (ios && rt_vm_is_committed(ios + 0x0Cu)) {
        uint32_t cur = ld32(ios + 0x0Cu);
        st32(ios + 0x0Cu, cur | state);
    }
    RET(0);
}
static void p_istream_extract_fail(X86Ctx *ctx)
{
    uint32_t self = ctx->ecx;
    if (self && rt_vm_is_committed(self)) {
        uint32_t vbptr = ld32(self);
        if (vbptr && rt_vm_is_committed(vbptr + 4u)) {
            uint32_t ios_off = ld32(vbptr + 4u);
            if (ios_off < 0x400u && rt_vm_is_committed(self + ios_off + 0x0Cu)) {
                uint32_t ios = self + ios_off;
                st32(ios + 0x0Cu, ld32(ios + 0x0Cu) | 0x2u); /* failbit */
            }
        }
    }
    RET(self);
}
static void p_basic_stream_ctor(X86Ctx *ctx)
{
    uint32_t self = ctx->ecx;
    uint32_t sb = A(0);
    if (self && rt_vm_is_committed(self)) {
        uint32_t vbptr = ld32(self);
        if (vbptr && rt_vm_is_committed(vbptr + 4u)) {
            uint32_t ios_off = ld32(vbptr + 4u);
            if (ios_off < 0x400u) p_basic_ios_init_mem(self + ios_off, sb);
        }
    }
    RET(self);
}
static void p_basic_streambuf_ctor(X86Ctx *ctx)
{
    uint32_t self = ctx->ecx;
    if (self && rt_vm_is_committed(self + 0x38u)) {
        memset(rt_ptr(self + 4u), 0, 0x34u);
        st32(self + 0x0Cu, self + 0x04u); /* _IGfirst = &_Gfirst */
        st32(self + 0x10u, self + 0x08u); /* _IPfirst = &_Pfirst */
        st32(self + 0x1Cu, self + 0x14u); /* _IGnext  = &_Gnext  */
        st32(self + 0x20u, self + 0x18u); /* _IPnext  = &_Pnext  */
        st32(self + 0x2Cu, self + 0x24u); /* _IGcount = &_Gcount */
        st32(self + 0x30u, self + 0x28u); /* _IPcount = &_Pcount */
    }
    RET(self);
}
static void p_this_noop(X86Ctx *ctx) { (void)ctx; }
static void p_this_ret0(X86Ctx *ctx) { (void)ctx; RET(0); }
static void p_this_ret_m1(X86Ctx *ctx) { (void)ctx; RET((uint32_t)-1); }
static void p_this_ret64_zero(X86Ctx *ctx) { (void)ctx; RET64(0); }
static void p_this_widen(X86Ctx *ctx) { RET(A(0) & 0xFFu); }
static uint32_t g_locale_vtable, g_codecvt_facet, g_locale_facets;
static void p_ensure_locale_imp(void)
{
    if (g_locale_imp) return;
    g_locale_vtable = rt_heap_alloc(16, 1);
    st32(g_locale_vtable + 0, rt_hle_thunk("msvcp140.dll", "__ogd_loc_dtor"));
    st32(g_locale_vtable + 4, rt_hle_thunk("msvcp140.dll", "__ogd_loc_incref"));
    st32(g_locale_vtable + 8, rt_hle_thunk("msvcp140.dll", "__ogd_loc_decref"));

    g_codecvt_facet = rt_heap_alloc(32, 1);
    st32(g_codecvt_facet + 0, g_locale_vtable);
    st32(g_codecvt_facet + 4, 1);

    g_locale_facets = rt_heap_alloc(64 * 4, 1);
    for (uint32_t i = 0; i < 64; i++) st32(g_locale_facets + i * 4u, g_codecvt_facet);

    g_locale_imp = rt_heap_alloc(64, 1);
    st32(g_locale_imp + 0x00u, g_locale_vtable);
    st32(g_locale_imp + 0x04u, 1);
    st32(g_locale_imp + 0x08u, g_locale_facets);
    st32(g_locale_imp + 0x0Cu, 64);
    st32(g_locale_imp + 0x14u, 0);
}
static void p_this_getloc(X86Ctx *ctx)
{
    uint32_t sret = A(0);
    p_ensure_locale_imp();
    if (sret) { st32(sret, 0); st32(sret + 4u, g_locale_imp); }
    RET(sret);
}
static void p_Getgloballocale(X86Ctx *ctx)
{
    (void)ctx;
    p_ensure_locale_imp();
    RET(g_locale_imp);
}
static void p_codecvt_getcat(X86Ctx *ctx)
{
    uint32_t pcat = A(0);
    p_ensure_locale_imp();
    if (pcat) st32(pcat, g_codecvt_facet);
    RET(1);
}
static void p_codecvt_always_noconv(X86Ctx *ctx) { (void)ctx; RET(1); }
static void p_codecvt_ok(X86Ctx *ctx) { (void)ctx; RET(3 /* noconv */); }
static void p_fiopen(X86Ctx *ctx)
{
    char path[1024];
    u_norm_path(rt_str(A(0)), path, sizeof(path));
    int mode = (int)A(1);
    const char *m = (mode & 2) ? ((mode & 1) ? "r+b" : "wb") : "rb";
    FILE *fp = path[0] ? fopen(path, m) : NULL;
    RET(u_file_alloc(fp));
}
static void p_streambuf_sputn(X86Ctx *ctx)
{
    uint64_t n = ld64(ctx->esp + 8);
    RET64(n);
}
static void p_ostream_insert_streambuf(X86Ctx *ctx)
{
    uint32_t self = ctx->ecx, sb = A(0);
    FILE *src = (sb && rt_vm_is_committed(sb + 0x50u)) ? u_file_host(ld32(sb + 0x4Cu)) : NULL;
    FILE *dst = (self && rt_vm_is_committed(self + 0x54u)) ? u_file_host(ld32(self + 0x50u)) : NULL;
    if (src && dst) {
        char buf[16384];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), src)) > 0) {
            fwrite(buf, 1, n, dst);
        }
        fflush(dst);
    }
    RET(self);
}

/* ---- KERNEL32 / SHELL32 additions ---- */
static void k_InitializeSListHead(X86Ctx *ctx) { uint32_t head = A(0); if (head) st64(head, 0); }
static void k_GetPhysicallyInstalledSystemMemory(X86Ctx *ctx)
{
    uint32_t out = A(0);
    if (out) st64(out, 8ULL * 1024ULL * 1024ULL);
    RET(1);
}
static void k_InitializeConditionVariable(X86Ctx *ctx) { uint32_t cv = A(0); if (cv) st32(cv, 0); }
static pthread_mutex_t cv_guard = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv_global = PTHREAD_COND_INITIALIZER;
static void k_SleepConditionVariableCS(X86Ctx *ctx)
{
    (void)ctx;
    pthread_mutex_lock(&cv_guard);
    pthread_mutex_unlock(&cv_guard);
    host_sleep_ms(1);
    RET(1);
}
static void k_WakeAllConditionVariable(X86Ctx *ctx) { (void)ctx; pthread_cond_broadcast(&cv_global); }
static void k_GetOverlappedResult(X86Ctx *ctx)
{
    uint32_t ovl = A(1), bytes = A(2);
    if (bytes && ovl) st32(bytes, ld32(ovl + 4));
    RET(1);
}
static void s_SHGetSpecialFolderPathA(X86Ctx *ctx)
{
    uint32_t buf = A(1), csidl = A(2);
    const char *path = (csidl & 0xFFu) == 5u ? "C:\\Users\\GrimDawn\\Documents" : "C:\\Users\\GrimDawn";
    if (buf) strcpy((char *)rt_ptr(buf), path);
    RET(1);
}

static void u_strcmp(X86Ctx *ctx) { RET((uint32_t)strcmp(rt_str(A(0)), rt_str(A(1)))); }
static void u_strcpy(X86Ctx *ctx) { strcpy((char *)rt_ptr(A(0)), rt_str(A(1))); RET(A(0)); }
static void u_vsnprintf(X86Ctx *ctx)
{
    uint32_t buf_g = A(0), count = A(1), fmt_g = A(2), va = A(3);
    const char *fmt = rt_str(fmt_g);
    if (!fmt) { RET(-1); return; }
    char out[4096];
    size_t pos = u_vformat(fmt, va, out, sizeof(out));
    if (buf_g && count > 0) {
        size_t w = pos < (size_t)count ? pos : (size_t)count - 1;
        memcpy(rt_ptr(buf_g), out, w);
        st8(buf_g + (uint32_t)w, 0);
    }
    RET((uint32_t)pos);
}
static void u_vsprintf(X86Ctx *ctx)
{
    uint32_t buf_g = A(0), fmt_g = A(1), va = A(2);
    const char *fmt = rt_str(fmt_g);
    if (!fmt) { RET(-1); return; }
    char out[4096];
    size_t pos = u_vformat(fmt, va, out, sizeof(out));
    if (buf_g) memcpy(rt_ptr(buf_g), out, (pos < sizeof(out) ? pos : sizeof(out) - 1) + 1);
    RET((uint32_t)pos);
}

static void u_sprintf(X86Ctx *ctx)
{
    uint32_t buf_g = A(0), fmt_g = A(1);
    const char *fmt = rt_str(fmt_g);
    if (!fmt) { RET(-1); return; }
    char out[4096];
    size_t pos = u_vformat(fmt, ctx->esp + 12, out, sizeof(out));
    if (buf_g) memcpy(rt_ptr(buf_g), out, (pos < sizeof(out) ? pos : sizeof(out) - 1) + 1);
    RET((uint32_t)pos);
}

static const HleDef ogd_ucrt_defs[] = {
    /* api-ms-win-crt-heap */
    {"api-ms-win-crt-heap-l1-1-0.dll", "malloc", u_malloc, 0},
    {"api-ms-win-crt-heap-l1-1-0.dll", "free", u_free, 0},
    {"api-ms-win-crt-heap-l1-1-0.dll", "calloc", u_calloc, 0},
    {"api-ms-win-crt-heap-l1-1-0.dll", "realloc", u_realloc, 0},
    {"api-ms-win-crt-heap-l1-1-0.dll", "_callnewh", u_callnewh, 0},
    {"api-ms-win-crt-heap-l1-1-0.dll", "_set_new_mode", u_set_new_mode, 0},

    /* api-ms-win-crt-environment & locale */
    {"api-ms-win-crt-environment-l1-1-0.dll", "getenv", u_getenv, 0},
    {"api-ms-win-crt-locale-l1-1-0.dll", "_configthreadlocale", u_configthreadlocale, 0},
    {"api-ms-win-crt-locale-l1-1-0.dll", "_create_locale", u_create_locale, 0},
    {"api-ms-win-crt-locale-l1-1-0.dll", "setlocale", u_setlocale, 0},

    /* api-ms-win-crt-runtime */
    {"api-ms-win-crt-runtime-l1-1-0.dll", "__p___argc", u_p___argc, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "__p___argv", u_p___argv, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_get_narrow_winmain_command_line", u_get_narrow_winmain_command_line, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_configure_narrow_argv", u_ret_zero, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_initialize_narrow_environment", u_ret_zero, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_controlfp_s", u_controlfp_s, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_errno", u_errno, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_initterm", u_initterm, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_initterm_e", u_initterm_e, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_initialize_onexit_table", u_initialize_onexit_table, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_register_onexit_function", u_register_onexit_function, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_execute_onexit_table", u_ret_zero, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_crt_atexit", u_crt_atexit, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_register_thread_local_exe_atexit_callback", u_ret_zero, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_cexit", u_ret_zero, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_c_exit", u_ret_zero, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_exit", u_exit_guest, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "exit", u_exit_guest, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_set_app_type", u_ret_zero, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_seh_filter_dll", u_ret_zero, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_seh_filter_exe", u_ret_zero, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_invalid_parameter_noinfo", u_invalid_param_noinfo, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_invalid_parameter_noinfo_noreturn", u_invalid_param, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "strerror", u_strerror, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "perror", u_perror, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "system", u_system, 0},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "terminate", u_terminate, 0},

    /* api-ms-win-crt-convert */
    {"api-ms-win-crt-convert-l1-1-0.dll", "atoi", u_atoi, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "atof", u_atof, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_wtoi", u_wtoi, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_wtof", u_wtof, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "strtol", u_strtol, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "strtod", u_strtod, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "strtoul", u_strtoul, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_strtoui64", u_strtoui64, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_itoa", u_itoa, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_itoa_s", u_itoa_s, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_itow", u_itow, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_itow_s", u_itow_s, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_gcvt_s", u_gcvt_s, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "mbstowcs", u_mbstowcs, 0},
    {"api-ms-win-crt-convert-l1-1-0.dll", "wcstombs", u_wcstombs, 0},

    /* api-ms-win-crt-string */
    {"api-ms-win-crt-string-l1-1-0.dll", "strlen", u_strlen, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "strncmp", u_strncmp, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "strncpy", u_strncpy, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "strncat", u_strncat, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "strcpy_s", u_strcpy_s, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "strncpy_s", u_strncpy_s, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "strcat_s", u_strcat_s, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "strpbrk", u_strpbrk, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "_strdup", u_strdup, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "_stricmp", u_stricmp, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "_strnicmp", u_strnicmp, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "_memicmp", u_memicmp, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "_wcsdup", u_wcsdup, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "_wcsicmp", u_wcsicmp, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "_wcsnicmp", u_wcsnicmp, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "wcscpy_s", u_wcscpy_s, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "isalpha", u_isalpha, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "isdigit", u_isdigit, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "ispunct", u_ispunct, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "isspace", u_isspace, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "isxdigit", u_isxdigit, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "tolower", u_tolower, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "toupper", u_toupper, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "iswalpha", u_iswalpha, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "iswblank", u_iswblank, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "iswdigit", u_iswdigit, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "iswpunct", u_iswpunct, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "towlower", u_towlower, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "_towlower_l", u_towlower, 0},
    {"api-ms-win-crt-string-l1-1-0.dll", "_towupper_l", u_towupper, 0},

    /* api-ms-win-crt-math */
    {"api-ms-win-crt-math-l1-1-0.dll", "__libm_sse2_cosf", u_libm_sse2_cosf, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "__libm_sse2_sinf", u_libm_sse2_sinf, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "__libm_sse2_tanf", u_libm_sse2_tanf, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "__libm_sse2_acosf", u_libm_sse2_acosf, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "__libm_sse2_asinf", u_libm_sse2_asinf, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "__libm_sse2_log10f", u_libm_sse2_log10f, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "__libm_sse2_powf", u_libm_sse2_powf, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "__libm_sse2_log", u_libm_sse2_log, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_libm_sse2_atan_precise", u_libm_sse2_atan_p, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_libm_sse2_cos_precise", u_libm_sse2_cos_p, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_libm_sse2_exp_precise", u_libm_sse2_exp_p, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_libm_sse2_log_precise", u_libm_sse2_log_p, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_libm_sse2_log10_precise", u_libm_sse2_log10_p, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_libm_sse2_pow_precise", u_libm_sse2_pow_p, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_libm_sse2_sin_precise", u_libm_sse2_sin_p, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_libm_sse2_sqrt_precise", u_libm_sse2_sqrt_p, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "ceil", u_ceil, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "floor", u_floor, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "cosh", u_cosh, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "sinh", u_sinh, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "tanh", u_tanh, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "ldexp", u_ldexp, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "truncf", u_truncf, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_finite", u_finite, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "__setusermatherr", u_ret_zero, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_except1", u_ret_zero, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_CIcosh", u_CIcosh, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_CIsinh", u_CIsinh, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_CItanh", u_CItanh, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_CIpow", u_CIpow, 0},
    {"api-ms-win-crt-math-l1-1-0.dll", "_CIfmod", u_CIfmod, 0},

    /* api-ms-win-crt-stdio & filesystem */
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__acrt_iob_func", u_acrt_iob_func, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__p__commode", u_p_commode, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__p__fmode", u_p_fmode, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "_set_fmode", u_set_fmode, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vsprintf", u_stdio_common_vsprintf, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vsprintf_s", u_stdio_common_vsprintf, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vswprintf", u_stdio_common_vswprintf, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vswprintf_s", u_stdio_common_vswprintf, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vfprintf", u_stdio_common_vfprintf, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vsscanf", u_stdio_common_vsscanf, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vfscanf", u_ret_zero, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vswscanf", u_stdio_common_vswscanf, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fopen", u_fopen, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fopen_s", u_fopen_s, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fclose", u_fclose, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fread", u_fread, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fwrite", u_fwrite, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fseek", u_fseek, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "ftell", u_ftell, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "_fseeki64", u_fseeki64, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "_ftelli64", u_ftelli64, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fflush", u_fflush, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "feof", u_feof, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "ferror", u_ferror, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "clearerr", u_clearerr, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fgetc", u_fgetc, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "getc", u_fgetc, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "ungetc", u_ungetc, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fputc", u_fputc, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "putchar", u_putchar, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fputs", u_fputs, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fgets", u_fgets, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fgetpos", u_fgetpos, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "fsetpos", u_fsetpos, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "setvbuf", u_setvbuf, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "_fileno", u_fileno, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "_commit", u_commit, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "_flushall", u_flushall, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "tmpfile", u_tmpfile, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "tmpnam", u_tmpnam, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "_popen", u_popen, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "_pclose", u_pclose, 0},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "_get_stream_buffer_pointers", u_get_stream_buffer_pointers, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "_mkdir", u_mkdir, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "_chmod", u_chmod, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "remove", u_remove, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "rename", u_rename, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "_fstat64", u_fstat64, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "_findfirst64i32", u_findfirst, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "_findnext64i32", u_findnext, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "_findclose", u_findclose, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "_lock_file", u_lock_file, 0},
    {"api-ms-win-crt-filesystem-l1-1-0.dll", "_unlock_file", u_lock_file, 0},

    /* api-ms-win-crt-time */
    {"api-ms-win-crt-time-l1-1-0.dll", "_time64", u_time64, 0},
    {"api-ms-win-crt-time-l1-1-0.dll", "_localtime64", u_localtime64, 0},
    {"api-ms-win-crt-time-l1-1-0.dll", "_gmtime64", u_gmtime64, 0},
    {"api-ms-win-crt-time-l1-1-0.dll", "_mktime64", u_mktime64, 0},
    {"api-ms-win-crt-time-l1-1-0.dll", "_difftime64", u_difftime64, 0},
    {"api-ms-win-crt-time-l1-1-0.dll", "clock", u_clock, 0},
    {"api-ms-win-crt-time-l1-1-0.dll", "strftime", u_strftime, 0},
    {"api-ms-win-crt-time-l1-1-0.dll", "_strdate", u_strdate, 0},
    {"api-ms-win-crt-time-l1-1-0.dll", "_strdate_s", u_strdate_s, 0},
    {"api-ms-win-crt-time-l1-1-0.dll", "_strtime_s", u_strtime_s, 0},

    /* api-ms-win-crt-utility */
    {"api-ms-win-crt-utility-l1-1-0.dll", "srand", u_srand, 0},
    {"api-ms-win-crt-utility-l1-1-0.dll", "rand", u_rand, 0},
    {"api-ms-win-crt-utility-l1-1-0.dll", "qsort", u_qsort, 0},

    /* VCRUNTIME140 */
    {"vcruntime140.dll", "memcpy", v_memcpy, 0},
    {"vcruntime140.dll", "memmove", v_memmove, 0},
    {"vcruntime140.dll", "memset", v_memset, 0},
    {"vcruntime140.dll", "memchr", v_memchr, 0},
    {"vcruntime140.dll", "strchr", v_strchr, 0},
    {"vcruntime140.dll", "strrchr", v_strrchr, 0},
    {"vcruntime140.dll", "strstr", v_strstr, 0},
    {"vcruntime140.dll", "wcsrchr", v_wcsrchr, 0},
    {"vcruntime140.dll", "_purecall", v_purecall, 0},
    {"vcruntime140.dll", "__std_exception_copy", v_std_exception_copy, 0},
    {"vcruntime140.dll", "__std_exception_destroy", v_std_exception_destroy, 0},
    {"vcruntime140.dll", "__std_terminate", u_terminate, 0},
    {"vcruntime140.dll", "__std_type_info_destroy_list", p_this_noop, 0},
    {"vcruntime140.dll", "__std_type_info_name", v_std_type_info_name, 0},
    {"vcruntime140.dll", "__vcrt_InitializeCriticalSectionEx", v_vcrt_InitCSEx, 0},
    {"vcruntime140.dll", "_except_handler3", v_except_handler4_common, 0},
    {"vcruntime140.dll", "_except_handler4_common", v_except_handler4_common, 0},
    {"vcruntime140.dll", "__CxxFrameHandler3", v_cxx_frame_handler3, 0},
    {"vcruntime140.dll", "_CxxThrowException", v_cxx_throw_exception, 2},

    /* MSVCP140 (functions; data symbols ?_BADOFF@std@@3_JB & ?id@?$codecvt... go via rt_stub_for is_data=1) */
    {"msvcp140.dll", "?_Xbad_alloc@std@@YAXXZ", p_xbad_alloc, 0},
    {"msvcp140.dll", "?_Xlength_error@std@@YAXPBD@Z", p_xlength_error, 0},
    {"msvcp140.dll", "?_Xout_of_range@std@@YAXPBD@Z", p_xout_of_range, 0},
    {"msvcp140.dll", "??0?$basic_ios@DU?$char_traits@D@std@@@std@@IAE@XZ", p_basic_ios_ctor, 0},
    {"msvcp140.dll", "??0?$basic_iostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@@Z", p_basic_stream_ctor, 2},
    {"msvcp140.dll", "??0?$basic_istream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@_N@Z", p_basic_stream_ctor, 3},
    {"msvcp140.dll", "??0?$basic_ostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@_N@Z", p_basic_stream_ctor, 3},
    {"msvcp140.dll", "??0?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAE@XZ", p_basic_streambuf_ctor, 0},
    {"msvcp140.dll", "??0_Lockit@std@@QAE@H@Z", p_this_ret_this, 1},
    {"msvcp140.dll", "??1?$basic_ios@DU?$char_traits@D@std@@@std@@UAE@XZ", p_this_noop, 0},
    {"msvcp140.dll", "??1?$basic_iostream@DU?$char_traits@D@std@@@std@@UAE@XZ", p_this_noop, 0},
    {"msvcp140.dll", "??1?$basic_istream@DU?$char_traits@D@std@@@std@@UAE@XZ", p_this_noop, 0},
    {"msvcp140.dll", "??1?$basic_ostream@DU?$char_traits@D@std@@@std@@UAE@XZ", p_this_noop, 0},
    {"msvcp140.dll", "??1?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAE@XZ", p_this_noop, 0},
    {"msvcp140.dll", "??1_Lockit@std@@QAE@XZ", p_this_noop, 0},
    {"msvcp140.dll", "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@H@Z", p_this_ret_this, 1},
    {"msvcp140.dll", "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@I@Z", p_this_ret_this, 1},
    {"msvcp140.dll", "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@M@Z", p_this_ret_this, 1},
    {"msvcp140.dll", "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@P6AAAV01@AAV01@@Z@Z", p_this_ret_this, 1},
    {"msvcp140.dll", "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@P6AAAVios_base@1@AAV21@@Z@Z", p_this_ret_this, 1},
    {"msvcp140.dll", "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@_K@Z", p_this_ret_this, 2},
    {"msvcp140.dll", "??5?$basic_istream@DU?$char_traits@D@std@@@std@@QAEAAV01@AAI@Z", p_istream_extract_fail, 1},
    {"msvcp140.dll", "?_Ipfx@?$basic_istream@DU?$char_traits@D@std@@@std@@QAE_N_N@Z", p_this_ret0, 1},
    {"msvcp140.dll", "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@@Z", p_ostream_insert_streambuf, 1},
    {"msvcp140.dll", "??Bid@locale@std@@QAEIXZ", p_this_ret0, 0},
    {"msvcp140.dll", "__ogd_loc_dtor",   p_this_ret0, 1},
    {"msvcp140.dll", "__ogd_loc_incref", p_this_noop, 0},
    {"msvcp140.dll", "__ogd_loc_decref", p_this_ret0, 0},
    {"msvcp140.dll", "?_Fiopen@std@@YAPAU_iobuf@@PBDHH@Z", p_fiopen, 0},
    {"msvcp140.dll", "?_Getcat@?$codecvt@DDU_Mbstatet@@@std@@SAIPAPBVfacet@locale@2@PBV42@@Z", p_codecvt_getcat, 0},
    {"msvcp140.dll", "?_Getgloballocale@locale@std@@CAPAV_Locimp@12@XZ", p_Getgloballocale, 0},
    {"msvcp140.dll", "?_Init@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEXXZ", p_basic_streambuf_ctor, 0},
    {"msvcp140.dll", "?_Lock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEXXZ", p_this_noop, 0},
    {"msvcp140.dll", "?_Osfx@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEXXZ", p_this_noop, 0},
    {"msvcp140.dll", "?_Unlock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEXXZ", p_this_noop, 0},
    {"msvcp140.dll", "?always_noconv@codecvt_base@std@@QBE_NXZ", p_codecvt_always_noconv, 0},
    {"msvcp140.dll", "?flush@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV12@XZ", p_this_ret_this, 0},
    {"msvcp140.dll", "?getloc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QBE?AVlocale@2@XZ", p_this_getloc, 1},
    {"msvcp140.dll", "?imbue@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEXABVlocale@2@@Z", p_this_noop, 1},
    {"msvcp140.dll", "?in@?$codecvt@DDU_Mbstatet@@@std@@QBEHAAU_Mbstatet@@PBD1AAPBDPAD3AAPAD@Z", p_codecvt_ok, 7},
    {"msvcp140.dll", "?out@?$codecvt@DDU_Mbstatet@@@std@@QBEHAAU_Mbstatet@@PBD1AAPBDPAD3AAPAD@Z", p_codecvt_ok, 7},
    {"msvcp140.dll", "?put@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV12@D@Z", p_this_ret_this, 1},
    {"msvcp140.dll", "?setbuf@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEPAV12@PAD_J@Z", p_this_ret_this, 3},
    {"msvcp140.dll", "?setstate@?$basic_ios@DU?$char_traits@D@std@@@std@@QAEXH_N@Z", p_basic_ios_setstate, 2},
    {"msvcp140.dll", "?showmanyc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JXZ", p_this_ret64_zero, 0},
    {"msvcp140.dll", "?sputc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAEHD@Z", p_this_ret0, 1},
    {"msvcp140.dll", "?sgetc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAEHXZ", p_this_ret_m1, 0},
    {"msvcp140.dll", "?sbumpc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAEHXZ", p_this_ret_m1, 0},
    {"msvcp140.dll", "?snextc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAEHXZ", p_this_ret_m1, 0},
    {"msvcp140.dll", "?sputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAE_JPBD_J@Z", p_streambuf_sputn, 3},
    {"msvcp140.dll", "?sync@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ", p_this_ret0, 0},
    {"msvcp140.dll", "?uflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ", p_this_ret_m1, 0},
    {"msvcp140.dll", "?uncaught_exception@std@@YA_NXZ", u_ret_zero, 0},
    {"msvcp140.dll", "?unshift@?$codecvt@DDU_Mbstatet@@@std@@QBEHAAU_Mbstatet@@PAD1AAPAD@Z", p_codecvt_ok, 4},
    {"msvcp140.dll", "?widen@?$basic_ios@DU?$char_traits@D@std@@@std@@QBEDD@Z", p_this_widen, 1},
    {"msvcp140.dll", "?xsgetn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPAD_J@Z", p_this_ret64_zero, 3},
    {"msvcp140.dll", "?xsputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPBD_J@Z", p_streambuf_sputn, 3},

    /* KERNEL32 & SHELL32 additions */
    {"kernel32.dll", "InitializeSListHead", k_InitializeSListHead, 1},
    {"kernel32.dll", "GetPhysicallyInstalledSystemMemory", k_GetPhysicallyInstalledSystemMemory, 1},
    {"kernel32.dll", "InitializeConditionVariable", k_InitializeConditionVariable, 1},
    {"kernel32.dll", "SleepConditionVariableCS", k_SleepConditionVariableCS, 3},
    {"kernel32.dll", "WakeAllConditionVariable", k_WakeAllConditionVariable, 1},
    {"kernel32.dll", "GetOverlappedResult", k_GetOverlappedResult, 4},
    {"shell32.dll", "SHGetSpecialFolderPathA", s_SHGetSpecialFolderPathA, 4},

    /* msvcrt.dll (used via GetProcAddress by PE wrappers / legacy plugins) */
    {"msvcrt.dll", "malloc", u_malloc, 0},
    {"msvcrt.dll", "free", u_free, 0},
    {"msvcrt.dll", "calloc", u_calloc, 0},
    {"msvcrt.dll", "realloc", u_realloc, 0},
    {"msvcrt.dll", "memcpy", v_memcpy, 0},
    {"msvcrt.dll", "memmove", v_memmove, 0},
    {"msvcrt.dll", "memset", v_memset, 0},
    {"msvcrt.dll", "memchr", v_memchr, 0},
    {"msvcrt.dll", "strlen", u_strlen, 0},
    {"msvcrt.dll", "strcmp", u_strcmp, 0},
    {"msvcrt.dll", "strncmp", u_strncmp, 0},
    {"msvcrt.dll", "strcpy", u_strcpy, 0},
    {"msvcrt.dll", "strncpy", u_strncpy, 0},
    {"msvcrt.dll", "strchr", v_strchr, 0},
    {"msvcrt.dll", "strrchr", v_strrchr, 0},
    {"msvcrt.dll", "strstr", v_strstr, 0},
    {"msvcrt.dll", "_stricmp", u_stricmp, 0},
    {"msvcrt.dll", "_strnicmp", u_strnicmp, 0},
    {"msvcrt.dll", "_strdup", u_strdup, 0},
    {"msvcrt.dll", "atoi", u_atoi, 0},
    {"msvcrt.dll", "strtol", u_strtol, 0},
    {"msvcrt.dll", "strtoul", u_strtoul, 0},
    {"msvcrt.dll", "_vsnprintf", u_vsnprintf, 0},
    {"msvcrt.dll", "vsnprintf", u_vsnprintf, 0},
    {"msvcrt.dll", "vsprintf", u_vsprintf, 0},
    {"msvcrt.dll", "sprintf", u_sprintf, 0},
    {"msvcrt.dll", "qsort", u_qsort, 0},
    {"msvcrt.dll", "fopen", u_fopen, 0},
    {"msvcrt.dll", "fclose", u_fclose, 0},
    {"msvcrt.dll", "fread", u_fread, 0},
    {"msvcrt.dll", "fwrite", u_fwrite, 0},
    {"msvcrt.dll", "fflush", u_fflush, 0},
    {"msvcrt.dll", "toupper", u_toupper, 0},
    {"msvcrt.dll", "tolower", u_tolower, 0},
    {"msvcrt.dll", "exit", u_exit_guest, 0},
};

void ogd_ucrt_register(void)
{
    rt_hle_register(ogd_ucrt_defs, sizeof(ogd_ucrt_defs) / sizeof(*ogd_ucrt_defs));
}
