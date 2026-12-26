/*
 * Android NativeActivity entry point for Open Grim Dawn (ARM64 + Vulkan).
 */
#define _GNU_SOURCE
#include "rt.h"

#include <android/asset_manager.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <dlfcn.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <ctype.h>

#include "oa_android_window_lifecycle.h"
#include "ogd_imgui_menu.h"
#include "ogd_touch_layout.h"
#include "vk_support/display_android.h"

extern const X86FnEntry x86_fns_grimdawn[];
extern const uint32_t x86_fns_grimdawn_count;
extern const X86FnEntry x86_fns_engine[];
extern const uint32_t x86_fns_engine_count;
extern const X86FnEntry x86_fns_game[];
extern const uint32_t x86_fns_game_count;
extern const X86FnEntry x86_fns_direct3d11[];
extern const uint32_t x86_fns_direct3d11_count;
extern const X86FnEntry x86_fns_directinput[];
extern const uint32_t x86_fns_directinput_count;
extern const X86FnEntry x86_fns_ds8sound[];
extern const uint32_t x86_fns_ds8sound_count;

void rt_kernel32_register(void);
void rt_sync_register(void);
void rt_dinput_register(void);
void ogd_ucrt_register(void);
void ogd_win32_register(void);
void ogd_dsound_register(void);
void ogd_dsound_set_muted(int muted);
void ogd_lua51_register(void);
void ogd_d3dcompile_register(void);
void oa_graphics_register(void);
void oa_vk_android_initialize_log(const char *path);
void ogd_register_pe_tls(uint32_t base);
void oa_initialize_new_thread_tls(RtThread *t);
void host_install_fault_handler(void);

void rt_android_set_window(ANativeWindow *w);
void rt_android_set_foreground(int in_front);
void rt_android_key(uint32_t vk, uint32_t scan, int extended, int down);
void rt_android_char(uint32_t ch);
void rt_android_mouse_move(int x, int y);
void rt_android_mouse_button(int button, int down, int x, int y);
void ogd_android_get_mouse(int *x, int *y, uint8_t buttons[3]);
void rt_android_pad(uint32_t index, int connected, uint16_t buttons, uint8_t lt, uint8_t rt,
                    int16_t lx, int16_t ly, int16_t rx, int16_t ry);

#include "../ui/ogd_imgui_menu.h"

extern void ogd_audio_set_dialogue_boost(float v);
extern void ogd_audio_set_duck_floor(float v);
extern void ogd_audio_set_rolloff_scale(float v);

static struct android_app *g_app;
static ANativeActivity *g_ogd_activity;
static pthread_t g_guest_thread;
static int g_guest_started;
extern volatile int g_ogd_first_present_seen;
static uint64_t ogd_now_ms(void);

/* ---- Opt-in SIGPROF CPU hot-spot sampler (gated on <root>/profile.trigger) ---- */
#define OGD_PROF_TARGET 3000u
static uintptr_t g_prof_lib_base = 0;
static _Atomic int g_prof_active = 0;
static _Atomic uint32_t g_prof_n = 0;
static uint32_t g_prof_pcs[OGD_PROF_TARGET];

static void ogd_prof_sig(int sig, siginfo_t *si, void *uc)
{
    (void)sig;
    (void)si;
    if (!uc || !atomic_load_explicit(&g_prof_active, memory_order_relaxed)) return;
    if (!pthread_equal(pthread_self(), g_guest_thread)) return;
    uint32_t idx = atomic_fetch_add_explicit(&g_prof_n, 1u, memory_order_relaxed);
    if (idx >= OGD_PROF_TARGET) return;
#if defined(__aarch64__)
    uintptr_t pc = (uintptr_t)((const ucontext_t *)uc)->uc_mcontext.pc;
#else
    uintptr_t pc = 0;
#endif
    uintptr_t base = g_prof_lib_base;
    if (base && pc >= base && (pc - base) < 0x05000000u) {
        g_prof_pcs[idx] = (uint32_t)(pc - base);
    } else {
        g_prof_pcs[idx] = 0xFFFFFFF0u;
    }
}

static int ogd_prof_u32_cmp(const void *a, const void *b)
{
    uint32_t va = *(const uint32_t *)a, vb = *(const uint32_t *)b;
    return (va > vb) - (va < vb);
}

static void ogd_prof_tick(int in_game)
{
    static int s_state = 0; /* 0=idle, 1=running, 2=done */
    static char s_trig[1024] = "";
    if (s_state == 2) return;

    if (s_state == 0) {
        if (!in_game || !g_guest_started) return;
        const char *root = getenv("OGD_GAME_ROOT");
        if (!root || !*root) { s_state = 2; return; }
        snprintf(s_trig, sizeof(s_trig), "%s/profile.trigger", root);
        if (access(s_trig, F_OK) != 0) return;

        Dl_info dl;
        if (!dladdr((void *)ogd_prof_sig, &dl) || !dl.dli_fbase) { s_state = 2; return; }
        g_prof_lib_base = (uintptr_t)dl.dli_fbase;
        atomic_store_explicit(&g_prof_n, 0u, memory_order_relaxed);
        atomic_store_explicit(&g_prof_active, 1, memory_order_release);

        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = ogd_prof_sig;
        sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGPROF, &sa, NULL);

        struct itimerval it = { {0, 2000}, {0, 2000} };
        setitimer(ITIMER_PROF, &it, NULL);
        rt_log("PROF_START: base=%#lx target=%u hz=500", (unsigned long)g_prof_lib_base, OGD_PROF_TARGET);
        s_state = 1;
        return;
    }

    uint32_t n = atomic_load_explicit(&g_prof_n, memory_order_acquire);
    if (n < OGD_PROF_TARGET) return;

    struct itimerval zero = { {0, 0}, {0, 0} };
    setitimer(ITIMER_PROF, &zero, NULL);
    atomic_store_explicit(&g_prof_active, 0, memory_order_release);
    unlink(s_trig);
    s_state = 2;

    uint32_t count = (n > OGD_PROF_TARGET) ? OGD_PROF_TARGET : n;
    for (uint32_t i = 0; i < count; i++) {
        if (g_prof_pcs[i] != 0xFFFFFFF0u) g_prof_pcs[i] &= ~0x1Fu;
    }
    qsort(g_prof_pcs, count, sizeof(uint32_t), ogd_prof_u32_cmp);

    typedef struct { uint32_t off, cnt; } ProfBin;
    ProfBin bins[OGD_PROF_TARGET];
    uint32_t nb = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (nb > 0 && bins[nb - 1].off == g_prof_pcs[i]) bins[nb - 1].cnt++;
        else { bins[nb].off = g_prof_pcs[i]; bins[nb].cnt = 1u; nb++; }
    }
    for (uint32_t i = 0; i < nb; i++) {
        for (uint32_t j = i + 1; j < nb; j++) {
            if (bins[j].cnt > bins[i].cnt) {
                ProfBin t = bins[i]; bins[i] = bins[j]; bins[j] = t;
            }
        }
    }
    uint32_t top = nb < 30u ? nb : 30u;
    rt_log("PROF_DONE: samples=%u unique_bins=%u", count, nb);
    for (uint32_t i = 0; i < top; i++) {
        rt_log("PROF_HOT: #%02u +0x%07x samples=%u (%.1f%%)",
               i + 1u, bins[i].off, bins[i].cnt,
               100.0 * (double)bins[i].cnt / (double)count);
    }
}

const char *rt_data_root(void)
{
    return getenv("OGD_GAME_ROOT");
}

