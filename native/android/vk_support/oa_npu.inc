/* Hexagon NPU (QNN HTP) QuickSRNet Medium 2x W8A8 INT8 neural upscaler.
 * Triple-buffered 1-frame async pipeline + 4-thread 128-bit NEON RGB/RGBA swizzle + post-NPU RCAS.
 * Included in place by oa_upscale.inc. */
#include <arm_neon.h>
#include <dlfcn.h>
#include <stdatomic.h>
#include <unistd.h>
#include "onnxruntime_c_api.h"

enum {
    OA_NPU_IN_W = 960u,
    OA_NPU_IN_H = 540u,
    OA_NPU_OUT_W = 1920u,
    OA_NPU_OUT_H = 1080u,
    OA_NPU_SLOTS = 3,
    OA_NPU_PACK_WORKERS = 4,
};

enum {
    NPU_SLOT_IDLE = 0,
    NPU_SLOT_QUEUED = 1,
    NPU_SLOT_DONE = 2,
};

static void *npu_ort_handle;
static const OrtApi *npu_ort;
static OrtEnv *npu_env;
static OrtSessionOptions *npu_opts;
static OrtSession *npu_session;
static OrtMemoryInfo *npu_mem_info;
static OrtAllocator *npu_shm_alloc;
static OrtValue *npu_in_tensor;
static OrtValue *npu_out_tensor;
static vk_buffer npu_in_stage[OA_NPU_SLOTS];
static vk_buffer npu_out_stage[OA_NPU_SLOTS];
static VkFence npu_in_fence[OA_NPU_SLOTS];
static oa_tex npu_rcas_tex;
static VkImageView npu_rcas_view;
static int npu_rcas_ready;
static uint8_t *npu_in_u8;
static uint8_t *npu_out_u8;
static int npu_init_state; /* 0 = uninitialized, 1 = ready, -1 = failed/unavailable */

static pthread_mutex_t npu_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t npu_cv_work = PTHREAD_COND_INITIALIZER;
static pthread_cond_t npu_cv_done = PTHREAD_COND_INITIALIZER;
static pthread_t npu_worker_thread;
static int npu_slot_state[OA_NPU_SLOTS];
static int npu_pending_submit_slot = -1;
static int npu_next_write_slot = 0;
static int npu_last_enqueued_slot = -1;
static uint64_t npu_last_enqueued_frame = 0;

/* 4-way parallel pack/unpack helpers (worker thread + 3 helper threads) */
static pthread_mutex_t npu_pack_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t npu_pack_cv_go = PTHREAD_COND_INITIALIZER;
static pthread_cond_t npu_pack_cv_done = PTHREAD_COND_INITIALIZER;
static pthread_t npu_pack_threads[OA_NPU_PACK_WORKERS - 1];
static int npu_pack_epoch;
static int npu_pack_mode;
static const void *npu_pack_src;
static void *npu_pack_dst;
static _Atomic int npu_pack_remaining;

/* Rolling stats updated by NPU worker and wait site */
static pthread_mutex_t npu_stat_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t npu_stat_frames;
static double npu_stat_fence_ms, npu_stat_run_ms, npu_stat_pack_ms, npu_stat_wait_ms;

static double oa_npu_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static void oa_npu_unpack_range(const uint8_t *restrict src, uint8_t *restrict dst,
                                size_t pix_begin, size_t pix_end)
{
    const uint8_t *s = src + pix_begin * 4u;
    uint8_t *d = dst + pix_begin * 3u;
    size_t count = pix_end - pix_begin;
    size_t i = 0;
    for (; i + 16 <= count; i += 16, s += 64, d += 48) {
        uint8x16x4_t rgba = vld4q_u8(s);
        uint8x16x3_t rgb = {{rgba.val[0], rgba.val[1], rgba.val[2]}};
        vst3q_u8(d, rgb);
    }
    for (; i < count; ++i, s += 4, d += 3) {
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
    }
}

