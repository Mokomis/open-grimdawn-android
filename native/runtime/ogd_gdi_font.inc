/* Real GDI32 TrueType font rasterizer for OpenGrimDawn using stb_truetype.h.
 * Engine.dll uses GDI bitmap DIB rasterization (AddFontMemResourceEx,
 * CreateFontIndirectA, CreateCompatibleDC, CreateBitmap, SelectObject,
 * FillRect, GetTextMetricsW, GetCharABCWidthsW, GetTextExtentPoint32W,
 * TextOutW, GetDIBits) for TrueType fonts such as fonts/credits.fnt. */

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "../third_party/stb_truetype.h"
#include <ctype.h>
#include <math.h>

#define OGD_MAX_TTF_FONTS   64
#define OGD_MAX_HFONTS      256
#define OGD_MAX_HBITMAPS    32
#define OGD_MAX_HDCS        32

#define OGD_HTYPE_MASK      0xFF000000u
#define OGD_HTYPE_TTF       0x61000000u
#define OGD_HTYPE_HFONT     0x62000000u
#define OGD_HTYPE_HBITMAP   0x63000000u
#define OGD_HTYPE_HDC       0x64000000u

typedef struct {
    uint8_t *data;
    size_t size;
    stbtt_fontinfo info;
    char family[64];
    int ascent;
    int descent;
    int line_gap;
    int ix0, iy0, ix1, iy1;
    int valid;
} OgdTtfFont;

typedef struct {
    int ttf_idx;
    int px_height;
    int valid;
} OgdHFont;

typedef struct {
    int w;
    int h;
    uint32_t *pixels;
    int valid;
} OgdHBitmap;

typedef struct {
    uint32_t hfont;
    uint32_t hbmp;
    int valid;
} OgdHDC;

static OgdTtfFont g_ttf_fonts[OGD_MAX_TTF_FONTS];
static OgdHFont   g_hfonts[OGD_MAX_HFONTS];
static OgdHBitmap g_hbitmaps[OGD_MAX_HBITMAPS];
static OgdHDC     g_hdcs[OGD_MAX_HDCS];

