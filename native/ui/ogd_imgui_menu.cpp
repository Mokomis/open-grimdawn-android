#include "ogd_imgui_menu.h"
#include "ogd_touch_layout.h"

#include "imgui.h"

#include <android/input.h>
#include <android/keycodes.h>
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

extern "C" {
const char *rt_data_root(void) __attribute__((weak));
void ogd_scaling_mark_dirty(void) __attribute__((weak));
void ogd_android_open_setup(void) __attribute__((weak));
void ogd_android_open_crash_report(void) __attribute__((weak));
void ogd_android_open_url(const char *url) __attribute__((weak));
void ogd_apply_ui_font(int font_id) __attribute__((weak));
int  ogd_vmouse_get(float *out_x, float *out_y) __attribute__((weak));
void ogd_vmouse_set(int enabled) __attribute__((weak));
void ogd_android_get_mouse(int *x, int *y, unsigned char buttons[3]) __attribute__((weak));
int  ogd_get_buf_width(void) __attribute__((weak));
int  ogd_get_buf_height(void) __attribute__((weak));
void ogd_android_get_game_size(int *out_w, int *out_h) __attribute__((weak));
int  ogd_touch_ctrl_render_state(OgdTouchRenderState *out) __attribute__((weak));
const char *ogd_vk_driver_label(void) __attribute__((weak));
const char *ogd_vk_driver_reported(void) __attribute__((weak));
void ogd_android_get_driver_list(char *out, size_t cap) __attribute__((weak));
void ogd_android_select_driver(const char *id) __attribute__((weak));
void ogd_android_download_latest_turnip(void) __attribute__((weak));
void ogd_android_get_driver_download_status(char *out, size_t cap) __attribute__((weak));
void ogd_android_restart_game(void) __attribute__((weak));

int  ogd_shader_precompile_start(int fresh) __attribute__((weak));
void ogd_shader_precompile_status(int *out_running, unsigned *out_done, unsigned *out_total,
                                  unsigned *out_failed, int *out_fresh,
                                  char *out_text, size_t text_cap) __attribute__((weak));
void ogd_shader_cache_stats(unsigned *out_active_pipes, unsigned *out_recipes,
                            unsigned *out_shaders, size_t *out_cache_bytes) __attribute__((weak));
void ogd_shader_precompile_flush_sync(void) __attribute__((weak));

float ogd_audio_get_dialogue_boost(void) __attribute__((weak));
void  ogd_audio_set_dialogue_boost(float v) __attribute__((weak));
float ogd_audio_get_duck_floor(void) __attribute__((weak));
void  ogd_audio_set_duck_floor(float v) __attribute__((weak));
float ogd_audio_get_rolloff_scale(void) __attribute__((weak));
void  ogd_audio_set_rolloff_scale(float v) __attribute__((weak));
int   ogd_audio_get_sound_profile(void) __attribute__((weak));
void  ogd_audio_set_sound_profile(int v) __attribute__((weak));
int   ogd_rumble_get_mode(void) __attribute__((weak));
void  ogd_rumble_set_mode(int m) __attribute__((weak));
int   ogd_rumble_get_strength(void) __attribute__((weak));
void  ogd_rumble_set_strength(int s) __attribute__((weak));
void  ogd_rumble_test(void) __attribute__((weak));
void  ogd_request_text_input(void) __attribute__((weak));
void  ogd_get_system_telemetry(int *out_bat_pct, float *out_bat_temp_c,
                               int *out_app_ram_mb, int *out_avail_ram_mb,
                               float *out_cpu_pct) __attribute__((weak));
}

namespace {

constexpr float kPillX = 16.0f;
constexpr float kPillY = 14.0f;
constexpr float kPillW = 204.0f;
constexpr float kPillH = 44.0f;

struct QueuedEvent {
    enum Type { TOUCH_DOWN, TOUCH_MOVE, TOUCH_UP, MOUSE_MOVE, MOUSE_BTN, KEY, AXIS } type;
    float x;
    float y;
    float hx;
    float hy;
    int keycode;
    int down;
};

constexpr int kMaxEvents = 128;

struct MenuSettings {
    int render_res = 0;     /* 0=native, 1=83% (~900p), 2=67% (~720p) */
    int upscaler = 0;       /* 0=none, 1=sgsr, 2=fsr1, 3=sgsr2 */
    int scale_3d = 0;       /* 0=100%, 1=83%, 2=67%, 3=50% */
    int dynamic_res = 0;    /* 0/1 */
    int oled_mode = 1;      /* 0=off, 1=rich, 2=aces, 3=gothic, 4=torchlight, 5=vibrant, 6=grimdark */
    int colorblind_mode = 0;/* 0=off, 1=protanopia, 2=deuteranopia, 3=tritanopia */
    int fps_cap = 0;        /* 0, 30, 40, 60, 90, 120 */
    int camera_smooth = 1;  /* 0=off, 1=standard, 2=smooth */
    int present_mode = 0;   /* 0=fifo, 1=mailbox */
    int force_sw_bc = 0;    /* 0/1 */
    int sw_bc_half_res = 0; /* 0/1 */
    int ui_font = 0;        /* 0=original, 1=alegreya, 2=atkinson, 3=inter, 4=lexend */
    int af_mode = 2;        /* 0=game default, 1=8x, 2=16x */
    float cas_sharpness = 0.35f; /* 0.0..1.0 */
    int edge_aa = 0;             /* 0/1 pre-UI subpixel edge AA */
    float bloom_strength = 0.0f; /* 0.0..1.0 pre-UI emissive bloom */
    int shadow_2x = 1;      /* 0=native, 1=2x high-res */

