/* Real libvorbisfile.dll HLE implementation backed by vendored stb_vorbis.
 * Restores Grim Dawn's .ogg music streaming (DS8OggStreamThread in DS8Sound.dll)
 * across both GOG and Steam builds.
 */
#include "rt.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define STB_VORBIS_NO_STDIO 1
#define STB_VORBIS_NO_PUSHDATA_API 1
#include "stb_vorbis.c"

#define A(i) rt_arg(ctx, (i))
#define RET(v) (ctx->eax = (uint32_t)(v))
#define RET64(v) do { \
    uint64_t r64_ = (uint64_t)(v); \
    ctx->eax = (uint32_t)r64_; \
    ctx->edx = (uint32_t)(r64_ >> 32); \
} while (0)

#define OGD_VORBIS_MAX_SLOTS 64
#define OGD_VORBIS_MAX_BYTES (64u * 1024u * 1024u)

typedef struct {
    int in_use;
    uint32_t vf_guest;
    uint32_t datasource;
    uint32_t close_func;
    uint32_t guest_info;
    uint8_t *ogg_data;
    size_t ogg_len;
    stb_vorbis *v;
    int channels;
    uint32_t rate;
    uint32_t cur_sample;
    uint32_t total_samples;
} OgdVorbisSlot;

static pthread_mutex_t g_ov_lock = PTHREAD_MUTEX_INITIALIZER;
static OgdVorbisSlot g_ov_slots[OGD_VORBIS_MAX_SLOTS];
static uint32_t g_ov_open_logs = 0;

static uint32_t ov_call_cdecl(X86Ctx *ctx, uint32_t fn, int nargs, const uint32_t *args)
{
    X86Ctx saved = *ctx;
    uint32_t sp = saved.esp;
    for (int i = nargs - 1; i >= 0; --i) {
        sp -= 4u;
        sts32(sp, args[i]);
    }
    sp -= 4u;
    sts32(sp, 0xFEFFFFF0u);
    ctx->esp = sp;
    x86_dispatch(ctx, fn);
    uint32_t ret = ctx->eax;
    *ctx = saved;
    return ret;
}

static OgdVorbisSlot *ov_find_slot_locked(uint32_t vf_guest)
{
    if (!vf_guest) return NULL;
    for (int i = 0; i < OGD_VORBIS_MAX_SLOTS; ++i) {
        if (g_ov_slots[i].in_use && g_ov_slots[i].vf_guest == vf_guest) {
            return &g_ov_slots[i];
        }
    }
    return NULL;
}

static uint64_t ov_approx_byte_offset(const OgdVorbisSlot *slot)
{
    if (slot->ogg_len <= 1u || slot->cur_sample == 0u || slot->total_samples == 0u) {
        return 0ull;
    }
    uint64_t max_active = (uint64_t)slot->ogg_len - 1ull;
    uint64_t off = ((uint64_t)slot->cur_sample * (uint64_t)slot->ogg_len) /
                   (uint64_t)slot->total_samples;
    if (off < 1ull) off = 1ull;
    if (off > max_active) off = max_active;
    return off;
}

static void ov_free_slot_resources(OgdVorbisSlot *slot)
{
    if (slot->v) {
        stb_vorbis_close(slot->v);
        slot->v = NULL;
    }
    free(slot->ogg_data);
    slot->ogg_data = NULL;
    slot->ogg_len = 0;
    if (slot->guest_info) {
        rt_heap_free(slot->guest_info);
        slot->guest_info = 0;
    }
}

