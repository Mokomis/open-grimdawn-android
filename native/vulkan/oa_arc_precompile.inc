/* Shaders.arc ARC v3 parser, .ssh DXBC->SPIR-V disk cache, and .ssh pair recipe builder.
 * Included inside oa_shader_precompile.inc. */

#ifndef OA_ARC_PRECOMPILE_INC
#define OA_ARC_PRECOMPILE_INC

#include <strings.h>

enum {
    OGD_SPV_CACHE_CAP = 4096,
    OGD_SPV_CACHE_MAX_LOAD = 3072,
    OGD_SPV_CACHE_MAX_FILE = 64 * 1024 * 1024
};

typedef struct {
    uint8_t magic[8];
    uint32_t version;
    uint32_t count;
    uint32_t reserved;
    uint64_t checksum;
} OgdSpvDiskHeader;

typedef struct {
    uint64_t dxbc_hash;
    uint32_t dxbc_size;
    uint32_t is_pixel;
    uint32_t spv_bytes;
    oa_shader_info info;
} OgdSpvDiskEntry;

typedef struct {
    uint64_t dxbc_hash;
    uint32_t dxbc_size;
    uint32_t is_pixel;
    uint32_t spv_bytes;
    uint64_t spv_recipe_id;
    oa_shader_info info;
    uint32_t *spv;
} OgdSpvMemEntry;

typedef struct {
    uint32_t type;
    uint32_t offset;
    uint32_t csize;
    uint32_t dsize;
    uint32_t hash;
    uint64_t time;
    uint32_t part_count;
    uint32_t first_part;
    uint32_t str_len;
    uint32_t str_off;
} __attribute__((packed)) OgdArcFileEntry;

_Static_assert(sizeof(OgdArcFileEntry) == 44, "ARC v3 file entry layout");

typedef struct {
    uint32_t offset;
    uint32_t csize;
    uint32_t dsize;
} OgdArcPartEntry;

_Static_assert(sizeof(OgdArcPartEntry) == 12, "ARC v3 part entry layout");

typedef struct {
    uint64_t dxbc_hash;
    uint32_t dxbc_size;
    uint32_t is_pixel;
    uint8_t *dxbc;
    uint64_t spv_recipe_id;
    oa_shader_info info;
    uint32_t *spv;
    uint32_t spv_bytes;
    int translated;
} OgdArcShader;

typedef struct {
    int32_t vs_idx;
    int32_t ps_idx; /* -1 if VS-only */
} OgdArcPair;

typedef struct {
    OgdArcShader *shaders;
    uint32_t shader_count;
    uint32_t shader_cap;
    uint32_t shader_buckets[OGD_SPV_CACHE_CAP]; /* 1-based */
    OgdArcPair *pairs;
    uint32_t pair_count;
    uint32_t pair_cap;
    uint32_t pair_buckets[8192]; /* 1-based */
} OgdArcScan;

static const uint8_t g_ogd_spv_magic[8] = {'O', 'G', 'D', 'S', 'P', 'V', 'C', 1};
static pthread_mutex_t g_spv_cache_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_spv_file_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_spv_cache_path[2048];
static OgdSpvMemEntry g_spv_entries[OGD_SPV_CACHE_CAP];
static uint32_t g_spv_buckets[OGD_SPV_CACHE_CAP]; /* 1-based into g_spv_entries */
static uint32_t g_spv_count;
static uint32_t g_spv_dirty;

static uint64_t ogd_dxbc_key_hash(const void *dxbc, size_t size, int is_pixel)
{
    uint64_t h = shader_recipe_id(dxbc, size) ^
                 ((uint64_t)(is_pixel ? K_PS : K_VS) << 56) ^
                 (uint64_t)size;
    return h ? h : 1;
}

static uint32_t ogd_u64_slot(uint64_t h, uint32_t mask)
{
    h ^= h >> 33;
    h *= UINT64_C(0xff51afd7ed558ccd);
    h ^= h >> 33;
    return (uint32_t)(h & mask);
}

static int ogd_spv_cache_exists(void)
{
    struct stat st;
    return g_spv_cache_path[0] && stat(g_spv_cache_path, &st) == 0 &&
           (size_t)st.st_size > sizeof(OgdSpvDiskHeader) + sizeof(OgdSpvDiskEntry);
}