    float dialogue_boost = 2.4f;
    float duck_floor = 0.30f;
    float rolloff_scale = 1.0f;
    int sound_profile = 1;  /* 0=original, 1=handheld, 2=headphones, 3=night */
    int precompile_shaders = 1; /* 0=manual, 1=auto on startup & driver switch */
    int safe_vulkan = 0;    /* 0=auto-tuned, 1=conservative Vulkan fallbacks */
    int rumble_mode = 2;    /* 0=off, 1=hits only, 2=combat & actions */
    int rumble_strength = 1; /* 0=low, 1=medium, 2=high */
    int show_fps = 0;        /* 0=off, 1=fps only, 2=full telemetry */
    int hide_corner_pills = 0; /* 0/1 */
    int always_show_cursor = 0; /* 0/1 */
    int touch_controls = 0;     /* 0=off, 1=auto, 2=always on */
    float touch_opacity = 0.55f;
    float touch_scale = 1.00f;
    int vmouse_trigger = 0;     /* 0=R3 tap, 1=Select+R3, 2=Off (Menu Only) */
};

struct Telemetry {
    float fps = 0.0f;
    int draws = 0;
    int hw_bc = 1;
    int present_mode = 0;
    char gpu_name[128] = "Vulkan GPU";
};

pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
ImGuiContext *g_ctx = nullptr;
int g_fb_w = 1920;
int g_fb_h = 1080;
bool g_open = false;
bool g_just_opened = false;
bool g_pill_tracking = false;
bool g_in_game = false;
bool g_update_pill_tracking = false;
char g_update_label[64] = "";
char g_update_url[256] = "";
float g_update_pill_w = 190.0f;
bool g_popup_was_open = false;
uint8_t g_prev_hat = 0;
int g_active_tab = 0;
int g_pending_tab = -1;
bool g_block_outside_close = false;
uint64_t g_font_tex_id = 0;
double g_last_time_s = 0.0;
double g_saved_flash_until = 0.0;

QueuedEvent g_events[kMaxEvents];
int g_event_count = 0;

MenuSettings g_cfg;
bool g_cfg_loaded = false;
int g_boot_render_res = -1;
Telemetry g_stats;
ImFont *g_fonts[5] = {};

double now_seconds() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void push_event_locked(const QueuedEvent &ev) {
    if (g_event_count >= kMaxEvents) {
        memmove(&g_events[0], &g_events[1], sizeof(QueuedEvent) * (kMaxEvents - 1));
        g_event_count = kMaxEvents - 1;
    }
    g_events[g_event_count++] = ev;
}

void build_ini_path(char *out, size_t cap) {
    const char *root = rt_data_root ? rt_data_root() : nullptr;
    if (root && *root) {
        snprintf(out, cap, "%s/scaling.ini", root);
    } else {
        snprintf(out, cap, "scaling.ini");
    }
}

void build_data_file_path(const char *rel, char *out, size_t cap) {
    const char *root = rt_data_root ? rt_data_root() : nullptr;
    if (root && *root) {
        snprintf(out, cap, "%s/%s", root, rel);
    } else {
        snprintf(out, cap, "%s", rel);
    }
}

void compute_target_res(int mode, int fb_w, int fb_h, int *out_w, int *out_h) {
    int base_w = (fb_w > 0) ? fb_w : 1920;
    int base_h = (fb_h > 0) ? fb_h : 1080;
    int w = base_w;
    int h = base_h;
    if (mode == 1) {
        w = (base_w * 5 / 6) & ~1;
        h = (base_h * 5 / 6) & ~1;
        if (w < 960) w = 960;
        if (h < 540) h = 540;
    } else if (mode == 2) {
        w = (base_w * 2 / 3) & ~1;
        h = (base_h * 2 / 3) & ~1;
        if (w < 800) w = 800;
        if (h < 450) h = 450;
    }
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
}

void write_options_txt_resolution(int mode) {
    int tw = 1920, th = 1080;
    compute_target_res(mode, g_fb_w, g_fb_h, &tw, &th);
    char path[640];
    char tmp[660];
    build_data_file_path("Users/GrimDawn/Documents/My Games/Grim Dawn/Settings/options.txt",
                         path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return;
    }
    long len = ftell(fp);
    if (len < 0 || len > 1048576 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return;
    }
    char *buf = (char *)malloc((size_t)len + 1u);
    if (!buf) {
        fclose(fp);
        return;
    }
    size_t n = fread(buf, 1, (size_t)len, fp);
    buf[n] = '\0';
    fclose(fp);

    FILE *out = fopen(tmp, "wb");
    if (!out) {
        free(buf);
        return;
    }
    bool replaced = false;
    char *cur = buf;
    while (*cur) {
        char *eol = strchr(cur, '\n');
        size_t line_len = eol ? (size_t)(eol - cur) : strlen(cur);
        int had_cr = (line_len > 0 && cur[line_len - 1] == '\r');
        size_t text_len = had_cr ? (line_len - 1) : line_len;
        char *eq = (char *)memchr(cur, '=', text_len);
        bool is_res = false;
        if (eq) {
            const char *ks = cur;
            while (ks < eq && isspace((unsigned char)*ks)) ++ks;
            const char *ke = eq;
            while (ke > ks && isspace((unsigned char)ke[-1])) --ke;
            if ((size_t)(ke - ks) == 10u && strncasecmp(ks, "resolution", 10u) == 0) {
                is_res = true;
            }
        }
        if (is_res) {
            fprintf(out, "resolution                = %d %d%s\n", tw, th, had_cr ? "\r" : "");
            replaced = true;
        } else {
            fwrite(cur, 1, text_len, out);
            fputs(had_cr ? "\r\n" : "\n", out);
        }
        if (!eol) break;
        cur = eol + 1;
    }
    if (!replaced) {
        fprintf(out, "resolution                = %d %d\n", tw, th);
    }
    fclose(out);
    free(buf);
    rename(tmp, path);
}

bool file_exists(const char *rel) {
    char path[512];
    build_data_file_path(rel, path, sizeof(path));
    struct stat st {};
    return stat(path, &st) == 0 && st.st_size > 0;
}

char *trim_str(char *s) {
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    return s;
}

void load_settings_from_ini() {
    MenuSettings cfg;
    char path[512];
    build_ini_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *p = trim_str(line);
            if (!*p || *p == '#' || *p == ';' || *p == '[') continue;
            char *eq = strchr(p, '=');
            if (!eq) continue;
            *eq = '\0';
            char *k = trim_str(p);
            char *v = trim_str(eq + 1);
            if (!strcasecmp(k, "render_res")) {
                cfg.render_res = atoi(v);
                if (cfg.render_res < 0 || cfg.render_res > 2) cfg.render_res = 0;
            } else if (!strcasecmp(k, "upscaler")) {
                if (!strcasecmp(v, "sgsr") || !strcasecmp(v, "sgsr1")) cfg.upscaler = 1;
                else if (!strcasecmp(v, "fsr") || !strcasecmp(v, "fsr1")) cfg.upscaler = 2;
                else if (!strcasecmp(v, "sgsr2")) cfg.upscaler = 3;
                else cfg.upscaler = 0;
            } else if (!strcasecmp(k, "3d_scale")) {
                cfg.scale_3d = 0;
            } else if (!strcasecmp(k, "dynamic_res")) {
                cfg.dynamic_res = 0;
            } else if (!strcasecmp(k, "oled_mode")) {
                if (!strcasecmp(v, "off") || !strcasecmp(v, "none")) cfg.oled_mode = 0;
                else if (!strcasecmp(v, "rich") || !strcasecmp(v, "oled")) cfg.oled_mode = 1;
                else if (!strcasecmp(v, "aces") || !strcasecmp(v, "filmic")) cfg.oled_mode = 2;
                else if (!strcasecmp(v, "gothic")) cfg.oled_mode = 3;
                else if (!strcasecmp(v, "torchlight") || !strcasecmp(v, "warm")) cfg.oled_mode = 4;
                else if (!strcasecmp(v, "vibrant")) cfg.oled_mode = 5;
                else if (!strcasecmp(v, "grimdark") || !strcasecmp(v, "noir")) cfg.oled_mode = 6;
                else cfg.oled_mode = atoi(v);
                if (cfg.oled_mode < 0) cfg.oled_mode = 0;
                if (cfg.oled_mode > 6) cfg.oled_mode = 6;
            } else if (!strcasecmp(k, "colorblind_mode")) {
                cfg.colorblind_mode = atoi(v);
                if (cfg.colorblind_mode < 0) cfg.colorblind_mode = 0;
                if (cfg.colorblind_mode > 3) cfg.colorblind_mode = 3;
            } else if (!strcasecmp(k, "fps_cap")) {
                cfg.fps_cap = atoi(v);
            } else if (!strcasecmp(k, "camera_smooth")) {
                if (!strcasecmp(v, "0") || !strcasecmp(v, "off")) cfg.camera_smooth = 0;
                else if (!strcasecmp(v, "2") || !strcasecmp(v, "smooth")) cfg.camera_smooth = 2;
                else cfg.camera_smooth = 1;
            } else if (!strcasecmp(k, "present_mode")) {
                cfg.present_mode = (!strcasecmp(v, "mailbox") || !strcasecmp(v, "1")) ? 1 : 0;
            } else if (!strcasecmp(k, "force_sw_bc")) {
                cfg.force_sw_bc = (!strcasecmp(v, "1") || !strcasecmp(v, "true")) ? 1 : 0;
            } else if (!strcasecmp(k, "sw_bc_half_res")) {
                cfg.sw_bc_half_res = (!strcasecmp(v, "1") || !strcasecmp(v, "true")) ? 1 : 0;
            } else if (!strcasecmp(k, "ui_font")) {
                cfg.ui_font = atoi(v);
                if (cfg.ui_font < 0 || cfg.ui_font > 4) cfg.ui_font = 0;
            } else if (!strcasecmp(k, "af_mode")) {
                cfg.af_mode = atoi(v);
                if (cfg.af_mode < 0) cfg.af_mode = 0;
                if (cfg.af_mode > 2) cfg.af_mode = 2;
            } else if (!strcasecmp(k, "cas_sharpness")) {
                cfg.cas_sharpness = strtof(v, nullptr);
                if (cfg.cas_sharpness < 0.0f) cfg.cas_sharpness = 0.0f;
                if (cfg.cas_sharpness > 1.0f) cfg.cas_sharpness = 1.0f;
            } else if (!strcasecmp(k, "edge_aa")) {
                cfg.edge_aa = (!strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "on")) ? 1 : 0;
            } else if (!strcasecmp(k, "bloom_strength")) {
                cfg.bloom_strength = strtof(v, nullptr);
                if (cfg.bloom_strength < 0.0f) cfg.bloom_strength = 0.0f;
                if (cfg.bloom_strength > 1.0f) cfg.bloom_strength = 1.0f;
            } else if (!strcasecmp(k, "shadow_2x")) {
                cfg.shadow_2x = (!strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "on")) ? 1 : 0;
            } else if (!strcasecmp(k, "dialogue_boost")) {
                cfg.dialogue_boost = strtof(v, nullptr);
            } else if (!strcasecmp(k, "duck_floor")) {
                cfg.duck_floor = strtof(v, nullptr);
            } else if (!strcasecmp(k, "audio_rolloff")) {
                cfg.rolloff_scale = strtof(v, nullptr);
            } else if (!strcasecmp(k, "sound_profile")) {
                cfg.sound_profile = atoi(v);
                if (cfg.sound_profile < 0) cfg.sound_profile = 0;
                if (cfg.sound_profile > 3) cfg.sound_profile = 3;
            } else if (!strcasecmp(k, "precompile_shaders")) {
                cfg.precompile_shaders = (!strcasecmp(v, "0") || !strcasecmp(v, "false") || !strcasecmp(v, "off")) ? 0 : 1;
            } else if (!strcasecmp(k, "safe_vulkan")) {
                cfg.safe_vulkan = (!strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "on")) ? 1 : 0;
            } else if (!strcasecmp(k, "rumble_mode")) {
                cfg.rumble_mode = atoi(v);
                if (cfg.rumble_mode < 0) cfg.rumble_mode = 0;
                if (cfg.rumble_mode > 2) cfg.rumble_mode = 2;
            } else if (!strcasecmp(k, "rumble_strength")) {
                cfg.rumble_strength = atoi(v);
                if (cfg.rumble_strength < 0) cfg.rumble_strength = 0;
                if (cfg.rumble_strength > 2) cfg.rumble_strength = 2;
            } else if (!strcasecmp(k, "show_fps")) {
                if (!strcasecmp(v, "2") || !strcasecmp(v, "full")) cfg.show_fps = 2;
                else if (!strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "on")) cfg.show_fps = 1;
                else cfg.show_fps = 0;
            } else if (!strcasecmp(k, "hide_corner_pills")) {
                cfg.hide_corner_pills = (!strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "on")) ? 1 : 0;
            } else if (!strcasecmp(k, "always_show_cursor")) {
                cfg.always_show_cursor = (!strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "on")) ? 1 : 0;
            } else if (!strcasecmp(k, "touch_controls")) {
                cfg.touch_controls = atoi(v);
                if (cfg.touch_controls < 0) cfg.touch_controls = 0;
                if (cfg.touch_controls > 2) cfg.touch_controls = 2;
            } else if (!strcasecmp(k, "touch_opacity")) {
                cfg.touch_opacity = strtof(v, nullptr);
                if (cfg.touch_opacity < 0.20f) cfg.touch_opacity = 0.20f;
                if (cfg.touch_opacity > 0.95f) cfg.touch_opacity = 0.95f;
            } else if (!strcasecmp(k, "touch_scale")) {
                cfg.touch_scale = strtof(v, nullptr);
                if (cfg.touch_scale < 0.75f) cfg.touch_scale = 0.75f;
                if (cfg.touch_scale > 1.40f) cfg.touch_scale = 1.40f;
            } else if (!strcasecmp(k, "vmouse_trigger")) {
                cfg.vmouse_trigger = atoi(v);
                if (cfg.vmouse_trigger < 0) cfg.vmouse_trigger = 0;
                if (cfg.vmouse_trigger > 2) cfg.vmouse_trigger = 2;
            }
        }
        fclose(f);
    }
    if (ogd_audio_get_dialogue_boost) cfg.dialogue_boost = ogd_audio_get_dialogue_boost();
    if (ogd_audio_get_duck_floor) cfg.duck_floor = ogd_audio_get_duck_floor();
    if (ogd_audio_get_rolloff_scale) cfg.rolloff_scale = ogd_audio_get_rolloff_scale();
    if (ogd_rumble_set_mode) ogd_rumble_set_mode(cfg.rumble_mode);
    if (ogd_rumble_set_strength) ogd_rumble_set_strength(cfg.rumble_strength);
    g_cfg = cfg;
    if (g_boot_render_res < 0) g_boot_render_res = cfg.render_res;
    g_cfg_loaded = true;
}

