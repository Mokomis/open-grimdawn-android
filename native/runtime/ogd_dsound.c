/*
 * DirectSound8 COM + PCM16 software mixer over AAudio (Android) / host clock (POSIX probe).
 *
 * Implements dsound.dll exports:
 *   #2  DirectSoundEnumerateA
 *   #7  DirectSoundCaptureEnumerateA
 *   #11 DirectSoundCreate8
 *   #12 DirectSoundCaptureCreate8
 */
#include "rt.h"

#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
int host_audio_start(uint32_t rate, void (*mix)(int16_t *out, uint32_t frames));
#endif

#define A(i) rt_arg(ctx, (i))
#define RET(v) (ctx->eax = (uint32_t)(v))

#define DS_OK              0u
#define DSERR_INVALIDPARAM 0x80070057u
#define DSERR_NODRIVER     0x88780078u
#define DSERR_NOINTERFACE  0x80004002u

#define DSBPLAY_LOOPING    0x00000001u
#define DSBCAPS_PRIMARYBUF 0x00000001u
#define DSBCAPS_CTRL3D     0x00000010u

#define DS_MAX_BUFFERS 256
#define DS_MIX_RATE    48000u

typedef struct {
    uint32_t vtbl;
    int32_t refcnt;
    uint32_t slot;
} DsComHeader;

typedef struct {
    int in_use;
    int32_t refcnt;
    int is_primary;
    int playing;
    int looping;
    uint32_t flags;
    uint32_t guest_buf;
    uint8_t *host_buf;
    uint32_t buf_bytes;
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bits_per_sample;
    int32_t volume_mb; /* 0 = 0 dB, -10000 = -100 dB */
    int32_t pan_mb;    /* -10000..10000 */
    double pos_frames;
    uint64_t play_start_ns;
    uint32_t play_byte_cursor;
    int is_3d;
    int has_pos_3d;
    uint32_t mode_3d; /* 0 = NORMAL, 1 = HEADRELATIVE, 2 = DISABLE */
    float pos_3d[3];
    float min_dist;
    float max_dist;
} DsBuffer;

typedef struct {
    float pos[3];
    float front[3];
    float top[3];
    float right[3];
    float distance_factor;
    float rolloff_factor;
    float doppler_factor;
} Ds3dListener;

static pthread_mutex_t g_ds_lock = PTHREAD_MUTEX_INITIALIZER;
static DsBuffer g_bufs[DS_MAX_BUFFERS];
static Ds3dListener g_listener = {
    {0.0f, 0.0f, 0.0f},
    {0.0f, 0.0f, 1.0f},
    {0.0f, 1.0f, 0.0f},
    {1.0f, 0.0f, 0.0f},
    1.0f, 1.0f, 1.0f
};
static int g_audio_started;
static int g_ds3d_log_bufs, g_ds3d_log_list;