static int ogd_spv_insert_locked(uint64_t dh, uint32_t dxbc_size, uint32_t is_pixel,
                                 const oa_shader_info *info, const uint32_t *spv,
                                 uint32_t spv_bytes, uint64_t spv_recipe_id, int replace)
{
    if (!dh || !info || !spv || !shader_bytes_valid(spv_bytes)) return 0;

    uint32_t mask = OGD_SPV_CACHE_CAP - 1;
    uint32_t slot = ogd_u64_slot(dh, mask);
    for (uint32_t probe = 0; probe < OGD_SPV_CACHE_CAP; ++probe) {
        uint32_t pos = (slot + probe) & mask;
        uint32_t idx1 = g_spv_buckets[pos];
        if (!idx1) {
            if (g_spv_count >= OGD_SPV_CACHE_MAX_LOAD) return 0;
            uint32_t *copy = malloc(spv_bytes);
            if (!copy) return 0;
            memcpy(copy, spv, spv_bytes);
            uint32_t idx = g_spv_count++;
            g_spv_entries[idx].dxbc_hash = dh;
            g_spv_entries[idx].dxbc_size = dxbc_size;
            g_spv_entries[idx].is_pixel = is_pixel ? 1u : 0u;
            g_spv_entries[idx].spv_bytes = spv_bytes;
            g_spv_entries[idx].spv_recipe_id = spv_recipe_id ? spv_recipe_id : shader_recipe_id(spv, spv_bytes);
            g_spv_entries[idx].info = *info;
            g_spv_entries[idx].spv = copy;
            g_spv_buckets[pos] = idx + 1;
            return 1;
        }
        OgdSpvMemEntry *e = &g_spv_entries[idx1 - 1];
        if (e->dxbc_hash == dh && e->dxbc_size == dxbc_size && e->is_pixel == (is_pixel ? 1u : 0u)) {
            if (replace) {
                uint32_t *copy = malloc(spv_bytes);
                if (!copy) return 0;
                memcpy(copy, spv, spv_bytes);
                free(e->spv);
                e->spv = copy;
                e->spv_bytes = spv_bytes;
                e->spv_recipe_id = spv_recipe_id ? spv_recipe_id : shader_recipe_id(spv, spv_bytes);
                e->info = *info;
                return 1;
            }
            return 0; /* already cached */
        }
    }
    return 0;
}

static int ogd_spv_cache_lookup(const void *dxbc, size_t size, int is_pixel,
                                oa_shader_info *out_info, uint32_t **out_spv, size_t *out_words)
{
    if (!dxbc || !size || !out_info || !out_spv || !out_words) return 0;
    uint64_t dh = ogd_dxbc_key_hash(dxbc, size, is_pixel);
    uint32_t ip = is_pixel ? 1u : 0u;
    uint32_t sz = (uint32_t)size;

    pthread_mutex_lock(&g_spv_cache_lock);
    uint32_t mask = OGD_SPV_CACHE_CAP - 1;
    uint32_t slot = ogd_u64_slot(dh, mask);
    for (uint32_t probe = 0; probe < OGD_SPV_CACHE_CAP; ++probe) {
        uint32_t idx1 = g_spv_buckets[(slot + probe) & mask];
        if (!idx1) break;
        const OgdSpvMemEntry *e = &g_spv_entries[idx1 - 1];
        if (e->dxbc_hash == dh && e->dxbc_size == sz && e->is_pixel == ip && e->spv) {
            uint32_t *copy = malloc(e->spv_bytes);
            if (!copy) {
                pthread_mutex_unlock(&g_spv_cache_lock);
                return 0;
            }
            memcpy(copy, e->spv, e->spv_bytes);
            *out_info = e->info;
            *out_spv = copy;
            *out_words = e->spv_bytes / 4;
            pthread_mutex_unlock(&g_spv_cache_lock);
            return 1;
        }
    }
    pthread_mutex_unlock(&g_spv_cache_lock);
    return 0;
}

