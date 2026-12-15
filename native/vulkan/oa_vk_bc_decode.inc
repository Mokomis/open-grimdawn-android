/* Part of oa_vk_fullscreen.c: software BC1-BC5 -> RGBA8 decoder for GPUs without textureCompressionBC (e.g. Mali). */

static int ogd_dxgi_is_bc(uint32_t dx) {
    switch (dx) {
    case 71: case 72:
    case 74: case 75:
    case 77: case 78:
    case 80:
    case 83:
        return 1;
    default:
        return 0;
    }
}

static uint32_t ogd_bc_src_block_bytes(uint32_t dx) {
    return (dx == 71 || dx == 72 || dx == 80) ? 8u : 16u;
}

static void ogd_unpack_565(uint16_t c, uint8_t out[3]) {
    uint32_t r = (c >> 11) & 31u;
    uint32_t g = (c >> 5) & 63u;
    uint32_t b = c & 31u;
    out[0] = (uint8_t)((r << 3) | (r >> 2));
    out[1] = (uint8_t)((g << 2) | (g >> 4));
    out[2] = (uint8_t)((b << 3) | (b >> 2));
}

static void ogd_decode_bc1_color(const uint8_t *blk, int allow_1bit_alpha, uint8_t rgba[16][4]) {
    uint16_t c0 = (uint16_t)blk[0] | ((uint16_t)blk[1] << 8);
    uint16_t c1 = (uint16_t)blk[2] | ((uint16_t)blk[3] << 8);
    uint32_t bits = (uint32_t)blk[4] | ((uint32_t)blk[5] << 8) |
                    ((uint32_t)blk[6] << 16) | ((uint32_t)blk[7] << 24);
    uint8_t pal[4][4];
    ogd_unpack_565(c0, pal[0]); pal[0][3] = 255;
    ogd_unpack_565(c1, pal[1]); pal[1][3] = 255;
    if (!allow_1bit_alpha || c0 > c1) {
        for (int c = 0; c < 3; c++) {
            pal[2][c] = (uint8_t)((2u * pal[0][c] + pal[1][c] + 1u) / 3u);
            pal[3][c] = (uint8_t)((pal[0][c] + 2u * pal[1][c] + 1u) / 3u);
        }
        pal[2][3] = 255;
        pal[3][3] = 255;
    } else {
        for (int c = 0; c < 3; c++) {
            pal[2][c] = (uint8_t)((pal[0][c] + pal[1][c]) >> 1);
            pal[3][c] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }
    for (int i = 0; i < 16; i++) {
        uint32_t idx = (bits >> (i * 2)) & 3u;
        rgba[i][0] = pal[idx][0];
        rgba[i][1] = pal[idx][1];
        rgba[i][2] = pal[idx][2];
        rgba[i][3] = pal[idx][3];
    }
}

static void ogd_decode_bc4_channel(const uint8_t *blk, uint8_t out[16]) {
    uint8_t a[8];
    a[0] = blk[0];
    a[1] = blk[1];
    if (a[0] > a[1]) {
        for (int i = 1; i <= 6; i++)
            a[i + 1] = (uint8_t)(((7 - i) * a[0] + i * a[1] + 3) / 7);
    } else {
        for (int i = 1; i <= 4; i++)
            a[i + 1] = (uint8_t)(((5 - i) * a[0] + i * a[1] + 2) / 5);
        a[6] = 0;
        a[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= ((uint64_t)blk[2 + i]) << (i * 8);
    for (int i = 0; i < 16; i++) out[i] = a[(bits >> (i * 3)) & 7u];
}

static void ogd_bc_decode_2d(uint32_t dx, const uint8_t *src, uint32_t src_row_bytes,
                             uint8_t *dst_rgba, uint32_t w, uint32_t h) {
    uint32_t bw = (w + 3u) / 4u;
    uint32_t bh = (h + 3u) / 4u;
    uint32_t bbytes = ogd_bc_src_block_bytes(dx);
    uint32_t dst_row = w * 4u;

    for (uint32_t by = 0; by < bh; by++) {
        const uint8_t *srow = src + (uint64_t)by * src_row_bytes;
        uint32_t py_max = (by * 4u + 4u <= h) ? 4u : (h - by * 4u);
        for (uint32_t bx = 0; bx < bw; bx++) {
            const uint8_t *blk = srow + (uint64_t)bx * bbytes;
            uint8_t rgba[16][4];
            if (dx == 71 || dx == 72) {
                ogd_decode_bc1_color(blk, 1, rgba);
            } else if (dx == 74 || dx == 75) {
                ogd_decode_bc1_color(blk + 8, 0, rgba);
                for (int i = 0; i < 16; i++) {
                    uint8_t a4 = (blk[i >> 1] >> ((i & 1) * 4)) & 0xFu;
                    rgba[i][3] = (uint8_t)(a4 | (a4 << 4));
                }
            } else if (dx == 77 || dx == 78) {
                uint8_t alpha[16];
                ogd_decode_bc4_channel(blk, alpha);
                ogd_decode_bc1_color(blk + 8, 0, rgba);
                for (int i = 0; i < 16; i++) rgba[i][3] = alpha[i];
            } else if (dx == 80) {
                uint8_t red[16];
                ogd_decode_bc4_channel(blk, red);
                for (int i = 0; i < 16; i++) {
                    rgba[i][0] = red[i];
                    rgba[i][1] = red[i];
                    rgba[i][2] = red[i];
                    rgba[i][3] = 255;
                }
            } else { /* 83: BC5 */
                uint8_t red[16], green[16];
                ogd_decode_bc4_channel(blk, red);
                ogd_decode_bc4_channel(blk + 8, green);
                for (int i = 0; i < 16; i++) {
                    rgba[i][0] = red[i];
                    rgba[i][1] = green[i];
                    rgba[i][2] = 0;
                    rgba[i][3] = 255;
                }
            }
            uint32_t px_max = (bx * 4u + 4u <= w) ? 4u : (w - bx * 4u);
            for (uint32_t py = 0; py < py_max; py++) {
                uint8_t *d = dst_rgba + (uint64_t)(by * 4u + py) * dst_row + (uint64_t)(bx * 4u) * 4u;
                memcpy(d, rgba[py * 4u], px_max * 4u);
            }
        }
    }
}