static void ogd_android_get_game_root(ANativeActivity *act, char *out, size_t out_cap)
{
    if (!out || out_cap == 0) return;
    out[0] = '\0';
    if (!act || !act->vm || !act->clazz) return;
    JNIEnv *env = NULL;
    int attached = 0;
    jint rc = (*act->vm)->GetEnv(act->vm, (void **)&env, JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if ((*act->vm)->AttachCurrentThread(act->vm, &env, NULL) != JNI_OK) return;
        attached = 1;
    } else if (rc != JNI_OK || !env) {
        return;
    }
    jclass act_cls = (*env)->GetObjectClass(env, act->clazz);
    if (act_cls) {
        jmethodID mid = (*env)->GetMethodID(env, act_cls, "getGameRoot", "()Ljava/lang/String;");
        if (mid) {
            jstring jpath = (jstring)(*env)->CallObjectMethod(env, act->clazz, mid);
            if (jpath) {
                const char *utf = (*env)->GetStringUTFChars(env, jpath, NULL);
                if (utf) {
                    snprintf(out, out_cap, "%s", utf);
                    (*env)->ReleaseStringUTFChars(env, jpath, utf);
                }
                (*env)->DeleteLocalRef(env, jpath);
            }
        }
        (*env)->DeleteLocalRef(env, act_cls);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
}

static void ogd_android_call_void_method(const char *method_name)
{
    ANativeActivity *act = g_ogd_activity;
    if (!act || !act->vm || !act->clazz || !method_name) return;
    JNIEnv *env = NULL;
    int attached = 0;
    jint rc = (*act->vm)->GetEnv(act->vm, (void **)&env, JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if ((*act->vm)->AttachCurrentThread(act->vm, &env, NULL) != JNI_OK) return;
        attached = 1;
    } else if (rc != JNI_OK || !env) {
        return;
    }
    jclass act_cls = (*env)->GetObjectClass(env, act->clazz);
    if (act_cls) {
        jmethodID mid = (*env)->GetMethodID(env, act_cls, method_name, "()V");
        if (mid) (*env)->CallVoidMethod(env, act->clazz, mid);
        (*env)->DeleteLocalRef(env, act_cls);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
}

static void ogd_android_call_string_method(const char *method_name, char *out, size_t out_cap)
{
    if (!out || out_cap == 0) return;
    out[0] = '\0';
    ANativeActivity *act = g_ogd_activity;
    if (!act || !act->vm || !act->clazz || !method_name) return;
    JNIEnv *env = NULL;
    int attached = 0;
    jint rc = (*act->vm)->GetEnv(act->vm, (void **)&env, JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if ((*act->vm)->AttachCurrentThread(act->vm, &env, NULL) != JNI_OK) return;
        attached = 1;
    } else if (rc != JNI_OK || !env) {
        return;
    }
    jclass act_cls = (*env)->GetObjectClass(env, act->clazz);
    if (act_cls) {
        jmethodID mid = (*env)->GetMethodID(env, act_cls, method_name, "()Ljava/lang/String;");
        if (mid) {
            jstring jval = (jstring)(*env)->CallObjectMethod(env, act->clazz, mid);
            if (jval) {
                const char *utf = (*env)->GetStringUTFChars(env, jval, NULL);
                if (utf) {
                    snprintf(out, out_cap, "%s", utf);
                    (*env)->ReleaseStringUTFChars(env, jval, utf);
                }
                (*env)->DeleteLocalRef(env, jval);
            }
        }
        (*env)->DeleteLocalRef(env, act_cls);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
}

static void ogd_android_call_string_arg_method(const char *method_name, const char *arg)
{
    ANativeActivity *act = g_ogd_activity;
    if (!act || !act->vm || !act->clazz || !method_name) return;
    JNIEnv *env = NULL;
    int attached = 0;
    jint rc = (*act->vm)->GetEnv(act->vm, (void **)&env, JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if ((*act->vm)->AttachCurrentThread(act->vm, &env, NULL) != JNI_OK) return;
        attached = 1;
    } else if (rc != JNI_OK || !env) {
        return;
    }
    jclass act_cls = (*env)->GetObjectClass(env, act->clazz);
    jstring jarg = (*env)->NewStringUTF(env, arg ? arg : "");
    if (act_cls && jarg) {
        jmethodID mid = (*env)->GetMethodID(env, act_cls, method_name, "(Ljava/lang/String;)V");
        if (mid) (*env)->CallVoidMethod(env, act->clazz, mid, jarg);
    }
    if (jarg) (*env)->DeleteLocalRef(env, jarg);
    if (act_cls) (*env)->DeleteLocalRef(env, act_cls);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
}

__attribute__((visibility("hidden"))) void ogd_android_open_setup(void)
{
    ogd_android_call_void_method("openSetup");
}

static void ogd_android_trigger_rumble(int dur_ms, int low_amp, int high_amp)
{
    ANativeActivity *act = g_ogd_activity;
    if (!act || !act->vm || !act->clazz) return;
    JNIEnv *env = NULL;
    int attached = 0;
    jint rc = (*act->vm)->GetEnv(act->vm, (void **)&env, JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if ((*act->vm)->AttachCurrentThread(act->vm, &env, NULL) != JNI_OK) return;
        attached = 1;
    } else if (rc != JNI_OK || !env) {
        return;
    }
    jclass act_cls = (*env)->GetObjectClass(env, act->clazz);
    if (act_cls) {
        jmethodID mid = (*env)->GetMethodID(env, act_cls, "triggerRumble", "(III)V");
        if (mid) (*env)->CallVoidMethod(env, act->clazz, mid, (jint)dur_ms, (jint)low_amp, (jint)high_amp);
        (*env)->DeleteLocalRef(env, act_cls);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
}

__attribute__((visibility("hidden"))) void ogd_android_open_crash_report(void)
{
    ogd_android_call_void_method("openCrashReport");
}

__attribute__((visibility("hidden"))) void ogd_android_get_driver_list(char *out, size_t cap)
{
    ogd_android_call_string_method("getDriverList", out, cap);
}

__attribute__((visibility("hidden"))) void ogd_android_select_driver(const char *id)
{
    ogd_android_call_string_arg_method("selectDriverId", id);
}

__attribute__((visibility("hidden"))) void ogd_android_download_latest_turnip(void)
{
    ogd_android_call_void_method("downloadLatestTurnip");
}

__attribute__((visibility("hidden"))) void ogd_android_get_driver_download_status(char *out, size_t cap)
{
    ogd_android_call_string_method("getDriverDownloadStatus", out, cap);
}

__attribute__((visibility("hidden"))) void ogd_android_restart_game(void)
{
    ogd_android_call_void_method("restartGame");
}

__attribute__((visibility("hidden"))) void ogd_android_open_url(const char *url)
{
    if (!url || !*url) return;
    ANativeActivity *act = g_ogd_activity;
    if (!act || !act->vm || !act->clazz) return;
    JNIEnv *env = NULL;
    int attached = 0;
    jint rc = (*act->vm)->GetEnv(act->vm, (void **)&env, JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if ((*act->vm)->AttachCurrentThread(act->vm, &env, NULL) != JNI_OK) return;
        attached = 1;
    } else if (rc != JNI_OK || !env) {
        return;
    }
    jstring jurl = (*env)->NewStringUTF(env, url);
    jstring jaction = (*env)->NewStringUTF(env, "android.intent.action.VIEW");
    jclass uri_cls = (*env)->FindClass(env, "android/net/Uri");
    jclass intent_cls = (*env)->FindClass(env, "android/content/Intent");
    jclass act_cls = (*env)->GetObjectClass(env, act->clazz);
    if (jurl && jaction && uri_cls && intent_cls && act_cls) {
        jmethodID parse_mid = (*env)->GetStaticMethodID(env, uri_cls, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
        jmethodID intent_init = (*env)->GetMethodID(env, intent_cls, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V");
        jmethodID add_flags = (*env)->GetMethodID(env, intent_cls, "addFlags", "(I)Landroid/content/Intent;");
        jmethodID start_act = (*env)->GetMethodID(env, act_cls, "startActivity", "(Landroid/content/Intent;)V");
        if (parse_mid && intent_init && start_act) {
            jobject uri = (*env)->CallStaticObjectMethod(env, uri_cls, parse_mid, jurl);
            if (!(*env)->ExceptionCheck(env) && uri) {
                jobject intent = (*env)->NewObject(env, intent_cls, intent_init, jaction, uri);
                if (!(*env)->ExceptionCheck(env) && intent) {
                    if (add_flags) {
                        (*env)->CallObjectMethod(env, intent, add_flags, (jint)0x10000000 /* FLAG_ACTIVITY_NEW_TASK */);
                    }
                    if (!(*env)->ExceptionCheck(env)) {
                        (*env)->CallVoidMethod(env, act->clazz, start_act, intent);
                    }
                    (*env)->DeleteLocalRef(env, intent);
                }
                (*env)->DeleteLocalRef(env, uri);
            }
        }
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (jurl) (*env)->DeleteLocalRef(env, jurl);
    if (jaction) (*env)->DeleteLocalRef(env, jaction);
    if (uri_cls) (*env)->DeleteLocalRef(env, uri_cls);
    if (intent_cls) (*env)->DeleteLocalRef(env, intent_cls);
    if (act_cls) (*env)->DeleteLocalRef(env, act_cls);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
}
static _Atomic int g_buf_width = 1280;
static _Atomic int g_buf_height = 720;
static _Atomic int g_game_w = 0;
static _Atomic int g_game_h = 0;
static _Atomic int g_app_paused = 0;
static _Atomic int g_app_destroying = 0;

int ogd_android_should_pause_render(void)
{
    return atomic_load_explicit(&g_app_paused, memory_order_acquire) &&
           !atomic_load_explicit(&g_app_destroying, memory_order_acquire);
}

int ogd_android_is_destroying(void)
{
    return atomic_load_explicit(&g_app_destroying, memory_order_acquire);
}

void ogd_android_set_game_size(int w, int h)
{
    if (w > 0 && h > 0) {
        atomic_store_explicit(&g_game_w, w, memory_order_release);
        atomic_store_explicit(&g_game_h, h, memory_order_release);
    }
}

void ogd_android_get_game_size(int *out_w, int *out_h)
{
    if (out_w) *out_w = atomic_load_explicit(&g_game_w, memory_order_acquire);
    if (out_h) *out_h = atomic_load_explicit(&g_game_h, memory_order_acquire);
}

static void ogd_surface_to_game(int sx, int sy, int *out_gx, int *out_gy)
{
    int vw = (g_app && g_app->window) ? ANativeWindow_getWidth(g_app->window) : atomic_load_explicit(&g_buf_width, memory_order_relaxed);
    int vh = (g_app && g_app->window) ? ANativeWindow_getHeight(g_app->window) : atomic_load_explicit(&g_buf_height, memory_order_relaxed);
    int gw = atomic_load_explicit(&g_game_w, memory_order_acquire);
    int gh = atomic_load_explicit(&g_game_h, memory_order_acquire);
    if (gw <= 0 || gh <= 0 || vw <= 0 || vh <= 0 || (gw == vw && gh == vh)) {
        *out_gx = sx;
        *out_gy = sy;
        return;
    }
    OaViewport vp = oa_centered_viewport(vw, vh, gw, gh);
    *out_gx = oa_viewport_input(sx, vp.x, vp.width, gw);
    *out_gy = oa_viewport_input(sy, vp.y, vp.height, gh);
}

static void ogd_game_to_surface(int gx, int gy, int *out_sx, int *out_sy)
{
    int vw = (g_app && g_app->window) ? ANativeWindow_getWidth(g_app->window) : atomic_load_explicit(&g_buf_width, memory_order_relaxed);
    int vh = (g_app && g_app->window) ? ANativeWindow_getHeight(g_app->window) : atomic_load_explicit(&g_buf_height, memory_order_relaxed);
    int gw = atomic_load_explicit(&g_game_w, memory_order_acquire);
    int gh = atomic_load_explicit(&g_game_h, memory_order_acquire);
    if (gw <= 0 || gh <= 0 || vw <= 0 || vh <= 0 || (gw == vw && gh == vh)) {
        *out_sx = gx;
        *out_sy = gy;
        return;
    }
    OaViewport vp = oa_centered_viewport(vw, vh, gw, gh);
    *out_sx = vp.x + (int)((float)gx * (float)vp.width / (float)gw + 0.5f);
    *out_sy = vp.y + (int)((float)gy * (float)vp.height / (float)gh + 0.5f);
}
static atomic_int g_vmouse_on = 0;
static atomic_int g_vmouse_ix = 960;
static atomic_int g_vmouse_iy = 540;
static float g_vmouse_x = 960.0f, g_vmouse_y = 540.0f;
static float g_vmouse_vx = 0.0f, g_vmouse_vy = 0.0f;

__attribute__((visibility("hidden"))) void ogd_vmouse_set(int enabled)
{
    atomic_store_explicit(&g_vmouse_on, enabled ? 1 : 0, memory_order_release);
}
static uint8_t g_vmouse_btn_l = 0, g_vmouse_btn_r = 0;

/* ---- Runtime hooks & host-bridging helpers ---- */
int rt_stub_for(const char *dll, const char *name, HleFn *fn, uint8_t *nargs, int *is_data)
{
    (void)fn;
    (void)nargs;
    if (!strcasecmp(dll, "msvcp140.dll") &&
        (strstr(name, "@@2") != NULL || strstr(name, "@@3") != NULL)) {
        *is_data = 1;
        return 1;
    }
    return 0;
}

void *rt_user32_host_hwnd(uint32_t hwnd)
{
    return hwnd ? (void *)(uintptr_t)hwnd : NULL;
}

uint32_t rt_user32_guest_hwnd(void *host_hwnd)
{
    return (uint32_t)(uintptr_t)host_hwnd;
}

int oa_android_buffer_width(void)  { return atomic_load(&g_buf_width); }
int oa_android_buffer_height(void) { return atomic_load(&g_buf_height); }

/* ---- Runtime compatibility hooks for rt_core / rt_sync / rt_kernel32 ---- */
int oa_diagnostics_enabled = 0;

/* ---- Vulkan performance flags ---- */
int oa_fast_pass_batches = 1;
int oa_fast_draw_preparation = 1;
int oa_fast_mapping = 1;
int oa_fast_map_registry = 1;
int oa_present_headroom_mailbox = 0;

static pthread_once_t g_prime_once = PTHREAD_ONCE_INIT;
static unsigned g_prime_cpus[8];
static unsigned g_prime_count;
static unsigned g_prime_cap;
static unsigned g_second_cpu;
static unsigned g_second_cap;
static _Atomic int32_t g_ogd_main_tid;
static _Atomic int32_t g_ogd_rt_tid;

static void ogd_discover_prime_cpus(void)
{
    unsigned max_cap = 0, min_cap = ~0u;
    unsigned tmp[8];
    unsigned count = 0;
    unsigned all_cpus[32];
    unsigned all_caps[32];
    unsigned all_count = 0;

    for (unsigned cpu = 0; cpu < 32; ++cpu) {
        unsigned cap = 0;
        int ok = 0;
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/cpu_capacity", cpu);
        FILE *f = fopen(path, "r");
        if (f) {
            ok = (fscanf(f, "%u", &cap) == 1 && cap > 0);
            fclose(f);
        }
        if (!ok) {
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/cpufreq/cpuinfo_max_freq", cpu);
            f = fopen(path, "r");
            if (f) {
                ok = (fscanf(f, "%u", &cap) == 1 && cap > 0);
                fclose(f);
            }
        }
        if (!ok) continue;

        all_cpus[all_count] = cpu;
        all_caps[all_count] = cap;
        all_count++;

        if (cap < min_cap) min_cap = cap;
        if (cap > max_cap) {
            max_cap = cap;
            count = 0;
        }
        if (cap == max_cap && count < 8) {
            tmp[count++] = cpu;
        }
    }

    unsigned mask = 0;
    if (max_cap > min_cap && count > 0) {
        memcpy(g_prime_cpus, tmp, count * sizeof(unsigned));
        g_prime_count = count;
        g_prime_cap = max_cap;
        for (unsigned i = 0; i < count; ++i) mask |= (1u << tmp[i]);

        if (count > 1) {
            g_second_cpu = g_prime_cpus[1];
            g_second_cap = g_prime_cap;
        } else {
            unsigned best_cpu = g_prime_cpus[0];
            unsigned best_cap = 0;
            for (unsigned i = 0; i < all_count; ++i) {
                if (all_cpus[i] == g_prime_cpus[0]) continue;
                if (all_caps[i] > best_cap || (all_caps[i] == best_cap && all_cpus[i] > best_cpu)) {
                    best_cpu = all_cpus[i];
                    best_cap = all_caps[i];
                }
            }
            g_second_cpu = best_cpu;
            g_second_cap = best_cap ? best_cap : g_prime_cap;
        }
    }
    rt_log("OGD_PERF: discover prime_count=%u min=%u max=%u mask=0x%x second=cpu%u(cap=%u)",
           g_prime_count, min_cap == ~0u ? 0u : min_cap, max_cap, mask,
           g_second_cpu, g_second_cap);
}

static void ogd_apply_main_affinity(void)
{
    if (g_prime_count > 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(g_prime_cpus[0], &set);
        if (sched_setaffinity(0, sizeof(set), &set) == 0) {
            rt_log("OGD_PERF: pinned main thread tid=%d to prime core cpu%u (mask=0x%x cap=%u)",
                   (int)gettid(), g_prime_cpus[0], 1u << g_prime_cpus[0], g_prime_cap);
        } else {
            rt_log("OGD_PERF: sched_setaffinity main cpu%u failed", g_prime_cpus[0]);
        }
    }
}

static void ogd_try_pin_prime_core(const char *role, unsigned cpu, unsigned cap, int32_t tid,
                                   _Atomic int *done, _Atomic int *attempts,
                                   _Atomic int *cooldown)
{
    if (g_prime_count == 0) {
        atomic_store_explicit(done, 1, memory_order_release);
        return;
    }
    int n = atomic_load_explicit(attempts, memory_order_relaxed);
    if (n > 0) {
        int cd = atomic_fetch_sub_explicit(cooldown, 1, memory_order_relaxed);
        if (cd > 1) return;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set) == 0) {
        rt_log("OGD_PERF: pinned %s thread tid=%d to core cpu%u (mask=0x%x cap=%u)",
               role, (int)tid, cpu, 1u << cpu, cap);
        atomic_store_explicit(done, 1, memory_order_release);
    } else {
        int cur = atomic_fetch_add_explicit(attempts, 1, memory_order_relaxed) + 1;
        atomic_store_explicit(cooldown, 60, memory_order_relaxed);
        if (cur >= 10) {
            rt_log("OGD_PERF: sched_setaffinity %s cpu%u failed after %d attempts",
                   role, cpu, cur);
            atomic_store_explicit(done, 1, memory_order_release);
        }
    }
}

void ogd_pin_main_core_once(void)
{
    static _Atomic int done;
    static _Atomic int attempts;
    static _Atomic int cooldown;
    if (atomic_load_explicit(&done, memory_order_relaxed)) return;

    pthread_once(&g_prime_once, ogd_discover_prime_cpus);
    int32_t tid = (int32_t)gettid();
    atomic_store_explicit(&g_ogd_main_tid, tid, memory_order_release);
    ogd_try_pin_prime_core("main", g_prime_cpus[0], g_prime_cap, tid, &done, &attempts, &cooldown);
}

void ogd_pin_render_core_once(void)
{
    static _Atomic int done;
    static _Atomic int attempts;
    static _Atomic int cooldown;
    if (atomic_load_explicit(&done, memory_order_relaxed)) return;
    int32_t tid = (int32_t)gettid();
    if (tid == atomic_load_explicit(&g_ogd_main_tid, memory_order_acquire)) return;

    pthread_once(&g_prime_once, ogd_discover_prime_cpus);
    atomic_store_explicit(&g_ogd_rt_tid, tid, memory_order_release);
    ogd_try_pin_prime_core("render", g_second_cpu, g_second_cap, tid, &done, &attempts, &cooldown);
}

typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
typedef struct AWorkDuration AWorkDuration;

static void ogd_adpf_report_frame(void)
{
    static int inited;
    static int attached_rt;
    static APerformanceHintSession *session;
    static int (*fn_report_elapsed)(APerformanceHintSession *, int64_t);
    static int (*fn_report_duration)(APerformanceHintSession *, AWorkDuration *);
    static int (*fn_set_threads)(APerformanceHintSession *, const int32_t *, size_t);
    static AWorkDuration *duration_obj;
    static void (*fn_set_start)(AWorkDuration *, int64_t);
    static void (*fn_set_total)(AWorkDuration *, int64_t);
    static void (*fn_set_cpu)(AWorkDuration *, int64_t);
    static int64_t prev_mono, prev_cpu;

    if (!inited) {
        inited = 1;
        void *lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        if (lib) {
            APerformanceHintManager *(*fn_get_mgr)(void) =
                (APerformanceHintManager *(*)(void))dlsym(lib, "APerformanceHint_getManager");
            APerformanceHintSession *(*fn_create)(APerformanceHintManager *, const int32_t *, size_t, int64_t) =
                (APerformanceHintSession *(*)(APerformanceHintManager *, const int32_t *, size_t, int64_t))
                    dlsym(lib, "APerformanceHint_createSession");
            fn_report_elapsed = (int (*)(APerformanceHintSession *, int64_t))
                dlsym(lib, "APerformanceHint_reportActualWorkDuration");
            fn_report_duration = (int (*)(APerformanceHintSession *, AWorkDuration *))
                dlsym(lib, "APerformanceHint_reportActualWorkDuration2");
            fn_set_threads = (int (*)(APerformanceHintSession *, const int32_t *, size_t))
                dlsym(lib, "APerformanceHint_setThreads");
            AWorkDuration *(*fn_create_dur)(void) =
                (AWorkDuration *(*)(void))dlsym(lib, "AWorkDuration_create");
            fn_set_start = (void (*)(AWorkDuration *, int64_t))
                dlsym(lib, "AWorkDuration_setWorkPeriodStartTimestampNanos");
            fn_set_total = (void (*)(AWorkDuration *, int64_t))
                dlsym(lib, "AWorkDuration_setActualTotalDurationNanos");
            fn_set_cpu = (void (*)(AWorkDuration *, int64_t))
                dlsym(lib, "AWorkDuration_setActualCpuDurationNanos");

            APerformanceHintManager *mgr = fn_get_mgr ? fn_get_mgr() : NULL;
            if (mgr && fn_create && fn_report_elapsed) {
                int32_t main_tid = (int32_t)gettid();
                int32_t rt_tid = atomic_load_explicit(&g_ogd_rt_tid, memory_order_acquire);
                int32_t tids[2] = { main_tid, rt_tid };
                size_t ntids = (rt_tid && rt_tid != main_tid) ? 2u : 1u;
                const int64_t target_ns = INT64_C(8333333);
                session = fn_create(mgr, tids, ntids, target_ns);
                attached_rt = (session != NULL && ntids == 2u);
                if (session && fn_report_duration && fn_create_dur &&
                    fn_set_start && fn_set_total && fn_set_cpu) {
                    duration_obj = fn_create_dur();
                }
                rt_log("OGD_PERF: ADPF session=%d dur2=%d tids=%zu main=%d rt=%d target_ns=%lld",
                       session != NULL, duration_obj != NULL, ntids, (int)main_tid, (int)rt_tid, (long long)target_ns);
                ogd_apply_main_affinity();
            } else {
                rt_log("OGD_PERF: ADPF unavailable");
            }
        }
    } else if (session && !attached_rt && fn_set_threads) {
        int32_t rt_tid = atomic_load_explicit(&g_ogd_rt_tid, memory_order_acquire);
        int32_t main_tid = atomic_load_explicit(&g_ogd_main_tid, memory_order_acquire);
        if (rt_tid && main_tid && rt_tid != main_tid) {
            int32_t tids[2] = { main_tid, rt_tid };
            if (fn_set_threads(session, tids, 2u) == 0) {
                attached_rt = 1;
                rt_log("OGD_PERF: ADPF added render thread main=%d rt=%d", (int)main_tid, (int)rt_tid);
                ogd_apply_main_affinity();
            }
        }
    }

    struct timespec ts_mono, ts_cpu;
    if (clock_gettime(CLOCK_MONOTONIC, &ts_mono) != 0 ||
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts_cpu) != 0) {
        return;
    }
    int64_t now_mono = (int64_t)ts_mono.tv_sec * INT64_C(1000000000) + ts_mono.tv_nsec;
    int64_t now_cpu = (int64_t)ts_cpu.tv_sec * INT64_C(1000000000) + ts_cpu.tv_nsec;

    if (session && prev_mono > 0 && now_mono > prev_mono) {
        int64_t total_ns = now_mono - prev_mono;
        int64_t cpu_ns = now_cpu - prev_cpu;
        if (cpu_ns <= 0) cpu_ns = 1;
        if (duration_obj) {
            fn_set_start(duration_obj, prev_mono);
            fn_set_total(duration_obj, total_ns);
            fn_set_cpu(duration_obj, cpu_ns);
            fn_report_duration(session, duration_obj);
        } else if (fn_report_elapsed) {
            fn_report_elapsed(session, total_ns);
        }
    }
    prev_mono = now_mono;
    prev_cpu = now_cpu;
}

void ogd_main_frame_tick(void)
{
    ogd_pin_main_core_once();
    ogd_adpf_report_frame();
}

void oa_perf_frame(uint64_t draws, unsigned width, unsigned height)
{
    (void)draws; (void)width; (void)height;
    ogd_pin_render_core_once();
}

static atomic_int g_scaling_dirty = 0;
static atomic_int g_safe_vulkan = 0;
static atomic_int g_precompile_shaders = 1;
static atomic_int g_colorblind_mode = 0;
static atomic_int g_edge_aa = 0;
static atomic_int g_bloom_pct = 0;

__attribute__((visibility("hidden"))) void ogd_scaling_mark_dirty(void)
{
    atomic_store_explicit(&g_scaling_dirty, 1, memory_order_release);
}

static void ogd_scaling_poll_all(int *out_up, int *out_scale, int *out_dyn,
                                 int *out_oled, int *out_fps_cap, int *out_cam_smooth,
                                 int *out_mailbox, int *out_force_sw_bc, int *out_sw_bc_half,
                                 int *out_ui_font)
{
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static int c_up, c_scale, c_dyn, c_oled = 1, c_fps_cap = 60, c_cam_smooth = 1, c_mailbox = 0, c_sw_bc = 0, c_sw_bc_half = 0, c_ui_font = 0, c_init;
    static int64_t last_ns;

    struct timespec ts;
    int64_t now = 0;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        now = (int64_t)ts.tv_sec * INT64_C(1000000000) + ts.tv_nsec;
    }

    int dirty = atomic_exchange_explicit(&g_scaling_dirty, 0, memory_order_acq_rel);
    pthread_mutex_lock(&mu);
    if (!c_init || dirty || (now && now - last_ns >= INT64_C(2000000000))) {
        last_ns = now;
        int prev_up = c_up, prev_scale = c_scale, prev_dyn = c_dyn;
        int prev_oled = c_oled, prev_fps = c_fps_cap, prev_cs = c_cam_smooth, prev_mb = c_mailbox, prev_bc = c_sw_bc, prev_bh = c_sw_bc_half, prev_uf = c_ui_font;
        int up = 0, scale = 0, dyn = 0, oled = 1, cb_mode = 0, edge_aa = 0, bloom_pct = 0, fps_cap = 60, cam_smooth = 1, mailbox = 0, sw_bc = 0, sw_bc_half = 0, ui_font = 0, safe_vk = 0, precompile = 1;
        const char *root = getenv("OGD_GAME_ROOT");
        char path[1024];
        if (root && *root) snprintf(path, sizeof(path), "%s/scaling.ini", root);
        else snprintf(path, sizeof(path), "scaling.ini");
        FILE *f = fopen(path, "r");
        if (f) {
            char line[256];
            while (fgets(line, sizeof(line), f)) {
                char *p = line;
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '#' || *p == ';' || *p == '\n' || *p == '\r' || !*p) continue;
                char *eq = strchr(p, '=');
                if (!eq) continue;
                *eq = '\0';
                char *k = p;
                char *kend = eq;
                while (kend > k && (kend[-1] == ' ' || kend[-1] == '\t')) *--kend = '\0';
                char *v = eq + 1;
                while (*v == ' ' || *v == '\t') v++;
                char *vend = v + strlen(v);
                while (vend > v && (vend[-1] == ' ' || vend[-1] == '\t' || vend[-1] == '\n' || vend[-1] == '\r'))
                    *--vend = '\0';
                if (!strcasecmp(k, "upscaler")) {
                    if (!strcasecmp(v, "sgsr")) up = 1;
                    else if (!strcasecmp(v, "fsr1")) up = 2;
                    else if (!strcasecmp(v, "sgsr2")) up = 3;
                    else up = 0;
                } else if (!strcasecmp(k, "3d_scale")) {
                    scale = 0;
                } else if (!strcasecmp(k, "dynamic_res")) {
                    dyn = 0;
                } else if (!strcasecmp(k, "oled_mode")) {
                    if (!strcasecmp(v, "off") || !strcasecmp(v, "none")) oled = 0;
                    else if (!strcasecmp(v, "rich") || !strcasecmp(v, "oled")) oled = 1;
                    else if (!strcasecmp(v, "aces") || !strcasecmp(v, "filmic")) oled = 2;
                    else if (!strcasecmp(v, "gothic")) oled = 3;
                    else if (!strcasecmp(v, "torchlight") || !strcasecmp(v, "warm")) oled = 4;
                    else if (!strcasecmp(v, "vibrant")) oled = 5;
                    else if (!strcasecmp(v, "grimdark") || !strcasecmp(v, "noir")) oled = 6;
                    else oled = atoi(v);
                } else if (!strcasecmp(k, "colorblind_mode")) {
                    cb_mode = atoi(v);
                } else if (!strcasecmp(k, "edge_aa")) {
                    edge_aa = (!strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "on")) ? 1 : 0;
                } else if (!strcasecmp(k, "bloom_strength")) {
                    float bs = strtof(v, NULL);
                    if (bs < 0.0f) bs = 0.0f;
                    if (bs > 1.0f) bs = 1.0f;
                    bloom_pct = (int)(bs * 100.0f + 0.5f);
                } else if (!strcasecmp(k, "fps_cap")) {
                    fps_cap = atoi(v);
                } else if (!strcasecmp(k, "camera_smooth")) {
                    if (!strcasecmp(v, "off") || !strcasecmp(v, "none")) cam_smooth = 0;
                    else if (!strcasecmp(v, "on")) cam_smooth = 1;
                    else if (!strcasecmp(v, "cinematic")) cam_smooth = 2;
                    else cam_smooth = atoi(v);
                } else if (!strcasecmp(k, "present_mode")) {
                    if (!strcasecmp(v, "fifo")) mailbox = 0;
                    else if (!strcasecmp(v, "mailbox")) mailbox = 1;
                    else mailbox = atoi(v) ? 1 : 0;
                } else if (!strcasecmp(k, "force_sw_bc")) {
                    sw_bc = atoi(v) ? 1 : 0;
                } else if (!strcasecmp(k, "sw_bc_half_res")) {
                    sw_bc_half = atoi(v) ? 1 : 0;
                } else if (!strcasecmp(k, "ui_font")) {
                    ui_font = atoi(v);
                } else if (!strcasecmp(k, "safe_vulkan")) {
                    safe_vk = atoi(v) ? 1 : 0;
                } else if (!strcasecmp(k, "precompile_shaders")) {
                    if (!strcasecmp(v, "0") || !strcasecmp(v, "false") || !strcasecmp(v, "off")) precompile = 0;
                    else precompile = 1;
                } else if (!strcasecmp(k, "dialogue_boost")) {
                    ogd_audio_set_dialogue_boost(strtof(v, NULL));
                } else if (!strcasecmp(k, "duck_floor")) {
                    ogd_audio_set_duck_floor(strtof(v, NULL));
                } else if (!strcasecmp(k, "audio_rolloff")) {
                    ogd_audio_set_rolloff_scale(strtof(v, NULL));
                }
            }
            fclose(f);
        }
        if (up < 0 || up > 4) up = 0;
        if (scale < 0) scale = 0;
        if (scale > 3) scale = 3;
        if (oled < 0) oled = 0;
        if (oled > 6) oled = 6;
        if (cb_mode < 0) cb_mode = 0;
        if (cb_mode > 3) cb_mode = 3;
        atomic_store_explicit(&g_colorblind_mode, cb_mode, memory_order_release);
        atomic_store_explicit(&g_edge_aa, edge_aa ? 1 : 0, memory_order_release);
        if (bloom_pct < 0) bloom_pct = 0;
        if (bloom_pct > 100) bloom_pct = 100;
        atomic_store_explicit(&g_bloom_pct, bloom_pct, memory_order_release);
        if (fps_cap < 0) fps_cap = 0;
        if (fps_cap > 240) fps_cap = 240;
        if (cam_smooth < 0) cam_smooth = 0;
        if (cam_smooth > 2) cam_smooth = 2;
        mailbox = mailbox ? 1 : 0;
        sw_bc = sw_bc ? 1 : 0;
        sw_bc_half = sw_bc_half ? 1 : 0;
        if (ui_font < 0 || ui_font > 4) ui_font = 0;
        safe_vk = safe_vk ? 1 : 0;
        precompile = precompile ? 1 : 0;
        atomic_store_explicit(&g_safe_vulkan, safe_vk, memory_order_release);
        atomic_store_explicit(&g_precompile_shaders, precompile, memory_order_release);
        c_up = up; c_scale = scale; c_dyn = dyn; c_oled = oled; c_fps_cap = fps_cap; c_cam_smooth = cam_smooth; c_mailbox = mailbox; c_sw_bc = sw_bc; c_sw_bc_half = sw_bc_half; c_ui_font = ui_font;
        if (!c_init || up != prev_up || scale != prev_scale || dyn != prev_dyn ||
            oled != prev_oled || fps_cap != prev_fps || cam_smooth != prev_cs ||
            mailbox != prev_mb || sw_bc != prev_bc || sw_bc_half != prev_bh || ui_font != prev_uf) {
            c_init = 1;
            rt_log("OGD_SCALING: upscaler=%d 3d_scale=%d dynamic_res=%d oled_mode=%d fps_cap=%d camera_smooth=%d mailbox=%d sw_bc=%d sw_bc_half=%d ui_font=%d",
                   up, scale, dyn, oled, fps_cap, cam_smooth, mailbox, sw_bc, sw_bc_half, ui_font);
        }
    }
    if (out_up) *out_up = c_up;
    if (out_scale) *out_scale = c_scale;
    if (out_dyn) *out_dyn = c_dyn;
    if (out_oled) *out_oled = c_oled;
    if (out_fps_cap) *out_fps_cap = c_fps_cap;
    if (out_cam_smooth) *out_cam_smooth = c_cam_smooth;
    if (out_mailbox) *out_mailbox = c_mailbox;
    if (out_force_sw_bc) *out_force_sw_bc = c_sw_bc;
    if (out_sw_bc_half) *out_sw_bc_half = c_sw_bc_half;
    if (out_ui_font) *out_ui_font = c_ui_font;
    pthread_mutex_unlock(&mu);
}

static void ogd_scaling_poll(int *out_up, int *out_scale, int *out_dyn)
{
    ogd_scaling_poll_all(out_up, out_scale, out_dyn, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
}

__attribute__((visibility("hidden"))) int ogd_oled_mode(void)
{
    int oled = 1;
    ogd_scaling_poll_all(NULL, NULL, NULL, &oled, NULL, NULL, NULL, NULL, NULL, NULL);
    return oled;
}

__attribute__((visibility("hidden"))) int ogd_colorblind_mode(void)
{
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    return atomic_load_explicit(&g_colorblind_mode, memory_order_acquire);
}

__attribute__((visibility("hidden"))) int ogd_edge_aa(void)
{
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    return atomic_load_explicit(&g_edge_aa, memory_order_acquire);
}

__attribute__((visibility("hidden"))) float ogd_bloom_strength(void)
{
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    return (float)atomic_load_explicit(&g_bloom_pct, memory_order_acquire) * 0.01f;
}

__attribute__((visibility("hidden"))) int ogd_fps_cap(void)
{
    int fps_cap = 60;
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, &fps_cap, NULL, NULL, NULL, NULL, NULL);
    return fps_cap;
}

__attribute__((visibility("hidden"))) int ogd_camera_smooth(void)
{
    int cs = 1;
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, &cs, NULL, NULL, NULL, NULL);
    return cs;
}

__attribute__((visibility("hidden"))) int ogd_present_mailbox(void)
{
    int mb = 0;
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, NULL, &mb, NULL, NULL, NULL);
    return mb;
}