void ogd_ov_open_callbacks(X86Ctx *ctx)
{
    uint32_t datasource = A(0);
    uint32_t vf_guest   = A(1);
    uint32_t initial    = A(2);
    uint32_t ibytes     = A(3);
    uint32_t read_func  = A(4);
    uint32_t close_func = A(6);

    if (!vf_guest || !read_func) {
        RET((uint32_t)-1);
        return;
    }

    size_t cap = (ibytes > 65536u) ? (size_t)ibytes : 262144u;
    size_t len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
        RET((uint32_t)-1);
        return;
    }
    if (initial && ibytes > 0u) {
        memcpy(buf, rt_ptr(initial), (size_t)ibytes);
        len = (size_t)ibytes;
    }

    const uint32_t chunk_bytes = 65536u;
    uint32_t scratch = rt_heap_alloc(chunk_bytes, 0);
    if (!scratch) {
        free(buf);
        RET((uint32_t)-1);
        return;
    }

    for (;;) {
        uint32_t args[4] = { scratch, 1u, chunk_bytes, datasource };
        uint32_t got = ov_call_cdecl(ctx, read_func, 4, args);
        if (got == 0u || got > chunk_bytes) break;
        if (len + (size_t)got > OGD_VORBIS_MAX_BYTES) break;
        if (len + (size_t)got > cap) {
            size_t new_cap = cap * 2u;
            while (new_cap < len + (size_t)got) new_cap *= 2u;
            uint8_t *nb = (uint8_t *)realloc(buf, new_cap);
            if (!nb) {
                rt_heap_free(scratch);
                free(buf);
                RET((uint32_t)-1);
                return;
            }
            buf = nb;
            cap = new_cap;
        }
        memcpy(buf + len, rt_ptr(scratch), (size_t)got);
        len += (size_t)got;
    }
    rt_heap_free(scratch);

    if (len == 0u) {
        free(buf);
        RET((uint32_t)-1);
        return;
    }

    int err = 0;
    stb_vorbis *v = stb_vorbis_open_memory(buf, (int)len, &err, NULL);
    if (!v) {
        rt_log("OGD_VORBIS: stb_vorbis_open_memory failed err=%d len=%zu", err, len);
        free(buf);
        RET((uint32_t)-1);
        return;
    }

    stb_vorbis_info info = stb_vorbis_get_info(v);
    uint32_t total = stb_vorbis_stream_length_in_samples(v);
    uint32_t guest_info = rt_heap_alloc(32u, 1);
    if (!guest_info) {
        stb_vorbis_close(v);
        free(buf);
        RET((uint32_t)-1);
        return;
    }
    st32(guest_info + 4u, (uint32_t)info.channels);
    st32(guest_info + 8u, (uint32_t)info.sample_rate);

    OgdVorbisSlot old_slot = {0};
    int had_old = 0;
    int placed = 0;

    pthread_mutex_lock(&g_ov_lock);
    OgdVorbisSlot *slot = ov_find_slot_locked(vf_guest);
    if (slot) {
        old_slot = *slot;
        had_old = 1;
    } else {
        for (int i = 0; i < OGD_VORBIS_MAX_SLOTS; ++i) {
            if (!g_ov_slots[i].in_use) {
                slot = &g_ov_slots[i];
                break;
            }
        }
    }
    if (slot) {
        memset(slot, 0, sizeof(*slot));
        slot->in_use = 1;
        slot->vf_guest = vf_guest;
        slot->datasource = datasource;
        slot->close_func = close_func;
        slot->guest_info = guest_info;
        slot->ogg_data = buf;
        slot->ogg_len = len;
        slot->v = v;
        slot->channels = info.channels;
        slot->rate = info.sample_rate;
        slot->cur_sample = 0u;
        slot->total_samples = total;
        placed = 1;
    }
    pthread_mutex_unlock(&g_ov_lock);

    if (had_old) {
        ov_free_slot_resources(&old_slot);
    }
    if (!placed) {
        stb_vorbis_close(v);
        free(buf);
        rt_heap_free(guest_info);
        RET((uint32_t)-1);
        return;
    }

    /* Populate guest OggVorbis_File header fields read directly by DS8Sound.dll
     * (vf+0x08 offset, vf+0x10 end; DS8OggStreamThread checks offset == end for EOF). */
    st32(vf_guest + 0x00u, datasource);
    st32(vf_guest + 0x04u, 1u);
    st64(vf_guest + 0x08u, 0ull);
    st64(vf_guest + 0x10u, (uint64_t)len);

    if (g_ov_open_logs < 8u) {
        ++g_ov_open_logs;
        rt_log("OGD_VORBIS: opened vf=%#x bytes=%zu ch=%d rate=%u samples=%u",
               vf_guest, len, info.channels, info.sample_rate, total);
    }
    RET(0);
}

void ogd_ov_info(X86Ctx *ctx)
{
    uint32_t vf_guest = A(0);
    uint32_t res = 0u;
    pthread_mutex_lock(&g_ov_lock);
    OgdVorbisSlot *slot = ov_find_slot_locked(vf_guest);
    if (slot) res = slot->guest_info;
    pthread_mutex_unlock(&g_ov_lock);
    RET(res);
}

void ogd_ov_pcm_total(X86Ctx *ctx)
{
    uint32_t vf_guest = A(0);
    int64_t total = -1;
    pthread_mutex_lock(&g_ov_lock);
    OgdVorbisSlot *slot = ov_find_slot_locked(vf_guest);
    if (slot) total = (int64_t)slot->total_samples;
    pthread_mutex_unlock(&g_ov_lock);
    RET64((uint64_t)total);
}

