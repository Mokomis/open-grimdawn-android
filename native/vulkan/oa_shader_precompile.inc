/* Driver-independent shader recipe store & background pipeline precompiler.
 * Included inside oa_vk_pipelines.inc after oa_shader_preparation.inc. */

#ifndef OA_SHADER_PRECOMPILE_INC
#define OA_SHADER_PRECOMPILE_INC

#include <sys/stat.h>

enum {
    OGD_PRECOMPILE_MAX_SHADERS = 4096,
    OGD_PRECOMPILE_MAX_RECIPES = 4096,
    OGD_PRECOMPILE_HASH_CAP = 8192,
    OGD_PRECOMPILE_MAX_SHADER_POOL = 32 * 1024 * 1024
};

typedef struct {
    uint8_t magic[8];
    uint32_t version;
    uint32_t shader_count;
    uint32_t recipe_count;
    uint32_t reserved;
    uint64_t checksum;
} OgdShaderStoreHeader;

typedef struct {
    uint64_t shader_id;
    uint32_t spv_bytes;
    uint32_t is_pixel;
    oa_shader_info info;
} OgdStoredShaderHeader;

typedef struct {
    uint64_t shader_id;
    uint32_t spv_bytes;
    uint32_t is_pixel;
    oa_shader_info info;
    uint32_t *spv;
} OgdPrecompileShader;

typedef struct {
    OaPipelineRecipe recipe;
    uint64_t recipe_hash;
} OgdPrecompileRecipe;

typedef struct {
    OgdPrecompileShader *shaders;
    uint32_t shader_count;
    uint32_t *shader_buckets;
    OgdPrecompileRecipe *recipes;
    uint32_t recipe_count;
    int fresh;
    unsigned save_gen;
    uint8_t *store_blob;
    size_t store_blob_size;
} OgdPrecompileWork;

static const uint8_t g_ogd_recipe_magic[8] = {'O', 'G', 'D', 'R', 'E', 'C', 'P', 1};

static pthread_mutex_t g_pc_store_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_pc_file_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_pc_status_lock = PTHREAD_MUTEX_INITIALIZER;

static char g_pc_store_path[2048];
static OgdPrecompileShader *g_pc_shaders;
static uint32_t g_pc_shader_count, g_pc_shader_cap;
static uint32_t g_pc_shader_buckets[OGD_PRECOMPILE_HASH_CAP]; /* 1-based index into g_pc_shaders */
static size_t g_pc_shader_pool_bytes;

static OgdPrecompileRecipe *g_pc_recipes;
static uint32_t g_pc_recipe_count, g_pc_recipe_cap;
static uint32_t g_pc_recipe_buckets[OGD_PRECOMPILE_HASH_CAP]; /* 1-based index into g_pc_recipes */

static unsigned g_pc_dirty_gen, g_pc_prev_dirty_gen;
static unsigned g_pc_saved_gen, g_pc_save_running;
static uint64_t g_pc_next_save_frame;

static int g_pc_running;
static unsigned g_pc_done, g_pc_total, g_pc_failed;
static int g_pc_fresh, g_pc_has_finished;
static char g_pc_status_text[192];

/* Defined later in oa_vk_setup.inc via oa_pipeline_cache.h */
static size_t pipeline_cache_merge_and_save(VkPipelineCache src_cache, int replace_existing);
static size_t pipeline_cache_size_bytes(void);
static int pipeline_cache_exists(void);
static void *cache_read_copy(size_t *out_size);
extern int ogd_safe_vulkan(void);
extern int ogd_precompile_on_startup(void);

static void precompile_set_status(const char *msg)
{
    pthread_mutex_lock(&g_pc_status_lock);
    snprintf(g_pc_status_text, sizeof(g_pc_status_text), "%s", msg ? msg : "");
    pthread_mutex_unlock(&g_pc_status_lock);
}

static uint32_t precompile_bucket_hash(uint64_t id)
{
    uint64_t h = id ^ (id >> 33);
    h *= UINT64_C(0xff51afd7ed558ccd);
    h ^= h >> 33;
    return (uint32_t)(h & (OGD_PRECOMPILE_HASH_CAP - 1));
}