void save_settings_to_ini() {
    char path[512];
    char tmp[540];
    build_ini_path(path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    static const char *const kUpscalerNames[] = {"none", "sgsr", "fsr1", "sgsr2"};
    const char *up_name = (g_cfg.upscaler >= 0 && g_cfg.upscaler <= 3) ? kUpscalerNames[g_cfg.upscaler] : "none";
    const char *pm_name = g_cfg.present_mode ? "mailbox" : "fifo";

    FILE *f = fopen(tmp, "w");
    if (!f) f = fopen(path, "w");
    if (f) {
        fprintf(f, "# OpenGrimDawn Android configuration\n");
        fprintf(f, "render_res = %d\n", g_cfg.render_res);
        fprintf(f, "upscaler = %s\n", up_name);
        fprintf(f, "3d_scale = 0\n");
        fprintf(f, "dynamic_res = 0\n");
        fprintf(f, "oled_mode = %d\n", g_cfg.oled_mode);
        fprintf(f, "colorblind_mode = %d\n", g_cfg.colorblind_mode);
        fprintf(f, "fps_cap = %d\n", g_cfg.fps_cap);
        fprintf(f, "camera_smooth = %d\n", g_cfg.camera_smooth);
        fprintf(f, "present_mode = %s\n", pm_name);
        fprintf(f, "force_sw_bc = %d\n", g_cfg.force_sw_bc ? 1 : 0);
        fprintf(f, "sw_bc_half_res = %d\n", g_cfg.sw_bc_half_res ? 1 : 0);
        fprintf(f, "ui_font = %d\n", g_cfg.ui_font);
        fprintf(f, "af_mode = %d\n", g_cfg.af_mode);
        fprintf(f, "cas_sharpness = %.2f\n", g_cfg.cas_sharpness);
        fprintf(f, "edge_aa = %d\n", g_cfg.edge_aa ? 1 : 0);
        fprintf(f, "bloom_strength = %.2f\n", g_cfg.bloom_strength);
        fprintf(f, "shadow_2x = %d\n", g_cfg.shadow_2x ? 1 : 0);
        fprintf(f, "dialogue_boost = %.2f\n", g_cfg.dialogue_boost);
        fprintf(f, "duck_floor = %.2f\n", g_cfg.duck_floor);
        fprintf(f, "audio_rolloff = %.2f\n", g_cfg.rolloff_scale);
        fprintf(f, "sound_profile = %d\n", g_cfg.sound_profile);
        fprintf(f, "precompile_shaders = %d\n", g_cfg.precompile_shaders ? 1 : 0);
        fprintf(f, "safe_vulkan = %d\n", g_cfg.safe_vulkan ? 1 : 0);
        fprintf(f, "rumble_mode = %d\n", g_cfg.rumble_mode);
        fprintf(f, "rumble_strength = %d\n", g_cfg.rumble_strength);
        fprintf(f, "show_fps = %d\n", g_cfg.show_fps);
        fprintf(f, "hide_corner_pills = %d\n", g_cfg.hide_corner_pills ? 1 : 0);
        fprintf(f, "always_show_cursor = %d\n", g_cfg.always_show_cursor ? 1 : 0);
        fprintf(f, "touch_controls = %d\n", g_cfg.touch_controls);
        fprintf(f, "touch_opacity = %.2f\n", g_cfg.touch_opacity);
        fprintf(f, "touch_scale = %.2f\n", g_cfg.touch_scale);
        fprintf(f, "vmouse_trigger = %d\n", g_cfg.vmouse_trigger);
        fclose(f);
        if (f) rename(tmp, path);
    }
    if (ogd_scaling_mark_dirty) ogd_scaling_mark_dirty();
    g_saved_flash_until = now_seconds() + 2.0;
}

void apply_audio_knobs() {
    if (ogd_audio_set_dialogue_boost) ogd_audio_set_dialogue_boost(g_cfg.dialogue_boost);
    if (ogd_audio_set_duck_floor) ogd_audio_set_duck_floor(g_cfg.duck_floor);
    if (ogd_audio_set_rolloff_scale) ogd_audio_set_rolloff_scale(g_cfg.rolloff_scale);
    if (ogd_audio_set_sound_profile) ogd_audio_set_sound_profile(g_cfg.sound_profile);
}

void apply_grimdawn_theme() {
    ImGuiStyle &s = ImGui::GetStyle();
    s = ImGuiStyle();
    s.WindowRounding = 0.0f;
    s.ChildRounding = 6.0f;
    s.FrameRounding = 6.0f;
    s.PopupRounding = 6.0f;
    s.ScrollbarRounding = 6.0f;
    s.GrabRounding = 6.0f;
    s.TabRounding = 6.0f;
    s.WindowBorderSize = 0.0f;
    s.FrameBorderSize = 1.0f;
    s.WindowPadding = ImVec2(18.0f, 16.0f);
    s.FramePadding = ImVec2(12.0f, 8.0f);
    s.ItemSpacing = ImVec2(10.0f, 9.0f);
    s.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
    s.ScrollbarSize = 18.0f;
    s.GrabMinSize = 20.0f;

    ImVec4 *c = s.Colors;
    c[ImGuiCol_Text]                 = ImVec4(0.95f, 0.91f, 0.83f, 1.00f);
    c[ImGuiCol_TextDisabled]         = ImVec4(0.58f, 0.54f, 0.48f, 1.00f);
    c[ImGuiCol_WindowBg]             = ImVec4(0.055f, 0.075f, 0.082f, 0.96f);
    c[ImGuiCol_ChildBg]              = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    c[ImGuiCol_PopupBg]              = ImVec4(0.065f, 0.088f, 0.096f, 0.98f);
    c[ImGuiCol_Border]               = ImVec4(0.67f, 0.58f, 0.40f, 0.40f);
    c[ImGuiCol_BorderShadow]         = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    c[ImGuiCol_FrameBg]              = ImVec4(0.085f, 0.115f, 0.125f, 0.88f);
    c[ImGuiCol_FrameBgHovered]       = ImVec4(0.15f, 0.18f, 0.19f, 0.95f);
    c[ImGuiCol_FrameBgActive]        = ImVec4(0.24f, 0.18f, 0.10f, 1.00f);
    c[ImGuiCol_TitleBg]              = ImVec4(0.055f, 0.075f, 0.082f, 1.00f);
    c[ImGuiCol_TitleBgActive]        = ImVec4(0.08f, 0.10f, 0.11f, 1.00f);
    c[ImGuiCol_CheckMark]            = ImVec4(0.95f, 0.80f, 0.46f, 1.00f);
    c[ImGuiCol_SliderGrab]           = ImVec4(0.84f, 0.68f, 0.38f, 1.00f);
    c[ImGuiCol_SliderGrabActive]     = ImVec4(1.00f, 0.88f, 0.58f, 1.00f);
    c[ImGuiCol_Button]               = ImVec4(0.095f, 0.130f, 0.140f, 0.90f);
    c[ImGuiCol_ButtonHovered]        = ImVec4(0.22f, 0.16f, 0.09f, 0.95f);
    c[ImGuiCol_ButtonActive]         = ImVec4(0.32f, 0.23f, 0.12f, 1.00f);
    c[ImGuiCol_Header]               = ImVec4(0.22f, 0.17f, 0.10f, 0.85f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(0.32f, 0.24f, 0.13f, 0.95f);
    c[ImGuiCol_HeaderActive]         = ImVec4(0.42f, 0.31f, 0.16f, 1.00f);
    c[ImGuiCol_Tab]                  = ImVec4(0.09f, 0.12f, 0.13f, 0.90f);
    c[ImGuiCol_TabHovered]           = ImVec4(0.22f, 0.16f, 0.09f, 0.95f);
    c[ImGuiCol_TabSelected]          = ImVec4(0.24f, 0.17f, 0.08f, 0.98f);
    c[ImGuiCol_TabSelectedOverline]  = ImVec4(0.95f, 0.80f, 0.46f, 1.00f);
    c[ImGuiCol_Separator]            = ImVec4(0.67f, 0.58f, 0.40f, 0.28f);
    c[ImGuiCol_NavHighlight]         = ImVec4(1.00f, 0.88f, 0.60f, 0.95f);
}

ImGuiKey map_android_key(int keycode) {
    switch (keycode) {
        case AKEYCODE_DPAD_UP:       return ImGuiKey_GamepadDpadUp;
        case AKEYCODE_DPAD_DOWN:     return ImGuiKey_GamepadDpadDown;
        case AKEYCODE_DPAD_LEFT:     return ImGuiKey_GamepadDpadLeft;
        case AKEYCODE_DPAD_RIGHT:    return ImGuiKey_GamepadDpadRight;
        case AKEYCODE_BUTTON_A:      return ImGuiKey_GamepadFaceDown;
        case AKEYCODE_BUTTON_B:      return ImGuiKey_GamepadFaceRight;
        case AKEYCODE_BUTTON_X:      return ImGuiKey_GamepadFaceLeft;
        case AKEYCODE_BUTTON_Y:      return ImGuiKey_GamepadFaceUp;
        case AKEYCODE_BUTTON_L1:     return ImGuiKey_GamepadL1;
        case AKEYCODE_BUTTON_R1:     return ImGuiKey_GamepadR1;
        case AKEYCODE_BUTTON_START:  return ImGuiKey_GamepadStart;
        case AKEYCODE_BUTTON_SELECT: return ImGuiKey_GamepadBack;
        case AKEYCODE_BACK:          return ImGuiKey_Escape;
        default:                     return ImGuiKey_None;
    }
}

void drain_events_locked() {
    ImGuiIO &io = ImGui::GetIO();
    for (int i = 0; i < g_event_count; ++i) {
        const QueuedEvent &ev = g_events[i];
        switch (ev.type) {
            case QueuedEvent::TOUCH_DOWN:
                io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
                io.AddMousePosEvent(ev.x, ev.y);
                io.AddMouseButtonEvent(0, true);
                break;
            case QueuedEvent::TOUCH_MOVE:
                io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
                io.AddMousePosEvent(ev.x, ev.y);
                break;
            case QueuedEvent::TOUCH_UP:
                io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
                io.AddMousePosEvent(ev.x, ev.y);
                io.AddMouseButtonEvent(0, false);
                break;
            case QueuedEvent::MOUSE_MOVE:
                io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
                io.AddMousePosEvent(ev.x, ev.y);
                break;
            case QueuedEvent::MOUSE_BTN:
                io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
                io.AddMousePosEvent(ev.x, ev.y);
                io.AddMouseButtonEvent(0, ev.down != 0);
                break;
            case QueuedEvent::KEY: {
                ImGuiKey ik = map_android_key(ev.keycode);
                if (ik != ImGuiKey_None) {
                    io.AddKeyEvent(ik, ev.down != 0);
                }
                if (ev.down && ev.keycode == AKEYCODE_BUTTON_L1) {
                    g_pending_tab = (g_active_tab + 4) % 5;
                } else if (ev.down && ev.keycode == AKEYCODE_BUTTON_R1) {
                    g_pending_tab = (g_active_tab + 1) % 5;
                } else if (ev.down && (ev.keycode == AKEYCODE_BUTTON_START || ev.keycode == AKEYCODE_BACK)) {
                    g_open = false;
                } else if (!ev.down && ev.keycode == AKEYCODE_BUTTON_B && !g_popup_was_open) {
                    g_open = false;
                }
                break;
            }
            case QueuedEvent::AXIS: {
                const float dz = 0.45f;
                float lx = ev.x;
                float ly = ev.y;
                uint8_t hat = 0;
                if (ev.hx < -0.5f || lx < -dz) hat |= 1u;
                if (ev.hx >  0.5f || lx >  dz) hat |= 2u;
                if (ev.hy < -0.5f || ly < -dz) hat |= 4u;
                if (ev.hy >  0.5f || ly >  dz) hat |= 8u;
                uint8_t changed = hat ^ g_prev_hat;
                if (changed & 1u) io.AddKeyEvent(ImGuiKey_GamepadDpadLeft,  (hat & 1u) != 0);
                if (changed & 2u) io.AddKeyEvent(ImGuiKey_GamepadDpadRight, (hat & 2u) != 0);
                if (changed & 4u) io.AddKeyEvent(ImGuiKey_GamepadDpadUp,    (hat & 4u) != 0);
                if (changed & 8u) io.AddKeyEvent(ImGuiKey_GamepadDpadDown,  (hat & 8u) != 0);
                g_prev_hat = hat;
                break;
            }
        }
    }
    g_event_count = 0;
}

void draw_pill() {
    ImGui::SetNextWindowPos(ImVec2(kPillX, kPillY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(kPillW, kPillH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav;
    if (ImGui::Begin("##OgdMenuPill", nullptr, flags)) {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 16.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.055f, 0.075f, 0.082f, 0.68f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.16f, 0.09f, 0.88f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.67f, 0.58f, 0.40f, 0.55f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.88f, 0.68f, 0.92f));
        if (ImGui::Button("Menu  [L3+R3]", ImVec2(kPillW, kPillH))) {
            g_open = true;
            g_just_opened = true;
            g_block_outside_close = true;
            load_settings_from_ini();
        }
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(2);
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

void draw_moving_progress_bar(float frac, bool running, float height, const char *overlay) {
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    ImVec4 fill_col = running ? ImVec4(0.72f, 0.48f, 0.14f, 0.94f)
                              : ImVec4(0.46f, 0.38f, 0.16f, 0.92f);
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, fill_col);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.16f, 0.13f, 0.10f, 0.88f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.91f, 0.76f, 1.0f));
    ImGui::ProgressBar(running ? frac : 1.0f, ImVec2(-1.0f, height), overlay);
    ImGui::PopStyleColor(3);

    if (running) {
        ImVec2 bmin = ImGui::GetItemRectMin();
        ImVec2 bmax = ImGui::GetItemRectMax();
        float bw = bmax.x - bmin.x - 4.0f;
        if (bw > 24.0f) {
            float pulse_w = fminf(72.0f, bw * 0.25f);
            float phase = fmodf((float)now_seconds() * 1.1f, 1.0f);
            float cx = bmin.x + 2.0f + phase * (bw + pulse_w) - pulse_w;
            float hx0 = fmaxf(bmin.x + 2.0f, cx);
            float hx1 = fminf(bmax.x - 2.0f, cx + pulse_w);
            if (hx1 > hx0) {
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(hx0, bmin.y + 1.0f), ImVec2(hx1, bmax.y - 1.0f),
                    IM_COL32(255, 224, 150, 72), 4.0f);
            }
        }
    }
}

static void game_to_fb_coords(int gx, int gy, float *out_x, float *out_y) {
    int gw = 0, gh = 0;
    if (ogd_android_get_game_size) {
        ogd_android_get_game_size(&gw, &gh);
    }
    if (gw <= 0 || gh <= 0 || g_fb_w <= 0 || g_fb_h <= 0 || (gw == g_fb_w && gh == g_fb_h)) {
        *out_x = (float)gx;
        *out_y = (float)gy;
        return;
    }
    float sx = (float)g_fb_w / (float)gw;
    float sy = (float)g_fb_h / (float)gh;
    float scale = (sx < sy) ? sx : sy;
    float vp_w = (float)gw * scale;
    float vp_h = (float)gh * scale;
    float vp_x = ((float)g_fb_w - vp_w) * 0.5f;
    float vp_y = ((float)g_fb_h - vp_h) * 0.5f;
    *out_x = vp_x + (float)gx * scale;
    *out_y = vp_y + (float)gy * scale;
}

static void surface_to_fb_coords(float sx, float sy, float *out_x, float *out_y) {
    int bw = ogd_get_buf_width ? ogd_get_buf_width() : g_fb_w;
    int bh = ogd_get_buf_height ? ogd_get_buf_height() : g_fb_h;
    *out_x = (bw > 0) ? (sx * (float)g_fb_w / (float)bw) : sx;
    *out_y = (bh > 0) ? (sy * (float)g_fb_h / (float)bh) : sy;
}

void draw_gold_cursor(float vx, float vy) {
    ImDrawList *fg = ImGui::GetForegroundDrawList();
    const ImVec2 outline[4] = {
        ImVec2(vx - 1.0f, vy - 1.0f),
        ImVec2(vx - 1.0f, vy + 28.0f),
        ImVec2(vx + 8.5f, vy + 21.0f),
        ImVec2(vx + 20.5f, vy + 20.5f),
    };
    const ImVec2 fill[4] = {
        ImVec2(vx, vy),
        ImVec2(vx, vy + 25.0f),
        ImVec2(vx + 8.0f, vy + 18.5f),
        ImVec2(vx + 18.0f, vy + 18.0f),
    };
    fg->AddConvexPolyFilled(outline, 4, IM_COL32(16, 12, 8, 235));
    fg->AddConvexPolyFilled(fill, 4, IM_COL32(246, 212, 120, 255));
}

void draw_touch_controls() {
    if (!ogd_touch_ctrl_render_state) return;
    OgdTouchRenderState st {};
    if (!ogd_touch_ctrl_render_state(&st) || !st.active) return;

    float alpha = st.opacity;
    if (alpha < 0.20f) alpha = 0.20f;
    if (alpha > 0.95f) alpha = 0.95f;

    OgdTouchLayout lay {};
    ogd_touch_compute_layout((float)g_fb_w, (float)g_fb_h, st.scale, &lay);
    ImDrawList *fg = ImGui::GetForegroundDrawList();

    auto rgba = [](int r, int g, int b, float a) -> ImU32 {
        int ia = (int)(a * 255.0f);
        if (ia < 0) ia = 0;
        if (ia > 255) ia = 255;
        return IM_COL32(r, g, b, ia);
    };

    ImU32 fill_idle   = rgba(18, 15, 12, alpha * 0.58f);
    ImU32 fill_active = rgba(196, 146, 56, alpha * 0.85f);
    ImU32 ring_idle   = rgba(182, 146, 86, alpha * 0.82f);
    ImU32 ring_active = rgba(246, 212, 120, alpha);
    ImU32 text_idle   = rgba(236, 224, 198, alpha * 0.95f);
    ImU32 text_active = rgba(24, 16, 8, alpha);

    /* Left virtual stick */
    bool stick_active = (fabsf(st.stick_nx) > 0.04f || fabsf(st.stick_ny) > 0.04f);
    ImVec2 sc(lay.stick_x, lay.stick_y);
    fg->AddCircleFilled(sc, lay.stick_r, fill_idle, 36);
    fg->AddCircle(sc, lay.stick_r, stick_active ? ring_active : ring_idle, 36, 2.2f);
    float max_off = lay.stick_r * 0.58f;
    ImVec2 kc(lay.stick_x + st.stick_nx * max_off, lay.stick_y + st.stick_ny * max_off);
    fg->AddCircleFilled(kc, lay.knob_r, stick_active ? fill_active : rgba(110, 92, 64, alpha * 0.72f), 28);
    fg->AddCircle(kc, lay.knob_r, stick_active ? ring_active : ring_idle, 28, 2.0f);

    /* Buttons */
    for (int i = 0; i < OGD_TB_COUNT; ++i) {
        const OgdTouchBtnSpec &b = lay.btns[i];
        bool pressed = (st.pressed_mask & (1u << i)) != 0u;
        ImVec2 bc(b.x, b.y);
        fg->AddCircleFilled(bc, b.r, pressed ? fill_active : fill_idle, 28);
        fg->AddCircle(bc, b.r, pressed ? ring_active : ring_idle, 28, 2.0f);
        if (b.label && b.label[0]) {
            ImVec2 ts = ImGui::CalcTextSize(b.label);
            fg->AddText(ImVec2(b.x - ts.x * 0.5f, b.y - ts.y * 0.5f),
                        pressed ? text_active : text_idle, b.label);
        }
    }
}

void draw_fps_pill() {
    char label[128];
    if (g_cfg.show_fps >= 2) {
        float ft_ms = (g_stats.fps > 0.1f) ? (1000.0f / g_stats.fps) : 0.0f;
        int bat_pct = -1, app_ram = 0, avail_ram = 0;
        float bat_temp = -1.0f, cpu_pct = 0.0f;
        if (ogd_get_system_telemetry) {
            ogd_get_system_telemetry(&bat_pct, &bat_temp, &app_ram, &avail_ram, &cpu_pct);
        }
        if (bat_pct >= 0 && bat_temp > 0.0f) {
            snprintf(label, sizeof(label),
                     "%.1f FPS | %.1f ms | %d%% %.1fC | RAM %dMB | CPU %.0f%%",
                     g_stats.fps, ft_ms, bat_pct, bat_temp, app_ram, cpu_pct);
        } else if (bat_pct >= 0) {
            snprintf(label, sizeof(label),
                     "%.1f FPS | %.1f ms | %d%% | RAM %dMB | CPU %.0f%%",
                     g_stats.fps, ft_ms, bat_pct, app_ram, cpu_pct);
        } else {
            snprintf(label, sizeof(label),
                     "%.1f FPS | %.1f ms | RAM %dMB | CPU %.0f%%",
                     g_stats.fps, ft_ms, app_ram, cpu_pct);
        }
    } else {
        snprintf(label, sizeof(label), "%.1f FPS", g_stats.fps);
    }
    float w = ImGui::CalcTextSize(label).x + 28.0f;
    if (w < 118.0f) w = 118.0f;
    float x = g_cfg.hide_corner_pills ? kPillX : (kPillX + kPillW + 12.0f);
    if (x + w > (float)g_fb_w - 16.0f) {
        w = (float)g_fb_w - x - 16.0f;
    }

    ImGui::SetNextWindowPos(ImVec2(x, kPillY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, kPillH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.07f, 0.06f, 0.68f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.58f, 0.42f, 0.18f, 0.72f));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                             ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##OgdFpsPill", nullptr, flags)) {
        ImGui::TextColored(ImVec4(0.96f, 0.86f, 0.56f, 1.0f), "%s", label);
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

void draw_precompile_pill() {
    if (!ogd_shader_precompile_status) return;
    if (!g_in_game && g_stats.draws < 80) return;

    int running = 0, fresh = 0;
    unsigned done = 0, total = 0, failed = 0;
    ogd_shader_precompile_status(&running, &done, &total, &failed, &fresh, nullptr, 0);
    if (!running || total == 0) return;

    float w = fminf(460.0f, (float)g_fb_w - (kPillX + kPillW + 32.0f));
    if (w < 240.0f) w = 240.0f;
    float x = ((float)g_fb_w - w) * 0.5f;
    float min_x = kPillX + kPillW + 14.0f;
    if (x < min_x) x = min_x;
    float h = 54.0f;

    ImGui::SetNextWindowPos(ImVec2(x, kPillY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 11.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.07f, 0.06f, 0.78f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.58f, 0.42f, 0.18f, 0.85f));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                             ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##OgdPrecompilePill", nullptr, flags)) {
        float frac = (float)done / (float)total;
        char label[96];
        snprintf(label, sizeof(label), "%s Shaders  %u / %u (%.0f%%)",
                 fresh ? "Recompiling" : "Compiling", done, total, frac * 100.0f);
        draw_moving_progress_bar(frac, true, 30.0f, label);
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

bool draw_update_pill() {
    bool open_url = false;
    float w = ImGui::CalcTextSize(g_update_label).x + 36.0f;
    if (w < 180.0f) w = 180.0f;
    if (w > 360.0f) w = 360.0f;
    g_update_pill_w = w;

    float x = (float)g_fb_w - w - kPillX;
    if (x < kPillX + kPillW + 16.0f) x = kPillX + kPillW + 16.0f;

    ImGui::SetNextWindowPos(ImVec2(x, kPillY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, kPillH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav;
    if (ImGui::Begin("##OgdUpdatePill", nullptr, flags)) {
        const bool has_update = (g_update_url[0] != '\0');
        ImGui::PushStyleColor(ImGuiCol_Button, has_update ? ImVec4(0.24f, 0.14f, 0.08f, 0.85f)
                                                          : ImVec4(0.08f, 0.07f, 0.06f, 0.56f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, has_update ? ImVec4(0.36f, 0.22f, 0.12f, 0.92f)
                                                                 : ImVec4(0.18f, 0.14f, 0.10f, 0.78f));
        ImGui::PushStyleColor(ImGuiCol_Text, has_update ? ImVec4(1.0f, 0.94f, 0.78f, 1.0f)
                                                        : ImVec4(0.92f, 0.84f, 0.64f, 0.88f));
        if (ImGui::Button(g_update_label, ImVec2(w, kPillH)) && has_update) {
            open_url = true;
        }
        ImGui::PopStyleColor(3);
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    return open_url;
}

void draw_section_heading(const char *text, bool top_pad = false) {
    if (top_pad) {
        ImGui::Spacing();
        ImGui::Separator();
    }
    ImGui::TextColored(ImVec4(0.90f, 0.79f, 0.54f, 1.0f), "%s", text);
}

void draw_display_graphics_section() {
    bool changed = false;
    float ctrl_w = fminf(520.0f, ImGui::GetContentRegionAvail().x * 0.60f);

    draw_section_heading("Quick Profiles");
    float half_w = fminf(280.0f, (ImGui::GetContentRegionAvail().x - 8.0f) * 0.5f);
    if (half_w < 140.0f) half_w = 140.0f;

    if (ImGui::Button("Low (30 FPS / Mali)", ImVec2(half_w, 38.0f))) {
        g_cfg.render_res = 2;
        g_cfg.upscaler = 1;
        g_cfg.scale_3d = 0;
        g_cfg.dynamic_res = 0;
        g_cfg.oled_mode = 0;
        g_cfg.af_mode = 0;
        g_cfg.cas_sharpness = 0.0f;
        g_cfg.edge_aa = 0;
        g_cfg.bloom_strength = 0.0f;
        g_cfg.shadow_2x = 0;
        g_cfg.fps_cap = 30;
        g_cfg.present_mode = 0;
        g_cfg.sw_bc_half_res = 1;
        write_options_txt_resolution(g_cfg.render_res);
        changed = true;
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button("Battery (40 FPS)", ImVec2(half_w, 38.0f))) {
        g_cfg.render_res = 2;
        g_cfg.upscaler = 1;
        g_cfg.scale_3d = 0;
        g_cfg.dynamic_res = 0;
        g_cfg.oled_mode = 0;
        g_cfg.af_mode = 0;
        g_cfg.cas_sharpness = 0.20f;
        g_cfg.edge_aa = 0;
        g_cfg.bloom_strength = 0.0f;
        g_cfg.shadow_2x = 0;
        g_cfg.fps_cap = 40;
        g_cfg.present_mode = 0;
        g_cfg.sw_bc_half_res = 0;
        write_options_txt_resolution(g_cfg.render_res);
        changed = true;
    }
    if (ImGui::Button("Balanced (60 FPS)", ImVec2(half_w, 38.0f))) {
        g_cfg.render_res = 0;
        g_cfg.upscaler = 0;
        g_cfg.scale_3d = 0;
        g_cfg.dynamic_res = 0;
        g_cfg.oled_mode = 1;
        g_cfg.af_mode = 1;
        g_cfg.cas_sharpness = 0.25f;
        g_cfg.edge_aa = 0;
        g_cfg.bloom_strength = 0.0f;
        g_cfg.shadow_2x = 0;
        g_cfg.fps_cap = 60;
        g_cfg.present_mode = 0;
        g_cfg.sw_bc_half_res = 0;
        write_options_txt_resolution(g_cfg.render_res);
        changed = true;
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button("Max (120 Hz)", ImVec2(half_w, 38.0f))) {
        g_cfg.render_res = 0;
        g_cfg.upscaler = 0;
        g_cfg.scale_3d = 0;
        g_cfg.dynamic_res = 0;
        g_cfg.oled_mode = 1;
        g_cfg.af_mode = 2;
        g_cfg.cas_sharpness = 0.35f;
        g_cfg.edge_aa = 0;
        g_cfg.bloom_strength = 0.0f;
        g_cfg.shadow_2x = 1;
        g_cfg.fps_cap = 0;
        g_cfg.present_mode = 0;
        g_cfg.sw_bc_half_res = 0;
        write_options_txt_resolution(g_cfg.render_res);
        changed = true;
    }

    draw_section_heading("Typography", true);
    static const char *const kFonts[] = {
        "Original (Grim Dawn)",
        "Alegreya Sans (Recommended)",
        "Atkinson Hyperlegible",
        "Inter",
        "Lexend"
    };
    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::Combo("UI Font", &g_cfg.ui_font, kFonts, 5)) {
        if (ogd_apply_ui_font) ogd_apply_ui_font(g_cfg.ui_font);
        changed = true;
    }
    ImGui::TextDisabled("Menu updates live; restart game to apply to all in-game text.");

    draw_section_heading("Upscaling & Image", true);
    int r0w, r0h, r1w, r1h, r2w, r2h;
    compute_target_res(0, g_fb_w, g_fb_h, &r0w, &r0h);
    compute_target_res(1, g_fb_w, g_fb_h, &r1w, &r1h);
    compute_target_res(2, g_fb_w, g_fb_h, &r2w, &r2h);
    char r0_lbl[48], r1_lbl[48], r2_lbl[48];
    snprintf(r0_lbl, sizeof(r0_lbl), "Native (%dx%d)", r0w, r0h);
    snprintf(r1_lbl, sizeof(r1_lbl), "83%% (%dx%d)", r1w, r1h);
    snprintf(r2_lbl, sizeof(r2_lbl), "67%% (%dx%d)", r2w, r2h);
    const char *kRenderRes[] = { r0_lbl, r1_lbl, r2_lbl };
    if (g_cfg.render_res < 0 || g_cfg.render_res > 2) g_cfg.render_res = 0;
    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::Combo("Render Resolution", &g_cfg.render_res, kRenderRes, 3)) {
        if (g_cfg.render_res > 0 && g_cfg.upscaler == 0) {
            g_cfg.upscaler = 1;
        } else if (g_cfg.render_res == 0) {
            g_cfg.upscaler = 0;
        }
        write_options_txt_resolution(g_cfg.render_res);
        changed = true;
    }
    if (g_boot_render_res >= 0 && g_cfg.render_res != g_boot_render_res) {
        ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.40f, 1.0f),
                           "Restart required to apply new render resolution.");
        if (ImGui::Button("Apply Resolution & Restart", ImVec2(ctrl_w, 36.0f))) {
            save_settings_to_ini();
            if (ogd_android_restart_game) ogd_android_restart_game();
        }
    }

    static const char *const kUpscalers[] = {
        "None (Native)",
        "SGSR v1 (Spatial)",
        "FSR 1.0 (EASU + RCAS)",
        "SGSR v2 (Temporal)"
    };
    if (g_cfg.upscaler < 0 || g_cfg.upscaler > 3) g_cfg.upscaler = 0;
    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::Combo("Upscaler", &g_cfg.upscaler, kUpscalers, 4)) changed = true;
    ImGui::TextDisabled("Pairs automatically when Render Resolution is below Native.");

    static const char *const kOled[] = {
        "Off (Original Gamma)",
        "OLED Rich (Deband + Deep Blacks)",
        "Filmic ACES (High Contrast)",
        "Gothic Contrast (Cool Shadows)",
        "Warm Torchlight (Golden Fire)",
        "Vibrant ARPG (Punchy Loot & Spells)",
        "Grimdark Noir (Desaturated)"
    };
    if (g_cfg.oled_mode < 0 || g_cfg.oled_mode > 6) g_cfg.oled_mode = 1;
    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::Combo("OLED Grading", &g_cfg.oled_mode, kOled, 7)) changed = true;

    static const char *const kColorblind[] = {
        "Off",
        "Protanopia (Red-Weak)",
        "Deuteranopia (Green-Weak)",
        "Tritanopia (Blue-Weak)"
    };
    if (g_cfg.colorblind_mode < 0 || g_cfg.colorblind_mode > 3) g_cfg.colorblind_mode = 0;
    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::Combo("Colorblind Filter", &g_cfg.colorblind_mode, kColorblind, 4)) changed = true;

    static const char *const kAfModes[] = {
        "Game Default",
        "8x Forced",
        "16x Forced"
    };
    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::Combo("Anisotropic Filtering", &g_cfg.af_mode, kAfModes, 3)) changed = true;

    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::SliderFloat("RCAS Sharpening", &g_cfg.cas_sharpness, 0.0f, 1.0f, "%.2f")) changed = true;

    bool eaa = g_cfg.edge_aa != 0;
    if (ImGui::Checkbox("Pre-UI Subpixel Edge AA", &eaa)) {
        g_cfg.edge_aa = eaa ? 1 : 0;
        changed = true;
    }

    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::SliderFloat("Emissive Bloom", &g_cfg.bloom_strength, 0.0f, 1.0f, "%.2f")) changed = true;

    bool s2x = g_cfg.shadow_2x != 0;
    if (ImGui::Checkbox("2x Shadow Map Resolution (Next Launch)", &s2x)) {
        g_cfg.shadow_2x = s2x ? 1 : 0;
        changed = true;
    }

    if (changed) save_settings_to_ini();
}