static void oa_npu_pack_range(const uint8_t *restrict src, uint8_t *restrict dst,
                              size_t pix_begin, size_t pix_end)
{
    const uint8_t *s = src + pix_begin * 3u;
    uint8_t *d = dst + pix_begin * 4u;
    const uint8x16_t valpha = vdupq_n_u8(255);
    size_t count = pix_end - pix_begin;
    size_t i = 0;
    for (; i + 16 <= count; i += 16, s += 48, d += 64) {
        uint8x16x3_t rgb = vld3q_u8(s);
        uint8x16x4_t rgba = {{rgb.val[0], rgb.val[1], rgb.val[2], valpha}};
        vst4q_u8(d, rgba);
    }
    for (; i < count; ++i, s += 3, d += 4) {
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
        d[3] = 255;
    }
}

static void oa_npu_pack_slice(int worker_id, int mode, const void *src, void *dst)
{
    size_t total = mode == 0 ? (size_t)OA_NPU_IN_W * OA_NPU_IN_H
                             : (size_t)OA_NPU_OUT_W * OA_NPU_OUT_H;
    size_t begin = (total * (size_t)worker_id) / OA_NPU_PACK_WORKERS;
    size_t end = (total * (size_t)(worker_id + 1)) / OA_NPU_PACK_WORKERS;
    if (mode == 0)
        oa_npu_unpack_range((const uint8_t *)src, (uint8_t *)dst, begin, end);
    else
        oa_npu_pack_range((const uint8_t *)src, (uint8_t *)dst, begin, end);
}

static void *oa_npu_pack_helper_main(void *arg)
{
    int id = (int)(intptr_t)arg;
    int seen_epoch = 0;
    for (;;) {
        pthread_mutex_lock(&npu_pack_lock);
        while (npu_pack_epoch == seen_epoch)
            pthread_cond_wait(&npu_pack_cv_go, &npu_pack_lock);
        seen_epoch = npu_pack_epoch;
        int mode = npu_pack_mode;
        const void *src = npu_pack_src;
        void *dst = npu_pack_dst;
        pthread_mutex_unlock(&npu_pack_lock);

        oa_npu_pack_slice(id, mode, src, dst);

        if (atomic_fetch_sub_explicit(&npu_pack_remaining, 1, memory_order_acq_rel) == 1) {
            pthread_mutex_lock(&npu_pack_lock);
            pthread_cond_signal(&npu_pack_cv_done);
            pthread_mutex_unlock(&npu_pack_lock);
        }
    }
    return NULL;
}

static void oa_npu_run_parallel_pack(int mode, const void *src, void *dst)
{
    pthread_mutex_lock(&npu_pack_lock);
    npu_pack_mode = mode;
    npu_pack_src = src;
    npu_pack_dst = dst;
    atomic_store_explicit(&npu_pack_remaining, OA_NPU_PACK_WORKERS - 1, memory_order_release);
    ++npu_pack_epoch;
    pthread_cond_broadcast(&npu_pack_cv_go);
    pthread_mutex_unlock(&npu_pack_lock);

    oa_npu_pack_slice(0, mode, src, dst);

    if (atomic_load_explicit(&npu_pack_remaining, memory_order_acquire) > 0) {
        pthread_mutex_lock(&npu_pack_lock);
        while (atomic_load_explicit(&npu_pack_remaining, memory_order_acquire) > 0)
            pthread_cond_wait(&npu_pack_cv_done, &npu_pack_lock);
        pthread_mutex_unlock(&npu_pack_lock);
    }
}

static int oa_npu_check_status(OrtStatus *st, const char *what)
{
    if (!st) return 1;
    const char *msg = npu_ort ? npu_ort->GetErrorMessage(st) : "?";
    logf_("NPU_HTP error (%s): %s", what, msg ? msg : "?");
    if (npu_ort) npu_ort->ReleaseStatus(st);
    return 0;
}