static int ogd_spv_cache_lookup_by_hash(uint64_t dh, uint32_t dxbc_size, uint32_t is_pixel,
                                        oa_shader_info *out_info, uint32_t **out_spv,
                                        uint32_t *out_bytes, uint64_t *out_recipe_id)
{
    pthread_mutex_lock(&g_spv_cache_lock);
    uint32_t mask = OGD_SPV_CACHE_CAP - 1;
    uint32_t slot = ogd_u64_slot(dh, mask);
    for (uint32_t probe = 0; probe < OGD_SPV_CACHE_CAP; ++probe) {
        uint32_t idx1 = g_spv_buckets[(slot + probe) & mask];
        if (!idx1) break;
        const OgdSpvMemEntry *e = &g_spv_entries[idx1 - 1];
        if (e->dxbc_hash == dh && e->dxbc_size == dxbc_size && e->is_pixel == is_pixel && e->spv) {
            uint32_t *copy = malloc(e->spv_bytes);
            if (!copy) {
                pthread_mutex_unlock(&g_spv_cache_lock);
                return 0;
            }
            memcpy(copy, e->spv, e->spv_bytes);
            *out_info = e->info;
            *out_spv = copy;
            *out_bytes = e->spv_bytes;
            *out_recipe_id = e->spv_recipe_id;
            pthread_mutex_unlock(&g_spv_cache_lock);
            return 1;
        }
    }
    pthread_mutex_unlock(&g_spv_cache_lock);
    return 0;
}

static void ogd_spv_cache_load(void)
{
    if (!g_spv_cache_path[0]) return;
    pthread_mutex_lock(&g_spv_file_lock);
    FILE *f = fopen(g_spv_cache_path, "rb");
    if (!f) {
        pthread_mutex_unlock(&g_spv_file_lock);
        return;
    }

    OgdSpvDiskHeader hdr;
    uint8_t *payload = NULL;
    size_t payload_size = 0;
    if (fread(&hdr, sizeof(hdr), 1, f) == 1 &&
        memcmp(hdr.magic, g_ogd_spv_magic, sizeof(hdr.magic)) == 0 &&
        hdr.version == 2 && hdr.count <= OGD_SPV_CACHE_MAX_LOAD) {
        struct stat st;
        if (fstat(fileno(f), &st) == 0 &&
            st.st_size >= (off_t)sizeof(hdr) &&
            (uint64_t)st.st_size <= OGD_SPV_CACHE_MAX_FILE) {
            payload_size = (size_t)st.st_size - sizeof(hdr);
            if (payload_size > 0) {
                payload = malloc(payload_size);
                if (!payload || fread(payload, 1, payload_size, f) != payload_size ||
                    fgetc(f) != EOF || ferror(f) ||
                    shader_recipe_id(payload, payload_size) != hdr.checksum) {
                    free(payload);
                    payload = NULL;
                }
            }
        }
    }
    fclose(f);
    pthread_mutex_unlock(&g_spv_file_lock);
    if (!payload) return;

    size_t off = 0;
    uint32_t loaded = 0;
    pthread_mutex_lock(&g_spv_cache_lock);
    for (uint32_t i = 0; i < hdr.count; ++i) {
        if (off + sizeof(OgdSpvDiskEntry) > payload_size) break;
        OgdSpvDiskEntry e;
        memcpy(&e, payload + off, sizeof(e));
        off += sizeof(e);
        if (!shader_bytes_valid(e.spv_bytes) || off + e.spv_bytes > payload_size) break;
        const uint32_t *spv = (const uint32_t *)(payload + off);
        off += e.spv_bytes;
        if (spv[0] != 0x07230203 || e.info.input_count < 0 || e.info.input_count > OA_MAX_SIG)
            continue;
        int sig_ok = 1;
        for (int s = 0; s < e.info.input_count; ++s) {
            if (!memchr(e.info.inputs[s].name, 0, sizeof(e.info.inputs[s].name))) {
                sig_ok = 0;
                break;
            }
        }
        if (!sig_ok) continue;
        if (ogd_spv_insert_locked(e.dxbc_hash, e.dxbc_size, e.is_pixel, &e.info, spv, e.spv_bytes, 0, 0))
            ++loaded;
    }
    pthread_mutex_unlock(&g_spv_cache_lock);
    free(payload);
    rt_log("SPV_CACHE loaded=%u", loaded);
}