static float u32_to_f32(uint32_t u)
{
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static uint32_t f32_to_u32(float f)
{
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static void update_listener_right(void)
{
    /* DirectSound uses a left-handed coordinate system: right = normalize(top x front). */
    float tx = g_listener.top[0], ty = g_listener.top[1], tz = g_listener.top[2];
    float fx = g_listener.front[0], fy = g_listener.front[1], fz = g_listener.front[2];
    float rx = ty * fz - tz * fy;
    float ry = tz * fx - tx * fz;
    float rz = tx * fy - ty * fx;
    float len = sqrtf(rx * rx + ry * ry + rz * rz);
    if (len > 1e-4f && isfinite(len)) {
        g_listener.right[0] = rx / len;
        g_listener.right[1] = ry / len;
        g_listener.right[2] = rz / len;
    } else {
        g_listener.right[0] = 1.0f;
        g_listener.right[1] = 0.0f;
        g_listener.right[2] = 0.0f;
    }
}

static uint32_t vt_ds8, vt_dsb8, vt_ds3d_listener, vt_ds3d_buf;

static double db_to_gain(int32_t mb)
{
    if (mb >= 0) return 1.0;
    if (mb <= -10000) return 0.0;
    return pow(10.0, (double)mb / 2000.0);
}

static int g_dialogue_boost_pct = 240;
static int g_duck_floor_pct = 30;
static int g_rolloff_scale_pct = 100;
static int g_sound_profile = 1; /* 0=Original, 1=Handheld Speakers, 2=Headphones/IEM, 3=Night Mode */

float ogd_audio_get_dialogue_boost(void) {
    return (float)__atomic_load_n(&g_dialogue_boost_pct, __ATOMIC_RELAXED) * 0.01f;
}
void ogd_audio_set_dialogue_boost(float v) {
    int p = (int)(v * 100.0f + 0.5f);
    if (p < 100) p = 100;
    if (p > 400) p = 400;
    __atomic_store_n(&g_dialogue_boost_pct, p, __ATOMIC_RELAXED);
}
float ogd_audio_get_duck_floor(void) {
    return (float)__atomic_load_n(&g_duck_floor_pct, __ATOMIC_RELAXED) * 0.01f;
}
void ogd_audio_set_duck_floor(float v) {
    int p = (int)(v * 100.0f + 0.5f);
    if (p < 10) p = 10;
    if (p > 100) p = 100;
    __atomic_store_n(&g_duck_floor_pct, p, __ATOMIC_RELAXED);
}
float ogd_audio_get_rolloff_scale(void) {
    return (float)__atomic_load_n(&g_rolloff_scale_pct, __ATOMIC_RELAXED) * 0.01f;
}
void ogd_audio_set_rolloff_scale(float v) {
    int p = (int)(v * 100.0f + 0.5f);
    if (p < 25) p = 25;
    if (p > 250) p = 250;
    __atomic_store_n(&g_rolloff_scale_pct, p, __ATOMIC_RELAXED);
}
int ogd_audio_get_sound_profile(void) {
    return __atomic_load_n(&g_sound_profile, __ATOMIC_RELAXED);
}
void ogd_audio_set_sound_profile(int profile) {
    if (profile < 0) profile = 0;
    if (profile > 3) profile = 3;
    __atomic_store_n(&g_sound_profile, profile, __ATOMIC_RELAXED);
}

typedef struct {
    double b0, b1, b2, a1, a2;
    double z1[2], z2[2];
} DsBiquad;

typedef struct {
    int profile;
    DsBiquad eq[3];
    double width;
    double comp_thresh;
    double comp_ratio;
    double makeup;
    double env;
    double atk_coeff;
    double rel_coeff;
} DsMasterDsp;

static DsMasterDsp g_master_dsp = { .profile = -1 };

static void biquad_set(DsBiquad *f, double b0, double b1, double b2, double a0, double a1, double a2)
{
    double inv_a0 = 1.0 / a0;
    f->b0 = b0 * inv_a0;
    f->b1 = b1 * inv_a0;
    f->b2 = b2 * inv_a0;
    f->a1 = a1 * inv_a0;
    f->a2 = a2 * inv_a0;
    f->z1[0] = f->z1[1] = 0.0;
    f->z2[0] = f->z2[1] = 0.0;
}

static void biquad_bypass(DsBiquad *f)
{
    biquad_set(f, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0);
}

static void biquad_hpf(DsBiquad *f, double freq, double q)
{
    double w0 = 6.28318530717958647692 * freq / (double)DS_MIX_RATE;
    double c = cos(w0), s = sin(w0), alpha = s / (2.0 * q);
    biquad_set(f, (1.0 + c) * 0.5, -(1.0 + c), (1.0 + c) * 0.5, 1.0 + alpha, -2.0 * c, 1.0 - alpha);
}

static void biquad_peak(DsBiquad *f, double freq, double db, double q)
{
    double A = pow(10.0, db / 40.0);
    double w0 = 6.28318530717958647692 * freq / (double)DS_MIX_RATE;
    double c = cos(w0), s = sin(w0), alpha = s / (2.0 * q);
    biquad_set(f, 1.0 + alpha * A, -2.0 * c, 1.0 - alpha * A, 1.0 + alpha / A, -2.0 * c, 1.0 - alpha / A);
}

static void biquad_shelf(DsBiquad *f, double freq, double db, int is_high)
{
    double A = pow(10.0, db / 40.0);
    double w0 = 6.28318530717958647692 * freq / (double)DS_MIX_RATE;
    double c = cos(w0), s = sin(w0);
    double k = 2.0 * sqrt(A) * (s * 0.70710678118654752440);
    if (!is_high) {
        biquad_set(f, A * ((A + 1.0) - (A - 1.0) * c + k),
                      2.0 * A * ((A - 1.0) - (A + 1.0) * c),
                      A * ((A + 1.0) - (A - 1.0) * c - k),
                      (A + 1.0) + (A - 1.0) * c + k,
                      -2.0 * ((A - 1.0) + (A + 1.0) * c),
                      (A + 1.0) + (A - 1.0) * c - k);
    } else {
        biquad_set(f, A * ((A + 1.0) + (A - 1.0) * c + k),
                      -2.0 * A * ((A - 1.0) + (A + 1.0) * c),
                      A * ((A + 1.0) + (A - 1.0) * c - k),
                      (A + 1.0) - (A - 1.0) * c + k,
                      2.0 * ((A - 1.0) - (A + 1.0) * c),
                      (A + 1.0) - (A - 1.0) * c - k);
    }
}

static inline double biquad_step(DsBiquad *f, int ch, double x)
{
    double y = f->b0 * x + f->z1[ch];
    double z1 = f->b1 * x - f->a1 * y + f->z2[ch];
    double z2 = f->b2 * x - f->a2 * y;
    f->z1[ch] = (fabs(z1) < 1e-18) ? 0.0 : z1;
    f->z2[ch] = (fabs(z2) < 1e-18) ? 0.0 : z2;
    return y;
}

static void ds_configure_profile(int profile)
{
    DsMasterDsp *d = &g_master_dsp;
    d->profile = profile;
    d->env = 0.0;
    d->atk_coeff = exp(-1.0 / (0.005 * (double)DS_MIX_RATE));
    d->rel_coeff = exp(-1.0 / (0.180 * (double)DS_MIX_RATE));
    if (profile == 1) {
        /* Handheld Speakers (Odin 3 / Built-In): clean sub-rolloff, upper-bass punch, voice presence */
        biquad_hpf(&d->eq[0], 95.0, 0.707);
        biquad_peak(&d->eq[1], 165.0, 3.5, 0.9);
        biquad_peak(&d->eq[2], 3000.0, 2.5, 1.0);
        d->width = 1.20;
        d->comp_thresh = 0.35;
        d->comp_ratio = 2.0;
        d->makeup = 1.12;
    } else if (profile == 2) {
        /* Headphones / IEM (Wide Spatial): deep sub-bass, subtle presence, airy highs, open dynamics */
        biquad_shelf(&d->eq[0], 80.0, 2.0, 0);
        biquad_peak(&d->eq[1], 2800.0, 1.0, 0.9);
        biquad_shelf(&d->eq[2], 9000.0, 1.5, 1);
        d->width = 1.05;
        d->comp_thresh = 0.0;
        d->comp_ratio = 1.0;
        d->makeup = 1.0;
    } else if (profile == 3) {
        /* Night Mode: tame explosions & sub-rumble, strong compression, boosted dialogue clarity */
        biquad_hpf(&d->eq[0], 75.0, 0.707);
        biquad_peak(&d->eq[1], 2600.0, 3.0, 0.9);
        biquad_shelf(&d->eq[2], 8500.0, -1.5, 1);
        d->width = 1.00;
        d->comp_thresh = 0.18;
        d->comp_ratio = 4.5;
        d->makeup = 1.45;
    } else {
        biquad_bypass(&d->eq[0]);
        biquad_bypass(&d->eq[1]);
        biquad_bypass(&d->eq[2]);
        d->width = 1.00;
        d->comp_thresh = 0.0;
        d->comp_ratio = 1.0;
        d->makeup = 1.0;
    }
    rt_log("OGD_AUDIO: sound_profile=%d", profile);
}

static int is_2d_dialogue(const DsBuffer *s)
{
    return !s->is_3d && !s->looping && s->buf_bytes >= 200000u;
}

static int is_3d_dialogue(const DsBuffer *s)
{
    return s->is_3d && !s->looping && s->channels == 2 && s->buf_bytes >= 100000u;
}

static int g_ogd_audio_muted = 0;

__attribute__((visibility("hidden"))) void ogd_dsound_set_muted(int muted)
{
    __atomic_store_n(&g_ogd_audio_muted, muted ? 1 : 0, __ATOMIC_RELAXED);
}

void ogd_dsound_mix(int16_t *out, uint32_t frames)
{
    if (!out || !frames) return;
    if (__atomic_load_n(&g_ogd_audio_muted, __ATOMIC_RELAXED)) {
        memset(out, 0, (size_t)frames * 2u * sizeof(int16_t));
        return;
    }
    int32_t accum[4096 * 2];
    uint32_t done = 0;

    while (done < frames) {
        uint32_t chunk = frames - done;
        if (chunk > 4096) chunk = 4096;
        memset(accum, 0, (size_t)chunk * 2u * sizeof(int32_t));

        pthread_mutex_lock(&g_ds_lock);
        int sound_prof = ogd_audio_get_sound_profile();
        if (sound_prof != g_master_dsp.profile) ds_configure_profile(sound_prof);
        double pan_strength = (sound_prof == 2) ? 0.90 : 0.75;
        int dialogue_active = 0;
        for (int b = 0; b < DS_MAX_BUFFERS; b++) {
            const DsBuffer *s = &g_bufs[b];
            if (!s->in_use || !s->playing || s->is_primary || !s->host_buf || s->volume_mb <= -9000)
                continue;
            if (is_2d_dialogue(s) || is_3d_dialogue(s)) {
                dialogue_active = 1;
                break;
            }
        }
        static double g_duck = 1.0;
        double duck_floor = (double)__atomic_load_n(&g_duck_floor_pct, __ATOMIC_RELAXED) * 0.01;
        double duck_target = dialogue_active ? duck_floor : 1.0;
        double duck_rate = (double)chunk / (double)DS_MIX_RATE * 6.0;
        if (duck_rate > 1.0) duck_rate = 1.0;
        g_duck += (duck_target - g_duck) * duck_rate;

        for (int b = 0; b < DS_MAX_BUFFERS; b++) {
            DsBuffer *s = &g_bufs[b];
            if (!s->in_use || !s->playing || s->is_primary || !s->host_buf || !s->buf_bytes)
                continue;
            if (s->bits_per_sample != 16 || (s->channels != 1 && s->channels != 2) || !s->sample_rate)
                continue;

            uint32_t frame_bytes = (uint32_t)s->channels * 2u;
            uint32_t total_frames = s->buf_bytes / frame_bytes;
            if (!total_frames) continue;

            double gain = db_to_gain(s->volume_mb);
            double d_boost = (double)__atomic_load_n(&g_dialogue_boost_pct, __ATOMIC_RELAXED) * 0.01;
            if (is_2d_dialogue(s)) {
                gain *= d_boost;
            } else if (is_3d_dialogue(s)) {
                gain *= (d_boost * 0.75);
            } else if (s->looping) {
                gain *= g_duck;
            }
            double att = 1.0;
            double pan_l = 1.0, pan_r = 1.0;
            if (s->is_3d && s->has_pos_3d && s->mode_3d != 2u) {
                double rx = s->pos_3d[0];
                double ry = s->pos_3d[1];
                double rz = s->pos_3d[2];
                if (s->mode_3d == 0u) {
                    rx -= g_listener.pos[0];
                    ry -= g_listener.pos[1];
                    rz -= g_listener.pos[2];
                }
                double dist = sqrt(rx * rx + ry * ry + rz * rz);
                double r_scale = (double)__atomic_load_n(&g_rolloff_scale_pct, __ATOMIC_RELAXED) * 0.01;
                double rolloff = (g_listener.rolloff_factor > 0.0f ? (double)g_listener.rolloff_factor : 0.0) * r_scale;
                double mind = s->min_dist > 0.01f ? (double)s->min_dist : 1.0;
                double maxd = s->max_dist > (float)mind ? (double)s->max_dist : 1e9;
                if (maxd < 1e6 && dist >= maxd) {
                    att = 0.0;
                } else if (dist > mind) {
                    att = mind / (mind + rolloff * (dist - mind));
                    if (maxd < 1e6 && dist > maxd * 0.85) {
                        double t = (maxd - dist) / (maxd * 0.15);
                        if (t < 0.0) t = 0.0;
                        if (t > 1.0) t = 1.0;
                        att *= t;
                    }
                }
                if (dist > 1e-4) {
                    double dot = (rx * g_listener.right[0] + ry * g_listener.right[1] + rz * g_listener.right[2]) / dist;
                    if (dot > 1.0) dot = 1.0;
                    if (dot < -1.0) dot = -1.0;
                    double pan = dot * pan_strength;
                    pan_l = (pan > 0.0) ? sqrt(1.0 - pan) : 1.0;
                    pan_r = (pan < 0.0) ? sqrt(1.0 + pan) : 1.0;
                }
            }
            double step = (double)s->sample_rate / (double)DS_MIX_RATE;
            if (att <= 0.0005 || gain <= 0.0005) {
                s->pos_frames += step * (double)chunk;
                if (s->pos_frames >= (double)total_frames) {
                    if (s->looping) {
                        s->pos_frames = fmod(s->pos_frames, (double)total_frames);
                    } else {
                        s->playing = 0;
                        s->pos_frames = 0.0;
                        s->play_byte_cursor = 0;
                        continue;
                    }
                }
                uint32_t cur_f = ((uint32_t)s->pos_frames) % total_frames;
                s->play_byte_cursor = cur_f * frame_bytes;
                continue;
            }
            double gl = gain * att * pan_l * (s->pan_mb > 0 ? db_to_gain(-s->pan_mb) : 1.0);
            double gr = gain * att * pan_r * (s->pan_mb < 0 ? db_to_gain(s->pan_mb) : 1.0);
            const int16_t *pcm = (const int16_t *)s->host_buf;

            for (uint32_t i = 0; i < chunk; i++) {
                uint32_t idx = (uint32_t)s->pos_frames;
                if (idx >= total_frames) {
                    if (s->looping) {
                        s->pos_frames -= (double)total_frames;
                        idx = (uint32_t)s->pos_frames % total_frames;
                    } else {
                        s->playing = 0;
                        s->pos_frames = 0.0;
                        s->play_byte_cursor = 0;
                        break;
                    }
                }
                uint32_t next_idx = idx + 1u;
                if (next_idx >= total_frames) next_idx = s->looping ? 0u : idx;
                double frac = s->pos_frames - (double)idx;

                int32_t l0, r0, l1, r1;
                if (s->channels == 1) {
                    l0 = r0 = pcm[idx];
                    l1 = r1 = pcm[next_idx];
                } else {
                    l0 = pcm[idx * 2u + 0u];
                    r0 = pcm[idx * 2u + 1u];
                    l1 = pcm[next_idx * 2u + 0u];
                    r1 = pcm[next_idx * 2u + 1u];
                }
                double ls = (double)l0 + ((double)l1 - (double)l0) * frac;
                double rs = (double)r0 + ((double)r1 - (double)r0) * frac;
                int32_t ml = (int32_t)(ls * gl);
                int32_t mr = (int32_t)(rs * gr);
                accum[i * 2u + 0u] += ml;
                accum[i * 2u + 1u] += mr;

                s->pos_frames += step;
            }
            if (s->playing) {
                uint32_t cur_f = ((uint32_t)s->pos_frames) % total_frames;
                s->play_byte_cursor = cur_f * frame_bytes;
            }
        }
        pthread_mutex_unlock(&g_ds_lock);

        int16_t *dst = out + done * 2u;
        DsMasterDsp *dsp = &g_master_dsp;
        for (uint32_t f = 0; f < chunk; f++) {
            double l = (double)accum[f * 2u + 0u] / 32768.0;
            double r = (double)accum[f * 2u + 1u] / 32768.0;
            if (dsp->profile > 0) {
                for (int b = 0; b < 3; b++) {
                    l = biquad_step(&dsp->eq[b], 0, l);
                    r = biquad_step(&dsp->eq[b], 1, r);
                }
                double mid = 0.5 * (l + r);
                double side = 0.5 * (l - r) * dsp->width;
                l = mid + side;
                r = mid - side;
                if (dsp->comp_thresh > 0.0) {
                    double pk = fabs(l) > fabs(r) ? fabs(l) : fabs(r);
                    double c = (pk > dsp->env) ? dsp->atk_coeff : dsp->rel_coeff;
                    dsp->env = c * dsp->env + (1.0 - c) * pk;
                    double gr = 1.0;
                    if (dsp->env > dsp->comp_thresh) {
                        gr = pow(dsp->env / dsp->comp_thresh, (1.0 / dsp->comp_ratio) - 1.0);
                    }
                    double g_total = gr * dsp->makeup;
                    l *= g_total;
                    r *= g_total;
                }
            }
            double ch_v[2] = { l * 32768.0, r * 32768.0 };
            for (int ch = 0; ch < 2; ch++) {
                double v = ch_v[ch];
                if (v > 24576.0) v = 24576.0 + 8191.0 * tanh((v - 24576.0) / 8191.0);
                else if (v < -24576.0) v = -24576.0 + 8191.0 * tanh((v + 24576.0) / 8191.0);
                int32_t iv = (int32_t)v;
                if (iv > 32767) iv = 32767;
                else if (iv < -32768) iv = -32768;
                dst[f * 2u + (uint32_t)ch] = (int16_t)iv;
            }
        }
        done += chunk;
    }
}

static void maybe_start_audio(void)
{
    if (g_audio_started) return;
    g_audio_started = 1;
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
    int ok = host_audio_start(DS_MIX_RATE, ogd_dsound_mix);
    rt_log("dsound: host_audio_start(%u Hz) -> %d", DS_MIX_RATE, ok);
#endif
}

static uint32_t make_com_obj(uint32_t vtbl, uint32_t slot)
{
    uint32_t obj = rt_heap_alloc(12, 1);
    st32(obj + 0, vtbl);
    st32(obj + 4, 1u);
    st32(obj + 8, slot);
    return obj;
}

static DsBuffer *buf_of(uint32_t obj)
{
    if (!obj) return NULL;
    uint32_t slot = ld32(obj + 8);
    if (slot >= DS_MAX_BUFFERS || !g_bufs[slot].in_use) return NULL;
    return &g_bufs[slot];
}

static void ds_com_noop(X86Ctx *ctx) { (void)ctx; RET(DS_OK); }

static void ds_com_addref(X86Ctx *ctx)
{
    uint32_t obj = A(0);
    if (!obj) { RET(0); return; }
    uint32_t rc = ld32(obj + 4) + 1u;
    st32(obj + 4, rc);
    RET(rc);
}

static void ds_com_release(X86Ctx *ctx)
{
    uint32_t obj = A(0);
    if (!obj) { RET(0); return; }
    uint32_t vtbl = ld32(obj + 0);
    uint32_t cur = ld32(obj + 4);
    uint32_t rc = cur > 0 ? cur - 1u : 0;
    st32(obj + 4, rc);
    if (rc == 0) {
        uint32_t guest_buf_to_free = 0;
        if (vtbl == vt_dsb8) {
            pthread_mutex_lock(&g_ds_lock);
            DsBuffer *b = buf_of(obj);
            if (b) {
                b->playing = 0;
                b->in_use = 0;
                free(b->host_buf);
                b->host_buf = NULL;
                guest_buf_to_free = b->guest_buf;
                b->guest_buf = 0;
            }
            pthread_mutex_unlock(&g_ds_lock);
        }
        if (guest_buf_to_free) {
            rt_heap_free(guest_buf_to_free);
        }
        if (vtbl == vt_dsb8 || vtbl == vt_ds3d_buf || vtbl == vt_ds3d_listener) {
            rt_heap_free(obj);
        }
    }
    RET(rc);
}

static void ds_com_qi(X86Ctx *ctx)
{
    uint32_t obj = A(0), riid = A(1), ppv = A(2);
    if (!ppv) { RET(DSERR_INVALIDPARAM); return; }
    uint32_t d1 = riid ? ld32(riid) : 0;
    if (d1 == 0x279AFA84u) { /* IID_IDirectSound3DListener */
        st32(ppv, make_com_obj(vt_ds3d_listener, ld32(obj + 8)));
        RET(DS_OK);
        return;
    }
    if (d1 == 0x279AFA86u) { /* IID_IDirectSound3DBuffer */
        st32(ppv, make_com_obj(vt_ds3d_buf, ld32(obj + 8)));
        RET(DS_OK);
        return;
    }
    st32(obj + 4, ld32(obj + 4) + 1u);
    st32(ppv, obj);
    RET(DS_OK);
}

/* ---- IDirectSound8 ---- */
static void ds8_create_buffer(X86Ctx *ctx)
{
    uint32_t pDesc = A(1), ppBuf = A(2);
    if (!pDesc || !ppBuf) { RET(DSERR_INVALIDPARAM); return; }

    uint32_t flags = ld32(pDesc + 4);
    uint32_t bytes = ld32(pDesc + 8);
    uint32_t wfx = ld32(pDesc + 16);
    int is_prim = (flags & DSBCAPS_PRIMARYBUF) != 0;
    if (!is_prim && bytes == 0) bytes = 4096;

    pthread_mutex_lock(&g_ds_lock);
    int idx = -1;
    for (int i = 0; i < DS_MAX_BUFFERS; i++) {
        if (!g_bufs[i].in_use) { idx = i; break; }
    }
    if (idx < 0) {
        pthread_mutex_unlock(&g_ds_lock);
        RET(DSERR_NODRIVER);
        return;
    }
    DsBuffer *b = &g_bufs[idx];
    memset(b, 0, sizeof(*b));
    b->in_use = 1;
    b->refcnt = 1;
    b->is_primary = is_prim;
    b->flags = flags;
    b->buf_bytes = is_prim ? 0u : bytes;
    b->sample_rate = wfx ? ld32(wfx + 4) : DS_MIX_RATE;
    b->channels = wfx ? ld16(wfx + 2) : 2;
    b->bits_per_sample = wfx ? ld16(wfx + 14) : 16;
    b->is_3d = (!is_prim && (flags & DSBCAPS_CTRL3D) != 0) ? 1 : 0;
    b->mode_3d = 0u;
    b->min_dist = 1.0f;
    b->max_dist = 1e9f;
    if (!is_prim && bytes > 0) {
        b->guest_buf = rt_heap_alloc(bytes, 1);
        b->host_buf = (uint8_t *)calloc(1, bytes);
        if (!b->guest_buf || !b->host_buf) {
            uint32_t gfree = b->guest_buf;
            free(b->host_buf);
            b->host_buf = NULL;
            b->guest_buf = 0;
            b->in_use = 0;
            pthread_mutex_unlock(&g_ds_lock);
            if (gfree) rt_heap_free(gfree);
            RET(0x8007000Eu); /* E_OUTOFMEMORY */
            return;
        }
    }
    pthread_mutex_unlock(&g_ds_lock);

    st32(ppBuf, make_com_obj(vt_dsb8, (uint32_t)idx));
    RET(DS_OK);
}

static void ds8_get_caps(X86Ctx *ctx)
{
    uint32_t caps = A(1);
    if (!caps) { RET(DSERR_INVALIDPARAM); return; }
    uint32_t sz = ld32(caps);
    if (sz >= 96) {
        memset(rt_ptr(caps + 4), 0, sz - 4);
        st32(caps + 4, 0x0FFFu); /* DSCAPS_CONTINUOUSRATE | PRIMARY16BIT | PRIMARYSTEREO | SECONDARY* */
        st32(caps + 8, 8000u);
        st32(caps + 12, 192000u);
        st32(caps + 16, 1u);
        st32(caps + 32, 256u);
    }
    RET(DS_OK);
}

static void ds8_duplicate_buffer(X86Ctx *ctx)
{
    uint32_t orig = A(1), ppDup = A(2);
    if (!orig || !ppDup) { RET(DSERR_INVALIDPARAM); return; }
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *src = buf_of(orig);
    int idx = -1;
    for (int i = 0; i < DS_MAX_BUFFERS; i++) {
        if (!g_bufs[i].in_use) { idx = i; break; }
    }
    if (!src || idx < 0) {
        pthread_mutex_unlock(&g_ds_lock);
        RET(DSERR_INVALIDPARAM);
        return;
    }
    DsBuffer *dst = &g_bufs[idx];
    *dst = *src;
    dst->playing = 0;
    dst->pos_frames = 0.0;
    dst->play_byte_cursor = 0;
    if (src->buf_bytes > 0) {
        dst->guest_buf = rt_heap_alloc(src->buf_bytes, 1);
        dst->host_buf = (uint8_t *)calloc(1, src->buf_bytes);
        if (!dst->guest_buf || !dst->host_buf) {
            uint32_t gfree = dst->guest_buf;
            free(dst->host_buf);
            dst->host_buf = NULL;
            dst->guest_buf = 0;
            dst->in_use = 0;
            pthread_mutex_unlock(&g_ds_lock);
            if (gfree) rt_heap_free(gfree);
            RET(0x8007000Eu); /* E_OUTOFMEMORY */
            return;
        }
        if (src->host_buf) {
            memcpy(dst->host_buf, src->host_buf, src->buf_bytes);
            memcpy(rt_ptr(dst->guest_buf), src->host_buf, src->buf_bytes);
        }
    }
    pthread_mutex_unlock(&g_ds_lock);
    st32(ppDup, make_com_obj(vt_dsb8, (uint32_t)idx));
    RET(DS_OK);
}

static void ds8_get_speaker_cfg(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), 2u); /* DSSPEAKER_STEREO */
    RET(DS_OK);
}