static int ogd_strcasestr_ci(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

static void ogd_extract_ttf_family(const stbtt_fontinfo *info, char *out, size_t cap)
{
    out[0] = '\0';
    int len = 0;
    /* Try Windows Unicode BMP (platform 3, encoding 1, lang 0x0409 or 0) for nameID 1 then 4 */
    const int ids[2] = { 1, 4 };
    for (int id_i = 0; id_i < 2 && !out[0]; id_i++) {
        const char *s = stbtt_GetFontNameString(info, &len, 3, 1, 0x0409, ids[id_i]);
        if (!s || len <= 0)
            s = stbtt_GetFontNameString(info, &len, 3, 1, 0, ids[id_i]);
        if (s && len >= 2) {
            size_t o = 0;
            for (int i = 0; i + 1 < len && o + 1 < cap; i += 2) {
                uint16_t ch = ((uint8_t)s[i] << 8) | (uint8_t)s[i + 1];
                if (ch >= 0x20 && ch < 0x7F) out[o++] = (char)ch;
            }
            out[o] = '\0';
        }
    }
    /* Fallback: Macintosh Roman (platform 1, encoding 0) */
    for (int id_i = 0; id_i < 2 && !out[0]; id_i++) {
        const char *s = stbtt_GetFontNameString(info, &len, 1, 0, 0, ids[id_i]);
        if (s && len > 0) {
            size_t o = 0;
            for (int i = 0; i < len && o + 1 < cap; i++) {
                if ((unsigned char)s[i] >= 0x20 && (unsigned char)s[i] < 0x7F)
                    out[o++] = s[i];
            }
            out[o] = '\0';
        }
    }
}

static OgdTtfFont *ogd_get_ttf(int idx)
{
    if (idx < 0 || idx >= OGD_MAX_TTF_FONTS || !g_ttf_fonts[idx].valid) return NULL;
    return &g_ttf_fonts[idx];
}

static OgdHFont *ogd_lookup_hfont(uint32_t h)
{
    if ((h & OGD_HTYPE_MASK) != OGD_HTYPE_HFONT) return NULL;
    uint32_t idx = h & ~OGD_HTYPE_MASK;
    if (idx >= OGD_MAX_HFONTS || !g_hfonts[idx].valid) return NULL;
    return &g_hfonts[idx];
}

static OgdHBitmap *ogd_lookup_hbmp(uint32_t h)
{
    if ((h & OGD_HTYPE_MASK) != OGD_HTYPE_HBITMAP) return NULL;
    uint32_t idx = h & ~OGD_HTYPE_MASK;
    if (idx >= OGD_MAX_HBITMAPS || !g_hbitmaps[idx].valid) return NULL;
    return &g_hbitmaps[idx];
}

static OgdHDC *ogd_lookup_hdc(uint32_t h)
{
    if ((h & OGD_HTYPE_MASK) != OGD_HTYPE_HDC) return NULL;
    uint32_t idx = h & ~OGD_HTYPE_MASK;
    if (idx >= OGD_MAX_HDCS || !g_hdcs[idx].valid) return NULL;
    return &g_hdcs[idx];
}

static float ogd_font_scale(const OgdTtfFont *ttf, int px_height)
{
    if (px_height < 4) px_height = 4;
    return stbtt_ScaleForPixelHeight(&ttf->info, (float)px_height);
}

static void g_AddFontMemResourceEx(X86Ctx *ctx)
{
    uint32_t pFileView = A(0), cjSize = A(1), pNumFonts = A(3);
    if (pNumFonts) st32(pNumFonts, 0);
    if (!pFileView || cjSize < 12 || cjSize > (32u << 20)) {
        RET(0);
        return;
    }
    int slot = -1;
    for (int i = 0; i < OGD_MAX_TTF_FONTS; i++) {
        if (!g_ttf_fonts[i].valid) { slot = i; break; }
    }
    if (slot < 0) {
        RET(0);
        return;
    }
    uint8_t *copy = (uint8_t *)malloc(cjSize);
    if (!copy) { RET(0); return; }
    memcpy(copy, rt_ptr(pFileView), cjSize);

    stbtt_fontinfo info;
    int offset = stbtt_GetFontOffsetForIndex(copy, 0);
    if (offset < 0 || !stbtt_InitFont(&info, copy, offset)) {
        free(copy);
        rt_log("AddFontMemResourceEx: stbtt_InitFont failed (size=%u)", cjSize);
        RET(0);
        return;
    }

    OgdTtfFont *f = &g_ttf_fonts[slot];
    memset(f, 0, sizeof(*f));
    f->data = copy;
    f->size = cjSize;
    f->info = info;
    ogd_extract_ttf_family(&f->info, f->family, sizeof(f->family));
    stbtt_GetFontVMetrics(&f->info, &f->ascent, &f->descent, &f->line_gap);
    stbtt_GetFontBoundingBox(&f->info, &f->ix0, &f->iy0, &f->ix1, &f->iy1);
    f->valid = 1;

    if (pNumFonts) st32(pNumFonts, 1);
    rt_log("AddFontMemResourceEx: loaded slot=%d family=\"%s\" size=%u ascent=%d descent=%d",
           slot, f->family, cjSize, f->ascent, f->descent);
    RET(OGD_HTYPE_TTF | (uint32_t)slot);
}

extern int ogd_ui_font(void) __attribute__((weak));

static void g_CreateFontIndirectA(X86Ctx *ctx)
{
    uint32_t lpLogFont = A(0);
    int slot = -1;
    for (int i = 0; i < OGD_MAX_HFONTS; i++) {
        if (!g_hfonts[i].valid) { slot = i; break; }
    }
    if (slot < 0) {
        RET(0x00040001u);
        return;
    }
    int32_t lfHeight = lpLogFont ? (int32_t)ld32(lpLogFont) : -16;
    int px_h = (lfHeight < 0) ? -lfHeight : (lfHeight > 0 ? lfHeight : 16);
    {
        static const int kFontScalePct[5] = { 100, 112, 106, 106, 104 };
        int uf = ogd_ui_font ? ogd_ui_font() : 0;
        if (uf >= 1 && uf <= 4 && kFontScalePct[uf] != 100) {
            px_h = (px_h * kFontScalePct[uf] + 50) / 100;
        }
        if (px_h <= 22) {
            px_h = (px_h * 130 + 50) / 100;
        } else if (px_h <= 30) {
            px_h = (px_h * 115 + 50) / 100;
        }
    }
    if (px_h < 4) px_h = 4;
    if (px_h > 512) px_h = 512;

    char face[33];
    face[0] = '\0';
    if (lpLogFont) {
        for (int i = 0; i < 32; i++) {
            uint8_t c = ld8(lpLogFont + 28u + (uint32_t)i);
            face[i] = (char)c;
            if (!c) break;
        }
        face[32] = '\0';
    }

    int ttf_idx = -1;
    int last_valid = -1;
    for (int i = 0; i < OGD_MAX_TTF_FONTS; i++) {
        if (!g_ttf_fonts[i].valid) continue;
        last_valid = i;
        if (face[0] && g_ttf_fonts[i].family[0]) {
            if (ogd_strcasestr_ci(g_ttf_fonts[i].family, face) ||
                ogd_strcasestr_ci(face, g_ttf_fonts[i].family)) {
                ttf_idx = i;
                break;
            }
        }
    }
    if (ttf_idx < 0) ttf_idx = last_valid;

    g_hfonts[slot].ttf_idx = ttf_idx;
    g_hfonts[slot].px_height = px_h;
    g_hfonts[slot].valid = 1;
    rt_log("CreateFontIndirectA(face=\"%s\", lfHeight=%d) -> slot=%d ttf=%d px=%d",
           face, lfHeight, slot, ttf_idx, px_h);
    RET(OGD_HTYPE_HFONT | (uint32_t)slot);
}

static uint32_t ogd_alloc_bitmap(int w, int h)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > 2048) w = 2048;
    if (h > 2048) h = 2048;
    int slot = -1;
    for (int i = 0; i < OGD_MAX_HBITMAPS; i++) {
        if (!g_hbitmaps[i].valid) { slot = i; break; }
    }
    if (slot < 0) return 0x00040001u;
    uint32_t *px = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!px) return 0;
    g_hbitmaps[slot].w = w;
    g_hbitmaps[slot].h = h;
    g_hbitmaps[slot].pixels = px;
    g_hbitmaps[slot].valid = 1;
    return OGD_HTYPE_HBITMAP | (uint32_t)slot;
}

