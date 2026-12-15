/* FreeImage.dll HLE backed by public-domain stb_image.h.
 * Included inside native/runtime/ogd_win32_stubs.c.
 */

#ifdef A
#pragma push_macro("A")
#undef A
#define OGD_FI_POP_A 1
#endif
#ifdef RET
#pragma push_macro("RET")
#undef RET
#define OGD_FI_POP_RET 1
#endif
#ifdef RET64
#pragma push_macro("RET64")
#undef RET64
#define OGD_FI_POP_RET64 1
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#include "../third_party/stb_image.h"

#ifdef OGD_FI_POP_RET64
#pragma pop_macro("RET64")
#undef OGD_FI_POP_RET64
#endif
#ifdef OGD_FI_POP_RET
#pragma pop_macro("RET")
#undef OGD_FI_POP_RET
#endif
#ifdef OGD_FI_POP_A
#pragma pop_macro("A")
#undef OGD_FI_POP_A
#endif

enum {
    OGD_FIF_UNKNOWN = -1,
    OGD_FIF_BMP     = 0,
    OGD_FIF_JPEG    = 2,
    OGD_FIF_PNG     = 13,
    OGD_FIF_TARGA   = 17,
    OGD_FIF_PSD     = 20,
    OGD_FIF_GIF     = 25,
};

typedef struct {
    int used;
    uint32_t data_guest;
    uint32_t size;
} OgdFiMem;

typedef struct {
    int used;
    uint32_t bits_guest;
    int w;
    int h;
    int bpp;
    int pitch;
} OgdFiBmp;

#define OGD_FI_MEM_BASE 0x7F100000u
#define OGD_FI_BMP_BASE 0x7F200000u
#define OGD_FI_MAX_MEM  64u
#define OGD_FI_MAX_BMP  256u

static pthread_mutex_t ogd_fi_lock = PTHREAD_MUTEX_INITIALIZER;
static OgdFiMem ogd_fi_mems[OGD_FI_MAX_MEM];
static OgdFiBmp ogd_fi_bmps[OGD_FI_MAX_BMP];

static OgdFiMem *ogd_fi_get_mem(uint32_t handle)
{
    if (handle <= OGD_FI_MEM_BASE) return NULL;
    uint32_t idx = handle - OGD_FI_MEM_BASE - 1u;
    if (idx >= OGD_FI_MAX_MEM || !ogd_fi_mems[idx].used) return NULL;
    return &ogd_fi_mems[idx];
}

static OgdFiBmp *ogd_fi_get_bmp(uint32_t handle)
{
    if (handle <= OGD_FI_BMP_BASE) return NULL;
    uint32_t idx = handle - OGD_FI_BMP_BASE - 1u;
    if (idx >= OGD_FI_MAX_BMP || !ogd_fi_bmps[idx].used) return NULL;
    return &ogd_fi_bmps[idx];
}

static uint32_t ogd_fi_alloc_bmp(int w, int h, int bpp, OgdFiBmp **out_bmp)
{
    int bytes_pp = bpp / 8;
    int pitch = (w * bytes_pp + 3) & ~3;
    uint64_t total = (uint64_t)pitch * (uint64_t)h;
    if (w <= 0 || h <= 0 || bytes_pp <= 0 || total == 0 || total > 128u * 1024u * 1024u)
        return 0;
    uint32_t bits_guest = rt_heap_alloc((uint32_t)total, 1);
    if (!bits_guest) return 0;
    memset(rt_ptr(bits_guest), 0, (size_t)total);

    pthread_mutex_lock(&ogd_fi_lock);
    uint32_t handle = 0;
    for (uint32_t i = 0; i < OGD_FI_MAX_BMP; i++) {
        if (!ogd_fi_bmps[i].used) {
            ogd_fi_bmps[i].used = 1;
            ogd_fi_bmps[i].bits_guest = bits_guest;
            ogd_fi_bmps[i].w = w;
            ogd_fi_bmps[i].h = h;
            ogd_fi_bmps[i].bpp = bpp;
            ogd_fi_bmps[i].pitch = pitch;
            handle = OGD_FI_BMP_BASE + i + 1u;
            if (out_bmp) *out_bmp = &ogd_fi_bmps[i];
            break;
        }
    }
    pthread_mutex_unlock(&ogd_fi_lock);
    if (!handle) rt_heap_free(bits_guest);
    return handle;
}

