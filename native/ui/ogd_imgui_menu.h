#ifndef OGD_IMGUI_MENU_H
#define OGD_IMGUI_MENU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ogd_imgui_init(int width, int height);
void ogd_imgui_resize(int width, int height);
void ogd_imgui_shutdown(void);

void ogd_imgui_toggle(void);
void ogd_imgui_set_open(int open);
int  ogd_imgui_is_open(void);
void ogd_imgui_set_in_game(int in_game);
void ogd_imgui_set_update_status(const char *label, const char *url);

/* Returns 1 if ImGui consumed the input event (either the top-left Menu pill or the open overlay). */
int  ogd_imgui_on_touch(int action, int x, int y, int view_w, int view_h);
int  ogd_imgui_on_key(int keycode, int down);
int  ogd_imgui_on_axis(float lx, float ly, float hx, float hy);
void ogd_imgui_on_mouse(float x, float y, int has_btn, int down);

/* Renderer telemetry & font atlas handshake */
void ogd_imgui_set_stats(float fps, int draws, int hw_bc, int present_mode, const char *gpu_name);
void ogd_imgui_get_font_rgba8(unsigned char **out_pixels, int *out_w, int *out_h);
void ogd_imgui_set_font_tex_id(uint64_t tex_id);

typedef struct OgdImVert {
    float x, y;
    float u, v;
    uint32_t col;
} OgdImVert;

typedef struct OgdImCmd {
    uint32_t elem_count;
    uint32_t idx_offset;
    int32_t  vtx_offset;
    float    clip_x, clip_y, clip_z, clip_w;
} OgdImCmd;

typedef struct OgdImFrame {
    const OgdImVert *vtx;
    uint32_t vtx_count;
    const uint16_t *idx;
    uint32_t idx_count;
    const OgdImCmd *cmds;
    uint32_t cmd_count;
    float disp_pos_x, disp_pos_y;
    float disp_size_x, disp_size_y;
} OgdImFrame;

/* Build frame on the render thread. Returns 1 and fills out_frame if there is geometry to draw. */
int  ogd_imgui_build_c_frame(OgdImFrame *out_frame);

#ifdef __cplusplus
}
#endif

#endif