static void g_CreateBitmap(X86Ctx *ctx)
{
    int w = (int32_t)A(0), h = (int32_t)A(1);
    RET(ogd_alloc_bitmap(w, h));
}

static void g_CreateCompatibleBitmap(X86Ctx *ctx)
{
    int w = (int32_t)A(1), h = (int32_t)A(2);
    RET(ogd_alloc_bitmap(w, h));
}

static void g_CreateCompatibleDC(X86Ctx *ctx)
{
    (void)ctx;
    for (int i = 0; i < OGD_MAX_HDCS; i++) {
        if (!g_hdcs[i].valid) {
            g_hdcs[i].hfont = 0;
            g_hdcs[i].hbmp = 0;
            g_hdcs[i].valid = 1;
            RET(OGD_HTYPE_HDC | (uint32_t)i);
            return;
        }
    }
    RET(0x00040001u);
}

static void g_SelectObject(X86Ctx *ctx)
{
    uint32_t hdc = A(0), hobj = A(1);
    OgdHDC *dc = ogd_lookup_hdc(hdc);
    if (!dc) { RET(hobj ? hobj : 0x00040001u); return; }
    uint32_t prev = 0x00040001u;
    if ((hobj & OGD_HTYPE_MASK) == OGD_HTYPE_HFONT) {
        prev = dc->hfont ? dc->hfont : 0x00040001u;
        dc->hfont = hobj;
    } else if ((hobj & OGD_HTYPE_MASK) == OGD_HTYPE_HBITMAP) {
        prev = dc->hbmp ? dc->hbmp : 0x00040001u;
        dc->hbmp = hobj;
    }
    RET(prev);
}

static void g_DeleteObject(X86Ctx *ctx)
{
    uint32_t hobj = A(0);
    if ((hobj & OGD_HTYPE_MASK) == OGD_HTYPE_HBITMAP) {
        uint32_t idx = hobj & ~OGD_HTYPE_MASK;
        if (idx < OGD_MAX_HBITMAPS && g_hbitmaps[idx].valid) {
            free(g_hbitmaps[idx].pixels);
            memset(&g_hbitmaps[idx], 0, sizeof(g_hbitmaps[idx]));
        }
    } else if ((hobj & OGD_HTYPE_MASK) == OGD_HTYPE_HFONT) {
        uint32_t idx = hobj & ~OGD_HTYPE_MASK;
        if (idx < OGD_MAX_HFONTS) {
            memset(&g_hfonts[idx], 0, sizeof(g_hfonts[idx]));
        }
    }
    RET(1);
}

