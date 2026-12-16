/* Lock-free SPSC Vulkan Render Thread queue for graphics_android.c.
 * Runs all immediate-context D3D11 -> Vulkan command recording, descriptor
 * updates, queue submit, and swapchain present on the second prime core (cpu7)
 * asynchronously, pipelined up to 1 frame ahead of the main guest thread (cpu6).
 */
#ifdef __ANDROID__
#include <linux/futex.h>
#include <sys/syscall.h>
#endif
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <unistd.h>

static inline void oa_futex_wake(atomic_uint *addr) {
#ifdef __ANDROID__
    syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
#else
    (void)addr;
#endif
}

static inline void oa_futex_wait(atomic_uint *addr, uint32_t expected) {
#ifdef __ANDROID__
    syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, expected, NULL, NULL, 0);
#else
    (void)addr;
    (void)expected;
    usleep(50);
#endif
}

extern void ogd_pin_main_core_once(void);
extern void ogd_pin_render_core_once(void);
extern void ogd_main_frame_tick(void);

extern int oa_vk_is_ring_buffer(void *resource);
extern int oa_vk_get_ring_shadow(void *resource, uint32_t *out_guest, uint32_t *out_size);
extern void oa_vk_rt_cb_upload(void *resource, const void *data, uint32_t bytes);
extern void oa_vk_rt_vb_range_upload(void *resource, uint32_t map_type, uint32_t off, uint32_t len, const void *data);

#define RT_CMD_CAP   65536u
#define RT_CMD_MASK  (RT_CMD_CAP - 1u)
#define RT_SLAB_SIZE (16u << 20)
#define RT_SLAB_MASK ((uint64_t)(RT_SLAB_SIZE - 1u))

enum {
    RT_CMD_NONE = 0,
    RT_CMD_CB_UPLOAD,
    RT_CMD_VB_RANGE_UPLOAD,
    RT_CMD_CLEAR_STATE,
    RT_CMD_SET_CB,
    RT_CMD_SET_SRV,
    RT_CMD_SET_SMP,
    RT_CMD_SET_SHADER,
    RT_CMD_IA_LAYOUT,
    RT_CMD_IA_TOPOLOGY,
    RT_CMD_IA_VBS,
    RT_CMD_IA_IB,
    RT_CMD_RS_STATE,
    RT_CMD_RS_VIEWPORTS,
    RT_CMD_RS_SCISSORS,
    RT_CMD_OM_BLEND,
    RT_CMD_OM_DEPTH,
    RT_CMD_OM_TARGETS,
    RT_CMD_DRAW,
    RT_CMD_DRAW_INDEXED,
    RT_CMD_DRAW_INSTANCED,
    RT_CMD_DRAW_INDEXED_INSTANCED,
    RT_CMD_CLEAR_RTV,
    RT_CMD_CLEAR_DSV,
    RT_CMD_UPDATE_SUBRESOURCE_BUF,
    RT_CMD_COPY_RESOURCE,
    RT_CMD_COPY_SUBRESOURCE_REGION,
    RT_CMD_RESOLVE_SUBRESOURCE,
    RT_CMD_GENERATE_MIPS,
    RT_CMD_SET_PREDICATION,
    RT_CMD_QUERY_BEGIN,
    RT_CMD_QUERY_END,
    RT_CMD_PRESENT,
    RT_CMD_FENCE
};

typedef struct {
    uint8_t op;
    uint8_t stage;
    uint16_t flags;
    uint32_t u0;
    uint32_t u1;
    uint32_t u2;
    uint32_t u3;
    void *p0;
    void *p1;
    uint64_t slab_end;
    union {
        float f[4];
        uint32_t u32[4];
        struct { uint32_t slab_off, size, arg0, arg1; } s;
    };
} RtCmd;

static struct {
    _Alignas(64) atomic_uint head;
    _Alignas(64) atomic_uint tail;
    _Alignas(64) atomic_uint_fast64_t slab_head;
    _Alignas(64) atomic_uint_fast64_t slab_tail;
    _Alignas(64) atomic_uint_fast64_t frames_enqueued;
    _Alignas(64) atomic_uint_fast64_t frames_completed;
    _Alignas(64) atomic_uint_fast64_t fence_seq;
    _Alignas(64) atomic_uint_fast64_t fence_done;
    _Alignas(64) atomic_uint rt_sleeping;
    _Alignas(64) atomic_uint main_sleeping;