/* ---- IDirectSoundBuffer8 ---- */
static void dsb_get_caps(X86Ctx *ctx)
{
    uint32_t obj = A(0), caps = A(1);
    if (!caps) { RET(DSERR_INVALIDPARAM); return; }
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(obj);
    uint32_t flags = b ? b->flags : DSBCAPS_PRIMARYBUF;
    uint32_t bytes = b ? b->buf_bytes : 0;
    pthread_mutex_unlock(&g_ds_lock);
    st32(caps + 4, flags);
    st32(caps + 8, bytes);
    st32(caps + 12, 0);
    st32(caps + 16, 0);
    RET(DS_OK);
}

static void dsb_get_pos(X86Ctx *ctx)
{
    uint32_t obj = A(0), pPlay = A(1), pWrite = A(2);
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(obj);
    uint32_t play = 0, write = 0;
    if (b && b->buf_bytes) {
        play = b->play_byte_cursor % b->buf_bytes;
#if !defined(__ANDROID__) && !defined(OGD_USE_VULKAN_BACKEND)
        if (b->playing && b->play_byte_cursor == 0 && b->sample_rate && b->channels) {
            uint64_t dt_ns = host_ticks_ns() - b->play_start_ns;
            uint64_t f = (dt_ns * b->sample_rate) / 1000000000ull;
            uint32_t byte_pos = (uint32_t)(f * b->channels * (b->bits_per_sample / 8u));
            if (b->looping) play = byte_pos % b->buf_bytes;
            else if (byte_pos >= b->buf_bytes) { b->playing = 0; play = 0; }
            else play = byte_pos;
        }
#endif
        write = (play + 1024u) % b->buf_bytes;
    }
    pthread_mutex_unlock(&g_ds_lock);
    if (pPlay) st32(pPlay, play);
    if (pWrite) st32(pWrite, write);
    RET(DS_OK);
}