void draw_driver_tab();

void draw_performance_driver_section() {
    bool changed = false;
    float ctrl_w = fminf(520.0f, ImGui::GetContentRegionAvail().x * 0.60f);

    draw_section_heading("Frame Pacing & Overlay");
    static const int kCaps[] = {0, 30, 40, 60, 90, 120};
    static const char *const kCapLabels[] = {"Uncapped (Display Max)", "30 FPS", "40 FPS", "60 FPS", "90 FPS", "120 FPS"};
    int cap_idx = 0;
    for (int i = 0; i < 6; ++i) {
        if (g_cfg.fps_cap == kCaps[i]) { cap_idx = i; break; }
    }
    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::Combo("FPS Cap", &cap_idx, kCapLabels, 6)) {
        g_cfg.fps_cap = kCaps[cap_idx];
        changed = true;
    }

    static const char *const kPresentModes[] = {
        "FIFO (Standard VSync)",
        "Mailbox (Low Latency)"
    };
    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::Combo("Present Mode", &g_cfg.present_mode, kPresentModes, 2)) changed = true;

    static const char *const kPerfModes[] = {
        "Off",
        "FPS Only",
        "Full Telemetry (FPS, ms, Bat, Temp, RAM, CPU)"
    };
    if (g_cfg.show_fps < 0 || g_cfg.show_fps > 2) g_cfg.show_fps = 0;
    ImGui::SetNextItemWidth(ctrl_w);
    if (ImGui::Combo("Performance Overlay", &g_cfg.show_fps, kPerfModes, 3)) changed = true;

    bool hide_pills = g_cfg.hide_corner_pills != 0;
    if (ImGui::Checkbox("Hide Top-Corner Menu Pill (Use L3+R3)", &hide_pills)) {
        g_cfg.hide_corner_pills = hide_pills ? 1 : 0;
        changed = true;
    }

    draw_section_heading("Texture Compatibility", true);
    bool sw_bc = g_cfg.force_sw_bc != 0;
    if (ImGui::Checkbox("Force Software BC1-BC5 Decode (Mali Test)", &sw_bc)) {
        g_cfg.force_sw_bc = sw_bc ? 1 : 0;
        changed = true;
    }
    bool sw_half = g_cfg.sw_bc_half_res != 0;
    if (ImGui::Checkbox("Half-Res Software BC Textures (4x Less RAM)", &sw_half)) {
        g_cfg.sw_bc_half_res = sw_half ? 1 : 0;
        changed = true;
    }
    ImGui::TextDisabled("Software BCn fallback engages automatically when hardware BC is absent.");

    if (changed) save_settings_to_ini();

    draw_section_heading("Vulkan Driver & Shaders", true);
    draw_driver_tab();
}