static int precompile_find_shader_in_table(const OgdPrecompileShader *shaders,
                                           const uint32_t *buckets,
                                           uint64_t shader_id)
{
    uint32_t mask = OGD_PRECOMPILE_HASH_CAP - 1;
    uint32_t slot = precompile_bucket_hash(shader_id);
    for (uint32_t probe = 0; probe < OGD_PRECOMPILE_HASH_CAP; ++probe) {
        uint32_t idx1 = buckets[(slot + probe) & mask];
        if (!idx1) return -1;
        if (shaders[idx1 - 1].shader_id == shader_id) return (int)(idx1 - 1);
    }
    return -1;
}

static void precompile_insert_shader_bucket(uint32_t *buckets, uint64_t shader_id, uint32_t idx)
{
    uint32_t mask = OGD_PRECOMPILE_HASH_CAP - 1;
    uint32_t slot = precompile_bucket_hash(shader_id);
    for (uint32_t probe = 0; probe < OGD_PRECOMPILE_HASH_CAP; ++probe) {
        uint32_t pos = (slot + probe) & mask;
        if (!buckets[pos]) {
            buckets[pos] = idx + 1;
            return;
        }
    }
}

static int precompile_add_shader_locked(uint64_t shader_id, const oa_shader_info *info,
                                        uint32_t is_pixel, const uint32_t *spv,
                                        uint32_t spv_bytes, int *out_added)
{
    if (out_added) *out_added = 0;
    if (!shader_id || !info || !spv || !shader_bytes_valid(spv_bytes) || spv[0] != 0x07230203)
        return -1;

    int existing = precompile_find_shader_in_table(g_pc_shaders, g_pc_shader_buckets, shader_id);
    if (existing >= 0) return existing;

    if (g_pc_shader_count >= OGD_PRECOMPILE_MAX_SHADERS) return -1;
    if (g_pc_shader_pool_bytes + spv_bytes > OGD_PRECOMPILE_MAX_SHADER_POOL) return -1;

    if (g_pc_shader_count >= g_pc_shader_cap) {
        uint32_t new_cap = g_pc_shader_cap ? g_pc_shader_cap * 2 : 256;
        if (new_cap > OGD_PRECOMPILE_MAX_SHADERS) new_cap = OGD_PRECOMPILE_MAX_SHADERS;
        OgdPrecompileShader *grown = realloc(g_pc_shaders, (size_t)new_cap * sizeof(*grown));
        if (!grown) return -1;
        g_pc_shaders = grown;
        g_pc_shader_cap = new_cap;
    }

    uint32_t *copy = malloc(spv_bytes);
    if (!copy) return -1;
    memcpy(copy, spv, spv_bytes);

    uint32_t idx = g_pc_shader_count++;
    g_pc_shaders[idx].shader_id = shader_id;
    g_pc_shaders[idx].spv_bytes = spv_bytes;
    g_pc_shaders[idx].is_pixel = is_pixel ? 1u : 0u;
    g_pc_shaders[idx].info = *info;
    g_pc_shaders[idx].spv = copy;
    g_pc_shader_pool_bytes += spv_bytes;
    precompile_insert_shader_bucket(g_pc_shader_buckets, shader_id, idx);
    if (out_added) *out_added = 1;
    return (int)idx;
}

static int precompile_add_recipe_locked(const OaPipelineRecipe *recipe, int *out_added)
{
    if (out_added) *out_added = 0;
    if (!recipe || !recipe->vertex_shader) return 0;

    OaPipelineRecipe canon = *recipe;
    canonicalize_recipe(&canon);
    uint64_t rhash = shader_recipe_id(&canon, recipe_size);

    uint32_t mask = OGD_PRECOMPILE_HASH_CAP - 1;
    uint32_t slot = precompile_bucket_hash(rhash);
    uint32_t empty_pos = OGD_PRECOMPILE_HASH_CAP;
    for (uint32_t probe = 0; probe < OGD_PRECOMPILE_HASH_CAP; ++probe) {
        uint32_t pos = (slot + probe) & mask;
        uint32_t idx1 = g_pc_recipe_buckets[pos];
        if (!idx1) {
            empty_pos = pos;
            break;
        }
        const OgdPrecompileRecipe *e = &g_pc_recipes[idx1 - 1];
        if (e->recipe_hash == rhash && memcmp(&e->recipe, &canon, recipe_size) == 0)
            return 1;
    }

    if (empty_pos >= OGD_PRECOMPILE_HASH_CAP || g_pc_recipe_count >= OGD_PRECOMPILE_MAX_RECIPES)
        return 0;

    if (g_pc_recipe_count >= g_pc_recipe_cap) {
        uint32_t new_cap = g_pc_recipe_cap ? g_pc_recipe_cap * 2 : 256;
        if (new_cap > OGD_PRECOMPILE_MAX_RECIPES) new_cap = OGD_PRECOMPILE_MAX_RECIPES;
        OgdPrecompileRecipe *grown = realloc(g_pc_recipes, (size_t)new_cap * sizeof(*grown));
        if (!grown) return 0;
        g_pc_recipes = grown;
        g_pc_recipe_cap = new_cap;
    }

    uint32_t idx = g_pc_recipe_count++;
    g_pc_recipes[idx].recipe = canon;
    g_pc_recipes[idx].recipe_hash = rhash;
    g_pc_recipe_buckets[empty_pos] = idx + 1;
    if (out_added) *out_added = 1;
    return 1;
}