static void dsb_get_format(X86Ctx *ctx)
{
    uint32_t obj = A(0), wfx = A(1), alloc = A(2), pWritten = A(3);
    if (pWritten) st32(pWritten, 18u);
    if (wfx && alloc >= 18) {
        pthread_mutex_lock(&g_ds_lock);
        DsBuffer *b = buf_of(obj);
        uint32_t rate = (b && b->sample_rate) ? b->sample_rate : DS_MIX_RATE;
        uint16_t ch = (b && b->channels) ? b->channels : 2;
        uint16_t bits = (b && b->bits_per_sample) ? b->bits_per_sample : 16;
        pthread_mutex_unlock(&g_ds_lock);
        uint16_t align = (uint16_t)(ch * (bits / 8u));
        st16(wfx + 0, 1u);
        st16(wfx + 2, ch);
        st32(wfx + 4, rate);
        st32(wfx + 8, rate * align);
        st16(wfx + 12, align);
        st16(wfx + 14, bits);
        st16(wfx + 16, 0);
    }
    RET(DS_OK);
}

static void dsb_get_vol(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    int32_t v = b ? b->volume_mb : 0;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), (uint32_t)v);
    RET(DS_OK);
}

static void dsb_get_pan(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    int32_t p = b ? b->pan_mb : 0;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), (uint32_t)p);
    RET(DS_OK);
}