    _Atomic int active;
    ID3D11DeviceContext *imm_ctx;
    pthread_t thread;
    RtCmd *cmds;
    uint8_t *slab;

    uint64_t stat_flushes;
    uint64_t stat_ring_stalls;
    uint64_t stat_slab_stalls;
    uint64_t stat_present_waits;
} g_rt;

static inline void oa_rt_yield(void) {
#if defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#else
    sched_yield();
#endif
}

static inline void oa_rt_wake_worker(void) {
    if (atomic_load_explicit(&g_rt.rt_sleeping, memory_order_seq_cst)) {
        atomic_store_explicit(&g_rt.rt_sleeping, 0u, memory_order_relaxed);
        oa_futex_wake(&g_rt.rt_sleeping);
    }
}

static inline void oa_rt_wake_main(void) {
    if (atomic_load_explicit(&g_rt.main_sleeping, memory_order_seq_cst)) {
        atomic_store_explicit(&g_rt.main_sleeping, 0u, memory_order_relaxed);
        oa_futex_wake(&g_rt.main_sleeping);
    }
}

static inline int oa_rt_active(void) {
    return atomic_load_explicit(&g_rt.active, memory_order_acquire) != 0;
}

static RtCmd *oa_rt_begin_cmd(uint32_t slab_bytes, uint32_t *out_off, uint64_t *out_end) {
    uint32_t head = atomic_load_explicit(&g_rt.head, memory_order_relaxed);
    if ((head - atomic_load_explicit(&g_rt.tail, memory_order_acquire)) >= RT_CMD_CAP) {
        g_rt.stat_ring_stalls++;
        oa_rt_wake_worker();
        while ((head - atomic_load_explicit(&g_rt.tail, memory_order_acquire)) >= RT_CMD_CAP) {
            int spun = 0;
            for (int i = 0; i < 1000; ++i) {
                oa_rt_yield();
                if ((head - atomic_load_explicit(&g_rt.tail, memory_order_acquire)) < RT_CMD_CAP) {
                    spun = 1;
                    break;
                }
            }
            if (spun) break;
            atomic_store_explicit(&g_rt.main_sleeping, 1u, memory_order_seq_cst);
            oa_rt_wake_worker();
            if ((head - atomic_load_explicit(&g_rt.tail, memory_order_seq_cst)) >= RT_CMD_CAP) {
                oa_futex_wait(&g_rt.main_sleeping, 1);
            }
            atomic_store_explicit(&g_rt.main_sleeping, 0u, memory_order_relaxed);
        }
    }

    uint64_t slab_end = 0;
    uint32_t slab_off = 0;
    if (slab_bytes) {
        uint32_t aligned = (slab_bytes + 15u) & ~15u;
        if (aligned > (RT_SLAB_SIZE >> 1))
            rt_fatal("render thread slab request too large: %u bytes", aligned);
        uint64_t sh = atomic_load_explicit(&g_rt.slab_head, memory_order_relaxed);
        uint32_t off = (uint32_t)(sh & RT_SLAB_MASK);
        if (off + aligned > RT_SLAB_SIZE) {
            sh += (uint64_t)(RT_SLAB_SIZE - off);
            off = 0;
        }
        uint64_t need_tail = sh + aligned;
        if (need_tail - atomic_load_explicit(&g_rt.slab_tail, memory_order_acquire) > RT_SLAB_SIZE) {
            g_rt.stat_slab_stalls++;
            oa_rt_wake_worker();
            while (need_tail - atomic_load_explicit(&g_rt.slab_tail, memory_order_acquire) > RT_SLAB_SIZE) {
                int spun = 0;
                for (int i = 0; i < 1000; ++i) {
                    oa_rt_yield();
                    if (need_tail - atomic_load_explicit(&g_rt.slab_tail, memory_order_acquire) <= RT_SLAB_SIZE) {
                        spun = 1;
                        break;
                    }
                }
                if (spun) break;
                atomic_store_explicit(&g_rt.main_sleeping, 1u, memory_order_seq_cst);
                oa_rt_wake_worker();
                if (need_tail - atomic_load_explicit(&g_rt.slab_tail, memory_order_seq_cst) > RT_SLAB_SIZE) {
                    oa_futex_wait(&g_rt.main_sleeping, 1);
                }
                atomic_store_explicit(&g_rt.main_sleeping, 0u, memory_order_relaxed);
            }
        }
        atomic_store_explicit(&g_rt.slab_head, need_tail, memory_order_relaxed);
        slab_off = off;
        slab_end = need_tail;
    }

    if (out_off) *out_off = slab_off;
    if (out_end) *out_end = slab_end;
    RtCmd *cmd = &g_rt.cmds[head & RT_CMD_MASK];
    cmd->slab_end = slab_end;
    return cmd;
}