static void fi_OpenMemory(X86Ctx *ctx)
{
    uint32_t data = A(0), size = A(1);
    if (!data || !size) { RET(0); return; }
    pthread_mutex_lock(&ogd_fi_lock);
    uint32_t handle = 0;
    for (uint32_t i = 0; i < OGD_FI_MAX_MEM; i++) {
        if (!ogd_fi_mems[i].used) {
            ogd_fi_mems[i].used = 1;
            ogd_fi_mems[i].data_guest = data;
            ogd_fi_mems[i].size = size;
            handle = OGD_FI_MEM_BASE + i + 1u;
            break;
        }
    }
    pthread_mutex_unlock(&ogd_fi_lock);
    RET(handle);
}

static void fi_CloseMemory(X86Ctx *ctx)
{
    uint32_t hm = A(0);
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiMem *m = ogd_fi_get_mem(hm);
    if (m) memset(m, 0, sizeof(*m));
    pthread_mutex_unlock(&ogd_fi_lock);
    RET(0);
}

static int fi_detect_type(const uint8_t *p, uint32_t sz)
{
    if (!p || sz < 4) return OGD_FIF_UNKNOWN;
    if (sz >= 8 && p[0] == 0x89 && p[1] == 'P' && p[2] == 'N' && p[3] == 'G')
        return OGD_FIF_PNG;
    if (p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF)
        return OGD_FIF_JPEG;
    if (p[0] == 'B' && p[1] == 'M')
        return OGD_FIF_BMP;
    if (p[0] == 'G' && p[1] == 'I' && p[2] == 'F' && p[3] == '8')
        return OGD_FIF_GIF;
    if (p[0] == '8' && p[1] == 'B' && p[2] == 'P' && p[3] == 'S')
        return OGD_FIF_PSD;
    int w = 0, h = 0, c = 0;
    if (stbi_info_from_memory(p, (int)sz, &w, &h, &c))
        return OGD_FIF_TARGA;
    return OGD_FIF_UNKNOWN;
}

static void fi_GetFileTypeFromMemory(X86Ctx *ctx)
{
    uint32_t hm = A(0);
    (void)A(1);
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiMem *m = ogd_fi_get_mem(hm);
    uint32_t data_guest = m ? m->data_guest : 0;
    uint32_t size = m ? m->size : 0;
    pthread_mutex_unlock(&ogd_fi_lock);
    if (!data_guest || !size) { RET((uint32_t)OGD_FIF_UNKNOWN); return; }
    const uint8_t *p = (const uint8_t *)rt_ptr(data_guest);
    RET((uint32_t)fi_detect_type(p, size));
}

static void fi_LoadFromMemory(X86Ctx *ctx)
{
    (void)A(0); /* fif */
    uint32_t hm = A(1);
    (void)A(2); /* flags */

    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiMem *m = ogd_fi_get_mem(hm);
    uint32_t data_guest = m ? m->data_guest : 0;
    uint32_t size = m ? m->size : 0;
    pthread_mutex_unlock(&ogd_fi_lock);
    if (!data_guest || !size) { RET(0); return; }

    const uint8_t *buf = (const uint8_t *)rt_ptr(data_guest);
    int iw = 0, ih = 0, comp = 0;
    if (!stbi_info_from_memory(buf, (int)size, &iw, &ih, &comp)) { RET(0); return; }
    int desired = (comp == 1) ? 1 : (comp == 3 ? 3 : 4);
    int w = 0, h = 0, fc = 0;
    stbi_uc *pix = stbi_load_from_memory(buf, (int)size, &w, &h, &fc, desired);
    if (!pix || w <= 0 || h <= 0) {
        if (pix) stbi_image_free(pix);
        RET(0);
        return;
    }

    OgdFiBmp *bmp = NULL;
    uint32_t handle = ogd_fi_alloc_bmp(w, h, desired * 8, &bmp);
    if (!handle || !bmp) {
        stbi_image_free(pix);
        RET(0);
        return;
    }

    /* Windows FreeImage stores bottom-up rows in BGRA / BGR / L8 byte order. */
    uint8_t *dst_base = (uint8_t *)rt_ptr(bmp->bits_guest);
    int pitch = bmp->pitch;
    for (int y = 0; y < h; y++) {
        const uint8_t *s = pix + (size_t)(h - 1 - y) * (size_t)w * (size_t)desired;
        uint8_t *d = dst_base + (size_t)y * (size_t)pitch;
        if (desired == 1) {
            memcpy(d, s, (size_t)w);
        } else if (desired == 3) {
            for (int x = 0; x < w; x++) {
                d[x * 3 + 0] = s[x * 3 + 2];
                d[x * 3 + 1] = s[x * 3 + 1];
                d[x * 3 + 2] = s[x * 3 + 0];
            }
        } else {
            for (int x = 0; x < w; x++) {
                d[x * 4 + 0] = s[x * 4 + 2];
                d[x * 4 + 1] = s[x * 4 + 1];
                d[x * 4 + 2] = s[x * 4 + 0];
                d[x * 4 + 3] = s[x * 4 + 3];
            }
        }
    }
    stbi_image_free(pix);
    RET(handle);
}