__attribute__((visibility("hidden"))) int ogd_force_sw_bc(void)
{
    int sb = 0;
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, NULL, NULL, &sb, NULL, NULL);
    return sb;
}

__attribute__((visibility("hidden"))) int ogd_sw_bc_half_res(void)
{
    int bh = 0;
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &bh, NULL);
    return bh;
}

__attribute__((visibility("hidden"))) int ogd_ui_font(void)
{
    int uf = 0;
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &uf);
    return uf;
}

__attribute__((visibility("hidden"))) int ogd_safe_vulkan(void)
{
    const char *env = getenv("OGD_SAFE_VULKAN");
    if (env && atoi(env) != 0) return 1;
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    return atomic_load_explicit(&g_safe_vulkan, memory_order_acquire) ? 1 : 0;
}

__attribute__((visibility("hidden"))) int ogd_precompile_on_startup(void)
{
    ogd_scaling_poll_all(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    return atomic_load_explicit(&g_precompile_shaders, memory_order_acquire) ? 1 : 0;
}

static void mkdir_p(const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0775);
            *p = '/';
        }
    }
    mkdir(tmp, 0775);
}

static const char *const kOgdBundledFonts[5] = {
    NULL,
    "alegreya_sans.ttf",
    "atkinson_hyperlegible.ttf",
    "inter.ttf",
    "lexend.ttf",
};

static void ogd_extract_bundled_fonts(AAssetManager *mgr)
{
    if (!mgr) return;
    const char *root = getenv("OGD_GAME_ROOT");
    char dir[1024];
    if (root && *root) snprintf(dir, sizeof(dir), "%s/ogd_fonts", root);
    else snprintf(dir, sizeof(dir), "ogd_fonts");
    mkdir_p(dir);

    for (int i = 1; i <= 4; ++i) {
        char apath[128], dst[1088];
        snprintf(apath, sizeof(apath), "fonts/%s", kOgdBundledFonts[i]);
        snprintf(dst, sizeof(dst), "%s/%s", dir, kOgdBundledFonts[i]);
        AAsset *asset = AAssetManager_open(mgr, apath, AASSET_MODE_BUFFER);
        if (!asset) continue;
        off_t len = AAsset_getLength(asset);
        struct stat st;
        if (len > 0 && (stat(dst, &st) != 0 || st.st_size != len)) {
            const void *buf = AAsset_getBuffer(asset);
            if (buf) {
                FILE *f = fopen(dst, "wb");
                if (f) {
                    fwrite(buf, 1, (size_t)len, f);
                    fclose(f);
                }
            }
        }
        AAsset_close(asset);
    }
}

__attribute__((visibility("hidden"))) void ogd_apply_ui_font(int font_id)
{
    static const char *const kGdFonts[] = {
        "jura.fnt",
        "jurashadow.fnt",
        "juranooutline.fnt",
        "briosopro.fnt",
        "linlibertine_r.fnt",
        "linlibertine_r_nooutline.fnt",
        "linbiolinum_sansserif.fnt",
        "linbiolinum_shadow-lg_spaced.fnt",
        "questtext.fnt",
        "nevis.fnt",
        "nevisnooutline.fnt",
        "nevisnooutlinespaced.fnt",
        "nevisshadow.fnt",
        "nevisshadow-lg_spaced.fnt",
        "libertinusmono-regular.fnt",
        "misc.fnt",
        "savapromedium.fnt",
        "titlescreen.fnt",
        "combattext.fnt",
        "criticalhit.fnt",
        "cinematic.fnt",
        "credits.fnt",
    };

    const char *root = getenv("OGD_GAME_ROOT");
    char fnt_dir[1024];
    if (root && *root) snprintf(fnt_dir, sizeof(fnt_dir), "%s/Users/GrimDawn/Documents/My Games/Grim Dawn/Settings/fonts", root);
    else snprintf(fnt_dir, sizeof(fnt_dir), "Users/GrimDawn/Documents/My Games/Grim Dawn/Settings/fonts");

    if (font_id <= 0 || font_id > 4) {
        for (size_t i = 0; i < sizeof(kGdFonts) / sizeof(*kGdFonts); ++i) {
            char p[1200];
            snprintf(p, sizeof(p), "%s/%s", fnt_dir, kGdFonts[i]);
            unlink(p);
        }
        rt_log("OGD_FONT: restored original Fonts.arc UI fonts");
        return;
    }

    char ttf_path[1088];
    if (root && *root) snprintf(ttf_path, sizeof(ttf_path), "%s/ogd_fonts/%s", root, kOgdBundledFonts[font_id]);
    else snprintf(ttf_path, sizeof(ttf_path), "ogd_fonts/%s", kOgdBundledFonts[font_id]);

    FILE *tf = fopen(ttf_path, "rb");
    if (!tf) {
        rt_log("OGD_FONT: missing TTF %s", ttf_path);
        return;
    }
    fseek(tf, 0, SEEK_END);
    long sz = ftell(tf);
    fseek(tf, 0, SEEK_SET);
    if (sz <= 0 || sz > (16L << 20)) {
        fclose(tf);
        return;
    }
    uint8_t *ttf = (uint8_t *)malloc((size_t)sz);
    if (!ttf) { fclose(tf); return; }
    size_t nr = fread(ttf, 1, (size_t)sz, tf);
    fclose(tf);
    if ((long)nr != sz) { free(ttf); return; }

    mkdir_p(fnt_dir);
    for (size_t i = 0; i < sizeof(kGdFonts) / sizeof(*kGdFonts); ++i) {
        char dst[1200];
        snprintf(dst, sizeof(dst), "%s/%s", fnt_dir, kGdFonts[i]);
        uint32_t outline = strstr(kGdFonts[i], "nooutline") ? 0u : 1u;
        uint32_t shadow  = strstr(kGdFonts[i], "shadow")    ? 1u : 0u;
        uint32_t hdr[7] = { 0x44544E46u /* FNTD */, 1u, outline, shadow, 0u, 0u, 0u };
        FILE *out = fopen(dst, "wb");
        if (out) {
            fwrite(hdr, 1, sizeof(hdr), out);
            fwrite(ttf, 1, (size_t)sz, out);
            fclose(out);
        }
    }
    free(ttf);
    rt_log("OGD_FONT: applied \"%s\" (%ld bytes) across %zu UI .fnt files",
           kOgdBundledFonts[font_id], sz, sizeof(kGdFonts) / sizeof(*kGdFonts));
}