static inline void oa_rt_commit_cmd(void) {
    uint32_t head = atomic_load_explicit(&g_rt.head, memory_order_relaxed);
    atomic_store_explicit(&g_rt.head, head + 1u, memory_order_release);
    if ((head & 31u) == 31u) oa_rt_wake_worker();
}

static inline void oa_rt_commit_cmd_wake(void) {
    uint32_t head = atomic_load_explicit(&g_rt.head, memory_order_relaxed);
    atomic_store_explicit(&g_rt.head, head + 1u, memory_order_seq_cst);
    oa_rt_wake_worker();
}

static void oa_rt_exec_cmd(ID3D11DeviceContext *imm, const RtCmd *cmd) {
    switch (cmd->op) {
    case RT_CMD_CB_UPLOAD:
        oa_vk_rt_cb_upload(cmd->p0, g_rt.slab + cmd->s.slab_off, cmd->s.size);
        break;
    case RT_CMD_VB_RANGE_UPLOAD:
        oa_vk_rt_vb_range_upload(cmd->p0, cmd->u0, cmd->u1, cmd->u2, g_rt.slab + cmd->s.slab_off);
        break;
    case RT_CMD_CLEAR_STATE:
        ID3D11DeviceContext_ClearState(imm);
        break;
    case RT_CMD_SET_CB: {
        ID3D11Buffer *const *b = (ID3D11Buffer *const *)(g_rt.slab + cmd->s.slab_off);
        switch (cmd->stage) {
        case 0: ID3D11DeviceContext_VSSetConstantBuffers(imm, cmd->u0, cmd->u1, b); break;
        case 1: ID3D11DeviceContext_PSSetConstantBuffers(imm, cmd->u0, cmd->u1, b); break;
        case 2: ID3D11DeviceContext_GSSetConstantBuffers(imm, cmd->u0, cmd->u1, b); break;
        case 3: ID3D11DeviceContext_HSSetConstantBuffers(imm, cmd->u0, cmd->u1, b); break;
        case 4: ID3D11DeviceContext_DSSetConstantBuffers(imm, cmd->u0, cmd->u1, b); break;
        case 5: ID3D11DeviceContext_CSSetConstantBuffers(imm, cmd->u0, cmd->u1, b); break;
        }
        break;
    }
    case RT_CMD_SET_SRV: {
        ID3D11ShaderResourceView *const *v = (ID3D11ShaderResourceView *const *)(g_rt.slab + cmd->s.slab_off);
        switch (cmd->stage) {
        case 0: ID3D11DeviceContext_VSSetShaderResources(imm, cmd->u0, cmd->u1, v); break;
        case 1: ID3D11DeviceContext_PSSetShaderResources(imm, cmd->u0, cmd->u1, v); break;
        case 2: ID3D11DeviceContext_GSSetShaderResources(imm, cmd->u0, cmd->u1, v); break;
        case 3: ID3D11DeviceContext_HSSetShaderResources(imm, cmd->u0, cmd->u1, v); break;
        case 4: ID3D11DeviceContext_DSSetShaderResources(imm, cmd->u0, cmd->u1, v); break;
        case 5: ID3D11DeviceContext_CSSetShaderResources(imm, cmd->u0, cmd->u1, v); break;
        }
        break;
    }
    case RT_CMD_SET_SMP: {
        ID3D11SamplerState *const *s = (ID3D11SamplerState *const *)(g_rt.slab + cmd->s.slab_off);
        switch (cmd->stage) {
        case 0: ID3D11DeviceContext_VSSetSamplers(imm, cmd->u0, cmd->u1, s); break;
        case 1: ID3D11DeviceContext_PSSetSamplers(imm, cmd->u0, cmd->u1, s); break;
        case 2: ID3D11DeviceContext_GSSetSamplers(imm, cmd->u0, cmd->u1, s); break;
        case 3: ID3D11DeviceContext_HSSetSamplers(imm, cmd->u0, cmd->u1, s); break;
        case 4: ID3D11DeviceContext_DSSetSamplers(imm, cmd->u0, cmd->u1, s); break;
        case 5: ID3D11DeviceContext_CSSetSamplers(imm, cmd->u0, cmd->u1, s); break;
        }
        break;
    }
    case RT_CMD_SET_SHADER:
        switch (cmd->stage) {
        case 0: ID3D11DeviceContext_VSSetShader(imm, (ID3D11VertexShader *)cmd->p0, NULL, 0); break;
        case 1: ID3D11DeviceContext_PSSetShader(imm, (ID3D11PixelShader *)cmd->p0, NULL, 0); break;
        case 2: ID3D11DeviceContext_GSSetShader(imm, (ID3D11GeometryShader *)cmd->p0, NULL, 0); break;
        case 3: ID3D11DeviceContext_HSSetShader(imm, (ID3D11HullShader *)cmd->p0, NULL, 0); break;
        case 4: ID3D11DeviceContext_DSSetShader(imm, (ID3D11DomainShader *)cmd->p0, NULL, 0); break;
        case 5: ID3D11DeviceContext_CSSetShader(imm, (ID3D11ComputeShader *)cmd->p0, NULL, 0); break;
        }
        break;
    case RT_CMD_IA_LAYOUT:
        ID3D11DeviceContext_IASetInputLayout(imm, (ID3D11InputLayout *)cmd->p0);
        break;
    case RT_CMD_IA_TOPOLOGY:
        ID3D11DeviceContext_IASetPrimitiveTopology(imm, cmd->u0);
        break;
    case RT_CMD_IA_VBS: {
        const uint8_t *base = g_rt.slab + cmd->s.slab_off;
        ID3D11Buffer *const *b = (ID3D11Buffer *const *)base;
        const UINT *st = (const UINT *)(base + cmd->s.arg0);
        const UINT *of = (const UINT *)(base + cmd->s.arg1);
        ID3D11DeviceContext_IASetVertexBuffers(imm, cmd->u0, cmd->u1, b, st, of);
        break;
    }
    case RT_CMD_IA_IB:
        ID3D11DeviceContext_IASetIndexBuffer(imm, (ID3D11Buffer *)cmd->p0, cmd->u0, cmd->u1);
        break;
    case RT_CMD_RS_STATE:
        ID3D11DeviceContext_RSSetState(imm, (ID3D11RasterizerState *)cmd->p0);
        break;
    case RT_CMD_RS_VIEWPORTS:
        ID3D11DeviceContext_RSSetViewports(imm, cmd->u0,
            cmd->flags ? (const D3D11_VIEWPORT *)(g_rt.slab + cmd->s.slab_off) : NULL);
        break;
    case RT_CMD_RS_SCISSORS:
        ID3D11DeviceContext_RSSetScissorRects(imm, cmd->u0,
            cmd->flags ? (const D3D11_RECT *)(g_rt.slab + cmd->s.slab_off) : NULL);
        break;
    case RT_CMD_OM_BLEND:
        ID3D11DeviceContext_OMSetBlendState(imm, (ID3D11BlendState *)cmd->p0,
            cmd->flags ? cmd->f : NULL, cmd->u0);
        break;
    case RT_CMD_OM_DEPTH:
        ID3D11DeviceContext_OMSetDepthStencilState(imm, (ID3D11DepthStencilState *)cmd->p0, cmd->u0);
        break;
    case RT_CMD_OM_TARGETS:
        ID3D11DeviceContext_OMSetRenderTargets(imm, cmd->u0,
            cmd->u0 ? (ID3D11RenderTargetView *const *)(g_rt.slab + cmd->s.slab_off) : NULL,
            (ID3D11DepthStencilView *)cmd->p0);
        break;
    case RT_CMD_DRAW:
        ID3D11DeviceContext_Draw(imm, cmd->u0, cmd->u1);
        break;
    case RT_CMD_DRAW_INDEXED:
        ID3D11DeviceContext_DrawIndexed(imm, cmd->u0, cmd->u1, (INT)cmd->u2);
        break;
    case RT_CMD_DRAW_INSTANCED:
        ID3D11DeviceContext_DrawInstanced(imm, cmd->u0, cmd->u1, cmd->u2, cmd->u3);
        break;
    case RT_CMD_DRAW_INDEXED_INSTANCED:
        ID3D11DeviceContext_DrawIndexedInstanced(imm, cmd->u0, cmd->u1, cmd->u2, (INT)cmd->u3, cmd->u32[0]);
        break;
    case RT_CMD_CLEAR_RTV:
        ID3D11DeviceContext_ClearRenderTargetView(imm, (ID3D11RenderTargetView *)cmd->p0, cmd->f);
        break;
    case RT_CMD_CLEAR_DSV:
        ID3D11DeviceContext_ClearDepthStencilView(imm, (ID3D11DepthStencilView *)cmd->p0,
            cmd->u0, cmd->f[0], (UINT8)cmd->u1);
        break;
    case RT_CMD_UPDATE_SUBRESOURCE_BUF:
        ID3D11DeviceContext_UpdateSubresource(imm, (ID3D11Resource *)cmd->p0, cmd->u0,
            cmd->flags ? (const D3D11_BOX *)(g_rt.slab + cmd->s.slab_off) : NULL,
            g_rt.slab + cmd->s.slab_off + cmd->s.arg0, cmd->u1, cmd->u2);
        break;
    case RT_CMD_COPY_RESOURCE:
        ID3D11DeviceContext_CopyResource(imm, (ID3D11Resource *)cmd->p0, (ID3D11Resource *)cmd->p1);
        break;
    case RT_CMD_COPY_SUBRESOURCE_REGION:
        ID3D11DeviceContext_CopySubresourceRegion(imm, (ID3D11Resource *)cmd->p0, cmd->u0,
            cmd->u1, cmd->u2, cmd->u3, (ID3D11Resource *)cmd->p1, cmd->s.arg0,
            cmd->flags ? (const D3D11_BOX *)(g_rt.slab + cmd->s.slab_off) : NULL);
        break;
    case RT_CMD_RESOLVE_SUBRESOURCE:
        ID3D11DeviceContext_ResolveSubresource(imm, (ID3D11Resource *)cmd->p0, cmd->u0,
            (ID3D11Resource *)cmd->p1, cmd->u1, cmd->u2);
        break;
    case RT_CMD_GENERATE_MIPS:
        ID3D11DeviceContext_GenerateMips(imm, (ID3D11ShaderResourceView *)cmd->p0);
        break;
    case RT_CMD_SET_PREDICATION:
        ID3D11DeviceContext_SetPredication(imm, (ID3D11Predicate *)cmd->p0, cmd->u0);
        break;
    case RT_CMD_QUERY_BEGIN:
        ID3D11DeviceContext_Begin(imm, (ID3D11Asynchronous *)cmd->p0);
        break;
    case RT_CMD_QUERY_END:
        ID3D11DeviceContext_End(imm, (ID3D11Asynchronous *)cmd->p0);
        break;
    case RT_CMD_PRESENT: {
        HRESULT hr = IDXGISwapChain_Present((IDXGISwapChain *)cmd->p0, cmd->u0, cmd->u1);
        (void)hr;
        atomic_fetch_add_explicit(&g_rt.frames_completed, 1u, memory_order_release);
        oa_rt_wake_main();
        break;
    }
    case RT_CMD_FENCE: {
        uint64_t seq = ((uint64_t)cmd->u1 << 32) | cmd->u0;
        atomic_store_explicit(&g_rt.fence_done, seq, memory_order_release);
        oa_rt_wake_main();
        break;
    }
    }
}