static void ogd_spv_cache_save(void)
{
    if (!g_spv_cache_path[0]) return;
    pthread_mutex_lock(&g_spv_cache_lock);
    uint32_t cnt = g_spv_count;
    if (cnt == 0 || !g_spv_dirty) {
        pthread_mutex_unlock(&g_spv_cache_lock);
        return;
    }
    size_t payload = 0;
    for (uint32_t i = 0; i < cnt; ++i)
        payload += sizeof(OgdSpvDiskEntry) + g_spv_entries[i].spv_bytes;
    size_t total = sizeof(OgdSpvDiskHeader) + payload;
    uint8_t *buf = malloc(total);
    if (!buf) {
        pthread_mutex_unlock(&g_spv_cache_lock);
        return;
    }
    uint8_t *p = buf + sizeof(OgdSpvDiskHeader);
    for (uint32_t i = 0; i < cnt; ++i) {
        OgdSpvDiskEntry e = {
            .dxbc_hash = g_spv_entries[i].dxbc_hash,
            .dxbc_size = g_spv_entries[i].dxbc_size,
            .is_pixel = g_spv_entries[i].is_pixel,
            .spv_bytes = g_spv_entries[i].spv_bytes,
            .info = g_spv_entries[i].info,
        };
        memcpy(p, &e, sizeof(e));
        p += sizeof(e);
        memcpy(p, g_spv_entries[i].spv, e.spv_bytes);
        p += e.spv_bytes;
    }
    g_spv_dirty = 0;
    pthread_mutex_unlock(&g_spv_cache_lock);

    OgdSpvDiskHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, g_ogd_spv_magic, sizeof(hdr.magic));
    hdr.version = 2;
    hdr.count = cnt;
    hdr.checksum = shader_recipe_id(buf + sizeof(OgdSpvDiskHeader), payload);
    memcpy(buf, &hdr, sizeof(hdr));

    char tmp[2080];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_spv_cache_path);
    pthread_mutex_lock(&g_spv_file_lock);
    FILE *f = fopen(tmp, "wb");
    int ok = 0;
    if (f) {
        int wr = fwrite(buf, 1, total, f) == total;
        int cl = fclose(f) == 0;
        if (wr && cl && rename(tmp, g_spv_cache_path) == 0) ok = 1;
        else unlink(tmp);
    }
    pthread_mutex_unlock(&g_spv_file_lock);
    free(buf);
    if (ok) rt_log("SPV_CACHE stored count=%u bytes=%zu", cnt, total);
}

static size_t arc_lz4_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap)
{
    size_t ip = 0, op = 0;
    while (ip < src_len) {
        uint8_t tok = src[ip++];
        size_t lit = (size_t)(tok >> 4);
        if (lit == 15) {
            for (;;) {
                if (ip >= src_len) return 0;
                uint8_t b = src[ip++];
                lit += b;
                if (b != 255) break;
            }
        }
        if (ip + lit > src_len || op + lit > dst_cap) return 0;
        if (lit) memcpy(dst + op, src + ip, lit);
        ip += lit;
        op += lit;
        if (ip >= src_len) break;
        if (ip + 2 > src_len) return 0;
        size_t offset = (size_t)src[ip] | ((size_t)src[ip + 1] << 8);
        ip += 2;
        if (offset == 0 || offset > op) return 0;
        size_t mlen = (size_t)(tok & 15) + 4;
        if ((tok & 15) == 15) {
            for (;;) {
                if (ip >= src_len) return 0;
                uint8_t b = src[ip++];
                mlen += b;
                if (b != 255) break;
            }
        }
        if (op + mlen > dst_cap) return 0;
        size_t match = op - offset;
        for (size_t k = 0; k < mlen; ++k)
            dst[op++] = dst[match++];
    }
    return op;
}