static uint8_t *precompile_serialize_locked(size_t *out_bytes, unsigned *out_gen)
{
    uint32_t sc = g_pc_shader_count;
    uint32_t rc = g_pc_recipe_count;
    size_t payload = 0;
    for (uint32_t i = 0; i < sc; ++i)
        payload += sizeof(OgdStoredShaderHeader) + g_pc_shaders[i].spv_bytes;
    payload += (size_t)rc * sizeof(OaPipelineRecipe);

    size_t total = sizeof(OgdShaderStoreHeader) + payload;
    uint8_t *buf = malloc(total);
    if (!buf) return NULL;

    uint8_t *p = buf + sizeof(OgdShaderStoreHeader);
    for (uint32_t i = 0; i < sc; ++i) {
        OgdStoredShaderHeader sh = {
            .shader_id = g_pc_shaders[i].shader_id,
            .spv_bytes = g_pc_shaders[i].spv_bytes,
            .is_pixel = g_pc_shaders[i].is_pixel,
            .info = g_pc_shaders[i].info,
        };
        memcpy(p, &sh, sizeof(sh));
        p += sizeof(sh);
        memcpy(p, g_pc_shaders[i].spv, sh.spv_bytes);
        p += sh.spv_bytes;
    }
    for (uint32_t i = 0; i < rc; ++i) {
        memcpy(p, &g_pc_recipes[i].recipe, sizeof(OaPipelineRecipe));
        p += sizeof(OaPipelineRecipe);
    }

    OgdShaderStoreHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, g_ogd_recipe_magic, sizeof(hdr.magic));
    hdr.version = 1;
    hdr.shader_count = sc;
    hdr.recipe_count = rc;
    hdr.checksum = shader_recipe_id(buf + sizeof(OgdShaderStoreHeader), payload);
    memcpy(buf, &hdr, sizeof(hdr));

    if (out_bytes) *out_bytes = total;
    if (out_gen) *out_gen = g_pc_dirty_gen;
    return buf;
}

static int precompile_write_store_blob(const uint8_t *buf, size_t size, unsigned gen)
{
    if (!buf || size < sizeof(OgdShaderStoreHeader) || !g_pc_store_path[0]) return 0;

    char tmp[2080];
    int len = snprintf(tmp, sizeof(tmp), "%s.tmp", g_pc_store_path);
    if (len <= 0 || (size_t)len >= sizeof(tmp)) return 0;

    pthread_mutex_lock(&g_pc_file_lock);
    FILE *f = fopen(tmp, "wb");
    int ok = 0;
    if (f) {
        int written = fwrite(buf, 1, size, f) == size;
        int closed = fclose(f) == 0;
        if (written && closed && rename(tmp, g_pc_store_path) == 0)
            ok = 1;
        else
            unlink(tmp);
    }
    pthread_mutex_unlock(&g_pc_file_lock);

    if (ok) {
        unsigned cur = __atomic_load_n(&g_pc_saved_gen, __ATOMIC_RELAXED);
        while (gen > cur) {
            if (__atomic_compare_exchange_n(&g_pc_saved_gen, &cur, gen, 1,
                                            __ATOMIC_RELEASE, __ATOMIC_RELAXED))
                break;
        }
        rt_log("SHADER_RECIPES stored bytes=%zu gen=%u", size, gen);
    }
    return ok;
}