static int read_total_ram_mb(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    char line[128];
    int mb = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned long kb = 0;
        if (sscanf(line, "MemTotal: %lu kB", &kb) == 1) {
            mb = (int)(kb / 1024ul);
            break;
        }
    }
    fclose(f);
    return mb;
}

__attribute__((visibility("hidden"))) void ogd_scaling_init_defaults_for_gpu(const char *gpu_name, int is_mali, int has_bc)
{
    const char *root = getenv("OGD_GAME_ROOT");
    char path[1024], tmp[1050];
    if (root && *root) snprintf(path, sizeof(path), "%s/scaling.ini", root);
    else snprintf(path, sizeof(path), "scaling.ini");

    char preserved[4096];
    size_t preserved_len = 0;
    preserved[0] = '\0';

    FILE *rf = fopen(path, "r");
    if (rf) {
        static const char *const kPresetKeys[] = {
            "upscaler", "3d_scale", "dynamic_res", "oled_mode",
            "af_mode", "cas_sharpness", "shadow_2x", "fps_cap",
            "camera_smooth", "present_mode", "force_sw_bc", "sw_bc_half_res"
        };
        char line[256];
        while (fgets(line, sizeof(line), rf)) {
            char *p = line;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '#' || *p == ';' || *p == '\n' || *p == '\r' || !*p) continue;
            char *eq = strchr(p, '=');
            if (!eq) continue;
            *eq = '\0';
            char *k = p;
            char *kend = eq;
            while (kend > k && (kend[-1] == ' ' || kend[-1] == '\t')) *--kend = '\0';
            if (!*k) continue;
            if (!strcasecmp(k, "upscaler") || !strcasecmp(k, "sw_bc_half_res")) {
                fclose(rf);
                return;
            }
            int is_preset_key = 0;
            for (size_t i = 0; i < sizeof(kPresetKeys) / sizeof(kPresetKeys[0]); i++) {
                if (!strcasecmp(k, kPresetKeys[i])) {
                    is_preset_key = 1;
                    break;
                }
            }
            if (is_preset_key) continue;
            char *v = eq + 1;
            while (*v == ' ' || *v == '\t') v++;
            char *vend = v + strlen(v);
            while (vend > v && (vend[-1] == ' ' || vend[-1] == '\t' || vend[-1] == '\n' || vend[-1] == '\r'))
                *--vend = '\0';
            int n = snprintf(preserved + preserved_len, sizeof(preserved) - preserved_len,
                             "%s = %s\n", k, v);
            if (n > 0 && (size_t)n < sizeof(preserved) - preserved_len) {
                preserved_len += (size_t)n;
            }
        }
        fclose(rf);
    }

    int adreno_model = 0;
    if (gpu_name) {
        const char *p = strstr(gpu_name, "Adreno");
        if (p) {
            while (*p && !isdigit((unsigned char)*p)) p++;
            if (isdigit((unsigned char)*p)) adreno_model = atoi(p);
        }
    }
    int total_ram_mb = read_total_ram_mb();
    int is_high = (!is_mali && has_bc && adreno_model >= 730);
    int sw_bc_half = (!has_bc && total_ram_mb > 0 && total_ram_mb <= 6500) ? 1 : 0;

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) f = fopen(path, "w");
    if (f) {
        if (is_high) {
            fprintf(f, "# OpenGrimDawn Android configuration (auto: high)\n");
            fprintf(f, "upscaler = none\n");
            fprintf(f, "3d_scale = 0\n");
            fprintf(f, "dynamic_res = 0\n");
            fprintf(f, "oled_mode = 1\n");
            fprintf(f, "af_mode = 2\n");
            fprintf(f, "cas_sharpness = 0.35\n");
            fprintf(f, "shadow_2x = 1\n");
            fprintf(f, "fps_cap = 0\n");
        } else {
            fprintf(f, "# OpenGrimDawn Android configuration (auto: balanced)\n");
            fprintf(f, "upscaler = none\n");
            fprintf(f, "3d_scale = 0\n");
            fprintf(f, "dynamic_res = 0\n");
            fprintf(f, "oled_mode = 0\n");
            fprintf(f, "af_mode = 1\n");
            fprintf(f, "cas_sharpness = 0.25\n");
            fprintf(f, "shadow_2x = 0\n");
            fprintf(f, "fps_cap = 60\n");
        }
        fprintf(f, "camera_smooth = 1\n");
        fprintf(f, "present_mode = fifo\n");
        fprintf(f, "force_sw_bc = 0\n");
        fprintf(f, "sw_bc_half_res = %d\n", sw_bc_half);
        if (preserved_len > 0) {
            fwrite(preserved, 1, preserved_len, f);
        }
        fclose(f);
        rename(tmp, path);
    }
    rt_log("OGD_AUTOPRESET: gpu=%s mali=%d bc=%d ram=%dMB tier=%s sw_bc_half=%d",
           gpu_name ? gpu_name : "unknown", is_mali, has_bc, total_ram_mb,
           is_high ? "high" : "medium", sw_bc_half);
    ogd_scaling_mark_dirty();
}

__attribute__((visibility("hidden"))) int veil_dynamic_resolution_enabled(void)
{
    return 0;
}
__attribute__((visibility("hidden"))) int veil_resolution_heat_response_enabled(void) { return 0; }
__attribute__((visibility("hidden"))) int veil_upscaler_mode(const char *root)
{
    (void)root;
    int u, s, d;
    ogd_scaling_poll(&u, &s, &d);
    return u;
}
__attribute__((visibility("hidden"))) int veil_3d_scale_level(const char *root)
{
    (void)root;
    return 0;
}

struct AAsset;
struct AAsset *oa_pause_asset(void) { return NULL; }
void oa_pause_renderer_ready(unsigned ready) { (void)ready; }
void oa_pause_frame(unsigned draws) { (void)draws; }
unsigned oa_pause_visible(void) { return 0; }
unsigned oa_pause_focus(void) { return 0; }
void oa_pause_row_rect(unsigned row, int width, int height, float out[4])
{
    (void)row; (void)width; (void)height;
    if (out) memset(out, 0, 16);
}

void veil_display_resolutions(const int *sizes, int count, int width, int height)
{
    (void)sizes; (void)count; (void)width; (void)height;
}

/* ---- Guest loader thread ---- */
static RtModule *load_rebased_mod(const char *root, const char *file, const char *modname,
                                  const X86FnEntry *fns, uint32_t nfns)
{
    char path[1024];
    if (root && *root) {
        snprintf(path, sizeof(path), "%s/rebased/%s", root, file);
        RtModule *m = rt_load_module(path, modname, fns, nfns);
        if (m) return m;
    }
    snprintf(path, sizeof(path), "rebased/%s", file);
    RtModule *m = rt_load_module(path, modname, fns, nfns);
    if (m) return m;
    snprintf(path, sizeof(path), "build/rebased/%s", file);
    return rt_load_module(path, modname, fns, nfns);
}

static void ogd_ensure_android_options(const char *root)
{
    static const char *const dirs[] = {
        "Users",
        "Users/GrimDawn",
        "Users/GrimDawn/Documents",
        "Users/GrimDawn/Documents/My Games",
        "Users/GrimDawn/Documents/My Games/Grim Dawn",
        "Users/GrimDawn/Documents/My Games/Grim Dawn/Settings",
    };
    const char *base = (root && *root) ? root : ".";
    char path[1024];
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        snprintf(path, sizeof(path), "%s/%s", base, dirs[i]);
        mkdir(path, 0775);
    }
    snprintf(path, sizeof(path), "%s/Users/GrimDawn/Documents/My Games/Grim Dawn/Settings/options.txt", base);
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fp = fopen(path, "wb");
        if (fp) {
            fputs("cloudSaving = false\ngamepadSupport = true\nuiScale = 0.82\nmaxResourceThreads = 4\n"
                  "setupComplete = true\nv1200FirstRun = false\nv1300FirstRun = false\ngdx3FirstRun = false\n", fp);
            fclose(fp);
        }
        return;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return;
    }
    long len = ftell(fp);
    if (len < 0 || len > 1048576 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return;
    }
    char *buf = (char *)malloc((size_t)len + 1);
    if (!buf) {
        fclose(fp);
        return;
    }
    size_t n = fread(buf, 1, (size_t)len, fp);
    buf[n] = '\0';
    fclose(fp);

    static const char *const kForceKeys[][2] = {
        { "cloudSaving",        "false" },
        { "gamepadSupport",     "true"  },
        { "maxResourceThreads", "4"     },
    };
    static const char *const kDefaultKeys[][2] = {
        { "cloudSaving",        "false" },
        { "gamepadSupport",     "true"  },
        { "maxResourceThreads", "4"     },
        { "setupComplete",      "true"  },
        { "v1200FirstRun",      "false" },
        { "v1300FirstRun",      "false" },
        { "gdx3FirstRun",       "false" },
    };
    int seen_default[sizeof(kDefaultKeys) / sizeof(kDefaultKeys[0])] = {0};
    int changed = 0;

    char *out_buf = (char *)malloc((size_t)n + 512u);
    if (!out_buf) {
        free(buf);
        return;
    }
    size_t out_len = 0;
    size_t out_cap = (size_t)n + 512u;

    char *cur = buf;
    while (*cur) {
        char *eol = strchr(cur, '\n');
        size_t line_len = eol ? (size_t)(eol - cur) : strlen(cur);
        int had_cr = (line_len > 0 && cur[line_len - 1] == '\r');
        size_t text_len = had_cr ? (line_len - 1) : line_len;

        char *eq = (char *)memchr(cur, '=', text_len);
        int replaced = 0;
        if (eq) {
            const char *ks = cur;
            while (ks < eq && isspace((unsigned char)*ks)) ++ks;
            const char *ke = eq;
            while (ke > ks && isspace((unsigned char)ke[-1])) --ke;
            size_t klen = (size_t)(ke - ks);

            for (size_t d = 0; d < sizeof(kDefaultKeys) / sizeof(kDefaultKeys[0]); ++d) {
                if (strlen(kDefaultKeys[d][0]) == klen &&
                    strncasecmp(ks, kDefaultKeys[d][0], klen) == 0) {
                    seen_default[d] = 1;
                    break;
                }
            }
            for (size_t f = 0; f < sizeof(kForceKeys) / sizeof(kForceKeys[0]); ++f) {
                if (strlen(kForceKeys[f][0]) == klen &&
                    strncasecmp(ks, kForceKeys[f][0], klen) == 0) {
                    const char *vs = eq + 1;
                    const char *ve = cur + text_len;
                    while (vs < ve && isspace((unsigned char)*vs)) ++vs;
                    while (ve > vs && isspace((unsigned char)ve[-1])) --ve;
                    size_t vlen = (size_t)(ve - vs);
                    if (strlen(kForceKeys[f][1]) != vlen ||
                        strncasecmp(vs, kForceKeys[f][1], vlen) != 0) {
                        int w = snprintf(out_buf + out_len, out_cap - out_len, "%s = %s\n",
                                         kForceKeys[f][0], kForceKeys[f][1]);
                        if (w > 0 && out_len + (size_t)w < out_cap) out_len += (size_t)w;
                        changed = 1;
                        replaced = 1;
                    }
                    break;
                }
            }
        }
        if (!replaced) {
            if (out_len + text_len + 2u < out_cap) {
                memcpy(out_buf + out_len, cur, text_len);
                out_len += text_len;
                out_buf[out_len++] = '\n';
            }
        }
        cur = eol ? (eol + 1) : (cur + line_len);
    }

    for (size_t d = 0; d < sizeof(kDefaultKeys) / sizeof(kDefaultKeys[0]); ++d) {
        if (!seen_default[d]) {
            int w = snprintf(out_buf + out_len, out_cap - out_len, "%s = %s\n",
                             kDefaultKeys[d][0], kDefaultKeys[d][1]);
            if (w > 0 && out_len + (size_t)w < out_cap) out_len += (size_t)w;
            changed = 1;
        }
    }

    if (changed) {
        FILE *out = fopen(path, "wb");
        if (out) {
            fwrite(out_buf, 1, out_len, out);
            fclose(out);
        }
    }
    free(out_buf);
    free(buf);
}

static void ogd_install_rumble_hooks(RtModule *engine_mod, RtModule *game_mod);

static void *ogd_hang_watchdog_thread(void *arg)
{
    (void)arg;
    static const unsigned delays[3] = {3u, 5u, 7u};
    unsigned elapsed = 0;
    for (int i = 0; i < 3; i++) {
        sleep(delays[i]);
        elapsed += delays[i];
        if (g_ogd_first_present_seen) return NULL;
        rt_dump_startup_hang(elapsed);
    }
    return NULL;
}

#ifdef OGD_PGO_GEN
extern void __llvm_profile_set_filename(const char *Name);
extern int __llvm_profile_write_file(void);
static atomic_int g_pgo_file_ready = 0;
static void ogd_pgo_flush_now(const char *reason)
{
    if (!atomic_load_explicit(&g_pgo_file_ready, memory_order_acquire)) return;
    int rc = __llvm_profile_write_file();
    rt_log("OGD_PGO_FLUSH: reason=%s rc=%d", reason ? reason : "?", rc);
}
#endif

static void *ogd_guest_thread(void *arg)
{
    (void)arg;
    const char *root = getenv("OGD_GAME_ROOT");
    if (root && *root) chdir(root);
#ifdef OGD_PGO_GEN
    {
        char prof_path[1024];
        if (root && *root) snprintf(prof_path, sizeof(prof_path), "%s/ogd.profraw", root);
        else snprintf(prof_path, sizeof(prof_path), "ogd.profraw");
        __llvm_profile_set_filename(prof_path);
        atomic_store_explicit(&g_pgo_file_ready, 1, memory_order_release);
    }
#endif
    rename("pc-runtime.log", "pc-runtime.prev.log");
    ogd_ensure_android_options(root);

    rt_mem_init();
    host_install_fault_handler();
#ifdef OGD_STEAM_BUILD
    rt_log("OGD_APP SteamShip v1.3.1.2 (Steam build 26655545)");
#else
    rt_log("OGD_APP GOG v1.3.1.2 (2026-11-13)");
#endif
    {
        char infop[1024];
        if (root && *root) snprintf(infop, sizeof(infop), "%s/install_info.txt", root);
        else snprintf(infop, sizeof(infop), "install_info.txt");
        FILE *fp = fopen(infop, "r");
        if (fp) {
            char line[512];
            if (fgets(line, sizeof(line), fp)) {
                size_t len = strlen(line);
                while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
                rt_log("OGD_INSTALL %s", line);
            }
            fclose(fp);
        }
    }
    rt_kernel32_register();
    rt_sync_register();
    rt_dinput_register();
    ogd_ucrt_register();
    ogd_win32_register();
    ogd_dsound_register();
    ogd_lua51_register();
    {
        char vklog[1024];
        if (root && *root) snprintf(vklog, sizeof(vklog), "%s/ogd_vulkan.log", root);
        else snprintf(vklog, sizeof(vklog), "/data/local/tmp/ogd_vulkan.log");
        oa_vk_android_initialize_log(vklog);
    }
    oa_graphics_register();
    ogd_d3dcompile_register();

    RtThread *main_th = rt_thread_create_main(1u << 20);
    X86Ctx *ctx = &main_th->ctx;
    rt_set_startup_trace(1);
    {
        pthread_t wd;
        pthread_attr_t wd_attr;
        pthread_attr_init(&wd_attr);
        pthread_attr_setdetachstate(&wd_attr, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&wd_attr, 512u << 10);
        if (pthread_create(&wd, &wd_attr, ogd_hang_watchdog_thread, NULL) == 0) {
            rt_log("OGD_WATCHDOG_ARMED thresholds=3s,8s,15s");
        }
        pthread_attr_destroy(&wd_attr);
    }

    RtModule *mods[6];
    mods[0] = load_rebased_mod(root, "Direct3D11.dll", "Direct3D11.dll", x86_fns_direct3d11, x86_fns_direct3d11_count);
    mods[1] = load_rebased_mod(root, "DirectInput.dll","DirectInput.dll",x86_fns_directinput,x86_fns_directinput_count);
    mods[2] = load_rebased_mod(root, "DS8Sound.dll",   "DS8Sound.dll",   x86_fns_ds8sound,   x86_fns_ds8sound_count);
    mods[3] = load_rebased_mod(root, "Engine.dll",     "Engine.dll",     x86_fns_engine,     x86_fns_engine_count);
    mods[4] = load_rebased_mod(root, "Game.dll",       "Game.dll",       x86_fns_game,       x86_fns_game_count);
    mods[5] = load_rebased_mod(root, "Grim Dawn.exe",  "Grim Dawn.exe",  x86_fns_grimdawn,   x86_fns_grimdawn_count);

    for (int i = 0; i < 6; i++) {
        if (!mods[i]) {
            __android_log_print(ANDROID_LOG_ERROR, "OpenGrimDawn", "Failed to load PE module %d", i);
            return NULL;
        }
        ogd_register_pe_tls(mods[i]->base);
    }
    oa_initialize_new_thread_tls(main_th);

    for (int i = 0; i < 6; i++) rt_resolve_imports(mods[i]);
    ogd_install_rumble_hooks(mods[3], mods[4]);

    RtModule *exe = mods[5];
    rt_module_init_tree(exe, ctx);
    uint32_t rc = rt_call(ctx, exe->entry, 0, NULL);
    rt_log("Grim Dawn.exe exited with %u (%#x)", rc, rc);
    return NULL;
}