void ogd_ov_read(X86Ctx *ctx)
{
    uint32_t vf_guest  = A(0);
    uint32_t out_buf   = A(1);
    int32_t  length    = (int32_t)A(2);
    uint32_t bigendian = A(3);
    uint32_t bitstream = A(6);

    if (!out_buf || length < 2) {
        RET(0);
        return;
    }

    int32_t bytes_written = 0;
    uint64_t new_off = 0ull;
    int update_off = 0;
    pthread_mutex_lock(&g_ov_lock);
    OgdVorbisSlot *slot = ov_find_slot_locked(vf_guest);
    if (slot && slot->v && slot->channels > 0) {
        short *dst = (short *)rt_ptr(out_buf);
        int max_shorts = length / 2;
        if (max_shorts >= slot->channels) {
            int samples = stb_vorbis_get_samples_short_interleaved(
                slot->v, slot->channels, dst, max_shorts);
            if (samples > 0) {
                int total_shorts = samples * slot->channels;
                if (bigendian) {
                    for (int i = 0; i < total_shorts; ++i) {
                        uint16_t u = (uint16_t)dst[i];
                        dst[i] = (short)((u >> 8) | (u << 8));
                    }
                }
                slot->cur_sample += (uint32_t)samples;
                bytes_written = total_shorts * 2;
                new_off = ov_approx_byte_offset(slot);
                update_off = 1;
            } else {
                new_off = (uint64_t)slot->ogg_len;
                update_off = 1;
            }
        }
    }
    pthread_mutex_unlock(&g_ov_lock);

    if (update_off && vf_guest) st64(vf_guest + 0x08u, new_off);
    if (bitstream) st32(bitstream, 0u);
    RET((uint32_t)bytes_written);
}

void ogd_ov_time_seek(X86Ctx *ctx)
{
    uint32_t vf_guest = A(0);
    double s = ldd(ctx->esp + 8u);
    int ret = -1;
    uint64_t seek_off = 0ull;
    int update_off = 0;

    pthread_mutex_lock(&g_ov_lock);
    OgdVorbisSlot *slot = ov_find_slot_locked(vf_guest);
    if (slot && slot->v && slot->rate > 0u) {
        uint32_t sample = 0u;
        if (s > 0.0) {
            double target = s * (double)slot->rate;
            if (target >= (double)slot->total_samples) {
                sample = slot->total_samples > 0u ? slot->total_samples - 1u : 0u;
            } else {
                sample = (uint32_t)target;
            }
        }
        int ok = (sample == 0u) ? stb_vorbis_seek_start(slot->v)
                                : stb_vorbis_seek(slot->v, sample);
        if (ok) {
            slot->cur_sample = sample;
            seek_off = ov_approx_byte_offset(slot);
            update_off = 1;
            ret = 0;
        }
    }
    pthread_mutex_unlock(&g_ov_lock);
    if (update_off && vf_guest) st64(vf_guest + 0x08u, seek_off);
    RET((uint32_t)ret);
}

void ogd_ov_time_tell(X86Ctx *ctx)
{
    uint32_t vf_guest = A(0);
    double sec = 0.0;
    pthread_mutex_lock(&g_ov_lock);
    OgdVorbisSlot *slot = ov_find_slot_locked(vf_guest);
    if (slot && slot->rate > 0u) {
        sec = (double)slot->cur_sample / (double)slot->rate;
    }
    pthread_mutex_unlock(&g_ov_lock);
    x87_push(ctx, sec);
    RET(0);
}

void ogd_ov_clear(X86Ctx *ctx)
{
    uint32_t vf_guest = A(0);
    OgdVorbisSlot detached = {0};
    int found = 0;

    pthread_mutex_lock(&g_ov_lock);
    OgdVorbisSlot *slot = ov_find_slot_locked(vf_guest);
    if (slot) {
        detached = *slot;
        memset(slot, 0, sizeof(*slot));
        found = 1;
    }
    pthread_mutex_unlock(&g_ov_lock);

    if (found) {
        if (vf_guest) {
            st64(vf_guest + 0x00u, 0ull);
            st64(vf_guest + 0x08u, 0ull);
            st64(vf_guest + 0x10u, 0ull);
        }
        ov_free_slot_resources(&detached);
        if (detached.close_func) {
            ov_call_cdecl(ctx, detached.close_func, 1, &detached.datasource);
        }
    }
    RET(0);
}