static void dsb_get_freq(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    uint32_t r = (b && b->sample_rate) ? b->sample_rate : DS_MIX_RATE;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), r);
    RET(DS_OK);
}

static void dsb_get_status(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    uint32_t st = (b && b->playing) ? (1u | (b->looping ? 4u : 0u)) : 0u;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), st);
    RET(DS_OK);
}

static void dsb_lock(X86Ctx *ctx)
{
    uint32_t obj = A(0), off = A(1), bytes = A(2);
    uint32_t pp1 = A(3), pcb1 = A(4), pp2 = A(5), pcb2 = A(6), flags = A(7);
    if (pp1) st32(pp1, 0);
    if (pcb1) st32(pcb1, 0);
    if (pp2) st32(pp2, 0);
    if (pcb2) st32(pcb2, 0);

    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(obj);
    if (!b || !b->guest_buf || !b->buf_bytes) {
        pthread_mutex_unlock(&g_ds_lock);
        RET(DSERR_INVALIDPARAM);
        return;
    }
    if (flags & 0x02u /* DSBLOCK_ENTIREBUFFER */) bytes = b->buf_bytes;
    off %= b->buf_bytes;
    if (bytes > b->buf_bytes) bytes = b->buf_bytes;
    uint32_t n1 = b->buf_bytes - off;
    if (n1 > bytes) n1 = bytes;
    uint32_t n2 = bytes - n1;
    uint32_t g1 = b->guest_buf + off;
    uint32_t g2 = n2 ? b->guest_buf : 0u;
    pthread_mutex_unlock(&g_ds_lock);

    if (pp1) st32(pp1, g1);
    if (pcb1) st32(pcb1, n1);
    if (pp2) st32(pp2, g2);
    if (pcb2) st32(pcb2, n2);
    RET(DS_OK);
}

static void dsb_unlock(X86Ctx *ctx)
{
    uint32_t obj = A(0), p1 = A(1), b1 = A(2), p2 = A(3), b2 = A(4);
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(obj);
    if (b && b->guest_buf && b->host_buf && b->buf_bytes) {
        if (p1 && b1 && p1 >= b->guest_buf && p1 + b1 <= b->guest_buf + b->buf_bytes) {
            memcpy(b->host_buf + (p1 - b->guest_buf), rt_ptr(p1), b1);
        }
        if (p2 && b2 && p2 >= b->guest_buf && p2 + b2 <= b->guest_buf + b->buf_bytes) {
            memcpy(b->host_buf + (p2 - b->guest_buf), rt_ptr(p2), b2);
        }
    }
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}

static void dsb_play(X86Ctx *ctx)
{
    uint32_t obj = A(0), flags = A(3);
    maybe_start_audio();
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(obj);
    if (b) {
        b->playing = 1;
        b->looping = (flags & DSBPLAY_LOOPING) != 0;
        b->play_start_ns = host_ticks_ns();
        static int s_play_log = 0;
        if (s_play_log < 10) {
            s_play_log++;
            double dist = 0.0;
            if (b->is_3d && b->has_pos_3d && b->mode_3d == 0u) {
                double rx = b->pos_3d[0] - g_listener.pos[0];
                double ry = b->pos_3d[1] - g_listener.pos[1];
                double rz = b->pos_3d[2] - g_listener.pos[2];
                dist = sqrt(rx * rx + ry * ry + rz * rz);
            }
            rt_log("DSB_PLAY: slot=%u 3d=%d has_pos=%d mode=%u loop=%d ch=%u rate=%u bytes=%u vol_mb=%d dist=%.1f min=%.1f max=%.1f",
                   ld32(obj + 8), b->is_3d, b->has_pos_3d, b->mode_3d, b->looping,
                   b->channels, b->sample_rate, b->buf_bytes, b->volume_mb,
                   dist, b->min_dist, b->max_dist);
        }
    }
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}

static void dsb_stop(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    if (b) b->playing = 0;
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}

static void dsb_set_pos(X86Ctx *ctx)
{
    uint32_t obj = A(0), pos = A(1);
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(obj);
    if (b && b->buf_bytes) {
        uint32_t fb = (uint32_t)(b->channels ? b->channels : 2) * (uint32_t)(b->bits_per_sample ? b->bits_per_sample / 8u : 2);
        b->play_byte_cursor = pos % b->buf_bytes;
        b->pos_frames = fb ? (double)(b->play_byte_cursor / fb) : 0.0;
    }
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}

static void dsb_set_format(X86Ctx *ctx)
{
    uint32_t obj = A(0), wfx = A(1);
    if (!wfx) { RET(DSERR_INVALIDPARAM); return; }
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(obj);
    if (b) {
        b->channels = ld16(wfx + 2);
        b->sample_rate = ld32(wfx + 4);
        b->bits_per_sample = ld16(wfx + 14);
    }
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}

static void dsb_set_vol(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    if (b) b->volume_mb = (int32_t)A(1);
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}