static void update_window_size(ANativeWindow *win)
{
    if (!win) return;
    int32_t w = ANativeWindow_getWidth(win);
    int32_t h = ANativeWindow_getHeight(win);
    if (w > 0 && h > 0) {
        atomic_store(&g_buf_width, w);
        atomic_store(&g_buf_height, h);
    }
}

static void ogd_on_app_cmd(struct android_app *app, int32_t cmd)
{
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        if (app->window) {
            update_window_size(app->window);
            oa_window_publish(app->window);
            rt_android_set_window(app->window);
            if (!g_guest_started) {
                g_guest_started = 1;
                pthread_attr_t attr;
                pthread_attr_init(&attr);
                pthread_attr_setstacksize(&attr, 8u << 20);
                pthread_create(&g_guest_thread, &attr, ogd_guest_thread, NULL);
                pthread_attr_destroy(&attr);
            }
        }
        break;
    case APP_CMD_WINDOW_RESIZED:
        if (app->window) {
            update_window_size(app->window);
            oa_window_publish(app->window);
            rt_android_set_window(app->window);
        }
        break;
    case APP_CMD_TERM_WINDOW:
#ifdef OGD_PGO_GEN
        ogd_pgo_flush_now("term_window");
#endif
        oa_window_publish(NULL);
        rt_android_set_window(NULL);
        ogd_dsound_set_muted(1);
        break;
    case APP_CMD_GAINED_FOCUS:
        rt_android_set_foreground(1);
        ogd_dsound_set_muted(0);
        break;
    case APP_CMD_LOST_FOCUS:
        rt_android_set_foreground(0);
        ogd_dsound_set_muted(1);
        break;
    case APP_CMD_PAUSE:
#ifdef OGD_PGO_GEN
        ogd_pgo_flush_now("pause");
#endif
        atomic_store_explicit(&g_app_paused, 1, memory_order_release);
        rt_android_set_foreground(0);
        ogd_dsound_set_muted(1);
        break;
    case APP_CMD_STOP:
        atomic_store_explicit(&g_app_paused, 1, memory_order_release);
        ogd_dsound_set_muted(1);
        break;
    case APP_CMD_START:
        atomic_store_explicit(&g_app_paused, 0, memory_order_release);
        break;
    case APP_CMD_RESUME:
        atomic_store_explicit(&g_app_paused, 0, memory_order_release);
        rt_android_set_foreground(1);
        ogd_dsound_set_muted(0);
        break;
    case APP_CMD_DESTROY:
        atomic_store_explicit(&g_app_destroying, 1, memory_order_release);
        break;
    default:
        break;
    }
}

static uint16_t g_pad_buttons, g_pad_hat, g_pad_stick_dpad;
static uint16_t g_touch_buttons;
static uint8_t  g_touch_lt, g_touch_rt;
static int16_t  g_touch_lx, g_touch_ly;
static _Atomic int g_phys_pad_active = 0;
static _Atomic uint32_t g_touch_pressed_mask = 0;
static _Atomic float g_touch_stick_nx = 0.0f, g_touch_stick_ny = 0.0f;
static int g_touch_stick_pid = -1;
static int g_touch_btn_pid[OGD_TB_COUNT] = {-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
extern void ogd_touch_ctrl_cfg(int *out_mode, float *out_opacity, float *out_scale) __attribute__((weak));
extern int  ogd_vmouse_trigger_mode(void) __attribute__((weak));
static uint16_t g_lstick_held_dir;
static uint64_t g_lstick_next_ms, g_lstick_pulse_end_ms;
static uint64_t g_touch_park_ms;
static uint8_t g_pad_lt, g_pad_rt;
static int16_t g_pad_lx, g_pad_ly, g_pad_rx, g_pad_ry;

#ifdef OGD_STEAM_BUILD
/* Steam UI detection stays inactive until the matching render callbacks are verified. */
static _Atomic uint64_t g_ogd_skills_visible_ms = 0;
static _Atomic uint64_t g_ogd_hud_visible_ms = 0;
#else
extern _Atomic uint64_t g_ogd_skills_visible_ms;
extern _Atomic uint64_t g_ogd_hud_visible_ms;
#endif
static _Atomic uint32_t g_editbox_active_ptr = 0;
static _Atomic uint64_t g_editbox_active_ms = 0;
static _Atomic uint32_t g_editbox_click_seq = 0;
static int g_text_prompt_open = 0;
static atomic_int g_text_prompt_request = 0;
static char g_inject_text[256];
static int g_inject_len = 0, g_inject_pos = 0, g_inject_phase = 0;
static uint32_t g_inject_cur_vk = 0, g_inject_cur_scan = 0;
static int g_inject_cur_shift = 0;
static uint64_t g_inject_next_ms = 0;

static uint64_t ogd_now_ms(void);

void ogd_notify_editbox_focused(uint32_t ptr)
{
    atomic_store_explicit(&g_editbox_active_ptr, ptr, memory_order_relaxed);
    atomic_store_explicit(&g_editbox_active_ms, ogd_now_ms(), memory_order_release);
}

void ogd_notify_editbox_clicked(uint32_t ptr)
{
    ogd_notify_editbox_focused(ptr);
    atomic_fetch_add_explicit(&g_editbox_click_seq, 1u, memory_order_release);
}

void ogd_request_text_input(void)
{
    atomic_store_explicit(&g_text_prompt_request, 1, memory_order_release);
}

__attribute__((visibility("hidden"))) void ogd_get_system_telemetry(
    int *out_bat_pct, float *out_bat_temp_c,
    int *out_app_ram_mb, int *out_avail_ram_mb, float *out_cpu_pct)
{
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static int s_bat_pct = -1;
    static float s_bat_temp_c = -1.0f;
    static int s_app_ram_mb = 0;
    static int s_avail_ram_mb = 0;
    static float s_cpu_pct = 0.0f;
    static uint64_t s_last_ms = 0;
    static unsigned long s_prev_ticks = 0;
    static uint64_t s_prev_wall_ms = 0;

    uint64_t now = ogd_now_ms();
    pthread_mutex_lock(&mu);
    if (s_last_ms == 0 || (now >= s_last_ms && now - s_last_ms >= 1000ull)) {
        s_last_ms = now;
        /* Battery % and temperature via Android sticky broadcast */
        char bat_buf[64] = "";
        ogd_android_call_string_method("getBatteryTelemetry", bat_buf, sizeof(bat_buf));
        int bp = -1, bt = -1;
        if (sscanf(bat_buf, "%d:%d", &bp, &bt) == 2) {
            s_bat_pct = bp;
            s_bat_temp_c = (bt > 0) ? ((float)bt * 0.1f) : -1.0f;
        }
        /* App RSS RAM via /proc/self/statm */
        FILE *fm = fopen("/proc/self/statm", "r");
        if (fm) {
            unsigned long vsize = 0, rss = 0;
            if (fscanf(fm, "%lu %lu", &vsize, &rss) == 2) {
                long pg = sysconf(_SC_PAGESIZE);
                if (pg > 0) s_app_ram_mb = (int)(((uint64_t)rss * (uint64_t)pg) >> 20);
            }
            fclose(fm);
        }
        /* System available RAM via /proc/meminfo */
        FILE *fmi = fopen("/proc/meminfo", "r");
        if (fmi) {
            char line[128];
            while (fgets(line, sizeof(line), fmi)) {
                unsigned long kb = 0;
                if (sscanf(line, "MemAvailable: %lu kB", &kb) == 1) {
                    s_avail_ram_mb = (int)(kb >> 10);
                    break;
                }
            }
            fclose(fmi);
        }
        /* Process CPU % via /proc/self/stat */
        FILE *fs = fopen("/proc/self/stat", "r");
        if (fs) {
            char buf[512];
            size_t n = fread(buf, 1, sizeof(buf) - 1, fs);
            fclose(fs);
            buf[n] = '\0';
            char *rp = strrchr(buf, ')');
            if (rp) {
                unsigned long utime = 0, stime = 0;
                /* Fields after ") ": state(3), ppid(4), pgrp(5), session(6), tty(7), tpgid(8), flags(9),
                   minflt(10), cminflt(11), majflt(12), cmajflt(13), utime(14), stime(15) */
                if (sscanf(rp + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &utime, &stime) == 2) {
                    unsigned long tot = utime + stime;
                    if (s_prev_wall_ms > 0 && now > s_prev_wall_ms && tot >= s_prev_ticks) {
                        long hz = sysconf(_SC_CLK_TCK);
                        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
                        if (hz > 0 && ncpu > 0) {
                            double dt_s = (double)(now - s_prev_wall_ms) * 0.001;
                            double cpu_s = (double)(tot - s_prev_ticks) / (double)hz;
                            float pct = (float)(100.0 * cpu_s / (dt_s * (double)ncpu));
                            if (pct < 0.0f) pct = 0.0f;
                            if (pct > 100.0f) pct = 100.0f;
                            s_cpu_pct = pct;
                        }
                    }
                    s_prev_ticks = tot;
                    s_prev_wall_ms = now;
                }
            }
        }
    }
    if (out_bat_pct) *out_bat_pct = s_bat_pct;
    if (out_bat_temp_c) *out_bat_temp_c = s_bat_temp_c;
    if (out_app_ram_mb) *out_app_ram_mb = s_app_ram_mb;
    if (out_avail_ram_mb) *out_avail_ram_mb = s_avail_ram_mb;
    if (out_cpu_pct) *out_cpu_pct = s_cpu_pct;
    pthread_mutex_unlock(&mu);
}

__attribute__((visibility("hidden"))) int ogd_get_buf_width(void)
{
    return atomic_load_explicit(&g_buf_width, memory_order_relaxed);
}

__attribute__((visibility("hidden"))) int ogd_get_buf_height(void)
{
    return atomic_load_explicit(&g_buf_height, memory_order_relaxed);
}

static uint64_t ogd_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000ull);
}

/* ---- Pure Game-Event Controller Rumble / Haptics ---- */
static _Atomic int g_rumble_mode = 2;     /* 0=Off, 1=Hits Only, 2=Combat & Actions */
static _Atomic int g_rumble_strength = 1; /* 0=Low (45%), 1=Medium (75%), 2=High (100%) */
static _Atomic uint32_t g_rumble_pending_seq = 0;
static _Atomic int g_rumble_pending_dur = 0;
static _Atomic int g_rumble_pending_low = 0;
static _Atomic int g_rumble_pending_high = 0;
static _Atomic uint64_t g_rumble_last_submit_ms = 0;
static _Atomic int g_rumble_last_submit_amp = 0;

static void ogd_rumble_submit(int category, int dur_ms, int low_amp, int high_amp)
{
    int mode = atomic_load_explicit(&g_rumble_mode, memory_order_relaxed);
    if (category == 1 && mode != 1 && mode != 2) return;
    if (category == 2 && mode != 2) return;

    int strength = atomic_load_explicit(&g_rumble_strength, memory_order_relaxed);
    float scale = (strength <= 0) ? 0.45f : ((strength == 1) ? 0.75f : 1.0f);
    if (category == 3) scale = (strength <= 0) ? 0.60f : ((strength == 1) ? 0.82f : 1.0f);

    int l = (int)((float)low_amp * scale);
    int h = (int)((float)high_amp * scale);
    if (l < 0) l = 0;
    if (l > 255) l = 255;
    if (h < 0) h = 0;
    if (h > 255) h = 255;
    if (l == 0 && h == 0) return;

    if (dur_ms < 20) dur_ms = 20;
    if (dur_ms > 400) dur_ms = 400;

    int peak = (l > h) ? l : h;
    uint64_t now = ogd_now_ms();
    if (category != 3) {
        uint64_t prev_ms = atomic_load_explicit(&g_rumble_last_submit_ms, memory_order_relaxed);
        int prev_amp = atomic_load_explicit(&g_rumble_last_submit_amp, memory_order_relaxed);
        if (now >= prev_ms && (now - prev_ms) < 65ull && peak <= prev_amp + 25) {
            return;
        }
    }
    atomic_store_explicit(&g_rumble_last_submit_ms, now, memory_order_relaxed);
    atomic_store_explicit(&g_rumble_last_submit_amp, peak, memory_order_relaxed);
    atomic_store_explicit(&g_rumble_pending_dur, dur_ms, memory_order_relaxed);
    atomic_store_explicit(&g_rumble_pending_low, l, memory_order_relaxed);
    atomic_store_explicit(&g_rumble_pending_high, h, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_rumble_pending_seq, 1u, memory_order_release);
}

__attribute__((visibility("hidden"))) int ogd_rumble_get_mode(void)
{
    return atomic_load_explicit(&g_rumble_mode, memory_order_relaxed);
}

__attribute__((visibility("hidden"))) void ogd_rumble_set_mode(int m)
{
    if (m < 0) m = 0;
    if (m > 2) m = 2;
    atomic_store_explicit(&g_rumble_mode, m, memory_order_relaxed);
}

__attribute__((visibility("hidden"))) int ogd_rumble_get_strength(void)
{
    return atomic_load_explicit(&g_rumble_strength, memory_order_relaxed);
}

__attribute__((visibility("hidden"))) void ogd_rumble_set_strength(int s)
{
    if (s < 0) s = 0;
    if (s > 2) s = 2;
    atomic_store_explicit(&g_rumble_strength, s, memory_order_relaxed);
}

__attribute__((visibility("hidden"))) void ogd_rumble_test(void)
{
    ogd_rumble_submit(3, 130, 210, 155);
}

static X86Fn g_orig_cancel_regen = NULL;
static X86Fn g_orig_last_attacker = NULL;
static X86Fn g_orig_on_attack = NULL;
static X86Fn g_orig_combat_hit = NULL;
static X86Fn g_orig_combat_crit = NULL;
static X86Fn g_orig_activate_evade = NULL;
static X86Fn g_orig_player_shake = NULL;
static X86Fn g_orig_actor_shake = NULL;

static void ogd_emit_shake_rumble(X86Ctx *ctx)
{
    int32_t dur_arg = (int32_t)lds32(ctx->esp + 4u);
    float intensity = ldsf(ctx->esp + 8u);
    if (intensity > 0.01f) {
        int dur = (dur_arg >= 45 && dur_arg <= 350) ? dur_arg : ((dur_arg > 350) ? 240 : 95);
        float scaled = (intensity > 1.5f) ? (intensity * 55.0f) : (intensity * 220.0f);
        int low = (int)scaled;
        if (low < 75) low = 75;
        if (low > 255) low = 255;
        int high = (low * 65) / 100;
        ogd_rumble_submit(2, dur, low, high);
    }
}

static void ogd_hook_cancel_regen(X86Ctx *ctx)
{
    float dmg = ldsf(ctx->esp + 4u);
    if (dmg > 0.0f) {
        if (dmg >= 150.0f) {
            ogd_rumble_submit(1, 105, 225, 140);
        } else {
            ogd_rumble_submit(1, 70, 165, 100);
        }
    }
    if (g_orig_cancel_regen) g_orig_cancel_regen(ctx);
}

static void ogd_hook_last_attacker(X86Ctx *ctx)
{
    ogd_rumble_submit(1, 60, 150, 95);
    if (g_orig_last_attacker) g_orig_last_attacker(ctx);
}

static void ogd_hook_on_attack(X86Ctx *ctx)
{
    ogd_rumble_submit(1, 38, 95, 130);
    if (g_orig_on_attack) g_orig_on_attack(ctx);
}

static void ogd_hook_combat_hit(X86Ctx *ctx)
{
    float dmg = ldsf(ctx->esp + 4u);
    if (dmg > 0.0f) {
        ogd_rumble_submit(1, 40, 105, 125);
    }
    if (g_orig_combat_hit) g_orig_combat_hit(ctx);
}

static void ogd_hook_combat_crit(X86Ctx *ctx)
{
    float dmg = ldsf(ctx->esp + 4u);
    if (dmg > 0.0f) {
        ogd_rumble_submit(1, 90, 210, 185);
    }
    if (g_orig_combat_crit) g_orig_combat_crit(ctx);
}