void draw_camera_input_tab() {
    bool changed = false;
    static const char *const kCamModes[] = {
        "Off (Raw Engine Camera)",
        "Standard (Smooth Dash & Movement)",
        "Extra Smooth (Softer Damping)"
    };
    ImGui::SetNextItemWidth(520.0f);
    if (ImGui::Combo("Camera & Dash Smoothing", &g_cfg.camera_smooth, kCamModes, 3)) changed = true;
    if (changed) save_settings_to_ini();

    ImGui::Spacing();
    bool vm = ogd_vmouse_get ? (ogd_vmouse_get(nullptr, nullptr) != 0) : false;
    if (ImGui::Checkbox("Virtual Mouse Mode", &vm)) {
        if (ogd_vmouse_set) ogd_vmouse_set(vm ? 1 : 0);
    }
    static const char *const kVmouseTriggers[] = {
        "R3 Tap (Default)",
        "Select + R3 (Frees R3 for Skill Bar)",
        "Off (Menu Only - Frees R3)"
    };
    ImGui::SetNextItemWidth(520.0f);
    if (ImGui::Combo("Virtual Mouse Shortcut", &g_cfg.vmouse_trigger, kVmouseTriggers, 3)) {
        save_settings_to_ini();
    }
    bool overlay_cursor = g_cfg.always_show_cursor != 0;
    if (ImGui::Checkbox("Overlay Cursor (Fixes Steam Disappearing Cursor)", &overlay_cursor)) {
        g_cfg.always_show_cursor = overlay_cursor ? 1 : 0;
        save_settings_to_ini();
    }

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.36f, 1.0f), "On-Screen Touch Controls");
    static const char *const kTouchModes[] = {
        "Off",
        "Auto (Hide When Gamepad Used)",
        "Always On"
    };
    bool touch_changed = false;
    ImGui::SetNextItemWidth(520.0f);
    if (ImGui::Combo("Touch Controls Mode", &g_cfg.touch_controls, kTouchModes, 3)) touch_changed = true;
    if (g_cfg.touch_controls != 0) {
        ImGui::SetNextItemWidth(420.0f);
        if (ImGui::SliderFloat("Touch Controls Opacity", &g_cfg.touch_opacity, 0.20f, 0.95f, "%.2f")) touch_changed = true;
        ImGui::SetNextItemWidth(420.0f);
        if (ImGui::SliderFloat("Touch Controls Size", &g_cfg.touch_scale, 0.75f, 1.40f, "%.2fx")) touch_changed = true;
    }
    if (touch_changed) save_settings_to_ini();

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.36f, 1.0f), "Controller Rumble / Haptics");
    static const char *const kRumbleModes[] = {
        "Off",
        "Hits Only (Incoming & Outgoing)",
        "Combat & Actions (Recommended)"
    };
    bool rumble_changed = false;
    ImGui::SetNextItemWidth(520.0f);
    if (ImGui::Combo("Rumble Mode", &g_cfg.rumble_mode, kRumbleModes, 3)) {
        if (ogd_rumble_set_mode) ogd_rumble_set_mode(g_cfg.rumble_mode);
        rumble_changed = true;
    }
    static const char *const kRumbleStrengths[] = {"Low (45%)", "Medium (75%)", "High (100%)"};
    ImGui::SetNextItemWidth(340.0f);
    if (ImGui::Combo("Rumble Strength", &g_cfg.rumble_strength, kRumbleStrengths, 3)) {
        if (ogd_rumble_set_strength) ogd_rumble_set_strength(g_cfg.rumble_strength);
        rumble_changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Test Rumble", ImVec2(168.0f, 0.0f))) {
        if (ogd_rumble_test) ogd_rumble_test();
    }
    if (rumble_changed) save_settings_to_ini();

    if (ImGui::Button("Type Text (Open Android Keyboard)", ImVec2(420.0f, 38.0f))) {
        g_open = false;
        if (ogd_request_text_input) ogd_request_text_input();
    }

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.36f, 1.0f), "Controller Shortcuts");
    ImGui::BulletText("L3 + R3          : Toggle This Menu");
    const char *vm_hint = (g_cfg.vmouse_trigger == 1) ? "Select + R3"
                        : (g_cfg.vmouse_trigger == 2) ? "Menu Only"
                                                      : "R3 (Right Stick)";
    ImGui::BulletText("%-16s : Toggle Virtual Mouse Cursor", vm_hint);
    ImGui::BulletText("Left Stick       : Move / Navigate Menus");
    ImGui::BulletText("D-Pad / Face     : Skills, Inventory & Dialogue");
}

void draw_audio_tab() {
    bool audio_changed = false;
    bool save_needed = false;

    static const char *const kSoundProfiles[] = {
        "Original (Flat)",
        "Handheld Speakers (Odin 3)",
        "Headphones / IEM (Wide Spatial)",
        "Night Mode (Low-Volume Clarity)"
    };
    ImGui::SetNextItemWidth(520.0f);
    if (ImGui::Combo("Sound Profile", &g_cfg.sound_profile, kSoundProfiles, 4)) {
        audio_changed = true;
        save_needed = true;
    }

    ImGui::SetNextItemWidth(380.0f);
    if (ImGui::SliderFloat("NPC Dialogue Boost", &g_cfg.dialogue_boost, 1.0f, 3.5f, "%.2fx")) {
        audio_changed = true;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) save_needed = true;

    float duck_pct = g_cfg.duck_floor * 100.0f;
    ImGui::SetNextItemWidth(380.0f);
    if (ImGui::SliderFloat("Ambient Ducking During Dialogue", &duck_pct, 15.0f, 100.0f, "%.0f%%")) {
        g_cfg.duck_floor = duck_pct * 0.01f;
        audio_changed = true;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) save_needed = true;

    ImGui::SetNextItemWidth(380.0f);
    if (ImGui::SliderFloat("3D Environmental Rolloff", &g_cfg.rolloff_scale, 0.25f, 2.00f, "%.2fx")) {
        audio_changed = true;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) save_needed = true;

    ImGui::Spacing();
    if (ImGui::Button("Reset Audio Defaults")) {
        g_cfg.sound_profile = 1;
        g_cfg.dialogue_boost = 2.4f;
        g_cfg.duck_floor = 0.30f;
        g_cfg.rolloff_scale = 1.0f;
        audio_changed = true;
        save_needed = true;
    }
    if (audio_changed) apply_audio_knobs();
    if (save_needed) save_settings_to_ini();
}