static void g_DeleteDC(X86Ctx *ctx)
{
    uint32_t hdc = A(0);
    if ((hdc & OGD_HTYPE_MASK) == OGD_HTYPE_HDC) {
        uint32_t idx = hdc & ~OGD_HTYPE_MASK;
        if (idx < OGD_MAX_HDCS) memset(&g_hdcs[idx], 0, sizeof(g_hdcs[idx]));
    }
    RET(1);
}

static void u_FillRect(X86Ctx *ctx)
{
    uint32_t hdc = A(0);
    OgdHDC *dc = ogd_lookup_hdc(hdc);
    if (dc) {
        OgdHBitmap *bmp = ogd_lookup_hbmp(dc->hbmp);
        if (bmp && bmp->pixels) {
            memset(bmp->pixels, 0, (size_t)bmp->w * (size_t)bmp->h * sizeof(uint32_t));
        }
    }
    RET(1);
}

static void g_GetTextMetricsW(X86Ctx *ctx)
{
    uint32_t hdc = A(0), tm = A(1);
    if (!tm) { RET(0); return; }
    memset(rt_ptr(tm), 0, 60);

    OgdHDC *dc = ogd_lookup_hdc(hdc);
    OgdHFont *hf = dc ? ogd_lookup_hfont(dc->hfont) : NULL;
    OgdTtfFont *ttf = hf ? ogd_get_ttf(hf->ttf_idx) : NULL;
    if (ttf) {
        float scale = ogd_font_scale(ttf, hf->px_height);
        int32_t asc = (int32_t)ceilf((float)ttf->ascent * scale);
        int32_t desc = (int32_t)ceilf((float)(-ttf->descent) * scale);
        if (asc < 1) asc = hf->px_height;
        if (desc < 0) desc = 0;
        int32_t h = asc + desc;
        int32_t ext_lead = (int32_t)roundf((float)ttf->line_gap * scale);
        if (ext_lead < 0) ext_lead = 0;
        int32_t bbox_w = (int32_t)ceilf((float)(ttf->ix1 - ttf->ix0) * scale);
        if (bbox_w < hf->px_height) bbox_w = hf->px_height;
        int adv_m = 0, lsb_m = 0;
        stbtt_GetCodepointHMetrics(&ttf->info, 'W', &adv_m, &lsb_m);
        int32_t max_w = (int32_t)ceilf((float)adv_m * scale);
        if (bbox_w > max_w) max_w = bbox_w;
        int32_t ave_w = (max_w > 2) ? (max_w / 2) : hf->px_height / 2;

        st32(tm + 0,  (uint32_t)h);        /* tmHeight */
        st32(tm + 4,  (uint32_t)asc);      /* tmAscent */
        st32(tm + 8,  (uint32_t)desc);     /* tmDescent */
        st32(tm + 12, 0);                  /* tmInternalLeading */
        st32(tm + 16, (uint32_t)ext_lead); /* tmExternalLeading */
        st32(tm + 20, (uint32_t)ave_w);    /* tmAveCharWidth */
        st32(tm + 24, (uint32_t)max_w);    /* tmMaxCharWidth */
        st32(tm + 28, 400);                /* tmWeight */
    } else {
        st32(tm + 0, 16);
        st32(tm + 4, 13);
        st32(tm + 8, 3);
        st32(tm + 20, 8);
        st32(tm + 24, 16);
        st32(tm + 28, 400);
    }
    RET(1);
}