static void ogd_hook_evade(X86Ctx *ctx)
{
    ogd_rumble_submit(2, 45, 115, 155);
    if (g_orig_activate_evade) g_orig_activate_evade(ctx);
}

static void ogd_hook_player_shake(X86Ctx *ctx)
{
    ogd_emit_shake_rumble(ctx);
    if (g_orig_player_shake) g_orig_player_shake(ctx);
}

static void ogd_hook_actor_shake(X86Ctx *ctx)
{
    ogd_emit_shake_rumble(ctx);
    if (g_orig_actor_shake) g_orig_actor_shake(ctx);
}

static void ogd_install_rumble_hooks(RtModule *engine_mod, RtModule *game_mod)
{
    g_orig_cancel_regen = rt_hook_export(game_mod, "?CancelAcceleratedLifeRegen@Player@GAME@@UAEXMI@Z", ogd_hook_cancel_regen);
    g_orig_last_attacker = rt_hook_export(game_mod, "?SetLastAttackerId@Player@GAME@@MAEXI@Z", ogd_hook_last_attacker);
    g_orig_on_attack = rt_hook_export(game_mod, "?OnAttack@Player@GAME@@UAEXPAVEntity@2@@Z", ogd_hook_on_attack);
    g_orig_combat_hit = rt_hook_export(game_mod, "?RegisterCombatTextHit@Player@GAME@@UAEMM@Z", ogd_hook_combat_hit);
    g_orig_combat_crit = rt_hook_export(game_mod, "?RegisterCombatTextCrit@Player@GAME@@UAEMM@Z", ogd_hook_combat_crit);
    g_orig_activate_evade = rt_hook_export(game_mod, "?ActivateEvadeSlot@PlayerHotSlotCtrl@GAME@@QAEX_N@Z", ogd_hook_evade);
    g_orig_player_shake = rt_hook_export(game_mod, "?SendCameraShakeEvent@Player@GAME@@UAEXHM@Z", ogd_hook_player_shake);
    g_orig_actor_shake = rt_hook_export(engine_mod, "?SendCameraShakeEvent@Actor@GAME@@UAEXHM@Z", ogd_hook_actor_shake);
    rt_log("OGD_RUMBLE: cancel_regen=%s attacker=%s attack=%s hit=%s crit=%s evade=%s p_shake=%s a_shake=%s",
           g_orig_cancel_regen ? "ok" : "miss",
           g_orig_last_attacker ? "ok" : "miss",
           g_orig_on_attack ? "ok" : "miss",
           g_orig_combat_hit ? "ok" : "miss",
           g_orig_combat_crit ? "ok" : "miss",
           g_orig_activate_evade ? "ok" : "miss",
           g_orig_player_shake ? "ok" : "miss",
           g_orig_actor_shake ? "ok" : "miss");
}

static int ogd_skills_ui_visible(void)
{
    static int prev_vis = -1;
    uint64_t last = atomic_load_explicit(&g_ogd_skills_visible_ms, memory_order_acquire);
    int vis = 0;
    if (last) {
        uint64_t now = ogd_now_ms();
        vis = (now >= last) && ((now - last) < 120ull);
    }
    if (vis != prev_vis) {
        prev_vis = vis;
        rt_log("OGD_SKILLS_UI: %d", vis);
    }
    return vis;
}

static int ogd_touch_ctrl_is_active(float *out_opacity, float *out_scale)
{
    int mode = 0;
    float opacity = 0.55f, scale = 1.0f;
    if (ogd_touch_ctrl_cfg) ogd_touch_ctrl_cfg(&mode, &opacity, &scale);
    if (out_opacity) *out_opacity = opacity;
    if (out_scale) *out_scale = scale;
    if (mode == 2) return 1;
    if (mode == 1) return !atomic_load_explicit(&g_phys_pad_active, memory_order_relaxed);
    return 0;
}

int ogd_touch_ctrl_render_state(OgdTouchRenderState *out)
{
    if (!out) return 0;
    float opacity = 0.55f, scale = 1.0f;
    int active = ogd_touch_ctrl_is_active(&opacity, &scale);
    out->active = active;
    out->opacity = opacity;
    out->scale = scale;
    out->stick_nx = atomic_load_explicit(&g_touch_stick_nx, memory_order_relaxed);
    out->stick_ny = atomic_load_explicit(&g_touch_stick_ny, memory_order_relaxed);
    out->pressed_mask = atomic_load_explicit(&g_touch_pressed_mask, memory_order_relaxed);
    return active;
}

static void ogd_touch_update_btns(const OgdTouchLayout *lay)
{
    uint16_t btns = 0;
    uint8_t lt = 0, rt = 0;
    uint32_t mask = 0;
    for (int i = 0; i < OGD_TB_COUNT; ++i) {
        if (g_touch_btn_pid[i] >= 0) {
            mask |= (1u << i);
            btns |= lay->btns[i].xinput_bit;
            if (lay->btns[i].is_lt) lt = 255;
            if (lay->btns[i].is_rt) rt = 255;
        }
    }
    g_touch_buttons = btns;
    g_touch_lt = lt;
    g_touch_rt = rt;
    atomic_store_explicit(&g_touch_pressed_mask, mask, memory_order_relaxed);
}

static void ogd_touch_clear_all(void)
{
    g_touch_stick_pid = -1;
    g_touch_lx = 0;
    g_touch_ly = 0;
    atomic_store_explicit(&g_touch_stick_nx, 0.0f, memory_order_relaxed);
    atomic_store_explicit(&g_touch_stick_ny, 0.0f, memory_order_relaxed);
    for (int i = 0; i < OGD_TB_COUNT; ++i) g_touch_btn_pid[i] = -1;
    g_touch_buttons = 0;
    g_touch_lt = 0;
    g_touch_rt = 0;
    atomic_store_explicit(&g_touch_pressed_mask, 0u, memory_order_relaxed);
}

static void ogd_push_pad(void)
{
    uint16_t btns = (uint16_t)(g_pad_buttons | g_pad_hat | g_pad_stick_dpad | g_touch_buttons);
    uint8_t lt = g_pad_lt > g_touch_lt ? g_pad_lt : g_touch_lt;
    uint8_t rt = g_pad_rt > g_touch_rt ? g_pad_rt : g_touch_rt;
    int16_t lx = (g_pad_lx != 0 || g_pad_ly != 0) ? g_pad_lx : g_touch_lx;
    int16_t ly = (g_pad_lx != 0 || g_pad_ly != 0) ? g_pad_ly : g_touch_ly;
    rt_android_pad(0, 1, btns, lt, rt, lx, ly, g_pad_rx, g_pad_ry);
}

static uint16_t android_btn_to_xinput(int32_t code)
{
    switch (code) {
    case AKEYCODE_DPAD_UP:        return 0x0001u;
    case AKEYCODE_DPAD_DOWN:      return 0x0002u;
    case AKEYCODE_DPAD_LEFT:      return 0x0004u;
    case AKEYCODE_DPAD_RIGHT:     return 0x0008u;
    case AKEYCODE_BUTTON_START:   return 0x0010u;
    case AKEYCODE_BUTTON_SELECT:  return 0x0020u;
    case AKEYCODE_BUTTON_THUMBL:  return 0x0040u;
    case AKEYCODE_BUTTON_THUMBR:  return 0x0080u;
    case AKEYCODE_BUTTON_L1:      return 0x0100u;
    case AKEYCODE_BUTTON_R1:      return 0x0200u;
    case AKEYCODE_BUTTON_A:       return 0x1000u;
    case AKEYCODE_BUTTON_B:       return 0x2000u;
    case AKEYCODE_BUTTON_X:       return 0x4000u;
    case AKEYCODE_BUTTON_Y:       return 0x8000u;
    default:                      return 0u;
    }
}

static const uint8_t k_az_scan[26] = {
    0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17,
    0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13,
    0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C
};
static const uint8_t k_09_scan[10] = {
    0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A
};

static int ogd_ascii_to_key(unsigned char c, uint32_t *vk_out, uint32_t *scan_out, int *shift_out)
{
    *vk_out = 0;
    *scan_out = 0;
    *shift_out = 0;
    if (c >= 'a' && c <= 'z') {
        *vk_out = (uint32_t)('A' + (c - 'a'));
        *scan_out = k_az_scan[c - 'a'];
        return 1;
    }
    if (c >= 'A' && c <= 'Z') {
        *vk_out = (uint32_t)c;
        *scan_out = k_az_scan[c - 'A'];
        *shift_out = 1;
        return 1;
    }
    if (c >= '0' && c <= '9') {
        *vk_out = (uint32_t)c;
        *scan_out = k_09_scan[c - '0'];
        return 1;
    }
    switch (c) {
    case ' ':  *vk_out = 0x20u; *scan_out = 0x39u; return 1;
    case '-':  *vk_out = 0xBDu; *scan_out = 0x0Cu; return 1;
    case '_':  *vk_out = 0xBDu; *scan_out = 0x0Cu; *shift_out = 1; return 1;
    case '=':  *vk_out = 0xBBu; *scan_out = 0x0Du; return 1;
    case '+':  *vk_out = 0xBBu; *scan_out = 0x0Du; *shift_out = 1; return 1;
    case '[':  *vk_out = 0xDBu; *scan_out = 0x1Au; return 1;
    case '{':  *vk_out = 0xDBu; *scan_out = 0x1Au; *shift_out = 1; return 1;
    case ']':  *vk_out = 0xDDu; *scan_out = 0x1Bu; return 1;
    case '}':  *vk_out = 0xDDu; *scan_out = 0x1Bu; *shift_out = 1; return 1;
    case ';':  *vk_out = 0xBAu; *scan_out = 0x27u; return 1;
    case ':':  *vk_out = 0xBAu; *scan_out = 0x27u; *shift_out = 1; return 1;
    case '\'': *vk_out = 0xDEu; *scan_out = 0x28u; return 1;
    case '"':  *vk_out = 0xDEu; *scan_out = 0x28u; *shift_out = 1; return 1;
    case ',':  *vk_out = 0xBCu; *scan_out = 0x33u; return 1;
    case '<':  *vk_out = 0xBCu; *scan_out = 0x33u; *shift_out = 1; return 1;
    case '.':  *vk_out = 0xBEu; *scan_out = 0x34u; return 1;
    case '>':  *vk_out = 0xBEu; *scan_out = 0x34u; *shift_out = 1; return 1;
    case '/':  *vk_out = 0xBFu; *scan_out = 0x35u; return 1;
    case '?':  *vk_out = 0xBFu; *scan_out = 0x35u; *shift_out = 1; return 1;
    case '!':  *vk_out = '1';   *scan_out = 0x02u; *shift_out = 1; return 1;
    case '@':  *vk_out = '2';   *scan_out = 0x03u; *shift_out = 1; return 1;
    case '#':  *vk_out = '3';   *scan_out = 0x04u; *shift_out = 1; return 1;
    case '$':  *vk_out = '4';   *scan_out = 0x05u; *shift_out = 1; return 1;
    case '%':  *vk_out = '5';   *scan_out = 0x06u; *shift_out = 1; return 1;
    case '^':  *vk_out = '6';   *scan_out = 0x07u; *shift_out = 1; return 1;
    case '&':  *vk_out = '7';   *scan_out = 0x08u; *shift_out = 1; return 1;
    case '*':  *vk_out = '8';   *scan_out = 0x09u; *shift_out = 1; return 1;
    case '(':  *vk_out = '9';   *scan_out = 0x0Au; *shift_out = 1; return 1;
    case ')':  *vk_out = '0';   *scan_out = 0x0Bu; *shift_out = 1; return 1;
    default:   return 0;
    }
}

static uint32_t android_key_to_vk(int32_t key, uint32_t *scan, int *ext)
{
    *scan = 0;
    *ext = 0;
    if (key >= AKEYCODE_A && key <= AKEYCODE_Z) {
        *scan = k_az_scan[key - AKEYCODE_A];
        return (uint32_t)('A' + (key - AKEYCODE_A));
    }
    if (key >= AKEYCODE_0 && key <= AKEYCODE_9) {
        *scan = k_09_scan[key - AKEYCODE_0];
        return (uint32_t)('0' + (key - AKEYCODE_0));
    }
    switch (key) {
    case AKEYCODE_SPACE:      *scan = 0x39; return 0x20u;
    case AKEYCODE_ENTER:      *scan = 0x1C; return 0x0Du;
    case AKEYCODE_TAB:        *scan = 0x0F; return 0x09u;
    case AKEYCODE_DEL:        *scan = 0x0E; return 0x08u;
    case AKEYCODE_ESCAPE:
    case AKEYCODE_BACK:       *scan = 0x01; return 0x1Bu;
    case AKEYCODE_PERIOD:     *scan = 0x34; return 0xBEu;
    case AKEYCODE_APOSTROPHE: *scan = 0x28; return 0xDEu;
    case AKEYCODE_SHIFT_LEFT:  *scan = 0x2A; return 0x10u;
    case AKEYCODE_SHIFT_RIGHT: *scan = 0x36; return 0x10u;
    case AKEYCODE_MINUS:       *scan = 0x0C; return 0xBDu;
    case AKEYCODE_CTRL_LEFT:   *scan = 0x1D; return 0x11u;
    case AKEYCODE_ALT_LEFT:    *scan = 0x38; return 0x12u;
    case AKEYCODE_DPAD_UP:     *scan = 0x48; *ext = 1; return 0x26u;
    case AKEYCODE_DPAD_DOWN:   *scan = 0x50; *ext = 1; return 0x28u;
    case AKEYCODE_DPAD_LEFT:   *scan = 0x4B; *ext = 1; return 0x25u;
    case AKEYCODE_DPAD_RIGHT:  *scan = 0x4D; *ext = 1; return 0x27u;
    default:                   return 0u;
    }
}

static uint32_t android_key_to_char(int32_t key, int32_t meta)
{
    int shift = (meta & (AMETA_SHIFT_ON | AMETA_CAPS_LOCK_ON)) != 0;
    if (key >= AKEYCODE_A && key <= AKEYCODE_Z)
        return (uint32_t)((shift ? 'A' : 'a') + (key - AKEYCODE_A));
    if (key >= AKEYCODE_0 && key <= AKEYCODE_9)
        return (uint32_t)('0' + (key - AKEYCODE_0));
    switch (key) {
    case AKEYCODE_SPACE:      return ' ';
    case AKEYCODE_MINUS:      return shift ? '_' : '-';
    case AKEYCODE_PERIOD:     return '.';
    case AKEYCODE_APOSTROPHE: return '\'';
    case AKEYCODE_DEL:        return 0x08u;
    case AKEYCODE_ENTER:      return 0x0Du;
    default:                  return 0u;
    }
}

static void shape_stick_radial(float x, float y, float deadzone, float *ox, float *oy)
{
    float mag = sqrtf(x * x + y * y);
    if (mag <= deadzone || mag < 1e-6f) {
        *ox = 0.0f;
        *oy = 0.0f;
        return;
    }
    float s = (mag - deadzone) / (1.0f - deadzone);
    if (s > 1.0f) s = 1.0f;
    float shaped = powf(s, 1.15f);
    float inv = shaped / mag;
    *ox = x * inv;
    *oy = y * inv;
}

static int16_t axis_to_i16(float v, int invert)
{
    if (invert) v = -v;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    return (int16_t)(v * 32767.0f);
}

static uint8_t trigger_to_u8(float v)
{
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    return (uint8_t)(v * 255.0f);
}

static float vmouse_shape_axis(float v)
{
    float av = v < 0.0f ? -v : v;
    if (av <= 0.20f) return 0.0f;
    float s = (av - 0.20f) / 0.80f;
    if (s > 1.0f) s = 1.0f;
    float curved = s * s;
    return v < 0.0f ? -curved : curved;
}