static void *oa_rt_worker(void *arg) {
    (void)arg;
    ogd_pin_render_core_once();
#ifdef __ANDROID__
    rt_log("OGD_RT: render thread started tid=%d", (int)gettid());
#else
    rt_log("OGD_RT: render thread started tid=%lu", (unsigned long)pthread_self());
#endif
    ID3D11DeviceContext *imm = g_rt.imm_ctx;
    uint32_t tail = 0;

    for (;;) {
        uint32_t head = atomic_load_explicit(&g_rt.head, memory_order_acquire);
        if (tail == head) {
            for (int spin = 0; spin < 3000; ++spin) {
                oa_rt_yield();
                head = atomic_load_explicit(&g_rt.head, memory_order_acquire);
                if (tail != head) goto process;
            }
            atomic_store_explicit(&g_rt.rt_sleeping, 1u, memory_order_seq_cst);
            head = atomic_load_explicit(&g_rt.head, memory_order_seq_cst);
            if (tail == head) {
                oa_futex_wait(&g_rt.rt_sleeping, 1);
                atomic_store_explicit(&g_rt.rt_sleeping, 0u, memory_order_relaxed);
                continue;
            }
            atomic_store_explicit(&g_rt.rt_sleeping, 0u, memory_order_relaxed);
        }
process:
        while (tail != head) {
            const RtCmd *cmd = &g_rt.cmds[tail & RT_CMD_MASK];
            oa_rt_exec_cmd(imm, cmd);
            if (cmd->slab_end) {
                atomic_store_explicit(&g_rt.slab_tail, cmd->slab_end, memory_order_release);
            }
            tail++;
            if ((tail & 15u) == 0u) {
                atomic_store_explicit(&g_rt.tail, tail, memory_order_release);
            }
            if ((tail & 63u) == 0u) {
                oa_rt_wake_main();
            }
        }
        atomic_store_explicit(&g_rt.tail, tail, memory_order_release);
        oa_rt_wake_main();
    }
    return NULL;
}