static uint32_t read_le32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static int32_t arc_add_shader(OgdArcScan *scan, const uint8_t *dxbc, uint32_t size, uint32_t is_pixel)
{
    if (size < 32 || size > OA_PREPARED_SHADER_BYTES) return -1;
    uint64_t dh = ogd_dxbc_key_hash(dxbc, size, (int)is_pixel);
    uint32_t mask = OGD_SPV_CACHE_CAP - 1;
    uint32_t slot = ogd_u64_slot(dh, mask);
    uint32_t empty_pos = OGD_SPV_CACHE_CAP;
    for (uint32_t probe = 0; probe < OGD_SPV_CACHE_CAP; ++probe) {
        uint32_t pos = (slot + probe) & mask;
        uint32_t idx1 = scan->shader_buckets[pos];
        if (!idx1) {
            empty_pos = pos;
            break;
        }
        const OgdArcShader *e = &scan->shaders[idx1 - 1];
        if (e->dxbc_hash == dh && e->dxbc_size == size && e->is_pixel == is_pixel)
            return (int32_t)(idx1 - 1);
    }
    if (empty_pos >= OGD_SPV_CACHE_CAP || scan->shader_count >= OGD_SPV_CACHE_MAX_LOAD) return -1;
    if (scan->shader_count >= scan->shader_cap) {
        uint32_t nc = scan->shader_cap ? scan->shader_cap * 2 : 512;
        if (nc > OGD_SPV_CACHE_CAP) nc = OGD_SPV_CACHE_CAP;
        OgdArcShader *grown = realloc(scan->shaders, (size_t)nc * sizeof(*grown));
        if (!grown) return -1;
        scan->shaders = grown;
        scan->shader_cap = nc;
    }
    uint8_t *copy = malloc(size);
    if (!copy) return -1;
    memcpy(copy, dxbc, size);

    uint32_t idx = scan->shader_count++;
    memset(&scan->shaders[idx], 0, sizeof(scan->shaders[idx]));
    scan->shaders[idx].dxbc_hash = dh;
    scan->shaders[idx].dxbc_size = size;
    scan->shaders[idx].is_pixel = is_pixel;
    scan->shaders[idx].dxbc = copy;
    scan->shader_buckets[empty_pos] = idx + 1;
    return (int32_t)idx;
}

static void arc_add_pair(OgdArcScan *scan, int32_t vs_idx, int32_t ps_idx)
{
    if (vs_idx < 0) return;
    uint64_t key = ((uint64_t)(uint32_t)vs_idx << 32) | (uint32_t)ps_idx;
    uint32_t mask = 8191;
    uint32_t slot = ogd_u64_slot(key, mask);
    uint32_t empty_pos = 8192;
    for (uint32_t probe = 0; probe < 8192; ++probe) {
        uint32_t pos = (slot + probe) & mask;
        uint32_t idx1 = scan->pair_buckets[pos];
        if (!idx1) {
            empty_pos = pos;
            break;
        }
        const OgdArcPair *p = &scan->pairs[idx1 - 1];
        if (p->vs_idx == vs_idx && p->ps_idx == ps_idx) return;
    }
    if (empty_pos >= 8192 || scan->pair_count >= 6000) return;
    if (scan->pair_count >= scan->pair_cap) {
        uint32_t nc = scan->pair_cap ? scan->pair_cap * 2 : 512;
        OgdArcPair *grown = realloc(scan->pairs, (size_t)nc * sizeof(*grown));
        if (!grown) return;
        scan->pairs = grown;
        scan->pair_cap = nc;
    }
    uint32_t idx = scan->pair_count++;
    scan->pairs[idx].vs_idx = vs_idx;
    scan->pairs[idx].ps_idx = ps_idx;
    scan->pair_buckets[empty_pos] = idx + 1;
}

static void free_arc_scan(OgdArcScan *scan)
{
    if (!scan) return;
    for (uint32_t i = 0; i < scan->shader_count; ++i) {
        free(scan->shaders[i].dxbc);
        free(scan->shaders[i].spv);
    }
    free(scan->shaders);
    free(scan->pairs);
    memset(scan, 0, sizeof(*scan));
}