static void precompile_load_store(void)
{
    if (!g_pc_store_path[0]) return;

    pthread_mutex_lock(&g_pc_file_lock);
    FILE *f = fopen(g_pc_store_path, "rb");
    if (!f) {
        pthread_mutex_unlock(&g_pc_file_lock);
        return;
    }

    OgdShaderStoreHeader hdr;
    uint8_t *payload = NULL;
    size_t payload_size = 0;
    if (fread(&hdr, sizeof(hdr), 1, f) == 1 &&
        memcmp(hdr.magic, g_ogd_recipe_magic, sizeof(hdr.magic)) == 0 &&
        hdr.version == 1 &&
        hdr.shader_count <= OGD_PRECOMPILE_MAX_SHADERS &&
        hdr.recipe_count <= OGD_PRECOMPILE_MAX_RECIPES) {
        struct stat st;
        if (fstat(fileno(f), &st) == 0 &&
            st.st_size >= (off_t)sizeof(hdr) &&
            (uint64_t)st.st_size <= (uint64_t)(OGD_PRECOMPILE_MAX_SHADER_POOL + 16 * 1024 * 1024)) {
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
    pthread_mutex_unlock(&g_pc_file_lock);

    if (!payload) {
        rt_log("SHADER_RECIPES load failed or corrupt path=%s", g_pc_store_path);
        return;
    }

    size_t off = 0;
    uint32_t loaded_shaders = 0, loaded_recipes = 0;
    pthread_mutex_lock(&g_pc_store_lock);
    for (uint32_t i = 0; i < hdr.shader_count; ++i) {
        if (off + sizeof(OgdStoredShaderHeader) > payload_size) goto corrupt;
        OgdStoredShaderHeader sh;
        memcpy(&sh, payload + off, sizeof(sh));
        off += sizeof(sh);
        if (!shader_bytes_valid(sh.spv_bytes) || off + sh.spv_bytes > payload_size) goto corrupt;
        const uint32_t *spv = (const uint32_t *)(payload + off);
        off += sh.spv_bytes;
        if (sh.info.input_count < 0 || sh.info.input_count > OA_MAX_SIG) continue;
        int sig_ok = 1;
        for (int k = 0; k < sh.info.input_count; ++k) {
            if (!memchr(sh.info.inputs[k].name, 0, sizeof(sh.info.inputs[k].name))) {
                sig_ok = 0;
                break;
            }
        }
        if (!sig_ok) continue;
        if (shader_recipe_id(spv, sh.spv_bytes) != sh.shader_id) continue;
        int added = 0;
        if (precompile_add_shader_locked(sh.shader_id, &sh.info, sh.is_pixel, spv, sh.spv_bytes, &added) >= 0 && added)
            ++loaded_shaders;
    }

    for (uint32_t i = 0; i < hdr.recipe_count; ++i) {
        if (off + sizeof(OaPipelineRecipe) > payload_size) goto corrupt;
        OaPipelineRecipe r;
        memcpy(&r, payload + off, sizeof(r));
        off += sizeof(r);
        if (r.element_count > 32 ||
            (r.states & ~(OA_PRESENT_LAYOUT | OA_PRESENT_BLEND | OA_PRESENT_DEPTH | OA_PRESENT_RASTER)))
            continue;
        int elem_ok = 1;
        for (uint32_t e = 0; e < r.element_count; ++e) {
            if (r.elements[e].slot >= 16 || !memchr(r.elements[e].name, 0, sizeof(r.elements[e].name))) {
                elem_ok = 0;
                break;
            }
        }
        if (!elem_ok) continue;
        if (precompile_find_shader_in_table(g_pc_shaders, g_pc_shader_buckets, r.vertex_shader) < 0)
            continue;
        if (r.pixel_shader && precompile_find_shader_in_table(g_pc_shaders, g_pc_shader_buckets, r.pixel_shader) < 0)
            continue;
        int added = 0;
        if (precompile_add_recipe_locked(&r, &added) && added) ++loaded_recipes;
    }
    g_pc_saved_gen = g_pc_dirty_gen;
    pthread_mutex_unlock(&g_pc_store_lock);
    free(payload);
    rt_log("SHADER_RECIPES loaded=%u shaders=%u", loaded_recipes, loaded_shaders);
    return;

corrupt:
    pthread_mutex_unlock(&g_pc_store_lock);
    free(payload);
    rt_log("SHADER_RECIPES truncated payload path=%s", g_pc_store_path);
}

static void ogd_precompile_record_pipeline(const pipe_key *k)
{
    if (!k || !k->vs || !k->vs->recipe_id || !k->vs->recipe_code || !k->vs->recipe_bytes)
        return;
    if (k->ps && (!k->ps->recipe_id || !k->ps->recipe_code || !k->ps->recipe_bytes))
        return;

    OaPipelineRecipe recipe = describe_pipeline(k);

    pthread_mutex_lock(&g_pc_store_lock);
    int s_added = 0, r_added = 0;
    int vs_idx = precompile_add_shader_locked(k->vs->recipe_id, &k->vs->info, 0,
                                              k->vs->recipe_code, k->vs->recipe_bytes, &s_added);
    int ps_idx = 0;
    if (k->ps) {
        ps_idx = precompile_add_shader_locked(k->ps->recipe_id, &k->ps->info, 1,
                                              k->ps->recipe_code, k->ps->recipe_bytes, &s_added);
    }
    if (vs_idx >= 0 && (!k->ps || ps_idx >= 0)) {
        if (precompile_add_recipe_locked(&recipe, &r_added) && r_added)
            __atomic_fetch_add(&g_pc_dirty_gen, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_pc_store_lock);
}

static void *precompile_save_worker_fn(void *arg)
{
    (void)arg;
    size_t size = 0;
    unsigned gen = 0;
    pthread_mutex_lock(&g_pc_store_lock);
    uint8_t *buf = precompile_serialize_locked(&size, &gen);
    pthread_mutex_unlock(&g_pc_store_lock);

    if (buf) {
        precompile_write_store_blob(buf, size, gen);
        free(buf);
    }
    __atomic_store_n(&g_pc_save_running, 0, __ATOMIC_RELEASE);
    return NULL;
}

static void ogd_precompile_maybe_save(uint64_t frame)
{
    unsigned cur = __atomic_load_n(&g_pc_dirty_gen, __ATOMIC_ACQUIRE);
    unsigned prev = g_pc_prev_dirty_gen;
    g_pc_prev_dirty_gen = cur;
    if (!g_pc_store_path[0] || !cur || frame < g_pc_next_save_frame || prev != cur ||
        __atomic_load_n(&g_pc_saved_gen, __ATOMIC_ACQUIRE) == cur ||
        __atomic_exchange_n(&g_pc_save_running, 1, __ATOMIC_ACQUIRE))
        return;

    g_pc_next_save_frame = frame + 600;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) == 0) {
        pthread_t thread;
        int rc = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (!rc) rc = pthread_create(&thread, &attr, precompile_save_worker_fn, NULL);
        pthread_attr_destroy(&attr);
        if (!rc) return;
    }
    __atomic_store_n(&g_pc_save_running, 0, __ATOMIC_RELEASE);
}

static void free_precompile_work(OgdPrecompileWork *w)
{
    if (!w) return;
    if (w->shaders) {
        for (uint32_t i = 0; i < w->shader_count; ++i)
            free(w->shaders[i].spv);
        free(w->shaders);
    }
    free(w->shader_buckets);
    free(w->recipes);
    free(w->store_blob);
    free(w);
}

static void *precompile_worker_fn(void *arg)
{
    OgdPrecompileWork *w = (OgdPrecompileWork *)arg;
    setpriority(PRIO_PROCESS, 0, 4);

    if (w->store_blob) {
        precompile_write_store_blob(w->store_blob, w->store_blob_size, w->save_gen);
        free(w->store_blob);
        w->store_blob = NULL;
    }

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    size_t seed_size = 0;
    void *seed_data = w->fresh ? NULL : cache_read_copy(&seed_size);

    VkPipelineCache local_cache = VK_NULL_HANDLE;
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    ci.initialDataSize = seed_size;
    ci.pInitialData = seed_data;
    VkResult crc = pvkCreatePipelineCache(g_dev, &ci, NULL, &local_cache);
    free(seed_data);
    if (crc != VK_SUCCESS && seed_size > 0) {
        ci.initialDataSize = 0;
        ci.pInitialData = NULL;
        local_cache = VK_NULL_HANDLE;
        crc = pvkCreatePipelineCache(g_dev, &ci, NULL, &local_cache);
    }

    if (crc != VK_SUCCESS || !local_cache) {
        precompile_set_status("Failed to create Vulkan pipeline cache");
        free_precompile_work(w);
        __atomic_store_n(&g_pc_running, 0, __ATOMIC_RELEASE);
        return NULL;
    }

    VkShaderModule *mods = calloc(w->shader_count ? w->shader_count : 1, sizeof(*mods));
    uint32_t failed = 0;

    if (!mods) {
        pvkDestroyPipelineCache(g_dev, local_cache, NULL);
        precompile_set_status("Out of memory during shader precompile");
        free_precompile_work(w);
        __atomic_store_n(&g_pc_running, 0, __ATOMIC_RELEASE);
        return NULL;
    }

    for (uint32_t i = 0; i < w->recipe_count; ++i) {
        const OaPipelineRecipe *recipe = &w->recipes[i].recipe;
        int vs_i = precompile_find_shader_in_table(w->shaders, w->shader_buckets, recipe->vertex_shader);
        int ps_i = recipe->pixel_shader
                       ? precompile_find_shader_in_table(w->shaders, w->shader_buckets, recipe->pixel_shader)
                       : -1;

        if (vs_i < 0 || (recipe->pixel_shader && ps_i < 0)) {
            ++failed;
            __atomic_store_n(&g_pc_failed, failed, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pc_done, i + 1, __ATOMIC_RELEASE);
            continue;
        }

        if (!mods[vs_i])
            mods[vs_i] = prepared_shader_module(w->shaders[vs_i].spv, w->shaders[vs_i].spv_bytes);
        if (ps_i >= 0 && !mods[ps_i])
            mods[ps_i] = prepared_shader_module(w->shaders[ps_i].spv, w->shaders[ps_i].spv_bytes);

        if (!mods[vs_i] || (ps_i >= 0 && !mods[ps_i])) {
            ++failed;
            __atomic_store_n(&g_pc_failed, failed, __ATOMIC_RELEASE);
            __atomic_store_n(&g_pc_done, i + 1, __ATOMIC_RELEASE);
            continue;
        }

        oa_shader vs = {.module = mods[vs_i], .info = w->shaders[vs_i].info};
        oa_shader ps = {0};
        if (ps_i >= 0) {
            ps.module = mods[ps_i];
            ps.info = w->shaders[ps_i].info;
        }

        oa_layout layout = {.n = (int)recipe->element_count};
        oa_blend blend = {0};
        oa_state depth = {0}, raster = {0};
        memcpy(layout.e, recipe->elements, sizeof(layout.e));
        memcpy(blend.s.desc, recipe->blend_header, sizeof(recipe->blend_header));
        memcpy(blend.rt, recipe->blend_targets, sizeof(blend.rt));
        memcpy(depth.desc, recipe->depth_state, sizeof(recipe->depth_state));
        memcpy(raster.desc, recipe->raster_state, sizeof(recipe->raster_state));

        /* Map depth format to active driver's supported depth/stencil format. */
        VkFormat ds = recipe->depth_format;
        if (ds == VK_FORMAT_D24_UNORM_S8_UINT || ds == VK_FORMAT_D32_SFLOAT_S8_UINT)
            ds = g_d24s8;
        else if (ds == VK_FORMAT_D16_UNORM || ds == VK_FORMAT_D32_SFLOAT)
            ds = g_d16;

        pipe_key key = {
            .vs = &vs,
            .ps = (ps_i >= 0) ? &ps : NULL,
            .layout = (recipe->states & OA_PRESENT_LAYOUT) ? &layout : NULL,
            .blend = (recipe->states & OA_PRESENT_BLEND) ? &blend.s : NULL,
            .depth = (recipe->states & OA_PRESENT_DEPTH) ? &depth : NULL,
            .raster = (recipe->states & OA_PRESENT_RASTER) ? &raster : NULL,
            .topology = recipe->topology,
            .ds = ds,
            .use_regions = 0,
            .use_motion = 0,
        };
        memcpy(key.rt, recipe->color, sizeof(key.rt));

        VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
        VkPipelineLayout program = VK_NULL_HANDLE;
        VkPipeline pipe = VK_NULL_HANDLE;
        if (create_program_layout(&vs, key.ps, 0, &dsl, &program)) {
            pipe = build_pipeline(&key, program, local_cache);
            if (pipe) {
                pvkDestroyPipeline(g_dev, pipe, NULL);
            } else {
                ++failed;
                __atomic_store_n(&g_pc_failed, failed, __ATOMIC_RELEASE);
            }
            pvkDestroyPipelineLayout(g_dev, program, NULL);
            pvkDestroyDescriptorSetLayout(g_dev, dsl, NULL);
        } else {
            ++failed;
            __atomic_store_n(&g_pc_failed, failed, __ATOMIC_RELEASE);
        }

        __atomic_store_n(&g_pc_done, i + 1, __ATOMIC_RELEASE);
    }

    for (uint32_t i = 0; i < w->shader_count; ++i) {
        if (mods[i]) pvkDestroyShaderModule(g_dev, mods[i], NULL);
    }
    free(mods);

    pipeline_cache_merge_and_save(local_cache, w->fresh);
    pvkDestroyPipelineCache(g_dev, local_cache, NULL);

    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-9;
    if (secs < 0.0) secs = 0.0;

    unsigned compiled = w->recipe_count - failed;
    size_t cache_bytes = pipeline_cache_size_bytes();
    char msg[192];
    if (failed > 0) {
        snprintf(msg, sizeof(msg), "Compiled %u pipelines (%u skipped) in %.2fs (%zu KB cache)",
                 compiled, failed, secs, (cache_bytes + 1023) / 1024);
    } else {
        snprintf(msg, sizeof(msg), "Compiled %u pipelines in %.2fs (%zu KB cache)",
                 compiled, secs, (cache_bytes + 1023) / 1024);
    }
    precompile_set_status(msg);
    __atomic_store_n(&g_pc_has_finished, 1, __ATOMIC_RELEASE);

    rt_log("SHADER_PRECOMPILE done=%u failed=%u fresh=%d ms=%llu cache_bytes=%zu",
           compiled, failed, w->fresh, (unsigned long long)(secs * 1000.0), cache_bytes);

    free_precompile_work(w);
    __atomic_store_n(&g_pc_running, 0, __ATOMIC_RELEASE);
    return NULL;
}

int ogd_shader_precompile_start(int fresh)
{
    if (!g_dev) {
        precompile_set_status("Vulkan device not ready");
        return 0;
    }
    if (__atomic_exchange_n(&g_pc_running, 1, __ATOMIC_ACQ_REL))
        return 0;

    pthread_mutex_lock(&g_pc_store_lock);
    uint32_t sc = g_pc_shader_count;
    uint32_t rc = g_pc_recipe_count;
    if (rc == 0 || sc == 0) {
        pthread_mutex_unlock(&g_pc_store_lock);
        __atomic_store_n(&g_pc_done, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pc_total, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pc_failed, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pc_fresh, fresh ? 1 : 0, __ATOMIC_RELEASE);
        precompile_set_status("No shader recipes recorded yet — load a world first");
        __atomic_store_n(&g_pc_running, 0, __ATOMIC_RELEASE);
        return 0;
    }

    OgdPrecompileWork *w = calloc(1, sizeof(*w));
    if (w) {
        w->shaders = calloc(sc, sizeof(*w->shaders));
        w->shader_buckets = malloc(sizeof(g_pc_shader_buckets));
        w->recipes = malloc((size_t)rc * sizeof(*w->recipes));
    }
    if (!w || !w->shaders || !w->shader_buckets || !w->recipes) {
        pthread_mutex_unlock(&g_pc_store_lock);
        free_precompile_work(w);
        precompile_set_status("Out of memory starting shader precompile");
        __atomic_store_n(&g_pc_running, 0, __ATOMIC_RELEASE);
        return 0;
    }

    w->shader_count = sc;
    w->recipe_count = rc;
    w->fresh = fresh ? 1 : 0;
    memcpy(w->shader_buckets, g_pc_shader_buckets, sizeof(g_pc_shader_buckets));
    memcpy(w->recipes, g_pc_recipes, (size_t)rc * sizeof(*w->recipes));

    int alloc_ok = 1;
    for (uint32_t i = 0; i < sc; ++i) {
        w->shaders[i] = g_pc_shaders[i];
        w->shaders[i].spv = malloc(g_pc_shaders[i].spv_bytes);
        if (!w->shaders[i].spv) {
            alloc_ok = 0;
            w->shader_count = i;
            break;
        }
        memcpy(w->shaders[i].spv, g_pc_shaders[i].spv, g_pc_shaders[i].spv_bytes);
    }
    if (alloc_ok && g_pc_store_path[0] &&
        __atomic_load_n(&g_pc_saved_gen, __ATOMIC_ACQUIRE) != g_pc_dirty_gen) {
        w->store_blob = precompile_serialize_locked(&w->store_blob_size, &w->save_gen);
    }
    pthread_mutex_unlock(&g_pc_store_lock);

    if (!alloc_ok) {
        free_precompile_work(w);
        precompile_set_status("Out of memory cloning shader SPIR-V");
        __atomic_store_n(&g_pc_running, 0, __ATOMIC_RELEASE);
        return 0;
    }

    __atomic_store_n(&g_pc_done, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pc_total, rc, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pc_failed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pc_fresh, fresh ? 1 : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pc_has_finished, 0, __ATOMIC_RELEASE);
    precompile_set_status(fresh ? "Recompiling all shaders..." : "Precompiling shaders...");

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) == 0) {
        pthread_t th;
        int rc_th = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (!rc_th) rc_th = pthread_create(&th, &attr, precompile_worker_fn, w);
        pthread_attr_destroy(&attr);
        if (!rc_th) return 1;
    }

    free_precompile_work(w);
    precompile_set_status("Failed to launch shader precompile thread");
    __atomic_store_n(&g_pc_running, 0, __ATOMIC_RELEASE);
    return 0;
}