struct UiDriverItem {
    char id[128];
    char name[160];
    bool selected;
};

void draw_driver_tab() {
    static UiDriverItem s_drivers[16];
    static int s_driver_count = 0;
    static bool s_list_loaded = false;
    static char s_dl_status[256] = "";
    static double s_last_poll = 0.0;
    static bool s_was_installed = false;

    auto refresh_list = [&]() {
        s_driver_count = 0;
        if (!ogd_android_get_driver_list) return;
        char raw[2048];
        raw[0] = '\0';
        ogd_android_get_driver_list(raw, sizeof(raw));
        char *save = nullptr;
        for (char *line = strtok_r(raw, "\n", &save);
             line && s_driver_count < 16;
             line = strtok_r(nullptr, "\n", &save)) {
            char *p1 = strchr(line, '|');
            if (!p1) continue;
            *p1 = '\0';
            char *p2 = strchr(p1 + 1, '|');
            if (!p2) continue;
            *p2 = '\0';
            UiDriverItem &it = s_drivers[s_driver_count++];
            snprintf(it.id, sizeof(it.id), "%s", line);
            snprintf(it.name, sizeof(it.name), "%s", p1 + 1);
            it.selected = (atoi(p2 + 1) != 0);
        }
        s_list_loaded = true;
    };

    double now = now_seconds();
    if (!s_list_loaded) {
        refresh_list();
    }
    if (ogd_android_get_driver_download_status && (now - s_last_poll) >= 0.20) {
        s_last_poll = now;
        ogd_android_get_driver_download_status(s_dl_status, sizeof(s_dl_status));
        bool is_installed = (strncmp(s_dl_status, "Installed", 9) == 0);
        if (is_installed && !s_was_installed) {
            refresh_list();
        }
        s_was_installed = is_installed;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 7.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));

    const char *vk_lbl = ogd_vk_driver_label ? ogd_vk_driver_label() : "System Default";
    const char *vk_rep = ogd_vk_driver_reported ? ogd_vk_driver_reported() : "";
    ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.36f, 1.0f), "Active Vulkan Driver: %s", vk_lbl);
    if (vk_rep && vk_rep[0]) {
        char flat_info[256];
        size_t o = 0;
        bool prev_sp = true;
        for (size_t i = 0; vk_rep[i] && o + 1 < sizeof(flat_info); ++i) {
            char c = vk_rep[i];
            if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
                if (!prev_sp) {
                    flat_info[o++] = ' ';
                    prev_sp = true;
                }
            } else {
                flat_info[o++] = c;
                prev_sp = false;
            }
        }
        while (o > 0 && flat_info[o - 1] == ' ') --o;
        flat_info[o] = '\0';
        ImGui::TextWrapped("Driver Info: %s", flat_info);
    }

    ImGui::Separator();
    const char *selected_name = "";
    for (int i = 0; i < s_driver_count; ++i) {
        if (s_drivers[i].selected) {
            selected_name = s_drivers[i].name;
            break;
        }
    }
    float drv_w = fminf(500.0f, ImGui::GetContentRegionAvail().x * 0.58f);
    ImGui::SetNextItemWidth(drv_w);
    if (ImGui::BeginCombo("Vulkan Driver (Restart)", selected_name[0] ? selected_name : "System Default")) {
        for (int i = 0; i < s_driver_count; ++i) {
            char label[200];
            snprintf(label, sizeof(label), "%s##drv_%d", s_drivers[i].name, i);
            if (ImGui::Selectable(label, s_drivers[i].selected)) {
                if (ogd_android_select_driver) {
                    ogd_android_select_driver(s_drivers[i].id);
                    refresh_list();
                }
            }
            if (s_drivers[i].selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    bool pending_change = false;
    if (selected_name[0]) {
        if (strcmp(s_drivers[0].id, "system") == 0 && s_drivers[0].selected) {
            pending_change = (strncmp(vk_lbl, "System Default", 14) != 0);
        } else {
            pending_change = (strcmp(selected_name, vk_lbl) != 0);
        }
    }
    if (pending_change) {
        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.30f, 1.0f),
                           "Pending change: tap Apply & Restart Game to switch Vulkan driver.");
    }

    float half_btn = (ImGui::GetContentRegionAvail().x - 12.0f) * 0.5f;
    if (half_btn > 340.0f) half_btn = 340.0f;
    if (ImGui::Button("Download Latest Turnip", ImVec2(half_btn, 42.0f))) {
        s_was_installed = false;
        if (ogd_android_download_latest_turnip) {
            ogd_android_download_latest_turnip();
            if (ogd_android_get_driver_download_status) {
                ogd_android_get_driver_download_status(s_dl_status, sizeof(s_dl_status));
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Apply & Restart Game", ImVec2(half_btn, 42.0f))) {
        save_settings_to_ini();
        if (ogd_shader_precompile_flush_sync) ogd_shader_precompile_flush_sync();
        g_open = false;
        if (ogd_android_restart_game) ogd_android_restart_game();
    }
    if (ImGui::Button("Import .zip (Setup)", ImVec2(half_btn, 42.0f))) {
        g_open = false;
        if (ogd_android_open_setup) ogd_android_open_setup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh Driver List", ImVec2(half_btn, 42.0f))) {
        refresh_list();
    }

    if (s_dl_status[0]) {
        ImVec4 col(0.92f, 0.74f, 0.36f, 1.0f);
        if (strncmp(s_dl_status, "Installed", 9) == 0) {
            col = ImVec4(0.42f, 0.90f, 0.48f, 1.0f);
        } else if (strstr(s_dl_status, "failed") != nullptr) {
            col = ImVec4(0.95f, 0.38f, 0.35f, 1.0f);
        }
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::TextWrapped("%s", s_dl_status);
        ImGui::PopStyleColor();
    }

    ImGui::Separator();
    bool safe_vk = (g_cfg.safe_vulkan != 0);
    if (ImGui::Checkbox("Safe Vulkan Mode (No Pipeline Cache - Restart)", &safe_vk)) {
        g_cfg.safe_vulkan = safe_vk ? 1 : 0;
        save_settings_to_ini();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Uncheck for better Mali/stock-driver FPS if stable, then tap Apply & Restart Game.");
    ImGui::PopStyleColor();

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.36f, 1.0f), "Shader Cache & Precompilation");
    {
        unsigned active_pipes = 0, recipes = 0, shaders = 0;
        size_t cache_bytes = 0;
        if (ogd_shader_cache_stats) {
            ogd_shader_cache_stats(&active_pipes, &recipes, &shaders, &cache_bytes);
        }
        ImGui::TextWrapped("Pipelines: %u  |  Recipes: %u (%u shaders)  |  Cache: %zu KB",
                           active_pipes, recipes, shaders, (cache_bytes + 1023) / 1024);

        bool precompile_boot = (g_cfg.precompile_shaders != 0);
        if (ImGui::Checkbox("Precompile Shaders on Startup (per-driver Vulkan cache)", &precompile_boot)) {
            g_cfg.precompile_shaders = precompile_boot ? 1 : 0;
            save_settings_to_ini();
        }

        int pc_running = 0, pc_fresh = 0;
        unsigned pc_done = 0, pc_total = 0, pc_failed = 0;
        char pc_status[192] = "";
        if (ogd_shader_precompile_status) {
            ogd_shader_precompile_status(&pc_running, &pc_done, &pc_total, &pc_failed, &pc_fresh,
                                         pc_status, sizeof(pc_status));
        }

        ImGui::BeginDisabled(pc_running != 0);
        if (ImGui::Button("Precompile Shaders", ImVec2(270.0f, 42.0f))) {
            if (ogd_shader_precompile_start) ogd_shader_precompile_start(1);
        }
        ImGui::EndDisabled();

        if (pc_running != 0 || pc_total > 0) {
            float frac = (pc_total > 0) ? ((float)pc_done / (float)pc_total) : 0.0f;
            char overlay[224];
            if (pc_running) {
                snprintf(overlay, sizeof(overlay), "%s: %u / %u (%.0f%%)",
                         pc_fresh ? "Recompiling" : "Compiling", pc_done, pc_total, frac * 100.0f);
            } else if (pc_status[0]) {
                snprintf(overlay, sizeof(overlay), "%s", pc_status);
            } else {
                snprintf(overlay, sizeof(overlay), "Ready: %u / %u (100%%)", pc_done, pc_total);
            }
            draw_moving_progress_bar(frac, pc_running != 0, 28.0f, overlay);
        } else if (pc_status[0]) {
            ImVec4 st_col(0.92f, 0.74f, 0.36f, 1.0f);
            if (strstr(pc_status, "Failed") != nullptr || strstr(pc_status, "Out of memory") != nullptr) {
                st_col = ImVec4(0.95f, 0.38f, 0.35f, 1.0f);
            }
            ImGui::PushStyleColor(ImGuiCol_Text, st_col);
            ImGui::TextWrapped("%s", pc_status);
            ImGui::PopStyleColor();
        }
    }
    ImGui::PopStyleVar(2);
}

void draw_system_dlc_tab() {
    ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.36f, 1.0f), "Renderer Telemetry");
    ImGui::Text("GPU: %s", g_stats.gpu_name);
    float ms = (g_stats.fps > 0.1f) ? (1000.0f / g_stats.fps) : 0.0f;
    ImGui::Text("Frame Rate: %.1f FPS (%.2f ms)   |   Draws/Frame: %d", g_stats.fps, ms, g_stats.draws);
    ImGui::Text("Textures: %s   |   Swapchain: %s",
                g_stats.hw_bc ? "Hardware BC1-BC7" : "Software RGBA8 Fallback",
                g_stats.present_mode == 1 ? "Mailbox" : "FIFO (VSync)");
    {
        const char *vk_lbl = ogd_vk_driver_label ? ogd_vk_driver_label() : "System Default";
        const char *vk_rep = ogd_vk_driver_reported ? ogd_vk_driver_reported() : "";
        ImGui::Text("Vulkan Driver: %s", vk_lbl);
        if (vk_rep && vk_rep[0]) {
            ImGui::TextWrapped("Driver Info: %s", vk_rep);
        }
    }

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.36f, 1.0f), "Installed Data & Expansions (Steam / GOG)");
    auto status_row = [](const char *label, const char *rel) {
        bool ok = file_exists(rel);
        ImGui::TextColored(ok ? ImVec4(0.42f, 0.90f, 0.48f, 1.0f) : ImVec4(0.65f, 0.60f, 0.55f, 1.0f),
                           "%s  %s", ok ? "[OK]" : "[--]", label);
    };
    status_row("Grim Dawn Base Game (database/database.arz)", "database/database.arz");
    {
        bool sm0 = file_exists("mods/survivalmode/database/SurvivalMode.arz") ||
                   file_exists("mods/survivalmode/database/survivalmode.arz");
        bool sm1 = file_exists("survivalmode1/database/SurvivalMode1.arz") ||
                   file_exists("survivalmode1/database/survivalmode1.arz");
        bool sm2 = file_exists("survivalmode2/database/SurvivalMode2.arz") ||
                   file_exists("survivalmode2/database/survivalmode2.arz");
        bool sm3 = file_exists("survivalmode3/database/SurvivalMode3.arz") ||
                   file_exists("survivalmode3/database/survivalmode3.arz");
        bool ok = sm0 || sm1 || sm2 || sm3;
        if (ok) {
            char detail[64] = {0};
            auto add_tier = [&](const char *t) {
                if (detail[0]) strncat(detail, " + ", sizeof(detail) - strlen(detail) - 1);
                strncat(detail, t, sizeof(detail) - strlen(detail) - 1);
            };
            if (sm0) add_tier("Base");
            if (sm1) add_tier("AoM");
            if (sm2) add_tier("FG");
            if (sm3) add_tier("FoA");
            ImGui::TextColored(ImVec4(0.42f, 0.90f, 0.48f, 1.0f),
                               "[OK]  Crucible DLC (%s)", detail);
        } else {
            ImGui::TextColored(ImVec4(0.65f, 0.60f, 0.55f, 1.0f),
                               "[--]  Crucible DLC (survivalmode)");
        }
    }
    status_row("Ashes of Malmouth (gdx1)", "gdx1/database/GDX1.arz");
    status_row("Forgotten Gods (gdx2)", "gdx2/database/GDX2.arz");
    status_row("Fangs of Asterkarn (gdx3)", "gdx3/database/GDX3.arz");

    ImGui::Spacing();
    if (ImGui::Button("Manage / Install Files (Steam & GOG)", ImVec2(390.0f, 48.0f))) {
        g_open = false;
        if (ogd_android_open_setup) ogd_android_open_setup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Crash / Diagnostic Report", ImVec2(280.0f, 48.0f))) {
        g_open = false;
        if (ogd_android_open_crash_report) ogd_android_open_crash_report();
    }
    ImGui::SameLine();
    if (ImGui::Button("Save scaling.ini", ImVec2(200.0f, 48.0f))) {
        save_settings_to_ini();
    }
}