static int32_t ogd_on_input_event(struct android_app *app, AInputEvent *event)
{
    (void)app;
    int32_t type = AInputEvent_getType(event);
    int32_t src = AInputEvent_getSource(event);

    if (type == AINPUT_EVENT_TYPE_MOTION) {
        if ((src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK ||
            (src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD) {
            atomic_store_explicit(&g_phys_pad_active, 1, memory_order_relaxed);
            float lx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_X, 0);
            float ly = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_Y, 0);
            float rx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_Z, 0);
            if (rx == 0.0f) rx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RX, 0);
            float ry = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RZ, 0);
            if (ry == 0.0f) ry = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RY, 0);
            float hx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_HAT_X, 0);
            float hy = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_HAT_Y, 0);

            if (ogd_imgui_is_open()) {
                ogd_imgui_on_axis(lx, ly, hx, hy);
                return 1;
            }
            if (atomic_load_explicit(&g_vmouse_on, memory_order_acquire)) {
                float sx = (lx * lx + ly * ly) >= (rx * rx + ry * ry) ? lx : rx;
                float sy = (lx * lx + ly * ly) >= (rx * rx + ry * ry) ? ly : ry;
                g_vmouse_vx = vmouse_shape_axis(sx);
                g_vmouse_vy = vmouse_shape_axis(sy);
                return 1;
            }
            if (g_text_prompt_open) {
                return 1;
            }

            float slx = 0.0f, sly = 0.0f;
            shape_stick_radial(lx, ly, 0.10f, &slx, &sly);
            g_pad_lx = axis_to_i16(slx, 0);
            g_pad_ly = axis_to_i16(sly, 1);

            if (ogd_skills_ui_visible()) {
                float alx = fabsf(lx), aly = fabsf(ly);
                uint16_t dir = g_lstick_held_dir;
                if (alx > 0.55f || aly > 0.55f) {
                    if (alx >= aly) dir = (lx < 0.0f) ? 0x0004u : 0x0008u;
                    else dir = (ly < 0.0f) ? 0x0001u : 0x0002u;
                } else if (alx < 0.35f && aly < 0.35f) {
                    dir = 0u;
                }
                if (dir != g_lstick_held_dir) {
                    g_lstick_held_dir = dir;
                    if (dir) {
                        uint64_t now = ogd_now_ms();
                        g_pad_stick_dpad = dir;
                        g_lstick_pulse_end_ms = now + 45ull;
                        g_lstick_next_ms = now + 240ull;
                    } else {
                        g_pad_stick_dpad = 0u;
                        g_lstick_pulse_end_ms = 0ull;
                        g_lstick_next_ms = 0ull;
                    }
                }
            } else {
                g_lstick_held_dir = 0u;
                g_pad_stick_dpad = 0u;
            }
            g_pad_rx = axis_to_i16(rx, 0);
            g_pad_ry = axis_to_i16(ry, 1);
            float lt = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_LTRIGGER, 0);
            float brk = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_BRAKE, 0);
            if (brk > lt) lt = brk;
            float rt = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RTRIGGER, 0);
            float gas = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_GAS, 0);
            if (gas > rt) rt = gas;
            g_pad_lt = trigger_to_u8(lt);
            g_pad_rt = trigger_to_u8(rt);
            g_pad_hat = 0;
            if (hy < -0.5f) g_pad_hat |= 0x0001u;
            if (hy >  0.5f) g_pad_hat |= 0x0002u;
            if (hx < -0.5f) g_pad_hat |= 0x0004u;
            if (hx >  0.5f) g_pad_hat |= 0x0008u;
            ogd_push_pad();
            return 1;
        }
        if ((src & AINPUT_SOURCE_TOUCHSCREEN) == AINPUT_SOURCE_TOUCHSCREEN ||
            (src & AINPUT_SOURCE_MOUSE) == AINPUT_SOURCE_MOUSE) {
            int is_touch = (src & AINPUT_SOURCE_TOUCHSCREEN) == AINPUT_SOURCE_TOUCHSCREEN;
            int action = AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK;
            int x = (int)AMotionEvent_getX(event, 0);
            int y = (int)AMotionEvent_getY(event, 0);
            if (is_touch || ogd_imgui_is_open()) {
                int vw = (g_app && g_app->window) ? ANativeWindow_getWidth(g_app->window) : 1920;
                int vh = (g_app && g_app->window) ? ANativeWindow_getHeight(g_app->window) : 1080;
                int im_act = action;
                if (im_act == AMOTION_EVENT_ACTION_POINTER_DOWN) im_act = AMOTION_EVENT_ACTION_DOWN;
                else if (im_act == AMOTION_EVENT_ACTION_POINTER_UP) im_act = AMOTION_EVENT_ACTION_UP;
                if (ogd_imgui_on_touch(im_act, x, y, vw > 0 ? vw : 1920, vh > 0 ? vh : 1080)) {
                    return 1;
                }
            }
            if (is_touch && !ogd_imgui_is_open()) {
                float opacity = 0.55f, scale = 1.0f;
                if (ogd_touch_ctrl_is_active(&opacity, &scale)) {
                    int vw = (g_app && g_app->window) ? ANativeWindow_getWidth(g_app->window) : 1920;
                    int vh = (g_app && g_app->window) ? ANativeWindow_getHeight(g_app->window) : 1080;
                    if (vw <= 0) vw = 1920;
                    if (vh <= 0) vh = 1080;
                    OgdTouchLayout lay;
                    ogd_touch_compute_layout((float)vw, (float)vh, scale, &lay);
                    int32_t raw_act = AMotionEvent_getAction(event);
                    int32_t p_idx = (raw_act & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK)
                                    >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
                    size_t p_cnt = AMotionEvent_getPointerCount(event);
                    int consumed = 0;

                    if (action == AMOTION_EVENT_ACTION_CANCEL) {
                        ogd_touch_clear_all();
                        ogd_push_pad();
                        return 1;
                    }
                    if (action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_POINTER_DOWN) {
                        int32_t pid = AMotionEvent_getPointerId(event, (size_t)p_idx);
                        float px = AMotionEvent_getX(event, (size_t)p_idx);
                        float py = AMotionEvent_getY(event, (size_t)p_idx);
                        float sdx = px - lay.stick_x;
                        float sdy = py - lay.stick_y;
                        if (g_touch_stick_pid < 0 && (sdx * sdx + sdy * sdy) <= (1.35f * lay.stick_r) * (1.35f * lay.stick_r)) {
                            g_touch_stick_pid = pid;
                            float d = sqrtf(sdx * sdx + sdy * sdy);
                            float max_d = lay.stick_r * 0.65f;
                            float nx = max_d > 0.0f ? (sdx / max_d) : 0.0f;
                            float ny = max_d > 0.0f ? (sdy / max_d) : 0.0f;
                            if (d > max_d && d > 0.0f) { nx = sdx / d; ny = sdy / d; }
                            atomic_store_explicit(&g_touch_stick_nx, nx, memory_order_relaxed);
                            atomic_store_explicit(&g_touch_stick_ny, ny, memory_order_relaxed);
                            g_touch_lx = (int16_t)(nx * 32767.0f);
                            g_touch_ly = (int16_t)(-ny * 32767.0f);
                            ogd_push_pad();
                            return 1;
                        }
                        for (int bi = 0; bi < OGD_TB_COUNT; ++bi) {
                            const OgdTouchBtnSpec *b = &lay.btns[bi];
                            float bdx = px - b->x;
                            float bdy = py - b->y;
                            float hr = b->r * 1.25f;
                            if (g_touch_btn_pid[bi] < 0 && (bdx * bdx + bdy * bdy) <= hr * hr) {
                                g_touch_btn_pid[bi] = pid;
                                ogd_touch_update_btns(&lay);
                                ogd_push_pad();
                                return 1;
                            }
                        }
                    } else if (action == AMOTION_EVENT_ACTION_MOVE) {
                        for (size_t i = 0; i < p_cnt; ++i) {
                            int32_t pid = AMotionEvent_getPointerId(event, i);
                            if (pid == g_touch_stick_pid) {
                                float px = AMotionEvent_getX(event, i);
                                float py = AMotionEvent_getY(event, i);
                                float sdx = px - lay.stick_x;
                                float sdy = py - lay.stick_y;
                                float d = sqrtf(sdx * sdx + sdy * sdy);
                                float max_d = lay.stick_r * 0.65f;
                                float nx = max_d > 0.0f ? (sdx / max_d) : 0.0f;
                                float ny = max_d > 0.0f ? (sdy / max_d) : 0.0f;
                                if (d > max_d && d > 0.0f) { nx = sdx / d; ny = sdy / d; }
                                atomic_store_explicit(&g_touch_stick_nx, nx, memory_order_relaxed);
                                atomic_store_explicit(&g_touch_stick_ny, ny, memory_order_relaxed);
                                g_touch_lx = (int16_t)(nx * 32767.0f);
                                g_touch_ly = (int16_t)(-ny * 32767.0f);
                                consumed = 1;
                            } else {
                                for (int bi = 0; bi < OGD_TB_COUNT; ++bi) {
                                    if (g_touch_btn_pid[bi] == pid) consumed = 1;
                                }
                            }
                        }
                        if (consumed) {
                            ogd_push_pad();
                            return 1;
                        }
                    } else if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_POINTER_UP) {
                        int32_t pid = AMotionEvent_getPointerId(event, (size_t)p_idx);
                        if (pid == g_touch_stick_pid) {
                            g_touch_stick_pid = -1;
                            g_touch_lx = 0;
                            g_touch_ly = 0;
                            atomic_store_explicit(&g_touch_stick_nx, 0.0f, memory_order_relaxed);
                            atomic_store_explicit(&g_touch_stick_ny, 0.0f, memory_order_relaxed);
                            consumed = 1;
                        }
                        for (int bi = 0; bi < OGD_TB_COUNT; ++bi) {
                            if (g_touch_btn_pid[bi] == pid) {
                                g_touch_btn_pid[bi] = -1;
                                consumed = 1;
                            }
                        }
                        if (consumed) {
                            ogd_touch_update_btns(&lay);
                            ogd_push_pad();
                            return 1;
                        }
                    }
                }
            }
            int gx = x, gy = y;
            ogd_surface_to_game(x, y, &gx, &gy);
            rt_android_mouse_move(gx, gy);
            if (action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_POINTER_DOWN) {
                if (is_touch) g_touch_park_ms = 0ull;
                rt_android_mouse_button(0, 1, gx, gy);
            } else if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_POINTER_UP ||
                       action == AMOTION_EVENT_ACTION_CANCEL) {
                rt_android_mouse_button(0, 0, gx, gy);
                if (is_touch) g_touch_park_ms = ogd_now_ms() + 250ull;
            }
            return 1;
        }
    } else if (type == AINPUT_EVENT_TYPE_KEY) {
        int32_t code = AKeyEvent_getKeyCode(event);
        int32_t action = AKeyEvent_getAction(event);
        int down = (action == AKEY_EVENT_ACTION_DOWN);
        int up = (action == AKEY_EVENT_ACTION_UP);
        if (!down && !up) return 0;

        if (g_text_prompt_open) {
            return 1;
        }

        {
            static int s_l3_held = 0;
            static int s_r3_held = 0;
            static int s_select_held = 0;
            static int s_l3r3_latched = 0;
            static int s_selr3_latched = 0;
            static int s_vmouse_before_r3 = 0;
            int vmode = ogd_vmouse_trigger_mode ? ogd_vmouse_trigger_mode() : 0;

            if (code == AKEYCODE_BUTTON_SELECT) {
                s_select_held = down ? 1 : 0;
            }

            if (code == AKEYCODE_BUTTON_THUMBL) {
                s_l3_held = down ? 1 : 0;
                if (down && s_r3_held && !s_l3r3_latched && AKeyEvent_getRepeatCount(event) == 0) {
                    s_l3r3_latched = 1;
                    if (vmode == 0) {
                        atomic_store_explicit(&g_vmouse_on, s_vmouse_before_r3, memory_order_release);
                        g_vmouse_vx = 0.0f;
                        g_vmouse_vy = 0.0f;
                    }
                    g_pad_buttons = 0u;
                    g_pad_lt = 0u;
                    g_pad_rt = 0u;
                    ogd_push_pad();
                    ogd_imgui_toggle();
                    if (ogd_imgui_is_open()) {
                        atomic_store_explicit(&g_vmouse_on, 0, memory_order_release);
                        g_vmouse_vx = 0.0f;
                        g_vmouse_vy = 0.0f;
                    }
                    return 1;
                }
                if (!down && !s_r3_held) {
                    s_l3r3_latched = 0;
                }
                if (s_l3r3_latched) {
                    return 1;
                }
            }

            if (code == AKEYCODE_BUTTON_THUMBR) {
                s_r3_held = down ? 1 : 0;
                if (down && AKeyEvent_getRepeatCount(event) == 0 && s_l3_held) {
                    s_l3r3_latched = 1;
                    g_pad_buttons = 0u;
                    g_pad_lt = 0u;
                    g_pad_rt = 0u;
                    ogd_push_pad();
                    ogd_imgui_toggle();
                    if (ogd_imgui_is_open()) {
                        atomic_store_explicit(&g_vmouse_on, 0, memory_order_release);
                        g_vmouse_vx = 0.0f;
                        g_vmouse_vy = 0.0f;
                    }
                    return 1;
                }
                if (s_l3r3_latched) {
                    if (!down && !s_l3_held) {
                        s_l3r3_latched = 0;
                    }
                    return 1;
                }
                int should_toggle_vm = 0;
                int consume_r3 = 0;
                if (vmode == 0) {
                    consume_r3 = 1;
                    if (down && AKeyEvent_getRepeatCount(event) == 0) {
                        s_vmouse_before_r3 = atomic_load_explicit(&g_vmouse_on, memory_order_relaxed);
                        should_toggle_vm = 1;
                    }
                } else if (vmode == 1) {
                    if (down && s_select_held && AKeyEvent_getRepeatCount(event) == 0) {
                        s_selr3_latched = 1;
                        g_pad_buttons &= (uint16_t)~0x0020u; /* clear Select */
                        ogd_push_pad();
                        should_toggle_vm = 1;
                        consume_r3 = 1;
                    } else if (!down && s_selr3_latched) {
                        s_selr3_latched = 0;
                        consume_r3 = 1;
                    }
                }
                if (should_toggle_vm) {
                    int on = !atomic_load_explicit(&g_vmouse_on, memory_order_relaxed);
                    atomic_store_explicit(&g_vmouse_on, on, memory_order_release);
                    g_vmouse_vx = 0.0f;
                    g_vmouse_vy = 0.0f;
                    int bw = atomic_load(&g_buf_width);
                    int bh = atomic_load(&g_buf_height);
                    if (bw <= 0) bw = 1920;
                    if (bh <= 0) bh = 1080;
                    if (on) {
                        int mx = 0, my = 0;
                        ogd_android_get_mouse(&mx, &my, NULL);
                        int sx = bw / 2, sy = bh / 2;
                        if (mx > 0 || my > 0) {
                            ogd_game_to_surface(mx, my, &sx, &sy);
                        }
                        if (sx < 0) sx = 0;
                        if (sy < 0) sy = 0;
                        if (sx >= bw) sx = bw - 1;
                        if (sy >= bh) sy = bh - 1;
                        g_vmouse_x = (float)sx;
                        g_vmouse_y = (float)sy;
                        atomic_store_explicit(&g_vmouse_ix, sx, memory_order_relaxed);
                        atomic_store_explicit(&g_vmouse_iy, sy, memory_order_relaxed);
                        g_pad_lx = 0; g_pad_ly = 0; g_pad_rx = 0; g_pad_ry = 0;
                        ogd_push_pad();
                        if (ogd_imgui_is_open()) ogd_imgui_on_mouse((float)sx, (float)sy, 0, 0);
                        else {
                            int gx = sx, gy = sy;
                            ogd_surface_to_game(sx, sy, &gx, &gy);
                            rt_android_mouse_move(gx, gy);
                        }
                    } else {
                        if (g_vmouse_btn_l) {
                            g_vmouse_btn_l = 0;
                            if (ogd_imgui_is_open()) ogd_imgui_on_mouse(g_vmouse_x, g_vmouse_y, 1, 0);
                            else {
                                int gx = (int)g_vmouse_x, gy = (int)g_vmouse_y;
                                ogd_surface_to_game((int)g_vmouse_x, (int)g_vmouse_y, &gx, &gy);
                                rt_android_mouse_button(0, 0, gx, gy);
                            }
                        }
                        if (g_vmouse_btn_r) {
                            g_vmouse_btn_r = 0;
                            int gx = (int)g_vmouse_x, gy = (int)g_vmouse_y;
                            ogd_surface_to_game((int)g_vmouse_x, (int)g_vmouse_y, &gx, &gy);
                            rt_android_mouse_button(1, 0, gx, gy);
                        }
                    }
                    rt_log("OGD_VMOUSE: %s at (%d,%d) (mode=%d)", on ? "ON" : "OFF", (int)g_vmouse_x, (int)g_vmouse_y, vmode);
                }
                if (consume_r3) {
                    return 1;
                }
            }
        }

        if (atomic_load_explicit(&g_vmouse_on, memory_order_acquire) && !ogd_imgui_is_open()) {
            if (code == AKEYCODE_BUTTON_A) {
                g_vmouse_btn_l = down ? 1 : 0;
                int gx = (int)g_vmouse_x, gy = (int)g_vmouse_y;
                ogd_surface_to_game((int)g_vmouse_x, (int)g_vmouse_y, &gx, &gy);
                rt_android_mouse_button(0, down ? 1 : 0, gx, gy);
                return 1;
            }
            if (code == AKEYCODE_BUTTON_X) {
                g_vmouse_btn_r = down ? 1 : 0;
                int gx = (int)g_vmouse_x, gy = (int)g_vmouse_y;
                ogd_surface_to_game((int)g_vmouse_x, (int)g_vmouse_y, &gx, &gy);
                rt_android_mouse_button(1, down ? 1 : 0, gx, gy);
                return 1;
            }
        }

        if (code == AKEYCODE_BUTTON_L2 || code == AKEYCODE_BUTTON_R2) {
            if (code == AKEYCODE_BUTTON_L2) g_pad_lt = down ? 255u : 0u;
            else g_pad_rt = down ? 255u : 0u;
            ogd_push_pad();
            return 1;
        }

        uint16_t pad_bit = ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD ||
                            (src & AINPUT_SOURCE_DPAD) == AINPUT_SOURCE_DPAD ||
                            (code >= AKEYCODE_BUTTON_A && code <= AKEYCODE_BUTTON_MODE) ||
                            (code >= AKEYCODE_DPAD_UP && code <= AKEYCODE_DPAD_RIGHT))
                               ? android_btn_to_xinput(code)
                               : 0u;
        if (ogd_imgui_is_open()) {
            if (pad_bit || code == AKEYCODE_BACK || code == AKEYCODE_BUTTON_START || code == AKEYCODE_BUTTON_SELECT) {
                ogd_imgui_on_key(code, down);
                return 1;
            }
        }
        if (pad_bit) {
            atomic_store_explicit(&g_phys_pad_active, 1, memory_order_relaxed);
            if (down) g_pad_buttons |= pad_bit;
            else g_pad_buttons &= (uint16_t)~pad_bit;
            ogd_push_pad();
            return 1;
        }

        uint32_t scan = 0;
        int ext = 0;
        uint32_t vk = android_key_to_vk(code, &scan, &ext);
        uint32_t ch = down ? android_key_to_char(code, AKeyEvent_getMetaState(event)) : 0u;
        if (vk) {
            rt_android_key(vk, scan, ext, down);
        }
        if (ch) {
            rt_android_char(ch);
        }
        if (vk || ch) {
            return 1;
        }
    }
    return 0;
}