static int arc_scan_shaders_file(const char *arc_path, OgdArcScan *scan)
{
    memset(scan, 0, sizeof(*scan));
    FILE *f = fopen(arc_path, "rb");
    if (!f) return 0;

    uint32_t hdr[7] = {0};
    if (fread(hdr, 4, 7, f) != 7 || memcmp(&hdr[0], "ARC\0", 4) != 0 || hdr[1] != 3) {
        fclose(f);
        return 0;
    }
    uint32_t num_files = hdr[2], num_parts = hdr[3], parts_sz = hdr[4], strings_sz = hdr[5], toc_off = hdr[6];
    if (num_files == 0 || num_files > 16384 || num_parts > 65536 ||
        parts_sz < num_parts * sizeof(OgdArcPartEntry) || parts_sz > 4u * 1024u * 1024u ||
        strings_sz > 4u * 1024u * 1024u) {
        fclose(f);
        return 0;
    }

    OgdArcPartEntry *parts = malloc(parts_sz);
    char *strings = strings_sz ? malloc(strings_sz) : NULL;
    OgdArcFileEntry *files = malloc((size_t)num_files * sizeof(OgdArcFileEntry));
    if (!parts || (strings_sz && !strings) || !files) {
        free(parts); free(strings); free(files);
        fclose(f);
        return 0;
    }

    int ok = fseeko(f, (off_t)toc_off, SEEK_SET) == 0 &&
             fread(parts, 1, parts_sz, f) == parts_sz &&
             (!strings_sz || fread(strings, 1, strings_sz, f) == strings_sz) &&
             fread(files, sizeof(OgdArcFileEntry), num_files, f) == num_files;
    if (!ok) {
        free(parts); free(strings); free(files);
        fclose(f);
        return 0;
    }

    uint8_t *comp_buf = NULL, *file_buf = NULL;
    size_t comp_cap = 0, file_cap = 0;

    for (uint32_t fi = 0; fi < num_files; ++fi) {
        const OgdArcFileEntry *fe = &files[fi];
        if (strings && fe->str_len > 0 && (uint64_t)fe->str_off + fe->str_len <= strings_sz) {
            if (fe->str_len >= 6 && strncasecmp(strings + fe->str_off, "debug/", 6) == 0)
                continue;
        }
        if (!fe->dsize || fe->dsize > 16u * 1024u * 1024u) continue;
        if (fe->dsize > file_cap) {
            uint8_t *nb = realloc(file_buf, fe->dsize);
            if (!nb) break;
            file_buf = nb;
            file_cap = fe->dsize;
        }

        size_t out_len = 0;
        if (fe->type == 1) {
            if (fseeko(f, (off_t)fe->offset, SEEK_SET) != 0 ||
                fread(file_buf, 1, fe->dsize, f) != fe->dsize)
                continue;
            out_len = fe->dsize;
        } else if (fe->type == 3) {
            if ((uint64_t)fe->first_part + fe->part_count > num_parts) continue;
            int chunk_ok = 1;
            for (uint32_t pi = 0; pi < fe->part_count; ++pi) {
                const OgdArcPartEntry *pe = &parts[fe->first_part + pi];
                if (!pe->csize || !pe->dsize || out_len + pe->dsize > fe->dsize) {
                    chunk_ok = 0;
                    break;
                }
                if (pe->csize == pe->dsize) {
                    if (fseeko(f, (off_t)pe->offset, SEEK_SET) != 0 ||
                        fread(file_buf + out_len, 1, pe->dsize, f) != pe->dsize) {
                        chunk_ok = 0;
                        break;
                    }
                    out_len += pe->dsize;
                } else {
                    if (pe->csize > comp_cap) {
                        uint8_t *nc = realloc(comp_buf, pe->csize);
                        if (!nc) { chunk_ok = 0; break; }
                        comp_buf = nc;
                        comp_cap = pe->csize;
                    }
                    if (fseeko(f, (off_t)pe->offset, SEEK_SET) != 0 ||
                        fread(comp_buf, 1, pe->csize, f) != pe->csize) {
                        chunk_ok = 0;
                        break;
                    }
                    size_t dec = arc_lz4_decompress(comp_buf, pe->csize, file_buf + out_len, pe->dsize);
                    if (dec != pe->dsize) {
                        chunk_ok = 0;
                        break;
                    }
                    out_len += dec;
                }
            }
            if (!chunk_ok) continue;
        } else {
            continue;
        }

        /* Scan DXBC chunks in this .ssh buffer and pair VS -> following PS */
        int32_t last_vs = -1;
        int paired_last_vs = 0;
        size_t pos = 0;
        while (pos + 32 <= out_len) {
            const uint8_t *hit = memmem(file_buf + pos, out_len - pos, "DXBC", 4);
            if (!hit) break;
            size_t idx = (size_t)(hit - file_buf);
            if (idx + 32 > out_len) break;
            uint32_t dsz = read_le32(hit + 24);
            if (dsz < 32 || dsz > out_len - idx || dsz > OA_PREPARED_SHADER_BYTES) {
                pos = idx + 4;
                continue;
            }
            uint32_t ccnt = read_le32(hit + 28);
            int stype = -1;
            if (ccnt <= 32 && 32 + ccnt * 4 <= dsz) {
                for (uint32_t ci = 0; ci < ccnt; ++ci) {
                    uint32_t coff = read_le32(hit + 32 + ci * 4);
                    if (coff + 12 <= dsz &&
                        (memcmp(hit + coff, "SHDR", 4) == 0 || memcmp(hit + coff, "SHEX", 4) == 0)) {
                        stype = (int)(read_le32(hit + coff + 8) >> 16);
                        break;
                    }
                }
            }
            if (stype == 1) {
                if (last_vs >= 0 && !paired_last_vs)
                    arc_add_pair(scan, last_vs, -1);
                last_vs = arc_add_shader(scan, hit, dsz, 0);
                paired_last_vs = 0;
            } else if (stype == 0) {
                int32_t ps_i = arc_add_shader(scan, hit, dsz, 1);
                if (last_vs >= 0 && ps_i >= 0) {
                    arc_add_pair(scan, last_vs, ps_i);
                    paired_last_vs = 1;
                }
            }
            pos = idx + dsz;
        }
        if (last_vs >= 0 && !paired_last_vs)
            arc_add_pair(scan, last_vs, -1);
    }

    free(comp_buf);
    free(file_buf);
    free(parts);
    free(strings);
    free(files);
    fclose(f);
    rt_log("ARC_SCAN path=%s shaders=%u pairs=%u", arc_path, scan->shader_count, scan->pair_count);
    return scan->shader_count > 0;
}