static void *oa_npu_worker_main(void *unused)
{
    (void)unused;
    int cursor = 0;
    for (;;) {
        int slot = -1;
        pthread_mutex_lock(&npu_lock);
        for (;;) {
            for (int k = 0; k < OA_NPU_SLOTS; ++k) {
                int s = (cursor + k) % OA_NPU_SLOTS;
                if (npu_slot_state[s] == NPU_SLOT_QUEUED) {
                    slot = s;
                    cursor = (s + 1) % OA_NPU_SLOTS;
                    break;
                }
            }
            if (slot >= 0) break;
            pthread_cond_wait(&npu_cv_work, &npu_lock);
        }
        pthread_mutex_unlock(&npu_lock);

        double t0 = oa_npu_now_ms();
        if (pvkWaitForFences(g_dev, 1, &npu_in_fence[slot], VK_TRUE, UINT64_MAX) != VK_SUCCESS)
            rt_fatal("NPU worker fence wait failed");
        double t1 = oa_npu_now_ms();

        oa_npu_run_parallel_pack(0, npu_in_stage[slot].ptr, npu_in_u8);
        double t2 = oa_npu_now_ms();

        const char *in_names[1] = {"input_nhwc"};
        const char *out_names[1] = {"output_nhwc"};
        oa_npu_check_status(npu_ort->Run(npu_session, NULL, in_names,
                                         (const OrtValue *const *)&npu_in_tensor, 1,
                                         out_names, 1, &npu_out_tensor),
                            "WorkerRun");
        double t3 = oa_npu_now_ms();

        oa_npu_run_parallel_pack(1, npu_out_u8, npu_out_stage[slot].ptr);
        double t4 = oa_npu_now_ms();

        pthread_mutex_lock(&npu_lock);
        npu_slot_state[slot] = NPU_SLOT_DONE;
        pthread_cond_broadcast(&npu_cv_done);
        pthread_mutex_unlock(&npu_lock);

        pthread_mutex_lock(&npu_stat_lock);
        npu_stat_frames++;
        npu_stat_fence_ms += (t1 - t0);
        npu_stat_pack_ms += ((t2 - t1) + (t4 - t3));
        npu_stat_run_ms += (t3 - t2);
        if (npu_stat_frames % 300 == 0) {
            logf_("NPU_HTP_STATS frames=%llu avg_npu_ms=%.2f avg_pack_ms=%.2f avg_fence_ms=%.2f avg_wait_ms=%.2f",
                  (unsigned long long)npu_stat_frames,
                  npu_stat_run_ms / 300.0, npu_stat_pack_ms / 300.0,
                  npu_stat_fence_ms / 300.0, npu_stat_wait_ms / 300.0);
            npu_stat_run_ms = 0.0;
            npu_stat_pack_ms = 0.0;
            npu_stat_fence_ms = 0.0;
            npu_stat_wait_ms = 0.0;
        }
        pthread_mutex_unlock(&npu_stat_lock);
    }
    return NULL;
}

static void oa_npu_on_frame_submitted_locked(void)
{
    int slot = npu_pending_submit_slot;
    npu_pending_submit_slot = -1;
    if (slot < 0 || slot >= OA_NPU_SLOTS || npu_init_state <= 0)
        return;
    if (pvkResetFences(g_dev, 1, &npu_in_fence[slot]) != VK_SUCCESS)
        rt_fatal("NPU in_fence reset failed");
    if (pvkQueueSubmit(g_queue, 0, NULL, npu_in_fence[slot]) != VK_SUCCESS)
        rt_fatal("NPU in_fence submit failed");
    pthread_mutex_lock(&npu_lock);
    npu_slot_state[slot] = NPU_SLOT_QUEUED;
    pthread_cond_signal(&npu_cv_work);
    pthread_mutex_unlock(&npu_lock);
}