static void dsb_set_pan(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    if (b) b->pan_mb = (int32_t)A(1);
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}

static void dsb_set_freq(X86Ctx *ctx)
{
    uint32_t f = A(1);
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    if (b && f) b->sample_rate = f;
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}

static void ds3d_get_vec(X86Ctx *ctx)
{
    if (A(1)) memset(rt_ptr(A(1)), 0, 12);
    RET(DS_OK);
}
static void ds3dl_get_dist(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    float v = g_listener.distance_factor;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), f32_to_u32(v));
    RET(DS_OK);
}
static void ds3dl_set_dist(X86Ctx *ctx)
{
    float v = u32_to_f32(A(1));
    if (isfinite(v) && v > 0.0f) {
        pthread_mutex_lock(&g_ds_lock);
        g_listener.distance_factor = v;
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3dl_get_dopp(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    float v = g_listener.doppler_factor;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), f32_to_u32(v));
    RET(DS_OK);
}
static void ds3dl_set_dopp(X86Ctx *ctx)
{
    float v = u32_to_f32(A(1));
    if (isfinite(v) && v >= 0.0f) {
        pthread_mutex_lock(&g_ds_lock);
        g_listener.doppler_factor = v;
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3dl_get_roll(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    float v = g_listener.rolloff_factor;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), f32_to_u32(v));
    RET(DS_OK);
}
static void ds3dl_set_roll(X86Ctx *ctx)
{
    float v = u32_to_f32(A(1));
    if (isfinite(v) && v >= 0.0f) {
        pthread_mutex_lock(&g_ds_lock);
        g_listener.rolloff_factor = v;
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3dl_get_pos(X86Ctx *ctx)
{
    uint32_t pv = A(1);
    if (pv) {
        pthread_mutex_lock(&g_ds_lock);
        st32(pv + 0, f32_to_u32(g_listener.pos[0]));
        st32(pv + 4, f32_to_u32(g_listener.pos[1]));
        st32(pv + 8, f32_to_u32(g_listener.pos[2]));
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3dl_set_pos(X86Ctx *ctx)
{
    float x = u32_to_f32(A(1)), y = u32_to_f32(A(2)), z = u32_to_f32(A(3));
    if (isfinite(x) && isfinite(y) && isfinite(z)) {
        pthread_mutex_lock(&g_ds_lock);
        g_listener.pos[0] = x; g_listener.pos[1] = y; g_listener.pos[2] = z;
        if (g_ds3d_log_list < 3) {
            g_ds3d_log_list++;
            rt_log("DS3D: listener pos=(%.2f, %.2f, %.2f) roll=%.2f dist=%.2f",
                   x, y, z, g_listener.rolloff_factor, g_listener.distance_factor);
        }
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3dl_get_ori(X86Ctx *ctx)
{
    uint32_t pf = A(1), pt = A(2);
    pthread_mutex_lock(&g_ds_lock);
    if (pf) {
        st32(pf + 0, f32_to_u32(g_listener.front[0]));
        st32(pf + 4, f32_to_u32(g_listener.front[1]));
        st32(pf + 8, f32_to_u32(g_listener.front[2]));
    }
    if (pt) {
        st32(pt + 0, f32_to_u32(g_listener.top[0]));
        st32(pt + 4, f32_to_u32(g_listener.top[1]));
        st32(pt + 8, f32_to_u32(g_listener.top[2]));
    }
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}
static void ds3dl_set_ori(X86Ctx *ctx)
{
    float fx = u32_to_f32(A(1)), fy = u32_to_f32(A(2)), fz = u32_to_f32(A(3));
    float tx = u32_to_f32(A(4)), ty = u32_to_f32(A(5)), tz = u32_to_f32(A(6));
    if (isfinite(fx) && isfinite(fy) && isfinite(fz) && isfinite(tx) && isfinite(ty) && isfinite(tz)) {
        pthread_mutex_lock(&g_ds_lock);
        g_listener.front[0] = fx; g_listener.front[1] = fy; g_listener.front[2] = fz;
        g_listener.top[0] = tx; g_listener.top[1] = ty; g_listener.top[2] = tz;
        update_listener_right();
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3dl_get_all(X86Ctx *ctx)
{
    uint32_t p = A(1);
    if (!p || ld32(p) < 64) { RET(DSERR_INVALIDPARAM); return; }
    memset(rt_ptr(p + 4), 0, 60);
    pthread_mutex_lock(&g_ds_lock);
    st32(p + 4,  f32_to_u32(g_listener.pos[0]));
    st32(p + 8,  f32_to_u32(g_listener.pos[1]));
    st32(p + 12, f32_to_u32(g_listener.pos[2]));
    st32(p + 28, f32_to_u32(g_listener.front[0]));
    st32(p + 32, f32_to_u32(g_listener.front[1]));
    st32(p + 36, f32_to_u32(g_listener.front[2]));
    st32(p + 40, f32_to_u32(g_listener.top[0]));
    st32(p + 44, f32_to_u32(g_listener.top[1]));
    st32(p + 48, f32_to_u32(g_listener.top[2]));
    st32(p + 52, f32_to_u32(g_listener.distance_factor));
    st32(p + 56, f32_to_u32(g_listener.rolloff_factor));
    st32(p + 60, f32_to_u32(g_listener.doppler_factor));
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}
static void ds3dl_set_all(X86Ctx *ctx)
{
    uint32_t p = A(1);
    if (!p || ld32(p) < 64) { RET(DSERR_INVALIDPARAM); return; }
    pthread_mutex_lock(&g_ds_lock);
    g_listener.pos[0] = u32_to_f32(ld32(p + 4));
    g_listener.pos[1] = u32_to_f32(ld32(p + 8));
    g_listener.pos[2] = u32_to_f32(ld32(p + 12));
    g_listener.front[0] = u32_to_f32(ld32(p + 28));
    g_listener.front[1] = u32_to_f32(ld32(p + 32));
    g_listener.front[2] = u32_to_f32(ld32(p + 36));
    g_listener.top[0] = u32_to_f32(ld32(p + 40));
    g_listener.top[1] = u32_to_f32(ld32(p + 44));
    g_listener.top[2] = u32_to_f32(ld32(p + 48));
    float df = u32_to_f32(ld32(p + 52));
    float rf = u32_to_f32(ld32(p + 56));
    float dp = u32_to_f32(ld32(p + 60));
    if (isfinite(df) && df > 0.0f) g_listener.distance_factor = df;
    if (isfinite(rf) && rf >= 0.0f) g_listener.rolloff_factor = rf;
    if (isfinite(dp) && dp >= 0.0f) g_listener.doppler_factor = dp;
    update_listener_right();
    if (g_ds3d_log_list < 3) {
        g_ds3d_log_list++;
        rt_log("DS3D: listener set_all pos=(%.2f, %.2f, %.2f) roll=%.2f dist=%.2f",
               g_listener.pos[0], g_listener.pos[1], g_listener.pos[2],
               g_listener.rolloff_factor, g_listener.distance_factor);
    }
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}
static void ds3db_get_pos(X86Ctx *ctx)
{
    uint32_t obj = A(0), pv = A(1);
    if (pv) {
        pthread_mutex_lock(&g_ds_lock);
        DsBuffer *b = buf_of(obj);
        if (b) {
            st32(pv + 0, f32_to_u32(b->pos_3d[0]));
            st32(pv + 4, f32_to_u32(b->pos_3d[1]));
            st32(pv + 8, f32_to_u32(b->pos_3d[2]));
        } else {
            memset(rt_ptr(pv), 0, 12);
        }
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3db_set_pos(X86Ctx *ctx)
{
    float x = u32_to_f32(A(1)), y = u32_to_f32(A(2)), z = u32_to_f32(A(3));
    if (isfinite(x) && isfinite(y) && isfinite(z)) {
        pthread_mutex_lock(&g_ds_lock);
        DsBuffer *b = buf_of(A(0));
        if (b) {
            b->is_3d = 1;
            b->has_pos_3d = 1;
            b->pos_3d[0] = x; b->pos_3d[1] = y; b->pos_3d[2] = z;
            if (g_ds3d_log_bufs < 10) {
                g_ds3d_log_bufs++;
                rt_log("DS3D: buf=%u pos=(%.2f, %.2f, %.2f) min=%.2f max=%.2f mode=%u",
                       ld32(A(0) + 8), x, y, z, b->min_dist, b->max_dist, b->mode_3d);
            }
        }
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3db_get_min(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    float v = b ? b->min_dist : 1.0f;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), f32_to_u32(v));
    RET(DS_OK);
}
static void ds3db_set_min(X86Ctx *ctx)
{
    float v = u32_to_f32(A(1));
    if (isfinite(v)) {
        if (v < 0.001f) v = 0.001f;
        pthread_mutex_lock(&g_ds_lock);
        DsBuffer *b = buf_of(A(0));
        if (b) {
            b->is_3d = 1;
            b->min_dist = v;
            if (b->max_dist < v) b->max_dist = v;
            if (g_ds3d_log_bufs < 10) {
                g_ds3d_log_bufs++;
                rt_log("DS3D: buf=%u min=%.2f max=%.2f pos=(%.2f, %.2f, %.2f)",
                       ld32(A(0) + 8), b->min_dist, b->max_dist, b->pos_3d[0], b->pos_3d[1], b->pos_3d[2]);
            }
        }
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3db_get_max(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    float v = b ? b->max_dist : 1e9f;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), f32_to_u32(v));
    RET(DS_OK);
}
static void ds3db_set_max(X86Ctx *ctx)
{
    float v = u32_to_f32(A(1));
    if (isfinite(v)) {
        pthread_mutex_lock(&g_ds_lock);
        DsBuffer *b = buf_of(A(0));
        if (b) {
            b->is_3d = 1;
            if (v < b->min_dist) v = b->min_dist;
            b->max_dist = v;
            if (g_ds3d_log_bufs < 10) {
                g_ds3d_log_bufs++;
                rt_log("DS3D: buf=%u max=%.2f min=%.2f pos=(%.2f, %.2f, %.2f)",
                       ld32(A(0) + 8), b->max_dist, b->min_dist, b->pos_3d[0], b->pos_3d[1], b->pos_3d[2]);
            }
        }
        pthread_mutex_unlock(&g_ds_lock);
    }
    RET(DS_OK);
}
static void ds3db_get_mode(X86Ctx *ctx)
{
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    uint32_t m = b ? b->mode_3d : 0u;
    pthread_mutex_unlock(&g_ds_lock);
    if (A(1)) st32(A(1), m);
    RET(DS_OK);
}
static void ds3db_set_mode(X86Ctx *ctx)
{
    uint32_t m = A(1);
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(A(0));
    if (b) b->mode_3d = m;
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}
static void ds3db_get_all(X86Ctx *ctx)
{
    uint32_t obj = A(0), p = A(1);
    if (!p || ld32(p) < 64) { RET(DSERR_INVALIDPARAM); return; }
    memset(rt_ptr(p + 4), 0, 60);
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(obj);
    if (b) {
        st32(p + 4,  f32_to_u32(b->pos_3d[0]));
        st32(p + 8,  f32_to_u32(b->pos_3d[1]));
        st32(p + 12, f32_to_u32(b->pos_3d[2]));
        st32(p + 28, 360u);
        st32(p + 32, 360u);
        st32(p + 44, 0x3F800000u);
        st32(p + 52, f32_to_u32(b->min_dist));
        st32(p + 56, f32_to_u32(b->max_dist));
        st32(p + 60, b->mode_3d);
    }
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}
static void ds3db_set_all(X86Ctx *ctx)
{
    uint32_t obj = A(0), p = A(1);
    if (!p || ld32(p) < 64) { RET(DSERR_INVALIDPARAM); return; }
    pthread_mutex_lock(&g_ds_lock);
    DsBuffer *b = buf_of(obj);
    if (b) {
        b->is_3d = 1;
        float x = u32_to_f32(ld32(p + 4));
        float y = u32_to_f32(ld32(p + 8));
        float z = u32_to_f32(ld32(p + 12));
        float mind = u32_to_f32(ld32(p + 52));
        float maxd = u32_to_f32(ld32(p + 56));
        uint32_t mode = ld32(p + 60);
        if (isfinite(x) && isfinite(y) && isfinite(z)) {
            b->has_pos_3d = 1;
            b->pos_3d[0] = x; b->pos_3d[1] = y; b->pos_3d[2] = z;
        }
        if (isfinite(mind)) b->min_dist = mind > 0.001f ? mind : 0.001f;
        if (isfinite(maxd)) b->max_dist = maxd >= b->min_dist ? maxd : b->min_dist;
        b->mode_3d = mode;
        if (g_ds3d_log_bufs < 10) {
            g_ds3d_log_bufs++;
            rt_log("DS3D: buf=%u set_all pos=(%.2f, %.2f, %.2f) min=%.2f max=%.2f mode=%u",
                   ld32(obj + 8), b->pos_3d[0], b->pos_3d[1], b->pos_3d[2],
                   b->min_dist, b->max_dist, b->mode_3d);
        }
    }
    pthread_mutex_unlock(&g_ds_lock);
    RET(DS_OK);
}

/* ---- COM vtable builder using permanent HleDef storage ---- */
typedef struct {
    int slot;
    const char *name;
    HleFn fn;
    uint8_t nargs;
} DsSlotDef;

static uint32_t make_ds_vtbl(const DsSlotDef *slots, size_t nslots, int total_slots)
{
    static int init_unimpl;
    static uint32_t unimpl;
    if (!init_unimpl) {
        static const HleDef d = {"ogd-dsound-com", "__ds_unimpl", ds_com_noop, 1};
        rt_hle_register(&d, 1);
        unimpl = rt_hle_thunk("ogd-dsound-com", "__ds_unimpl");
        init_unimpl = 1;
    }
    HleDef *defs = (HleDef *)calloc(nslots, sizeof(*defs));
    for (size_t i = 0; i < nslots; i++) {
        defs[i].dll = "ogd-dsound-com";
        defs[i].name = slots[i].name;
        defs[i].fn = slots[i].fn;
        defs[i].nargs = slots[i].nargs;
    }
    rt_hle_register(defs, nslots);
    uint32_t vtbl = rt_heap_alloc((uint32_t)(total_slots * 4), 1);
    for (int s = 0; s < total_slots; s++) st32(vtbl + (uint32_t)(s * 4), unimpl);
    for (size_t i = 0; i < nslots; i++) {
        uint32_t th = rt_hle_thunk("ogd-dsound-com", slots[i].name);
        if (th && slots[i].slot >= 0 && slots[i].slot < total_slots)
            st32(vtbl + (uint32_t)(slots[i].slot * 4), th);
    }
    return vtbl;
}

static void init_ds_vtables(void)
{
    if (vt_ds8) return;

    static const DsSlotDef ds8_slots[] = {
        {0,  "ds8_qi",          ds_com_qi,            3},
        {1,  "ds8_addref",      ds_com_addref,        1},
        {2,  "ds8_rel",         ds_com_release,       1},
        {3,  "ds8_create",      ds8_create_buffer,    4},
        {4,  "ds8_caps",        ds8_get_caps,         2},
        {5,  "ds8_dup",         ds8_duplicate_buffer, 3},
        {6,  "ds8_coop",        ds_com_noop,          3},
        {7,  "ds8_compact",     ds_com_noop,          1},
        {8,  "ds8_getspk",      ds8_get_speaker_cfg,  2},
        {9,  "ds8_setspk",      ds_com_noop,          2},
        {10, "ds8_init",        ds_com_noop,          2},
        {11, "ds8_verify",      ds_com_noop,          2},
    };
    static const DsSlotDef dsb8_slots[] = {
        {0,  "dsb_qi",          ds_com_qi,            3},
        {1,  "dsb_addref",      ds_com_addref,        1},
        {2,  "dsb_rel",         ds_com_release,       1},
        {3,  "dsb_caps",        dsb_get_caps,         2},
        {4,  "dsb_pos",         dsb_get_pos,          3},
        {5,  "dsb_getfmt",      dsb_get_format,       4},
        {6,  "dsb_getvol",      dsb_get_vol,          2},
        {7,  "dsb_getpan",      dsb_get_pan,          2},
        {8,  "dsb_getfreq",     dsb_get_freq,         2},
        {9,  "dsb_status",      dsb_get_status,       2},
        {10, "dsb_init",        ds_com_noop,          3},
        {11, "dsb_lock",        dsb_lock,             8},
        {12, "dsb_play",        dsb_play,             4},
        {13, "dsb_setpos",      dsb_set_pos,          2},
        {14, "dsb_setfmt",      dsb_set_format,       2},
        {15, "dsb_setvol",      dsb_set_vol,          2},
        {16, "dsb_setpan",      dsb_set_pan,          2},
        {17, "dsb_setfreq",     dsb_set_freq,         2},
        {18, "dsb_stop",        dsb_stop,             1},
        {19, "dsb_unlock",      dsb_unlock,           5},
        {20, "dsb_restore",     ds_com_noop,          1},
        {21, "dsb_setfx",       ds_com_noop,          4},
        {22, "dsb_acq",         ds_com_noop,          4},
        {23, "dsb_obj",         ds_com_noop,          5},
    };
    static const DsSlotDef ds3d_listener_slots[] = {
        {0,  "ds3dl_qi",        ds_com_qi,            3},
        {1,  "ds3dl_addref",    ds_com_addref,        1},
        {2,  "ds3dl_rel",       ds_com_release,       1},
        {3,  "ds3dl_getall",    ds3dl_get_all,        2},
        {4,  "ds3dl_getdist",   ds3dl_get_dist,       2},
        {5,  "ds3dl_getdopp",   ds3dl_get_dopp,       2},
        {6,  "ds3dl_getori",    ds3dl_get_ori,        3},
        {7,  "ds3dl_getpos",    ds3dl_get_pos,        2},
        {8,  "ds3dl_getroll",   ds3dl_get_roll,       2},
        {9,  "ds3dl_getvel",    ds3d_get_vec,         2},
        {10, "ds3dl_setall",    ds3dl_set_all,        3},
        {11, "ds3dl_setdist",   ds3dl_set_dist,       3},
        {12, "ds3dl_setdopp",   ds3dl_set_dopp,       3},
        {13, "ds3dl_setori",    ds3dl_set_ori,        8},
        {14, "ds3dl_setpos",    ds3dl_set_pos,        5},
        {15, "ds3dl_setroll",   ds3dl_set_roll,       3},
        {16, "ds3dl_setvel",    ds_com_noop,          5},
        {17, "ds3dl_commit",    ds_com_noop,          1},
    };
    static const DsSlotDef ds3d_buf_slots[] = {
        {0,  "ds3db_qi",        ds_com_qi,            3},
        {1,  "ds3db_addref",    ds_com_addref,        1},
        {2,  "ds3db_rel",       ds_com_release,       1},
        {3,  "ds3db_getall",    ds3db_get_all,        2},
        {4,  "ds3db_getca",     ds_com_noop,          3},
        {5,  "ds3db_getco",     ds3d_get_vec,         2},
        {6,  "ds3db_getcov",    ds_com_noop,          2},
        {7,  "ds3db_getmax",    ds3db_get_max,        2},
        {8,  "ds3db_getmin",    ds3db_get_min,        2},
        {9,  "ds3db_getmode",   ds3db_get_mode,       2},
        {10, "ds3db_getpos",    ds3db_get_pos,        2},
        {11, "ds3db_getvel",    ds3d_get_vec,         2},
        {12, "ds3db_setall",    ds3db_set_all,        3},
        {13, "ds3db_setca",     ds_com_noop,          4},
        {14, "ds3db_setco",     ds_com_noop,          5},
        {15, "ds3db_setcov",    ds_com_noop,          3},
        {16, "ds3db_setmax",    ds3db_set_max,        3},
        {17, "ds3db_setmin",    ds3db_set_min,        3},
        {18, "ds3db_setmode",   ds3db_set_mode,       3},
        {19, "ds3db_setpos",    ds3db_set_pos,        5},
        {20, "ds3db_setvel",    ds_com_noop,          5},
    };

    vt_ds8           = make_ds_vtbl(ds8_slots,           sizeof(ds8_slots) / sizeof(*ds8_slots),                     12);
    vt_dsb8          = make_ds_vtbl(dsb8_slots,          sizeof(dsb8_slots) / sizeof(*dsb8_slots),                   26);
    vt_ds3d_listener = make_ds_vtbl(ds3d_listener_slots, sizeof(ds3d_listener_slots) / sizeof(*ds3d_listener_slots), 18);
    vt_ds3d_buf      = make_ds_vtbl(ds3d_buf_slots,      sizeof(ds3d_buf_slots) / sizeof(*ds3d_buf_slots),           22);
}

/* ---- dsound.dll exports ---- */
static void ds_enum_a(X86Ctx *ctx)
{
    uint32_t cb = A(0), user = A(1);
    if (!cb) { RET(DSERR_INVALIDPARAM); return; }
    static uint32_t descr, drv;
    if (!descr) {
        const char *d = "Open Grim Dawn Audio Device";
        descr = rt_heap_alloc((uint32_t)strlen(d) + 1u, 0);
        memcpy(rt_ptr(descr), d, strlen(d) + 1u);
        const char *m = "ogd_dsound.drv";
        drv = rt_heap_alloc((uint32_t)strlen(m) + 1u, 0);
        memcpy(rt_ptr(drv), m, strlen(m) + 1u);
    }
    uint32_t args[4] = {0u, descr, drv, user};
    rt_call(ctx, cb, 4, args);
    RET(DS_OK);
}

static void ds_cap_enum_a(X86Ctx *ctx)
{
    (void)ctx;
    RET(DS_OK);
}

static void ds_create8(X86Ctx *ctx)
{
    static int logged = 0;
    if (!logged) {
        rt_log("MILESTONE DirectSoundCreate8 enter");
        logged = 1;
    }
    uint32_t ppDS = A(1);
    if (!ppDS) { RET(DSERR_INVALIDPARAM); return; }
    init_ds_vtables();
    st32(ppDS, make_com_obj(vt_ds8, 0));
    RET(DS_OK);
}

static void ds_cap_create8(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), 0);
    RET(DSERR_NODRIVER);
}

void ogd_dsound_register(void)
{
    static const HleDef defs[] = {
        {"dsound.dll", "#2",  ds_enum_a,     2},
        {"dsound.dll", "#7",  ds_cap_enum_a, 2},
        {"dsound.dll", "#11", ds_create8,    3},
        {"dsound.dll", "#12", ds_cap_create8,3},
    };
    rt_hle_register(defs, sizeof(defs) / sizeof(*defs));
}