static void g_GetTextExtentPoint32W(X86Ctx *ctx)
{
    uint32_t hdc = A(0), lpString = A(1), sz = A(3);
    int32_t c = (int32_t)A(2);
    if (!sz) { RET(0); return; }
    if (c < 0) c = 0;

    OgdHDC *dc = ogd_lookup_hdc(hdc);
    OgdHFont *hf = dc ? ogd_lookup_hfont(dc->hfont) : NULL;
    OgdTtfFont *ttf = hf ? ogd_get_ttf(hf->ttf_idx) : NULL;
    if (ttf && lpString) {
        float scale = ogd_font_scale(ttf, hf->px_height);
        int32_t total_w = 0;
        for (int32_t i = 0; i < c; i++) {
            uint16_t cp = ld16(lpString + (uint32_t)i * 2u);
            int adv = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(&ttf->info, (int)cp, &adv, &lsb);
            total_w += (int32_t)roundf((float)adv * scale);
        }
        int32_t asc = (int32_t)ceilf((float)ttf->ascent * scale);
        int32_t desc = (int32_t)ceilf((float)(-ttf->descent) * scale);
        int32_t h = asc + (desc > 0 ? desc : 0);
        if (h < 1) h = hf->px_height;
        st32(sz + 0, (uint32_t)total_w);
        st32(sz + 4, (uint32_t)h);
    } else {
        st32(sz + 0, (uint32_t)(c * 8));
        st32(sz + 4, 16);
    }
    RET(1);
}

static void g_GetCharABCWidthsW(X86Ctx *ctx)
{
    uint32_t hdc = A(0), uFirst = A(1), uLast = A(2), lpABC = A(3);
    if (!lpABC || uLast < uFirst) { RET(0); return; }

    OgdHDC *dc = ogd_lookup_hdc(hdc);
    OgdHFont *hf = dc ? ogd_lookup_hfont(dc->hfont) : NULL;
    OgdTtfFont *ttf = hf ? ogd_get_ttf(hf->ttf_idx) : NULL;
    uint32_t count = uLast - uFirst + 1u;

    if (!ttf) {
        for (uint32_t i = 0; i < count; i++) {
            st32(lpABC + i * 12u + 0u, 0);
            st32(lpABC + i * 12u + 4u, 8);
            st32(lpABC + i * 12u + 8u, 0);
        }
        RET(1);
        return;
    }

    float scale = ogd_font_scale(ttf, hf->px_height);
    for (uint32_t i = 0; i < count; i++) {
        int cp = (int)(uFirst + i);
        int adv = 0, lsb = 0;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetCodepointHMetrics(&ttf->info, cp, &adv, &lsb);
        stbtt_GetCodepointBitmapBox(&ttf->info, cp, scale, scale, &x0, &y0, &x1, &y1);
        int32_t adv_px = (int32_t)roundf((float)adv * scale);
        int32_t a;
        uint32_t b;
        int32_t c_spc;
        if (x1 > x0) {
            a = (int32_t)x0;
            b = (uint32_t)(x1 - x0);
            c_spc = adv_px - a - (int32_t)b;
        } else {
            a = 0;
            b = 0;
            c_spc = adv_px;
        }
        st32(lpABC + i * 12u + 0u, (uint32_t)a);
        st32(lpABC + i * 12u + 4u, b);
        st32(lpABC + i * 12u + 8u, (uint32_t)c_spc);
    }
    RET(1);
}