void draw_menu_overlay() {
    ImGuiIO &io = ImGui::GetIO();
    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2((float)g_fb_w, (float)g_fb_h), IM_COL32(6, 9, 11, 145));

    float drawer_w = fminf(1240.0f, (float)g_fb_w * 0.72f);
    float sidebar_w = fminf(310.0f, drawer_w * 0.27f);
    if (sidebar_w < 220.0f) sidebar_w = 220.0f;

    if (g_pending_tab >= 0 && g_pending_tab < 5) {
        g_active_tab = g_pending_tab;
        g_pending_tab = -1;
    }

    bool focus_initial = g_just_opened;
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(drawer_w, (float)g_fb_h), ImGuiCond_Always);
    if (g_just_opened) {
        ImGui::SetNextWindowFocus();
        g_just_opened = false;
    }

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    if (ImGui::Begin("##OgdDrawer", nullptr, flags)) {
        static const char *const kTabNames[5] = {
            "Display & Graphics",
            "Performance & Driver",
            "Controls & Camera",
            "Audio",
            "System & DLC"
        };

        /* Left sidebar */
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 22.0f));
        ImGui::BeginChild("##DrawerSide", ImVec2(sidebar_w, (float)g_fb_h),
                          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened);
        {
            ImGui::TextColored(ImVec4(0.98f, 0.90f, 0.71f, 1.0f), "OPEN GRIM DAWN");
            const char *vk_lbl = ogd_vk_driver_label ? ogd_vk_driver_label() : "Vulkan";
            const char *vk_short = strstr(vk_lbl, "Turnip") ? "Turnip"
                                 : strstr(vk_lbl, "RADV")   ? "RADV"
                                 : strstr(vk_lbl, "System") ? "System Vulkan"
                                                            : vk_lbl;
            ImGui::TextDisabled("%.0f FPS  |  %.16s", g_stats.fps, vk_short);
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            for (int i = 0; i < 5; ++i) {
                bool active = (g_active_tab == i);
                ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
                ImGui::PushStyleColor(ImGuiCol_Button,
                    active ? ImVec4(0.24f, 0.17f, 0.08f, 0.95f) : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                    active ? ImVec4(0.32f, 0.22f, 0.10f, 0.98f) : ImVec4(0.14f, 0.17f, 0.18f, 0.78f));
                ImGui::PushStyleColor(ImGuiCol_Border,
                    active ? ImVec4(0.84f, 0.74f, 0.48f, 0.92f) : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleColor(ImGuiCol_Text,
                    active ? ImVec4(1.00f, 0.94f, 0.78f, 1.00f) : ImVec4(0.82f, 0.79f, 0.72f, 0.92f));
                if (focus_initial && active) {
                    ImGui::SetKeyboardFocusHere();
                }
                if (ImGui::Button(kTabNames[i], ImVec2(-1.0f, 48.0f))) {
                    g_active_tab = i;
                }
                if (active) {
                    ImGui::SetItemDefaultFocus();
                }
                ImGui::PopStyleColor(4);
                ImGui::PopStyleVar();
            }

            /* Pinned footer actions inside sidebar */
            float rem_h = ImGui::GetContentRegionAvail().y;
            if (rem_h > 118.0f) {
                ImGui::Dummy(ImVec2(0.0f, rem_h - 118.0f));
            }
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.28f, 0.19f, 0.09f, 0.96f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.86f, 0.74f, 0.48f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.00f, 0.93f, 0.74f, 1.00f));
            if (ImGui::Button("Resume Game", ImVec2(-1.0f, 46.0f))) {
                g_open = false;
            }
            ImGui::PopStyleColor(3);
            if (ImGui::Button("Launcher & Setup", ImVec2(-1.0f, 42.0f))) {
                g_open = false;
                if (ogd_android_open_setup) ogd_android_open_setup();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();

        /* Vertical hairline divider */
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddLine(ImVec2(sidebar_w, 0.0f), ImVec2(sidebar_w, (float)g_fb_h),
                    IM_COL32(170, 147, 101, 78), 1.0f);
        dl->AddLine(ImVec2(drawer_w - 1.0f, 0.0f), ImVec2(drawer_w - 1.0f, (float)g_fb_h),
                    IM_COL32(170, 147, 101, 140), 1.5f);

        /* Right content sheet */
        ImGui::SameLine(0.0f, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 22.0f));
        ImGui::BeginChild("##DrawerSheet", ImVec2(drawer_w - sidebar_w - 2.0f, (float)g_fb_h),
                          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        {
            ImGui::TextColored(ImVec4(0.95f, 0.87f, 0.67f, 1.0f), "%s", kTabNames[g_active_tab]);
            if (now_seconds() < g_saved_flash_until) {
                ImGui::SameLine(ImGui::GetContentRegionAvail().x - 160.0f);
                ImGui::TextColored(ImVec4(0.42f, 0.90f, 0.48f, 1.0f), "Saved scaling.ini");
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::BeginChild("##DrawerBody", ImVec2(0.0f, -40.0f), ImGuiChildFlags_NavFlattened);
            switch (g_active_tab) {
                case 0: draw_display_graphics_section(); break;
                case 1: draw_performance_driver_section(); break;
                case 2: draw_camera_input_tab(); break;
                case 3: draw_audio_tab(); break;
                case 4: draw_system_dlc_tab(); break;
            }
            ImGui::EndChild();

            ImGui::Separator();
            ImGui::TextDisabled("A: Select   ·   B / Start: Close   ·   L1 / R1: Section   ·   Tap outside to close");
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }
    ImGui::End();
    ImGui::PopStyleVar();

    bool any_popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    if (!g_block_outside_close && !any_popup && !g_popup_was_open &&
        ImGui::IsMouseClicked(0) && io.MousePos.x > drawer_w) {
        g_open = false;
    }
    g_block_outside_close = false;
    g_popup_was_open = any_popup;

    float vx = 0.0f, vy = 0.0f;
    if (ogd_vmouse_get && ogd_vmouse_get(&vx, &vy)) {
        float cx = vx, cy = vy;
        surface_to_fb_coords(vx, vy, &cx, &cy);
        draw_gold_cursor(cx, cy);
    }
}

}  // namespace

extern "C" {

void ogd_imgui_init(int width, int height) {
    pthread_mutex_lock(&g_lock);
    if (width > 0) g_fb_w = width;
    if (height > 0) g_fb_h = height;
    if (!g_ctx) {
        IMGUI_CHECKVERSION();
        g_ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(g_ctx);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.DisplaySize = ImVec2((float)g_fb_w, (float)g_fb_h);

        ImFontConfig fcfg;
        fcfg.SizePixels = 31.0f;
        fcfg.OversampleH = 1;
        fcfg.OversampleV = 1;
        g_fonts[0] = io.Fonts->AddFontDefault(&fcfg);

        static const char *const kFontFiles[5] = {
            nullptr,
            "ogd_fonts/alegreya_sans.ttf",
            "ogd_fonts/atkinson_hyperlegible.ttf",
            "ogd_fonts/inter.ttf",
            "ogd_fonts/lexend.ttf",
        };
        for (int i = 1; i <= 4; ++i) {
            char fpath[512];
            build_data_file_path(kFontFiles[i], fpath, sizeof(fpath));
            struct stat st {};
            if (stat(fpath, &st) == 0 && st.st_size > 0) {
                ImFontConfig tcfg;
                tcfg.OversampleH = 2;
                tcfg.OversampleV = 1;
                g_fonts[i] = io.Fonts->AddFontFromFileTTF(fpath, 31.0f, &tcfg);
            }
            if (!g_fonts[i]) g_fonts[i] = g_fonts[0];
        }
        io.Fonts->Build();

        apply_grimdawn_theme();
        load_settings_from_ini();
        apply_audio_knobs();
        g_last_time_s = now_seconds();
    }
    pthread_mutex_unlock(&g_lock);
}

void ogd_imgui_resize(int width, int height) {
    pthread_mutex_lock(&g_lock);
    if (width > 0) g_fb_w = width;
    if (height > 0) g_fb_h = height;
    pthread_mutex_unlock(&g_lock);
}

void ogd_imgui_shutdown(void) {
    pthread_mutex_lock(&g_lock);
    if (g_ctx) {
        ImGui::SetCurrentContext(g_ctx);
        ImGui::DestroyContext(g_ctx);
        g_ctx = nullptr;
    }
    g_font_tex_id = 0;
    pthread_mutex_unlock(&g_lock);
}

void ogd_imgui_toggle(void) {
    pthread_mutex_lock(&g_lock);
    g_open = !g_open;
    g_pill_tracking = false;
    g_update_pill_tracking = false;
    g_prev_hat = 0;
    if (g_open) {
        g_just_opened = true;
        load_settings_from_ini();
    }
    pthread_mutex_unlock(&g_lock);
}

void ogd_imgui_set_open(int open) {
    pthread_mutex_lock(&g_lock);
    g_open = (open != 0);
    g_pill_tracking = false;
    g_update_pill_tracking = false;
    g_prev_hat = 0;
    if (g_open) {
        g_just_opened = true;
        load_settings_from_ini();
    }
    pthread_mutex_unlock(&g_lock);
}

void ogd_imgui_set_in_game(int in_game) {
    pthread_mutex_lock(&g_lock);
    g_in_game = (in_game != 0);
    if (g_in_game) g_update_pill_tracking = false;
    pthread_mutex_unlock(&g_lock);
}

void ogd_imgui_set_update_status(const char *label, const char *url) {
    pthread_mutex_lock(&g_lock);
    snprintf(g_update_label, sizeof(g_update_label), "%s", label ? label : "");
    snprintf(g_update_url, sizeof(g_update_url), "%s", url ? url : "");
    pthread_mutex_unlock(&g_lock);
}

int ogd_imgui_is_open(void) {
    pthread_mutex_lock(&g_lock);
    int r = g_open ? 1 : 0;
    pthread_mutex_unlock(&g_lock);
    return r;
}

int ogd_imgui_on_touch(int action, int x, int y, int view_w, int view_h) {
    pthread_mutex_lock(&g_lock);
    float sx = (view_w > 0) ? ((float)x * (float)g_fb_w / (float)view_w) : (float)x;
    float sy = (view_h > 0) ? ((float)y * (float)g_fb_h / (float)view_h) : (float)y;

    if (!g_open) {
        if (g_cfg.hide_corner_pills) {
            g_pill_tracking = false;
            g_update_pill_tracking = false;
            pthread_mutex_unlock(&g_lock);
            return 0;
        }
        bool in_pill = (sx >= kPillX - 10.0f && sx <= kPillX + kPillW + 14.0f &&
                        sy >= kPillY - 10.0f && sy <= kPillY + kPillH + 14.0f);
        if (action == AMOTION_EVENT_ACTION_DOWN && in_pill) {
            g_pill_tracking = true;
            pthread_mutex_unlock(&g_lock);
            return 1;
        }
        if (g_pill_tracking) {
            if (action == AMOTION_EVENT_ACTION_UP) {
                g_pill_tracking = false;
                if (in_pill) {
                    g_open = true;
                    g_just_opened = true;
                    g_prev_hat = 0;
                    load_settings_from_ini();
                }
            } else if (action == AMOTION_EVENT_ACTION_CANCEL) {
                g_pill_tracking = false;
            }
            pthread_mutex_unlock(&g_lock);
            return 1;
        }
        if (!g_in_game && g_update_url[0] != '\0') {
            float uw = g_update_pill_w;
            float ux = (float)g_fb_w - uw - kPillX;
            bool in_update = (sx >= ux - 10.0f && sx <= ux + uw + 14.0f &&
                              sy >= kPillY - 10.0f && sy <= kPillY + kPillH + 14.0f);
            if (action == AMOTION_EVENT_ACTION_DOWN && in_update) {
                g_update_pill_tracking = true;
                pthread_mutex_unlock(&g_lock);
                return 1;
            }
            if (g_update_pill_tracking) {
                char url_copy[256] = "";
                if (action == AMOTION_EVENT_ACTION_UP) {
                    g_update_pill_tracking = false;
                    if (in_update) {
                        snprintf(url_copy, sizeof(url_copy), "%s", g_update_url);
                    }
                } else if (action == AMOTION_EVENT_ACTION_CANCEL) {
                    g_update_pill_tracking = false;
                }
                pthread_mutex_unlock(&g_lock);
                if (url_copy[0] && ogd_android_open_url) {
                    ogd_android_open_url(url_copy);
                }
                return 1;
            }
        } else {
            g_update_pill_tracking = false;
        }
        pthread_mutex_unlock(&g_lock);
        return 0;
    }

    QueuedEvent ev {};
    ev.x = sx;
    ev.y = sy;
    if (action == AMOTION_EVENT_ACTION_DOWN) ev.type = QueuedEvent::TOUCH_DOWN;
    else if (action == AMOTION_EVENT_ACTION_MOVE) ev.type = QueuedEvent::TOUCH_MOVE;
    else ev.type = QueuedEvent::TOUCH_UP;
    push_event_locked(ev);
    pthread_mutex_unlock(&g_lock);
    return 1;
}

int ogd_imgui_on_key(int keycode, int down) {
    pthread_mutex_lock(&g_lock);
    if (!g_open) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }
    QueuedEvent ev {};
    ev.type = QueuedEvent::KEY;
    ev.keycode = keycode;
    ev.down = down ? 1 : 0;
    push_event_locked(ev);
    pthread_mutex_unlock(&g_lock);
    return 1;
}