static void fi_Unload(X86Ctx *ctx)
{
    uint32_t dib = A(0);
    uint32_t bits_guest = 0;
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *b = ogd_fi_get_bmp(dib);
    if (b) {
        bits_guest = b->bits_guest;
        memset(b, 0, sizeof(*b));
    }
    pthread_mutex_unlock(&ogd_fi_lock);
    if (bits_guest) rt_heap_free(bits_guest);
    RET(0);
}

static void fi_GetWidth(X86Ctx *ctx)
{
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *b = ogd_fi_get_bmp(A(0));
    int v = b ? b->w : 0;
    pthread_mutex_unlock(&ogd_fi_lock);
    RET((uint32_t)v);
}

static void fi_GetHeight(X86Ctx *ctx)
{
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *b = ogd_fi_get_bmp(A(0));
    int v = b ? b->h : 0;
    pthread_mutex_unlock(&ogd_fi_lock);
    RET((uint32_t)v);
}

static void fi_GetBPP(X86Ctx *ctx)
{
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *b = ogd_fi_get_bmp(A(0));
    int v = b ? b->bpp : 0;
    pthread_mutex_unlock(&ogd_fi_lock);
    RET((uint32_t)v);
}

static void fi_GetPitch(X86Ctx *ctx)
{
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *b = ogd_fi_get_bmp(A(0));
    int v = b ? b->pitch : 0;
    pthread_mutex_unlock(&ogd_fi_lock);
    RET((uint32_t)v);
}

static void fi_GetLine(X86Ctx *ctx)
{
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *b = ogd_fi_get_bmp(A(0));
    int v = b ? (b->w * (b->bpp / 8)) : 0;
    pthread_mutex_unlock(&ogd_fi_lock);
    RET((uint32_t)v);
}

static void fi_GetBits(X86Ctx *ctx)
{
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *b = ogd_fi_get_bmp(A(0));
    uint32_t v = b ? b->bits_guest : 0;
    pthread_mutex_unlock(&ogd_fi_lock);
    RET(v);
}

static void fi_GetImageType(X86Ctx *ctx)
{
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *b = ogd_fi_get_bmp(A(0));
    int v = b ? 1 /* FIT_BITMAP */ : 0;
    pthread_mutex_unlock(&ogd_fi_lock);
    RET((uint32_t)v);
}

static uint32_t fi_convert_bpp(uint32_t src_handle, int dst_bpp)
{
    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *sb = ogd_fi_get_bmp(src_handle);
    if (!sb) {
        pthread_mutex_unlock(&ogd_fi_lock);
        return 0;
    }
    int w = sb->w, h = sb->h, sbpp = sb->bpp, spitch = sb->pitch;
    uint32_t sbits_guest = sb->bits_guest;
    pthread_mutex_unlock(&ogd_fi_lock);

    OgdFiBmp *db = NULL;
    uint32_t dhandle = ogd_fi_alloc_bmp(w, h, dst_bpp, &db);
    if (!dhandle || !db) return 0;

    const uint8_t *sbase = (const uint8_t *)rt_ptr(sbits_guest);
    uint8_t *dbase = (uint8_t *)rt_ptr(db->bits_guest);
    int dpitch = db->pitch;
    int sby = sbpp / 8;
    int dby = dst_bpp / 8;

    for (int y = 0; y < h; y++) {
        const uint8_t *s = sbase + (size_t)y * (size_t)spitch;
        uint8_t *d = dbase + (size_t)y * (size_t)dpitch;
        if (sby == dby) {
            memcpy(d, s, (size_t)w * (size_t)sby);
            continue;
        }
        for (int x = 0; x < w; x++) {
            uint8_t c0, c1, c2, a = 255;
            if (sby == 1) {
                c0 = c1 = c2 = s[x];
            } else if (sby == 3) {
                c0 = s[x * 3 + 0]; c1 = s[x * 3 + 1]; c2 = s[x * 3 + 2];
            } else {
                c0 = s[x * 4 + 0]; c1 = s[x * 4 + 1]; c2 = s[x * 4 + 2]; a = s[x * 4 + 3];
            }
            if (dby == 1) {
                d[x] = (uint8_t)((c2 * 77u + c1 * 150u + c0 * 29u) >> 8);
            } else if (dby == 3) {
                d[x * 3 + 0] = c0; d[x * 3 + 1] = c1; d[x * 3 + 2] = c2;
            } else {
                d[x * 4 + 0] = c0; d[x * 4 + 1] = c1; d[x * 4 + 2] = c2; d[x * 4 + 3] = a;
            }
        }
    }
    return dhandle;
}