static int arc_pair_compatible(const OgdArcShader *vs, const OgdArcShader *ps)
{
    if (!vs) return 0;
    if (!ps) return 1;
    for (int i = 0; i < ps->info.input_count; ++i) {
        const oa_sig_element *pin = &ps->info.inputs[i];
        if (pin->sysval != 0) continue;
        int matched = 0;
        for (int j = 0; j < vs->info.output_count; ++j) {
            const oa_sig_element *vout = &vs->info.outputs[j];
            if (vout->sysval == 0 && vout->reg == pin->reg) {
                matched = 1;
                break;
            }
        }
        if (!matched) return 0;
    }
    return 1;
}

static OaPipelineRecipe arc_synthesize_recipe(const OgdArcShader *vs, const OgdArcShader *ps)
{
    OaPipelineRecipe r;
    memset(&r, 0, sizeof(r));
    r.vertex_shader = vs->spv_recipe_id;
    r.pixel_shader = ps ? ps->spv_recipe_id : 0;
    r.states = OA_PRESENT_LAYOUT | OA_PRESENT_BLEND | OA_PRESENT_DEPTH | OA_PRESENT_RASTER;
    r.topology = 4; /* D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST */

    uint32_t nrt = 0;
    if (ps) {
        for (int i = 0; i < ps->info.output_count; ++i) {
            const oa_sig_element *o = &ps->info.outputs[i];
            if (o->reg < 8 && _stricmp(o->name, "SV_Depth") != 0 && o->reg + 1 > nrt)
                nrt = o->reg + 1;
        }
        if (nrt == 0 && !ps->info.writes_depth) nrt = 1;
    }
    for (uint32_t a = 0; a < nrt; ++a)
        r.color[a] = VK_FORMAT_R16G16B16A16_SFLOAT;
    r.depth_format = g_d24s8;

    uint32_t el = 0;
    for (int i = 0; i < vs->info.input_count && el < 32; ++i) {
        const oa_sig_element *in = &vs->info.inputs[i];
        if (in->sysval != 0) continue;
        oa_elem *e = &r.elements[el];
        snprintf(e->name, sizeof(e->name), "%s", in->name);
        e->index = in->semantic_index;
        e->slot = 0;
        e->offset = el * 16;
        e->cls = 0;
        e->step = 0;
        e->fmt = (in->comp_type == 1) ? 30u : (in->comp_type == 2) ? 32u : 2u;
        ++el;
    }
    r.element_count = el;

    /* Standard opaque depth + back-face raster + pass-through blend */
    r.depth_state[0] = 1; /* depthTestEnable */
    r.depth_state[1] = 1; /* depthWriteEnable */
    r.depth_state[2] = 4; /* VK_COMPARE_OP_LESS_OR_EQUAL -> d[2]-1 = 3 */
    r.raster_state[0] = 3; /* fill solid */
    r.raster_state[1] = 3; /* cull back */
    r.raster_state[6] = 1; /* depthClamp off */
    for (uint32_t a = 0; a < 8; ++a) {
        if (a < nrt) r.blend_targets[a * 8 + 7] = 0xf;
    }

    canonicalize_recipe(&r);
    return r;
}

#endif