static int oa_npu_init(void)
{
    if (npu_init_state) return npu_init_state > 0;
    npu_init_state = -1;

    if (access("/dev/fastrpc-cdsp", R_OK | W_OK) != 0) {
        logf_("NPU_HTP unavailable: /dev/fastrpc-cdsp not accessible");
        return 0;
    }

    const char *root = getenv("OA_OFFLINE_ROOT");
    if (!root || !*root) {
        logf_("NPU_HTP unavailable: OA_OFFLINE_ROOT not set");
        return 0;
    }

    char qnn_dir[1024], ctx_path[1280], adsp_path[1280];
    if (snprintf(qnn_dir, sizeof(qnn_dir), "%s/qnn", root) >= (int)sizeof(qnn_dir) ||
        snprintf(ctx_path, sizeof(ctx_path), "%s/quicksrnet_medium_u8_v79_ctx.onnx", qnn_dir) >= (int)sizeof(ctx_path) ||
        snprintf(adsp_path, sizeof(adsp_path),
                 "%s;/vendor/dsp/cdsp;/vendor/lib/rfsa/adsp;/system/lib/rfsa/adsp;/dsp",
                 qnn_dir) >= (int)sizeof(adsp_path)) {
        logf_("NPU_HTP unavailable: path too long");
        return 0;
    }
    if (access(ctx_path, R_OK) != 0) {
        logf_("NPU_HTP unavailable: missing %s", ctx_path);
        return 0;
    }
    setenv("ADSP_LIBRARY_PATH", adsp_path, 1);

    npu_ort_handle = dlopen("libonnxruntime.so", RTLD_NOW | RTLD_LOCAL);
    if (!npu_ort_handle) {
        logf_("NPU_HTP dlopen(libonnxruntime.so) failed: %s", dlerror());
        return 0;
    }
    typedef const OrtApiBase *(ORT_API_CALL *GetApiBaseFn)(void);
    GetApiBaseFn get_api_base = (GetApiBaseFn)dlsym(npu_ort_handle, "OrtGetApiBase");
    if (!get_api_base) {
        logf_("NPU_HTP dlsym(OrtGetApiBase) failed: %s", dlerror());
        return 0;
    }
    const OrtApiBase *base = get_api_base();
    npu_ort = base ? base->GetApi(ORT_API_VERSION) : NULL;
    if (!npu_ort) {
        logf_("NPU_HTP GetApi(%d) failed (runtime=%s)", ORT_API_VERSION,
              base ? base->GetVersionString() : "null");
        return 0;
    }

    char backend_path[1280] = "libQnnHtp.so";
    Dl_info dli = {0};
    if (dladdr((const void *)get_api_base, &dli) && dli.dli_fname) {
        const char *slash = strrchr(dli.dli_fname, '/');
        if (slash) {
            size_t dir_len = (size_t)(slash - dli.dli_fname);
            if (dir_len + sizeof("/libQnnHtp.so") <= sizeof(backend_path)) {
                memcpy(backend_path, dli.dli_fname, dir_len);
                memcpy(backend_path + dir_len, "/libQnnHtp.so", sizeof("/libQnnHtp.so"));
            }
        }
    }
    logf_("NPU_HTP loading backend=%s adsp=%s", backend_path, adsp_path);
    void *cdsp_rpc = dlopen("libcdsprpc.so", RTLD_NOW | RTLD_LOCAL);
    logf_("NPU_HTP dlopen(libcdsprpc.so)=%s err=%s",
          cdsp_rpc ? "ok" : "FAIL", cdsp_rpc ? "none" : dlerror());

    double t0 = oa_npu_now_ms();
    if (!oa_npu_check_status(npu_ort->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "oa_npu", &npu_env), "CreateEnv"))
        return 0;
    if (!oa_npu_check_status(npu_ort->CreateSessionOptions(&npu_opts), "CreateSessionOptions"))
        return 0;
    if (!oa_npu_check_status(npu_ort->SetSessionGraphOptimizationLevel(npu_opts, ORT_ENABLE_ALL), "SetOptLevel"))
        return 0;

    const char *keys[] = {
        "backend_path",
        "htp_performance_mode",
        "enable_htp_fp16_precision",
        "htp_graph_finalization_optimization_mode",
        "enable_htp_shared_memory_allocator",
    };
    const char *vals[] = {
        backend_path,
        "balanced",
        "0",
        "3",
        "1",
    };
    if (!oa_npu_check_status(
            npu_ort->SessionOptionsAppendExecutionProvider(npu_opts, "QNN", keys, vals,
                                                           sizeof(keys) / sizeof(keys[0])),
            "AppendQNN"))
        return 0;
    if (!oa_npu_check_status(npu_ort->CreateSession(npu_env, ctx_path, npu_opts, &npu_session), "CreateSession"))
        return 0;

    const size_t in_rgba_bytes = (size_t)OA_NPU_IN_W * OA_NPU_IN_H * 4u;
    const size_t out_rgba_bytes = (size_t)OA_NPU_OUT_W * OA_NPU_OUT_H * 4u;
    const size_t in_u8_bytes = (size_t)OA_NPU_IN_W * OA_NPU_IN_H * 3u;
    const size_t out_u8_bytes = (size_t)OA_NPU_OUT_W * OA_NPU_OUT_H * 3u;
    const int64_t in_dims[4] = {1, OA_NPU_IN_H, OA_NPU_IN_W, 3};
    const int64_t out_dims[4] = {1, OA_NPU_OUT_H, OA_NPU_OUT_W, 3};

    int using_shm = 0;
    OrtStatus *shm_st = npu_ort->CreateMemoryInfo("QnnHtpShared", OrtDeviceAllocator, 0,
                                                  OrtMemTypeDefault, &npu_mem_info);
    if (!shm_st) {
        shm_st = npu_ort->CreateAllocator(npu_session, npu_mem_info, &npu_shm_alloc);
        if (!shm_st &&
            oa_npu_check_status(npu_ort->CreateTensorAsOrtValue(
                                    npu_shm_alloc, in_dims, 4,
                                    ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, &npu_in_tensor),
                                "CreateShmInTensor") &&
            oa_npu_check_status(npu_ort->CreateTensorAsOrtValue(
                                    npu_shm_alloc, out_dims, 4,
                                    ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, &npu_out_tensor),
                                "CreateShmOutTensor") &&
            oa_npu_check_status(npu_ort->GetTensorMutableData(npu_in_tensor, (void **)&npu_in_u8),
                                "GetShmInPtr") &&
            oa_npu_check_status(npu_ort->GetTensorMutableData(npu_out_tensor, (void **)&npu_out_u8),
                                "GetShmOutPtr")) {
            using_shm = 1;
        }
    }
    if (!using_shm) {
        if (shm_st) {
            logf_("NPU_HTP QnnHtpShared unavailable (%s), falling back to malloc",
                  npu_ort->GetErrorMessage(shm_st));
            npu_ort->ReleaseStatus(shm_st);
        }
        if (npu_in_tensor) { npu_ort->ReleaseValue(npu_in_tensor); npu_in_tensor = NULL; }
        if (npu_out_tensor) { npu_ort->ReleaseValue(npu_out_tensor); npu_out_tensor = NULL; }
        if (npu_shm_alloc) { npu_ort->ReleaseAllocator(npu_shm_alloc); npu_shm_alloc = NULL; }
        if (npu_mem_info) { npu_ort->ReleaseMemoryInfo(npu_mem_info); npu_mem_info = NULL; }

        if (!oa_npu_check_status(npu_ort->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &npu_mem_info),
                                 "CreateCpuMemoryInfo"))
            return 0;
        npu_in_u8 = (uint8_t *)malloc(in_u8_bytes);
        npu_out_u8 = (uint8_t *)malloc(out_u8_bytes);
        if (!npu_in_u8 || !npu_out_u8) {
            logf_("NPU_HTP tensor buffer malloc failed");
            return 0;
        }
        if (!oa_npu_check_status(npu_ort->CreateTensorWithDataAsOrtValue(
                                     npu_mem_info, npu_in_u8, in_u8_bytes, in_dims, 4,
                                     ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, &npu_in_tensor),
                                 "CreateInTensor") ||
            !oa_npu_check_status(npu_ort->CreateTensorWithDataAsOrtValue(
                                     npu_mem_info, npu_out_u8, out_u8_bytes, out_dims, 4,
                                     ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, &npu_out_tensor),
                                 "CreateOutTensor"))
            return 0;
    }

    const VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (int i = 0; i < OA_NPU_SLOTS; ++i) {
        if (!make_buffer_with_mapping(&npu_in_stage[i], in_rgba_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1) ||
            !make_buffer_with_mapping(&npu_out_stage[i], out_rgba_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1) ||
            pvkCreateFence(g_dev, &fci, NULL, &npu_in_fence[i]) != VK_SUCCESS) {
            logf_("NPU_HTP staging/fence alloc failed slot=%d", i);
            return 0;
        }
        npu_slot_state[i] = NPU_SLOT_IDLE;
    }

    npu_rcas_tex = (oa_tex){
        .w = OA_NPU_OUT_W, .h = OA_NPU_OUT_H, .depth = 1, .mips = 1, .layers = 1,
        .vkfmt = VK_FORMAT_R8G8B8A8_UNORM,
    };
    if (make_image(&npu_rcas_tex, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                   0, VK_IMAGE_TYPE_2D)) {
        npu_rcas_view = make_view(&npu_rcas_tex, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
                                  VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, 0);
    }

    for (int i = 0; i < OA_NPU_PACK_WORKERS - 1; ++i)
        pthread_create(&npu_pack_threads[i], NULL, oa_npu_pack_helper_main, (void *)(intptr_t)(i + 1));
    pthread_create(&npu_worker_thread, NULL, oa_npu_worker_main, NULL);

    npu_init_state = 1;
    logf_("NPU_HTP initialized: QuickSRNet Medium 2x W8A8 INT8 async (perf=balanced mem=%s %d slots, %d pack128, rcas=0.30/%d) in %.1f ms",
          using_shm ? "QnnHtpShared" : "malloc", OA_NPU_SLOTS, OA_NPU_PACK_WORKERS,
          npu_rcas_view != VK_NULL_HANDLE, oa_npu_now_ms() - t0);
    return 1;
}