static void oa_rt_init(void *imm_ctx) {
    static pthread_mutex_t init_lock = PTHREAD_MUTEX_INITIALIZER;
    if (!imm_ctx || oa_rt_active()) return;
    pthread_mutex_lock(&init_lock);
    if (!oa_rt_active()) {
        ogd_pin_main_core_once();
        g_rt.cmds = calloc(RT_CMD_CAP, sizeof(RtCmd));
        g_rt.slab = malloc(RT_SLAB_SIZE);
        if (!g_rt.cmds || !g_rt.slab) rt_fatal("render thread buffer allocation failed");
        g_rt.imm_ctx = (ID3D11DeviceContext *)imm_ctx;
        if (pthread_create(&g_rt.thread, NULL, oa_rt_worker, NULL) != 0)
            rt_fatal("render thread creation failed");
        atomic_store_explicit(&g_rt.active, 1, memory_order_release);
    }
    pthread_mutex_unlock(&init_lock);
}

static void oa_rt_flush(void) {
    if (!oa_rt_active() || pthread_equal(pthread_self(), g_rt.thread)) return;
    g_rt.stat_flushes++;
    uint64_t seq = atomic_fetch_add_explicit(&g_rt.fence_seq, 1u, memory_order_relaxed) + 1u;
    RtCmd *cmd = oa_rt_begin_cmd(0, NULL, NULL);
    cmd->op = RT_CMD_FENCE;
    cmd->u0 = (uint32_t)seq;
    cmd->u1 = (uint32_t)(seq >> 32);
    oa_rt_commit_cmd_wake();

    while (atomic_load_explicit(&g_rt.fence_done, memory_order_acquire) < seq) {
        int spun = 0;
        for (int i = 0; i < 2000; ++i) {
            oa_rt_yield();
            if (atomic_load_explicit(&g_rt.fence_done, memory_order_acquire) >= seq) {
                spun = 1;
                break;
            }
        }
        if (spun) break;
        atomic_store_explicit(&g_rt.main_sleeping, 1u, memory_order_seq_cst);
        oa_rt_wake_worker();
        if (atomic_load_explicit(&g_rt.fence_done, memory_order_seq_cst) < seq) {
            oa_futex_wait(&g_rt.main_sleeping, 1);
        }
        atomic_store_explicit(&g_rt.main_sleeping, 0u, memory_order_relaxed);
    }
}

