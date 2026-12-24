#ifndef OGD_TOUCH_LAYOUT_H
#define OGD_TOUCH_LAYOUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    OGD_TB_A = 0,
    OGD_TB_B,
    OGD_TB_X,
    OGD_TB_Y,
    OGD_TB_LB,
    OGD_TB_LT,
    OGD_TB_RB,
    OGD_TB_RT,
    OGD_TB_DUP,
    OGD_TB_DDOWN,
    OGD_TB_DLEFT,
    OGD_TB_DRIGHT,
    OGD_TB_BACK,
    OGD_TB_START,
    OGD_TB_L3,
    OGD_TB_R3,
    OGD_TB_COUNT = 16
};

typedef struct {
    float x;
    float y;
    float r;
    uint16_t xinput_bit;
    int is_lt;
    int is_rt;
    const char *label;
} OgdTouchBtnSpec;

typedef struct {
    float stick_x;
    float stick_y;
    float stick_r;
    float knob_r;
    OgdTouchBtnSpec btns[OGD_TB_COUNT];
} OgdTouchLayout;

typedef struct {
    int active;
    float opacity;
    float scale;
    float stick_nx;
    float stick_ny;
    uint32_t pressed_mask;
} OgdTouchRenderState;

static inline void ogd_touch_set_btn(OgdTouchBtnSpec *b, float x, float y, float r,
                                     uint16_t xinput_bit, int is_lt, int is_rt, const char *label)
{
    b->x = x;
    b->y = y;
    b->r = r;
    b->xinput_bit = xinput_bit;
    b->is_lt = is_lt;
    b->is_rt = is_rt;
    b->label = label;
}

static inline void ogd_touch_compute_layout(float w, float h, float scale, OgdTouchLayout *out)
{
    if (scale < 0.75f) scale = 0.75f;
    if (scale > 1.40f) scale = 1.40f;
    float u = h * scale;

    out->stick_x = 0.125f * w;
    out->stick_y = 0.72f * h;
    out->stick_r = 0.115f * u;
    out->knob_r = 0.044f * u;

    float fx = 0.86f * w;
    float fy = 0.72f * h;
    float fo = 0.095f * u;
    float fr = 0.045f * u;

    ogd_touch_set_btn(&out->btns[OGD_TB_A], fx, fy + fo, fr, 0x1000u, 0, 0, "A");
    ogd_touch_set_btn(&out->btns[OGD_TB_B], fx + fo, fy, fr, 0x2000u, 0, 0, "B");
    ogd_touch_set_btn(&out->btns[OGD_TB_X], fx - fo, fy, fr, 0x4000u, 0, 0, "X");
    ogd_touch_set_btn(&out->btns[OGD_TB_Y], fx, fy - fo, fr, 0x8000u, 0, 0, "Y");

    float sr = 0.038f * u;
    ogd_touch_set_btn(&out->btns[OGD_TB_LB], 0.08f * w, 0.44f * h, sr, 0x0100u, 0, 0, "LB");
    ogd_touch_set_btn(&out->btns[OGD_TB_LT], 0.17f * w, 0.44f * h, sr, 0u, 1, 0, "LT");
    ogd_touch_set_btn(&out->btns[OGD_TB_RB], 0.81f * w, 0.44f * h, sr, 0x0200u, 0, 0, "RB");
    ogd_touch_set_btn(&out->btns[OGD_TB_RT], 0.90f * w, 0.44f * h, sr, 0u, 0, 1, "RT");

    float dx = 0.275f * w;
    float dy = 0.83f * h;
    float doff = 0.058f * u;
    float dr = 0.029f * u;
    ogd_touch_set_btn(&out->btns[OGD_TB_DUP],    dx, dy - doff, dr, 0x0001u, 0, 0, "^");
    ogd_touch_set_btn(&out->btns[OGD_TB_DDOWN],  dx, dy + doff, dr, 0x0002u, 0, 0, "v");
    ogd_touch_set_btn(&out->btns[OGD_TB_DLEFT],  dx - doff, dy, dr, 0x0004u, 0, 0, "<");
    ogd_touch_set_btn(&out->btns[OGD_TB_DRIGHT], dx + doff, dy, dr, 0x0008u, 0, 0, ">");

    float mr = 0.032f * u;
    ogd_touch_set_btn(&out->btns[OGD_TB_BACK],  0.43f * w, 0.91f * h, mr, 0x0020u, 0, 0, "INV");
    ogd_touch_set_btn(&out->btns[OGD_TB_START], 0.57f * w, 0.91f * h, mr, 0x0010u, 0, 0, "MENU");

    float l3r = sr * 0.88f;
    ogd_touch_set_btn(&out->btns[OGD_TB_L3], 0.08f * w, 0.30f * h, l3r, 0x0040u, 0, 0, "L3");
    ogd_touch_set_btn(&out->btns[OGD_TB_R3], 0.90f * w, 0.30f * h, l3r, 0x0080u, 0, 0, "R3");
}

#ifdef __cplusplus
}
#endif

#endif