void android_main(struct android_app *app)
{
    {
        struct rlimit rl;
        if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < rl.rlim_max) {
            rlim_t target = rl.rlim_max < (rlim_t)16384 ? rl.rlim_max : (rlim_t)16384;
            if (target > rl.rlim_cur) {
                rl.rlim_cur = target;
                setrlimit(RLIMIT_NOFILE, &rl);
            }
        }
    }
    g_app = app;
    g_ogd_activity = app->activity;
    char resolved_root[1024];
    ogd_android_get_game_root(app->activity, resolved_root, sizeof(resolved_root));
    if (resolved_root[0]) {
        setenv("OGD_GAME_ROOT", resolved_root, 1);
    } else if (!getenv("OGD_GAME_ROOT") && app->activity && app->activity->externalDataPath) {
        setenv("OGD_GAME_ROOT", app->activity->externalDataPath, 0);
    }
    __android_log_print(ANDROID_LOG_INFO, "OpenGrimDawn", "OGD_GAME_ROOT=%s",
                        getenv("OGD_GAME_ROOT") ? getenv("OGD_GAME_ROOT") : "(null)");
    {
        char buf[1024];
        ogd_android_call_string_method("getSelectedDriverDir", buf, sizeof(buf));
        if (buf[0]) setenv("OGD_VK_DRIVER_DIR", buf, 1); else unsetenv("OGD_VK_DRIVER_DIR");
        ogd_android_call_string_method("getSelectedDriverLib", buf, sizeof(buf));
        if (buf[0]) setenv("OGD_VK_DRIVER_LIB", buf, 1); else unsetenv("OGD_VK_DRIVER_LIB");
        ogd_android_call_string_method("getSelectedDriverName", buf, sizeof(buf));
        if (buf[0]) setenv("OGD_VK_DRIVER_NAME", buf, 1); else setenv("OGD_VK_DRIVER_NAME", "System Default", 1);
        ogd_android_call_string_method("getNativeLibDir", buf, sizeof(buf));
        if (buf[0]) setenv("OGD_NATIVE_LIB_DIR", buf, 1); else unsetenv("OGD_NATIVE_LIB_DIR");
        ogd_android_call_string_method("getDriverTmpDir", buf, sizeof(buf));
        if (buf[0]) setenv("OGD_TMP_LIB_DIR", buf, 1); else unsetenv("OGD_TMP_LIB_DIR");
        __android_log_print(ANDROID_LOG_INFO, "OpenGrimDawn",
                            "OGD_VK_DRIVER name=\"%s\" lib=\"%s\" hooks=\"%s\"",
                            getenv("OGD_VK_DRIVER_NAME") ? getenv("OGD_VK_DRIVER_NAME") : "",
                            getenv("OGD_VK_DRIVER_LIB") ? getenv("OGD_VK_DRIVER_LIB") : "",
                            getenv("OGD_NATIVE_LIB_DIR") ? getenv("OGD_NATIVE_LIB_DIR") : "");
    }
    ogd_extract_bundled_fonts(app->activity ? app->activity->assetManager : NULL);
    {
        int uf = ogd_ui_font();
        if (uf > 0) ogd_apply_ui_font(uf);
    }
    app->onAppCmd = ogd_on_app_cmd;
    app->onInputEvent = ogd_on_input_event;

    struct timespec prev_ts = {0};
    int have_ts = 0;
    int last_mx = -1, last_my = -1;

    for (;;) {
        int events = 0;
        struct android_poll_source *source = NULL;
        int vmouse = atomic_load_explicit(&g_vmouse_on, memory_order_acquire);
        int ui_active = ogd_skills_ui_visible();
        static uint32_t last_rumble_seq = 0;
        uint32_t cur_rumble_seq = atomic_load_explicit(&g_rumble_pending_seq, memory_order_acquire);
        if (cur_rumble_seq != last_rumble_seq) {
            last_rumble_seq = cur_rumble_seq;
            int r_dur = atomic_load_explicit(&g_rumble_pending_dur, memory_order_relaxed);
            int r_low = atomic_load_explicit(&g_rumble_pending_low, memory_order_relaxed);
            int r_high = atomic_load_explicit(&g_rumble_pending_high, memory_order_relaxed);
            ogd_android_trigger_rumble(r_dur, r_low, r_high);
        }

        uint64_t loop_now_ms = ogd_now_ms();
        uint64_t eb_ms = atomic_load_explicit(&g_editbox_active_ms, memory_order_acquire);
        uint32_t eb_ptr = atomic_load_explicit(&g_editbox_active_ptr, memory_order_relaxed);
        int eb_focused = (eb_ptr != 0u) && (loop_now_ms >= eb_ms) && ((loop_now_ms - eb_ms) < 400ull);
        int need_tick = vmouse || (g_touch_park_ms != 0ull) || (g_inject_phase != 0) ||
                        (ui_active && (g_lstick_held_dir != 0 || g_pad_stick_dpad != 0));
        int rc = ALooper_pollOnce(need_tick ? 16 : ((eb_focused || g_text_prompt_open) ? 35 : 50), NULL, &events, (void **)&source);
        if (rc >= 0 && source) {
            source->process(app, source);
        }
        if (app->destroyRequested) return;

        {
            static int notified_first_present = 0;
            if (!notified_first_present && g_ogd_first_present_seen) {
                notified_first_present = 1;
                rt_set_startup_trace(0);
                ogd_android_call_void_method("markFirstFramePresented");
            }
#ifdef OGD_PGO_GEN
            static uint64_t last_pgo_flush_ms = 0;
            if (g_ogd_first_present_seen && (last_pgo_flush_ms == 0 || (loop_now_ms - last_pgo_flush_ms) >= 15000ull)) {
                last_pgo_flush_ms = loop_now_ms;
                ogd_pgo_flush_now("periodic_15s");
            }
#endif
        }

        {
            static int prev_in_game = -1;
            static int update_resolved = 0;
            static char prev_status[64] = "";
            static char prev_url[256] = "";
            uint64_t now_ms = ogd_now_ms();
            uint64_t hud_ms = atomic_load_explicit(&g_ogd_hud_visible_ms, memory_order_acquire);
            int in_game = (hud_ms != 0ull) && (now_ms >= hud_ms) && ((now_ms - hud_ms) < 350ull);
            if (in_game != prev_in_game) {
                prev_in_game = in_game;
                ogd_imgui_set_in_game(in_game);
            }
            ogd_prof_tick(in_game);
            if (!update_resolved) {
                char status[64], url[256];
                ogd_android_call_string_method("getUpdateStatusText", status, sizeof(status));
                ogd_android_call_string_method("getUpdateDownloadUrl", url, sizeof(url));
                if (status[0] && (strcmp(status, prev_status) != 0 || strcmp(url, prev_url) != 0)) {
                    snprintf(prev_status, sizeof(prev_status), "%s", status);
                    snprintf(prev_url, sizeof(prev_url), "%s", url);
                    ogd_imgui_set_update_status(status, url);
                }
                if (status[0] && strncmp(status, "Checking", 8) != 0) {
                    update_resolved = 1;
                }
            }
        }

        {
            static uint32_t last_prompted_ptr = 0;
            static uint32_t last_click_seq = 0;
            uint64_t now_ms = ogd_now_ms();
            uint64_t active_ms = atomic_load_explicit(&g_editbox_active_ms, memory_order_acquire);
            uint32_t active_ptr = atomic_load_explicit(&g_editbox_active_ptr, memory_order_relaxed);
            uint32_t click_seq = atomic_load_explicit(&g_editbox_click_seq, memory_order_acquire);
            int focused = (active_ptr != 0u) && (now_ms >= active_ms) && ((now_ms - active_ms) < 400ull);
            if (g_text_prompt_open) {
                char text_buf[260];
                ogd_android_call_string_method("consumeTextInput", text_buf, sizeof(text_buf));
                if (text_buf[0] == '1' && text_buf[1] == ':') {
                    g_text_prompt_open = 0;
                    snprintf(g_inject_text, sizeof(g_inject_text), "%s", text_buf + 2);
                    g_inject_len = (int)strlen(g_inject_text);
                    g_inject_pos = 0;
                    g_inject_phase = 1;
                    g_inject_next_ms = now_ms + 80ull;
                    rt_log("OGD_TEXT_INPUT: commit len=%d", g_inject_len);
                } else if (text_buf[0] == '0' && text_buf[1] == ':') {
                    g_text_prompt_open = 0;
                    rt_log("OGD_TEXT_INPUT: cancelled");
                }
            }
            if (g_inject_phase != 0 && now_ms >= g_inject_next_ms) {
                if (g_inject_phase == 1) {
                    rt_android_key(0x23u, 0x4Fu, 1, 1);
                    rt_android_key(0x23u, 0x4Fu, 1, 0);
                    for (int k = 0; k < 24; k++) {
                        rt_android_key(0x08u, 0x0Eu, 0, 1);
                        rt_android_char(0x08u);
                        rt_android_key(0x08u, 0x0Eu, 0, 0);
                    }
                    if (g_inject_len > 0) {
                        g_inject_phase = 2;
                        g_inject_next_ms = now_ms + 25ull;
                    } else {
                        g_inject_phase = 0;
                    }
                } else if (g_inject_phase == 2) {
                    unsigned char c = (unsigned char)g_inject_text[g_inject_pos];
                    uint32_t vk = 0, scan = 0;
                    int shift = 0;
                    ogd_ascii_to_key(c, &vk, &scan, &shift);
                    g_inject_cur_vk = vk;
                    g_inject_cur_scan = scan;
                    g_inject_cur_shift = shift;
                    if (shift) {
                        rt_android_key(0x10u, 0x2Au, 0, 1);
                    }
                    if (vk && scan) {
                        rt_android_key(vk, scan, 0, 1);
                    }
                    rt_android_char((uint32_t)c);
                    g_inject_phase = 3;
                    g_inject_next_ms = now_ms + 20ull;
                } else if (g_inject_phase == 3) {
                    if (g_inject_cur_vk && g_inject_cur_scan) {
                        rt_android_key(g_inject_cur_vk, g_inject_cur_scan, 0, 0);
                    }
                    if (g_inject_cur_shift) {
                        rt_android_key(0x10u, 0x2Au, 0, 0);
                    }
                    g_inject_pos++;
                    if (g_inject_pos < g_inject_len) {
                        g_inject_phase = 2;
                        g_inject_next_ms = now_ms + 10ull;
                    } else {
                        g_inject_phase = 0;
                    }
                }
            }
            int req_open = atomic_exchange_explicit(&g_text_prompt_request, 0, memory_order_acq_rel);
            if (!focused && !g_text_prompt_open) {
                last_prompted_ptr = 0;
            }
            if (req_open && !g_text_prompt_open && !ogd_imgui_is_open()) {
                g_text_prompt_open = 1;
                rt_log("OGD_TEXT_INPUT: open (manual/steam request)");
                ogd_android_call_void_method("openTextInput");
            } else if (focused && !g_text_prompt_open && !ogd_imgui_is_open() &&
                       (active_ptr != last_prompted_ptr || click_seq != last_click_seq)) {
                last_prompted_ptr = active_ptr;
                last_click_seq = click_seq;
                g_text_prompt_open = 1;
                rt_log("OGD_TEXT_INPUT: open ptr=%#x seq=%u", active_ptr, click_seq);
                ogd_android_call_void_method("openTextInput");
            }
        }

        ui_active = ogd_skills_ui_visible();
        if (g_touch_park_ms != 0ull) {
            if (vmouse || ui_active) {
                g_touch_park_ms = 0ull;
            } else if (ogd_now_ms() >= g_touch_park_ms) {
                g_touch_park_ms = 0ull;
                rt_android_mouse_move(0, 0);
            }
        }
        if (!ui_active) {
            if (g_pad_stick_dpad || g_lstick_held_dir) {
                g_pad_stick_dpad = 0u;
                g_lstick_held_dir = 0u;
                ogd_push_pad();
            }
        } else if (g_lstick_held_dir) {
            uint64_t now = ogd_now_ms();
            if (g_pad_stick_dpad && now >= g_lstick_pulse_end_ms) {
                g_pad_stick_dpad = 0u;
                ogd_push_pad();
            } else if (!g_pad_stick_dpad && now >= g_lstick_next_ms) {
                g_pad_stick_dpad = g_lstick_held_dir;
                g_lstick_pulse_end_ms = now + 45ull;
                g_lstick_next_ms = now + 120ull;
                ogd_push_pad();
            }
        }

        vmouse = atomic_load_explicit(&g_vmouse_on, memory_order_acquire);
        if (vmouse) {
            struct timespec now_ts;
            clock_gettime(CLOCK_MONOTONIC, &now_ts);
            float dt = 0.016f;
            if (have_ts) {
                dt = (float)(now_ts.tv_sec - prev_ts.tv_sec) +
                     (float)(now_ts.tv_nsec - prev_ts.tv_nsec) * 1e-9f;
                if (dt < 0.001f) dt = 0.001f;
                if (dt > 0.05f) dt = 0.05f;
            }
            prev_ts = now_ts;
            have_ts = 1;

            if (g_vmouse_vx != 0.0f || g_vmouse_vy != 0.0f) {
                int bw = atomic_load(&g_buf_width);
                int bh = atomic_load(&g_buf_height);
                if (bw <= 0) bw = 1920;
                if (bh <= 0) bh = 1080;
                g_vmouse_x += g_vmouse_vx * dt * 1050.0f;
                g_vmouse_y += g_vmouse_vy * dt * 1050.0f;
                if (g_vmouse_x < 0.0f) g_vmouse_x = 0.0f;
                if (g_vmouse_y < 0.0f) g_vmouse_y = 0.0f;
                if (g_vmouse_x > (float)(bw - 1)) g_vmouse_x = (float)(bw - 1);
                if (g_vmouse_y > (float)(bh - 1)) g_vmouse_y = (float)(bh - 1);
                int ix = (int)g_vmouse_x;
                int iy = (int)g_vmouse_y;
                if (ix != last_mx || iy != last_my) {
                    last_mx = ix;
                    last_my = iy;
                    atomic_store_explicit(&g_vmouse_ix, ix, memory_order_relaxed);
                    atomic_store_explicit(&g_vmouse_iy, iy, memory_order_relaxed);
                    if (ogd_imgui_is_open()) ogd_imgui_on_mouse((float)ix, (float)iy, 0, 0);
                    else {
                        int gx = ix, gy = iy;
                        ogd_surface_to_game(ix, iy, &gx, &gy);
                        rt_android_mouse_move(gx, gy);
                    }
                }
            }
        } else {
            have_ts = 0;
            last_mx = -1;
            last_my = -1;
        }
    }
}

__attribute__((visibility("hidden"))) int ogd_vmouse_get(float *out_x, float *out_y)
{
    int on = atomic_load_explicit(&g_vmouse_on, memory_order_acquire);
    if (out_x) *out_x = (float)atomic_load_explicit(&g_vmouse_ix, memory_order_relaxed);
    if (out_y) *out_y = (float)atomic_load_explicit(&g_vmouse_iy, memory_order_relaxed);
    return on;
}