static HRESULT oa_rt_present(void *swapchain, UINT sync, UINT flags) {
    RtCmd *cmd = oa_rt_begin_cmd(0, NULL, NULL);
    cmd->op = RT_CMD_PRESENT;
    cmd->p0 = swapchain;
    cmd->u0 = sync;
    cmd->u1 = flags;
    oa_rt_commit_cmd_wake();

    uint64_t enq = atomic_fetch_add_explicit(&g_rt.frames_enqueued, 1u, memory_order_relaxed) + 1u;
    if (enq - atomic_load_explicit(&g_rt.frames_completed, memory_order_acquire) > 1u) {
        g_rt.stat_present_waits++;
        while (enq - atomic_load_explicit(&g_rt.frames_completed, memory_order_acquire) > 1u) {
            int spun = 0;
            for (int i = 0; i < 2000; ++i) {
                oa_rt_yield();
                if (enq - atomic_load_explicit(&g_rt.frames_completed, memory_order_acquire) <= 1u) {
                    spun = 1;
                    break;
                }
            }
            if (spun) break;
            atomic_store_explicit(&g_rt.main_sleeping, 1u, memory_order_seq_cst);
            oa_rt_wake_worker();
            if (enq - atomic_load_explicit(&g_rt.frames_completed, memory_order_seq_cst) > 1u) {
                oa_futex_wait(&g_rt.main_sleeping, 1);
            }
            atomic_store_explicit(&g_rt.main_sleeping, 0u, memory_order_relaxed);
        }
    }
    if ((enq % 600u) == 1u && enq > 1u) {
        rt_log("OGD_RT: frames=%llu flushes=%llu ring_stalls=%llu slab_stalls=%llu present_waits=%llu",
               (unsigned long long)enq,
               (unsigned long long)g_rt.stat_flushes,
               (unsigned long long)g_rt.stat_ring_stalls,
               (unsigned long long)g_rt.stat_slab_stalls,
               (unsigned long long)g_rt.stat_present_waits);
    }
    ogd_main_frame_tick();
    return S_OK;
}