int ogd_imgui_on_axis(float lx, float ly, float hx, float hy) {
    pthread_mutex_lock(&g_lock);
    if (!g_open) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }
    QueuedEvent ev {};
    ev.type = QueuedEvent::AXIS;
    ev.x = lx;
    ev.y = ly;
    ev.hx = hx;
    ev.hy = hy;
    push_event_locked(ev);
    pthread_mutex_unlock(&g_lock);
    return 1;
}

void ogd_imgui_on_mouse(float x, float y, int has_btn, int down) {
    pthread_mutex_lock(&g_lock);
    if (!g_open) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    QueuedEvent ev {};
    ev.type = has_btn ? QueuedEvent::MOUSE_BTN : QueuedEvent::MOUSE_MOVE;
    ev.x = x;
    ev.y = y;
    ev.down = down ? 1 : 0;
    push_event_locked(ev);
    pthread_mutex_unlock(&g_lock);
}

void ogd_imgui_set_stats(float fps, int draws, int hw_bc, int present_mode, const char *gpu_name) {
    pthread_mutex_lock(&g_lock);
    g_stats.fps = fps;
    g_stats.draws = draws;
    g_stats.hw_bc = hw_bc;
    g_stats.present_mode = present_mode;
    if (gpu_name && *gpu_name) {
        snprintf(g_stats.gpu_name, sizeof(g_stats.gpu_name), "%s", gpu_name);
    }
    pthread_mutex_unlock(&g_lock);
}

void ogd_imgui_get_font_rgba8(unsigned char **out_pixels, int *out_w, int *out_h) {
    pthread_mutex_lock(&g_lock);
    if (!g_ctx) {
        pthread_mutex_unlock(&g_lock);
        if (out_pixels) *out_pixels = nullptr;
        if (out_w) *out_w = 0;
        if (out_h) *out_h = 0;
        return;
    }
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.Fonts->GetTexDataAsRGBA32(out_pixels, out_w, out_h);
    pthread_mutex_unlock(&g_lock);
}

void ogd_imgui_set_font_tex_id(uint64_t tex_id) {
    pthread_mutex_lock(&g_lock);
    g_font_tex_id = tex_id;
    if (g_ctx) {
        ImGui::SetCurrentContext(g_ctx);
        ImGui::GetIO().Fonts->SetTexID((ImTextureID)(uintptr_t)tex_id);
    }
    pthread_mutex_unlock(&g_lock);
}

static OgdImVert *g_flat_vtx = nullptr;
static uint32_t g_flat_vtx_cap = 0;
static uint16_t *g_flat_idx = nullptr;
static uint32_t g_flat_idx_cap = 0;
static OgdImCmd *g_flat_cmds = nullptr;
static uint32_t g_flat_cmd_cap = 0;

static_assert(sizeof(ImDrawVert) == sizeof(OgdImVert), "OgdImVert size mismatch");
static_assert(sizeof(ImDrawIdx) == sizeof(uint16_t), "ImDrawIdx must be 16-bit");

int ogd_imgui_build_c_frame(OgdImFrame *out_frame) {
    if (!out_frame) return 0;
    memset(out_frame, 0, sizeof(*out_frame));

    pthread_mutex_lock(&g_lock);
    if (!g_ctx || !g_font_tex_id) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)g_fb_w, (float)g_fb_h);
    double t = now_seconds();
    float dt = (g_last_time_s > 0.0) ? (float)(t - g_last_time_s) : (1.0f / 60.0f);
    if (dt < 0.0005f) dt = 0.0005f;
    if (dt > 0.1f) dt = 0.1f;
    g_last_time_s = t;
    io.DeltaTime = dt;

    drain_events_locked();

    ImGui::NewFrame();
    ImFont *active_font = (g_cfg.ui_font >= 0 && g_cfg.ui_font <= 4 && g_fonts[g_cfg.ui_font])
                              ? g_fonts[g_cfg.ui_font]
                              : nullptr;
    char url_to_open[256] = "";
    if (active_font) ImGui::PushFont(active_font);
    if (g_open) {
        draw_menu_overlay();
    } else {
        if (!g_cfg.hide_corner_pills) {
            draw_pill();
        }
        if (g_cfg.show_fps) {
            draw_fps_pill();
        }
        draw_precompile_pill();
        if (!g_cfg.hide_corner_pills && !g_in_game && g_update_label[0] != '\0' && draw_update_pill()) {
            snprintf(url_to_open, sizeof(url_to_open), "%s", g_update_url);
        }
        float vx = 0.0f, vy = 0.0f;
        bool vm_active = (ogd_vmouse_get && ogd_vmouse_get(&vx, &vy));
        if (vm_active) {
            int gw = 0, gh = 0;
            if (ogd_android_get_game_size) ogd_android_get_game_size(&gw, &gh);
            if (gw > 0 && gh > 0 && (gw != g_fb_w || gh != g_fb_h)) {
                float cx = vx, cy = vy;
                surface_to_fb_coords(vx, vy, &cx, &cy);
                draw_gold_cursor(cx, cy);
            }
        } else if (g_cfg.always_show_cursor && ogd_android_get_mouse) {
            int mx = 0, my = 0;
            ogd_android_get_mouse(&mx, &my, nullptr);
            float cx = 0.0f, cy = 0.0f;
            game_to_fb_coords(mx, my, &cx, &cy);
            draw_gold_cursor(cx, cy);
        }
        draw_touch_controls();
    }
    if (active_font) ImGui::PopFont();
    ImGui::Render();
    ImDrawData *dd = ImGui::GetDrawData();
    if (!dd || !dd->Valid || dd->CmdListsCount <= 0 || dd->TotalVtxCount <= 0 || dd->TotalIdxCount <= 0) {
        pthread_mutex_unlock(&g_lock);
        if (url_to_open[0] && ogd_android_open_url) ogd_android_open_url(url_to_open);
        return 0;
    }

    uint32_t need_vtx = (uint32_t)dd->TotalVtxCount;
    uint32_t need_idx = (uint32_t)dd->TotalIdxCount;
    uint32_t need_cmds = 0;
    for (int n = 0; n < dd->CmdListsCount; ++n) {
        need_cmds += (uint32_t)dd->CmdLists[n]->CmdBuffer.Size;
    }
    if (need_vtx > g_flat_vtx_cap) {
        g_flat_vtx_cap = need_vtx + 4096u;
        g_flat_vtx = (OgdImVert *)realloc(g_flat_vtx, (size_t)g_flat_vtx_cap * sizeof(OgdImVert));
    }
    if (need_idx > g_flat_idx_cap) {
        g_flat_idx_cap = need_idx + 8192u;
        g_flat_idx = (uint16_t *)realloc(g_flat_idx, (size_t)g_flat_idx_cap * sizeof(uint16_t));
    }
    if (need_cmds > g_flat_cmd_cap) {
        g_flat_cmd_cap = need_cmds + 128u;
        g_flat_cmds = (OgdImCmd *)realloc(g_flat_cmds, (size_t)g_flat_cmd_cap * sizeof(OgdImCmd));
    }
    if (!g_flat_vtx || !g_flat_idx || !g_flat_cmds) {
        pthread_mutex_unlock(&g_lock);
        if (url_to_open[0] && ogd_android_open_url) ogd_android_open_url(url_to_open);
        return 0;
    }

    uint32_t vtx_off = 0;
    uint32_t idx_off = 0;
    uint32_t cmd_cnt = 0;
    for (int n = 0; n < dd->CmdListsCount; ++n) {
        const ImDrawList *dl = dd->CmdLists[n];
        memcpy(g_flat_vtx + vtx_off, dl->VtxBuffer.Data, (size_t)dl->VtxBuffer.Size * sizeof(OgdImVert));
        memcpy(g_flat_idx + idx_off, dl->IdxBuffer.Data, (size_t)dl->IdxBuffer.Size * sizeof(uint16_t));
        for (int ci = 0; ci < dl->CmdBuffer.Size; ++ci) {
            const ImDrawCmd &pcmd = dl->CmdBuffer[ci];
            if (pcmd.UserCallback || pcmd.ElemCount == 0) continue;
            OgdImCmd &c = g_flat_cmds[cmd_cnt++];
            c.elem_count = pcmd.ElemCount;
            c.idx_offset = idx_off + pcmd.IdxOffset;
            c.vtx_offset = (int32_t)vtx_off + (int32_t)pcmd.VtxOffset;
            c.clip_x = pcmd.ClipRect.x;
            c.clip_y = pcmd.ClipRect.y;
            c.clip_z = pcmd.ClipRect.z;
            c.clip_w = pcmd.ClipRect.w;
        }
        vtx_off += (uint32_t)dl->VtxBuffer.Size;
        idx_off += (uint32_t)dl->IdxBuffer.Size;
    }

    out_frame->vtx = g_flat_vtx;
    out_frame->vtx_count = vtx_off;
    out_frame->idx = g_flat_idx;
    out_frame->idx_count = idx_off;
    out_frame->cmds = g_flat_cmds;
    out_frame->cmd_count = cmd_cnt;
    out_frame->disp_pos_x = dd->DisplayPos.x;
    out_frame->disp_pos_y = dd->DisplayPos.y;
    out_frame->disp_size_x = dd->DisplaySize.x;
    out_frame->disp_size_y = dd->DisplaySize.y;

    pthread_mutex_unlock(&g_lock);
    if (url_to_open[0] && ogd_android_open_url) ogd_android_open_url(url_to_open);
    return cmd_cnt > 0 ? 1 : 0;
}

int ogd_af_mode(void) {
    if (!g_cfg_loaded) load_settings_from_ini();
    return g_cfg.af_mode;
}

float ogd_cas_sharpness(void) {
    if (!g_cfg_loaded) load_settings_from_ini();
    return g_cfg.cas_sharpness;
}

int ogd_shadow_2x(void) {
    if (!g_cfg_loaded) load_settings_from_ini();
    return g_cfg.shadow_2x;
}

void ogd_touch_ctrl_cfg(int *out_mode, float *out_opacity, float *out_scale) {
    if (!g_cfg_loaded) load_settings_from_ini();
    if (out_mode) *out_mode = g_cfg.touch_controls;
    if (out_opacity) *out_opacity = g_cfg.touch_opacity;
    if (out_scale) *out_scale = g_cfg.touch_scale;
}

int ogd_vmouse_trigger_mode(void) {
    if (!g_cfg_loaded) load_settings_from_ini();
    return g_cfg.vmouse_trigger;
}

}  // extern "C"