void ogd_shader_precompile_flush_sync(void)
{
    if (__atomic_load_n(&g_pc_saved_gen, __ATOMIC_ACQUIRE) ==
        __atomic_load_n(&g_pc_dirty_gen, __ATOMIC_ACQUIRE))
        return;

    size_t size = 0;
    unsigned gen = 0;
    pthread_mutex_lock(&g_pc_store_lock);
    uint8_t *buf = precompile_serialize_locked(&size, &gen);
    pthread_mutex_unlock(&g_pc_store_lock);
    if (buf) {
        precompile_write_store_blob(buf, size, gen);
        free(buf);
    }
}

static void ogd_precompile_init(void)
{
    const char *root = getenv("OGD_GAME_ROOT");
    if (root && *root) {
        int len = snprintf(g_pc_store_path, sizeof(g_pc_store_path), "%s/shader-recipes-v1.bin", root);
        if (len <= 0 || (size_t)len >= sizeof(g_pc_store_path))
            g_pc_store_path[0] = '\0';
    }
    precompile_load_store();

    unsigned rc = __atomic_load_n(&g_pc_recipe_count, __ATOMIC_RELAXED);
    if (rc > 0 && !ogd_safe_vulkan() && (ogd_precompile_on_startup() || !pipeline_cache_exists())) {
        rt_log("SHADER_PRECOMPILE startup_trigger recipes=%u cache_exists=%d", rc, pipeline_cache_exists());
        ogd_shader_precompile_start(0);
    }
}