static void oa_rt_enqueue_cb_upload(void *resource, const void *src, uint32_t bytes) {
    uint32_t off;
    RtCmd *cmd = oa_rt_begin_cmd(bytes ? bytes : 16u, &off, NULL);
    if (bytes) memcpy(g_rt.slab + off, src, bytes);
    cmd->op = RT_CMD_CB_UPLOAD;
    cmd->p0 = resource;
    cmd->s.slab_off = off;
    cmd->s.size = bytes;
    oa_rt_commit_cmd();
}

static void oa_rt_enqueue_vb_range(void *resource, uint32_t map_type, uint32_t range_off, uint32_t len, const void *src) {
    uint32_t off;
    RtCmd *cmd = oa_rt_begin_cmd(len ? len : 16u, &off, NULL);
    if (len) memcpy(g_rt.slab + off, src, len);
    cmd->op = RT_CMD_VB_RANGE_UPLOAD;
    cmd->p0 = resource;
    cmd->u0 = map_type;
    cmd->u1 = range_off;
    cmd->u2 = len;
    cmd->s.slab_off = off;
    cmd->s.size = len;
    oa_rt_commit_cmd();
}

static void oa_rt_enqueue_obj_array(uint8_t op, uint8_t stage, UINT start, UINT n, uint32_t guest_arr) {
    if (!n) return;
    uint32_t off;
    uint32_t bytes = n * (uint32_t)sizeof(void *);
    RtCmd *cmd = oa_rt_begin_cmd(bytes, &off, NULL);
    void **dst = (void **)(g_rt.slab + off);
    for (UINT i = 0; i < n; ++i)
        dst[i] = guest_arr ? host_object(ld32(guest_arr + 4u * i)) : NULL;
    cmd->op = op;
    cmd->stage = stage;
    cmd->u0 = start;
    cmd->u1 = n;
    cmd->s.slab_off = off;
    cmd->s.size = bytes;
    oa_rt_commit_cmd();
}
