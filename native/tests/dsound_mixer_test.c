/* Unit test for DirectSound8 COM vtables + PCM16 48 kHz software mixer (ogd_dsound.c). */
#include "rt.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void rt_kernel32_register(void);
void rt_sync_register(void);
void ogd_dsound_register(void);
void ogd_dsound_mix(int16_t *out, uint32_t frames);

int rt_stub_for(const char *dll, const char *name, HleFn *fn, uint8_t *nargs, int *is_data)
{
    (void)dll; (void)name; (void)fn; (void)nargs; (void)is_data;
    return 0;
}

static uint32_t com_call(X86Ctx *ctx, uint32_t obj, uint32_t slot, int nargs, const uint32_t *rest)
{
    uint32_t vtbl = ld32(obj);
    uint32_t fn = ld32(vtbl + slot * 4u);
    uint32_t args[12];
    args[0] = obj;
    for (int i = 0; i < nargs; i++) args[i + 1] = rest[i];
    return rt_call(ctx, fn, 1 + nargs, args);
}

int main(void)
{
    rt_mem_init();
    rt_kernel32_register();
    rt_sync_register();
    ogd_dsound_register();

    RtThread *th = rt_thread_create_main(256u * 1024u);
    X86Ctx *ctx = &th->ctx;

    uint32_t ppDS = rt_heap_alloc(4, 1);
    uint32_t ds_create_args[3] = {0u, ppDS, 0u};
    uint32_t hr = rt_call(ctx, rt_hle_thunk("dsound.dll", "#11"), 3, ds_create_args);
    assert(hr == 0);
    uint32_t ds = ld32(ppDS);
    assert(ds != 0);

    /* Create 44.1 kHz 16-bit stereo 1-second secondary buffer (176400 bytes). */
    const uint32_t rate = 44100u;
    const uint32_t ch = 2u;
    const uint32_t frames_src = rate;
    const uint32_t buf_bytes = frames_src * ch * 2u;

    uint32_t wfx = rt_heap_alloc(20, 1);
    st16(wfx + 0, 1u);               /* WAVE_FORMAT_PCM */
    st16(wfx + 2, (uint16_t)ch);
    st32(wfx + 4, rate);
    st32(wfx + 8, rate * ch * 2u);
    st16(wfx + 12, (uint16_t)(ch * 2u));
    st16(wfx + 14, 16u);
    st16(wfx + 16, 0u);

    uint32_t desc = rt_heap_alloc(36, 1);
    st32(desc + 0, 36u);
    st32(desc + 4, 0x80u /* DSBCAPS_CTRLVOLUME */);
    st32(desc + 8, buf_bytes);
    st32(desc + 16, wfx);

    uint32_t ppBuf = rt_heap_alloc(4, 1);
    uint32_t cb_args[3] = {desc, ppBuf, 0u};
    hr = com_call(ctx, ds, 3, 3, cb_args);
    assert(hr == 0);
    uint32_t dsb = ld32(ppBuf);
    assert(dsb != 0);

    /* Lock entire buffer and write 440 Hz sine wave at 16000 peak amplitude. */
    uint32_t p1 = rt_heap_alloc(4, 1), b1 = rt_heap_alloc(4, 1);
    uint32_t p2 = rt_heap_alloc(4, 1), b2 = rt_heap_alloc(4, 1);
    uint32_t lock_args[7] = {0u, buf_bytes, p1, b1, p2, b2, 0u};
    hr = com_call(ctx, dsb, 11, 7, lock_args);
    assert(hr == 0);
    uint32_t ptr1 = ld32(p1), len1 = ld32(b1);
    assert(ptr1 != 0 && len1 == buf_bytes && ld32(b2) == 0);

    int16_t *pcm = (int16_t *)rt_ptr(ptr1);
    for (uint32_t i = 0; i < frames_src; i++) {
        double phase = 2.0 * 3.14159265358979323846 * 440.0 * (double)i / (double)rate;
        int16_t s = (int16_t)(sin(phase) * 16000.0);
        pcm[i * 2u + 0u] = s;
        pcm[i * 2u + 1u] = s;
    }

    uint32_t unlock_args[4] = {ptr1, len1, 0u, 0u};
    hr = com_call(ctx, dsb, 19, 4, unlock_args);
    assert(hr == 0);

    /* Set full volume (0 mB) and Play looping. */
    uint32_t vol0 = 0u;
    assert(com_call(ctx, dsb, 15, 1, &vol0) == 0);
    uint32_t play_args[3] = {0u, 0u, 1u /* DSBPLAY_LOOPING */};
    assert(com_call(ctx, dsb, 12, 3, play_args) == 0);

    /* Mix 480 frames (10 ms @ 48 kHz) -> expect non-zero sine output & cursor advance. */
    int16_t out[480 * 2];
    ogd_dsound_mix(out, 480);
    int peak = 0;
    for (int i = 0; i < 480 * 2; i++) {
        int a = out[i] < 0 ? -out[i] : out[i];
        if (a > peak) peak = a;
    }
    assert(peak > 12000 && peak <= 16050);

    uint32_t pPlay = rt_heap_alloc(4, 1), pWrite = rt_heap_alloc(4, 1);
    uint32_t pos_args[2] = {pPlay, pWrite};
    assert(com_call(ctx, dsb, 4, 2, pos_args) == 0);
    uint32_t play_cur = ld32(pPlay);
    /* Expected cursor around 441 frames * 4 bytes = 1764 bytes */
    assert(play_cur >= 1600u && play_cur <= 2200u);

    /* Mute (-10000 mB) and verify silence. */
    uint32_t vol_mute = (uint32_t)-10000;
    assert(com_call(ctx, dsb, 15, 1, &vol_mute) == 0);
    ogd_dsound_mix(out, 480);
    int mute_peak = 0;
    for (int i = 0; i < 480 * 2; i++) {
        int a = out[i] < 0 ? -out[i] : out[i];
        if (a > mute_peak) mute_peak = a;
    }
    assert(mute_peak == 0);

    /* Stop + Release. */
    assert(com_call(ctx, dsb, 18, 0, NULL) == 0);
    com_call(ctx, dsb, 2, 0, NULL);
    com_call(ctx, ds, 2, 0, NULL);

    printf("dsound_mixer_test PASS: peak=%d play_cursor=%u mute_peak=%d\n",
           peak, play_cur, mute_peak);
    return 0;
}