static void g_TextOutW(X86Ctx *ctx)
{
    uint32_t hdc = A(0), lpString = A(3);
    int32_t x = (int32_t)A(1), y = (int32_t)A(2), c = (int32_t)A(4);
    OgdHDC *dc = ogd_lookup_hdc(hdc);
    OgdHBitmap *bmp = dc ? ogd_lookup_hbmp(dc->hbmp) : NULL;
    OgdHFont *hf = dc ? ogd_lookup_hfont(dc->hfont) : NULL;
    OgdTtfFont *ttf = hf ? ogd_get_ttf(hf->ttf_idx) : NULL;
    if (!bmp || !bmp->pixels || !ttf || !lpString || c <= 0) {
        RET(1);
        return;
    }

    float scale = ogd_font_scale(ttf, hf->px_height);
    int ascent_px = (int)ceilf((float)ttf->ascent * scale);
    int cur_x = x;

    uint8_t stack_buf[4096];
    for (int32_t i = 0; i < c; i++) {
        uint16_t cp = ld16(lpString + (uint32_t)i * 2u);
        int adv = 0, lsb = 0;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetCodepointHMetrics(&ttf->info, (int)cp, &adv, &lsb);
        stbtt_GetCodepointBitmapBox(&ttf->info, (int)cp, scale, scale, &x0, &y0, &x1, &y1);
        int gw = x1 - x0;
        int gh = y1 - y0;
        if (gw > 0 && gh > 0) {
            size_t need = (size_t)gw * (size_t)gh;
            uint8_t *gbuf = (need <= sizeof(stack_buf)) ? stack_buf : (uint8_t *)malloc(need);
            if (gbuf) {
                stbtt_MakeCodepointBitmap(&ttf->info, gbuf, gw, gh, gw, scale, scale, (int)cp);
                int dst_x0 = cur_x + x0;
                int dst_y0 = y + ascent_px + y0;
                for (int gy = 0; gy < gh; gy++) {
                    int py = dst_y0 + gy;
                    if ((unsigned)py >= (unsigned)bmp->h) continue;
                    for (int gx = 0; gx < gw; gx++) {
                        int px = dst_x0 + gx;
                        if ((unsigned)px >= (unsigned)bmp->w) continue;
                        uint8_t cov = gbuf[gy * gw + gx];
                        if (!cov) continue;
                        uint32_t *dst = &bmp->pixels[(size_t)py * (size_t)bmp->w + (size_t)px];
                        uint8_t old_cov = (uint8_t)(*dst & 0xFFu);
                        if (cov > old_cov) {
                            *dst = ((uint32_t)cov << 24) | ((uint32_t)cov << 16) |
                                   ((uint32_t)cov << 8)  | (uint32_t)cov;
                        }
                    }
                }
                if (gbuf != stack_buf) free(gbuf);
            }
        }
        cur_x += (int)roundf((float)adv * scale);
    }
    RET(1);
}

static void g_GetDIBits(X86Ctx *ctx)
{
    uint32_t hdc = A(0), hbmp = A(1), start = A(2), cLines = A(3), lpvBits = A(4), lpbmi = A(5);
    OgdHBitmap *bmp = ogd_lookup_hbmp(hbmp);
    if (!bmp) {
        OgdHDC *dc = ogd_lookup_hdc(hdc);
        if (dc) bmp = ogd_lookup_hbmp(dc->hbmp);
    }
    if (!bmp || !bmp->pixels || !lpbmi) {
        RET(0);
        return;
    }

    int32_t biWidth  = (int32_t)ld32(lpbmi + 4u);
    int32_t biHeight = (int32_t)ld32(lpbmi + 8u);
    int top_down = (biHeight < 0);
    int32_t abs_h = top_down ? -biHeight : biHeight;
    if (biWidth <= 0) biWidth = bmp->w;
    if (abs_h <= 0) abs_h = bmp->h;

    if (!lpvBits) {
        RET((uint32_t)abs_h);
        return;
    }

    int32_t copy_w = (biWidth < bmp->w) ? biWidth : bmp->w;
    int32_t avail_h = (abs_h < bmp->h) ? abs_h : bmp->h;
    if ((int32_t)start >= avail_h || cLines == 0) {
        RET(0);
        return;
    }
    int32_t lines = avail_h - (int32_t)start;
    if ((uint32_t)lines > cLines) lines = (int32_t)cLines;

    uint32_t *dst_base = (uint32_t *)rt_ptr(lpvBits);
    if (copy_w == biWidth) {
        for (int32_t i = 0; i < lines; i++) {
            int32_t src_y = top_down ? ((int32_t)start + i) : (bmp->h - 1 - ((int32_t)start + i));
            if ((unsigned)src_y >= (unsigned)bmp->h) continue;
            memcpy(dst_base + (size_t)i * (size_t)biWidth,
                   bmp->pixels + (size_t)src_y * (size_t)bmp->w,
                   (size_t)copy_w * sizeof(uint32_t));
        }
    } else {
        for (int32_t i = 0; i < lines; i++) {
            int32_t src_y = top_down ? ((int32_t)start + i) : (bmp->h - 1 - ((int32_t)start + i));
            uint32_t *dst_row = dst_base + (size_t)i * (size_t)biWidth;
            memset(dst_row, 0, (size_t)biWidth * sizeof(uint32_t));
            if ((unsigned)src_y < (unsigned)bmp->h && copy_w > 0) {
                memcpy(dst_row, bmp->pixels + (size_t)src_y * (size_t)bmp->w,
                       (size_t)copy_w * sizeof(uint32_t));
            }
        }
    }
    RET((uint32_t)lines);
}