static int oa_upscale_npu(oa_context *c, oa_tex *src, oa_tex *dst, uint32_t src_w, uint32_t src_h)
{
    if (src_w != OA_NPU_IN_W || src_h != OA_NPU_IN_H ||
        dst->w != OA_NPU_OUT_W || dst->h != OA_NPU_OUT_H ||
        src->vkfmt != VK_FORMAT_R8G8B8A8_UNORM || dst->vkfmt != VK_FORMAT_R8G8B8A8_UNORM)
        return 0;
    if (!oa_npu_init())
        return 0;

    int write_slot = npu_next_write_slot;
    npu_next_write_slot = (npu_next_write_slot + 1) % OA_NPU_SLOTS;

    pthread_mutex_lock(&npu_lock);
    while (npu_slot_state[write_slot] == NPU_SLOT_QUEUED)
        pthread_cond_wait(&npu_cv_done, &npu_lock);
    npu_slot_state[write_slot] = NPU_SLOT_IDLE;
    pthread_mutex_unlock(&npu_lock);

    end_rendering(c);
    VkCommandBuffer cmd = g_cur->cmd;

    transition_tex(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const VkBufferImageCopy in_copy = {
        .bufferOffset = 0,
        .bufferRowLength = OA_NPU_IN_W,
        .bufferImageHeight = OA_NPU_IN_H,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageOffset = {0, 0, 0},
        .imageExtent = {OA_NPU_IN_W, OA_NPU_IN_H, 1},
    };
    pvkCmdCopyImageToBuffer(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            npu_in_stage[write_slot].buf, 1, &in_copy);
    npu_pending_submit_slot = write_slot;

    int read_slot = npu_last_enqueued_slot;
    int have_prev = (read_slot >= 0 && read_slot != write_slot &&
                     g_frame >= npu_last_enqueued_frame &&
                     g_frame - npu_last_enqueued_frame <= 2);
    npu_last_enqueued_slot = write_slot;
    npu_last_enqueued_frame = g_frame;

    if (!have_prev) {
        /* Prime the 1-frame NPU pipeline while presenting this single warmup frame via SGSR v1. */
        transition_tex(cmd, src, src->is_rt ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier_all(cmd);
        return 0;
    }

    double w0 = oa_npu_now_ms();
    pthread_mutex_lock(&npu_lock);
    while (npu_slot_state[read_slot] == NPU_SLOT_QUEUED)
        pthread_cond_wait(&npu_cv_done, &npu_lock);
    int ready = (npu_slot_state[read_slot] == NPU_SLOT_DONE);
    pthread_mutex_unlock(&npu_lock);
    double w1 = oa_npu_now_ms();

    pthread_mutex_lock(&npu_stat_lock);
    npu_stat_wait_ms += (w1 - w0);
    pthread_mutex_unlock(&npu_stat_lock);

    if (!ready) {
        transition_tex(cmd, src, src->is_rt ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier_all(cmd);
        return 0;
    }

    const VkBufferImageCopy out_copy = {
        .bufferOffset = 0,
        .bufferRowLength = OA_NPU_OUT_W,
        .bufferImageHeight = OA_NPU_OUT_H,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageOffset = {0, 0, 0},
        .imageExtent = {OA_NPU_OUT_W, OA_NPU_OUT_H, 1},
    };
    VkPipeline rcas = npu_rcas_view ? upscale_fsr_rcas_pipeline(dst->vkfmt) : VK_NULL_HANDLE;
    VkImageView dst_view = rcas ? hdr_texture_view(dst) : VK_NULL_HANDLE;
    if (rcas && dst_view) {
        OaUpscaleFrame *uf = &upscale_frames[g_cur - g_f];
        image_layout(cmd, npu_rcas_tex.image, VK_IMAGE_ASPECT_COLOR_BIT,
                     npu_rcas_ready ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        pvkCmdCopyBufferToImage(cmd, npu_out_stage[read_slot].buf, npu_rcas_tex.image,
                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &out_copy);
        image_layout(cmd, npu_rcas_tex.image, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        npu_rcas_tex.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        npu_rcas_ready = 1;
        upscale_write_descriptor(uf->pre_ui_pass1_set, npu_rcas_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier_all(cmd);

        transition_tex(cmd, dst, VK_IMAGE_LAYOUT_GENERAL);
        const VkExtent2D dst_area = {dst->w, dst->h};
        const VkRect2D dst_rect = {{0, 0}, dst_area};
        const OaUpscalePush rcas_push = {
            .srcInvSize = {1.0f / (float)OA_NPU_OUT_W, 1.0f / (float)OA_NPU_OUT_H},
            .srcOrigin = {0.0f, 0.0f},
            .srcSpan = {1.0f, 1.0f},
            .sharpness = 0.30f,
            .pad = 0.0f,
        };
        upscale_draw(cmd, rcas, uf->pre_ui_pass1_set, dst_view, VK_IMAGE_LAYOUT_GENERAL,
                     dst_area, dst_rect, VK_ATTACHMENT_LOAD_OP_DONT_CARE, &rcas_push);
    } else {
        transition_tex(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        pvkCmdCopyBufferToImage(cmd, npu_out_stage[read_slot].buf, dst->image,
                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &out_copy);
        transition_tex(cmd, dst, VK_IMAGE_LAYOUT_GENERAL);
    }
    transition_tex(cmd, src, src->is_rt ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier_all(cmd);

    c->pipeline_valid = 0;
    c->cache_valid = 0;
    c->region_bindings_epoch = 0;
    set_texture_region(dst, OA_RESOLUTION_FULL);
    return 1;
}