void ogd_shader_precompile_status(int *out_running, unsigned *out_done, unsigned *out_total,
                                  unsigned *out_failed, int *out_fresh,
                                  char *out_text, size_t text_cap)
{
    if (out_running) *out_running = __atomic_load_n(&g_pc_running, __ATOMIC_ACQUIRE);
    if (out_done) *out_done = __atomic_load_n(&g_pc_done, __ATOMIC_ACQUIRE);
    if (out_total) *out_total = __atomic_load_n(&g_pc_total, __ATOMIC_ACQUIRE);
    if (out_failed) *out_failed = __atomic_load_n(&g_pc_failed, __ATOMIC_ACQUIRE);
    if (out_fresh) *out_fresh = __atomic_load_n(&g_pc_fresh, __ATOMIC_ACQUIRE);
    if (out_text && text_cap > 0) {
        pthread_mutex_lock(&g_pc_status_lock);
        snprintf(out_text, text_cap, "%s", g_pc_status_text);
        pthread_mutex_unlock(&g_pc_status_lock);
    }
}

void ogd_shader_cache_stats(unsigned *out_active_pipes, unsigned *out_recipes,
                            unsigned *out_shaders, size_t *out_cache_bytes)
{
    if (out_active_pipes) *out_active_pipes = __atomic_load_n(&g_pipes_n, __ATOMIC_RELAXED);
    pthread_mutex_lock(&g_pc_store_lock);
    if (out_recipes) *out_recipes = g_pc_recipe_count;
    if (out_shaders) *out_shaders = g_pc_shader_count;
    pthread_mutex_unlock(&g_pc_store_lock);
    if (out_cache_bytes) *out_cache_bytes = pipeline_cache_size_bytes();
}

#endif