static void fi_ConvertTo8Bits(X86Ctx *ctx)  { RET(fi_convert_bpp(A(0), 8)); }
static void fi_ConvertTo24Bits(X86Ctx *ctx) { RET(fi_convert_bpp(A(0), 24)); }
static void fi_ConvertTo32Bits(X86Ctx *ctx) { RET(fi_convert_bpp(A(0), 32)); }

static void fi_ConvertToRawBits(X86Ctx *ctx)
{
    uint32_t bits_guest = A(0), dib = A(1);
    int dst_pitch = (int)A(2);
    unsigned bpp = A(3);
    (void)A(4); (void)A(5); (void)A(6); /* masks already matched by caller / in-place swap */
    int topdown = (int)A(7);
    if (!bits_guest) { RET(0); return; }

    pthread_mutex_lock(&ogd_fi_lock);
    OgdFiBmp *b = ogd_fi_get_bmp(dib);
    if (!b) { pthread_mutex_unlock(&ogd_fi_lock); RET(0); return; }
    int w = b->w, h = b->h, sbpp = b->bpp, spitch = b->pitch;
    uint32_t sbits_guest = b->bits_guest;
    pthread_mutex_unlock(&ogd_fi_lock);

    const uint8_t *sbase = (const uint8_t *)rt_ptr(sbits_guest);
    uint8_t *dbase = (uint8_t *)rt_ptr(bits_guest);
    int sby = sbpp / 8;
    int dby = (int)(bpp / 8u);
    if (dby <= 0) dby = sby;
    if (dst_pitch <= 0) dst_pitch = w * dby;
    int copy_bytes = w * (sby < dby ? sby : dby);

    for (int y = 0; y < h; y++) {
        int sy = topdown ? (h - 1 - y) : y;
        const uint8_t *s = sbase + (size_t)sy * (size_t)spitch;
        uint8_t *d = dbase + (size_t)y * (size_t)dst_pitch;
        if (sby == dby) {
            memcpy(d, s, (size_t)copy_bytes);
        } else {
            for (int x = 0; x < w; x++) {
                uint8_t c0 = 0, c1 = 0, c2 = 0, a = 255;
                if (sby == 1) {
                    c0 = c1 = c2 = s[x];
                } else if (sby == 3) {
                    c0 = s[x * 3 + 0]; c1 = s[x * 3 + 1]; c2 = s[x * 3 + 2];
                } else {
                    c0 = s[x * 4 + 0]; c1 = s[x * 4 + 1]; c2 = s[x * 4 + 2]; a = s[x * 4 + 3];
                }
                if (dby == 1) {
                    d[x] = c0;
                } else if (dby == 3) {
                    d[x * 3 + 0] = c0; d[x * 3 + 1] = c1; d[x * 3 + 2] = c2;
                } else {
                    d[x * 4 + 0] = c0; d[x * 4 + 1] = c1; d[x * 4 + 2] = c2; d[x * 4 + 3] = a;
                }
            }
        }
    }
    RET(1);
}

static void fi_ConvertFromRawBits(X86Ctx *ctx)
{
    uint32_t bits_guest = A(0);
    int w = (int)A(1), h = (int)A(2), spitch = (int)A(3);
    unsigned bpp = A(4);
    (void)A(5); (void)A(6); (void)A(7);
    int topdown = (int)A(8);
    if (!bits_guest || w <= 0 || h <= 0 || (bpp != 8 && bpp != 24 && bpp != 32)) {
        RET(0);
        return;
    }

    OgdFiBmp *db = NULL;
    uint32_t handle = ogd_fi_alloc_bmp(w, h, (int)bpp, &db);
    if (!handle || !db) { RET(0); return; }

    const uint8_t *sbase = (const uint8_t *)rt_ptr(bits_guest);
    uint8_t *dbase = (uint8_t *)rt_ptr(db->bits_guest);
    int row_bytes = w * (int)(bpp / 8u);
    if (spitch <= 0) spitch = row_bytes;
    for (int y = 0; y < h; y++) {
        int sy = topdown ? (h - 1 - y) : y;
        memcpy(dbase + (size_t)y * (size_t)db->pitch,
               sbase + (size_t)sy * (size_t)spitch,
               (size_t)row_bytes);
    }
    RET(handle);
}

static void fi_Save(X86Ctx *ctx) { (void)ctx; RET(0); }
