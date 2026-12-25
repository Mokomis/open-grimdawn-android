/* Part of oa_vk_fullscreen.c: DXGI swap chain and presentation. Included in place; not compiled on its own. */
/* ---- DXGI ---- */
static void dxgi_screen_size(UINT *w, UINT *h) {
    extern int oa_android_buffer_width(void), oa_android_buffer_height(void);
    int bw = oa_android_buffer_width(), bh = oa_android_buffer_height();
    *w = bw > 0 ? (UINT)bw : 1920u;
    *h = bh > 0 ? (UINT)bh : 1080u;
}
static HRESULT COM x_get_parent(obj *o, const GUID *iid, void **out) {
    obj *p = (o->kind == K_DXGI_DEVICE || o->kind == K_OUTPUT) ? g_adapter : g_factory;
    (void)iid;
    o_addref(p);
    *out = p;
    return S_OK_;
}
static HRESULT COM x_get_adapter(obj *o, void **out) { (void)o; o_addref(g_adapter); *out = g_adapter; return S_OK_; }
static HRESULT COM x_set_priority(obj *o, INT p) { (void)o; (void)p; return S_OK_; }

static HRESULT COM a_enum_outputs(obj *o, UINT i, void **out) {
    (void)o;
    if (!out) return E_INVALIDARG;
    if (i == 0) { o_addref(g_output); *out = g_output; return S_OK_; }
    *out = NULL;
    return DXGI_NOT_FOUND;
}
static HRESULT COM a_get_desc(obj*o,DXGI_ADAPTER_DESC*d){(void)o;VkPhysicalDeviceProperties p;pvkGetPhysicalDeviceProperties(g_phys,&p);memset(d,0,sizeof(*d));for(unsigned i=0;i<127&&p.deviceName[i];i++)d->Description[i]=(unsigned char)p.deviceName[i];d->VendorId=p.vendorID;d->DeviceId=p.deviceID;for(unsigned i=0;i<g_mem.memoryHeapCount;i++)if(g_mem.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)d->DedicatedVideoMemory+=g_mem.memoryHeaps[i].size;return S_OK_;}
static HRESULT COM o_get_desc(obj *o, DXGI_OUTPUT_DESC *d) {
    static const char name[] = "\\\\.\\DISPLAY1";
    UINT sw, sh;
    (void)o;
    if (!d) return E_INVALIDARG;
    dxgi_screen_size(&sw, &sh);
    memset(d, 0, sizeof(*d));
    for (unsigned i = 0; name[i] && i < 31; i++) d->DeviceName[i] = (WCHAR)(unsigned char)name[i];
    d->DesktopCoordinates.left = 0;
    d->DesktopCoordinates.top = 0;
    d->DesktopCoordinates.right = (LONG)sw;
    d->DesktopCoordinates.bottom = (LONG)sh;
    d->AttachedToDesktop = TRUE;
    d->Rotation = DXGI_MODE_ROTATION_IDENTITY;
    d->Monitor = (HMONITOR)(uintptr_t)0x10001;
    return S_OK_;
}
static UINT build_output_modes(UINT fmt, DXGI_MODE_DESC *modes, UINT cap) {
    static const UINT std_w[] = {1280u, 1024u};
    static const UINT std_h[] = {720u, 768u};
    UINT sw, sh, n = 0;
    dxgi_screen_size(&sw, &sh);
    DXGI_FORMAT mfmt = fmt ? (DXGI_FORMAT)fmt : DXGI_FORMAT_R8G8B8A8_UNORM;
    DXGI_MODE_DESC m = {0};
    m.RefreshRate.Numerator = 60;
    m.RefreshRate.Denominator = 1;
    m.Format = mfmt;
    m.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
    m.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
    m.Width = sw;
    m.Height = sh;
    if (n < cap) modes[n] = m;
    n++;
    for (unsigned i = 0; i < sizeof(std_w) / sizeof(std_w[0]); i++) {
        if (std_w[i] == sw && std_h[i] == sh) continue;
        m.Width = std_w[i];
        m.Height = std_h[i];
        if (n < cap) modes[n] = m;
        n++;
    }
    return n;
}
static HRESULT COM o_get_modes(obj *o, UINT fmt, UINT flags, UINT *num, DXGI_MODE_DESC *desc) {
    DXGI_MODE_DESC modes[4];
    UINT total;
    (void)o; (void)flags;
    if (!num) return E_INVALIDARG;
    total = build_output_modes(fmt, modes, 4);
    if (!desc) {
        *num = total;
        return S_OK_;
    }
    UINT copy_n = *num < total ? *num : total;
    if (copy_n) memcpy(desc, modes, copy_n * sizeof(DXGI_MODE_DESC));
    HRESULT hr = (*num < total) ? DXGI_ERROR_MORE_DATA : S_OK_;
    *num = copy_n;
    return hr;
}
static HRESULT COM o_find_closest(obj *o, const DXGI_MODE_DESC *req, DXGI_MODE_DESC *out, void *dev) {
    UINT sw, sh;
    (void)o; (void)dev;
    if (!out) return E_INVALIDARG;
    dxgi_screen_size(&sw, &sh);
    if (req) *out = *req; else memset(out, 0, sizeof(*out));
    if (!out->Width) out->Width = sw;
    if (!out->Height) out->Height = sh;
    if (!out->RefreshRate.Numerator) { out->RefreshRate.Numerator = 60; out->RefreshRate.Denominator = 1; }
    if (!out->Format) out->Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (!out->ScanlineOrdering) out->ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
    return S_OK_;
}
static HRESULT COM o_wait_vblank(obj *o) { (void)o; return S_OK_; }
static HRESULT COM o_get_gamma_caps(obj *o, DXGI_GAMMA_CONTROL_CAPABILITIES *caps) {
    (void)o;
    if (!caps) return E_INVALIDARG;
    memset(caps, 0, sizeof(*caps));
    caps->ScaleAndOffsetSupported = FALSE;
    caps->MaxConvertedValue = 1.0f;
    caps->MinConvertedValue = 0.0f;
    caps->NumGammaControlPoints = 256;
    for (unsigned i = 0; i < 256; i++) caps->ControlPointPositions[i] = (float)i / 255.0f;
    return S_OK_;
}
static HRESULT COM o_set_gamma(obj *o, const DXGI_GAMMA_CONTROL *ctrl) { (void)o; (void)ctrl; return S_OK_; }
static HRESULT COM o_get_gamma(obj *o, DXGI_GAMMA_CONTROL *ctrl) {
    (void)o;
    if (!ctrl) return E_INVALIDARG;
    memset(ctrl, 0, sizeof(*ctrl));
    ctrl->Scale.Red = ctrl->Scale.Green = ctrl->Scale.Blue = 1.0f;
    for (unsigned i = 0; i < 1025; i++) {
        float v = (float)i / 1024.0f;
        ctrl->GammaCurve[i].Red = ctrl->GammaCurve[i].Green = ctrl->GammaCurve[i].Blue = v;
    }
    return S_OK_;
}

static VkResult create_swapchain(oa_chain *s) {
    VkSurfaceCapabilitiesKHR cap;
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    VkSurfaceFormatKHR fmts[128];
    uint32_t n = 128, i;
    VkBool32 sup = 0;
    VkResult query=pvkGetPhysicalDeviceSurfaceSupportKHR(g_phys,g_qfam,s->surface,&sup);
    if(query!=VK_SUCCESS)return query;
    if(!sup)return VK_ERROR_INITIALIZATION_FAILED;
    query=pvkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_phys,s->surface,&cap);
    if(query!=VK_SUCCESS)return query;
    VkResult formats=pvkGetPhysicalDeviceSurfaceFormatsKHR(g_phys,s->surface,&n,fmts);
    if(formats!=VK_SUCCESS && formats!=VK_INCOMPLETE)return formats;
    if(!n)return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if(!(cap.supportedUsageFlags&VK_IMAGE_USAGE_TRANSFER_DST_BIT))return VK_ERROR_FORMAT_NOT_SUPPORTED;
    uint32_t mode_count=0;
    VkPresentModeKHR *modes=NULL;
    VkResult mode_result=pvkGetPhysicalDeviceSurfacePresentModesKHR(g_phys,s->surface,&mode_count,NULL);
    if(mode_result==VK_SUCCESS && mode_count && mode_count<=1024){
        modes=calloc(mode_count,sizeof(*modes));
        if(modes)mode_result=pvkGetPhysicalDeviceSurfacePresentModesKHR(g_phys,s->surface,&mode_count,modes);
        else mode_result=VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    {
        extern int ogd_present_mailbox(void);
        s->mailbox_requested = ogd_present_mailbox();
    }
    ci.presentMode=mode_result==VK_SUCCESS && modes?oa_present_mode(modes,mode_count,s->mailbox_requested):VK_PRESENT_MODE_FIFO_KHR;
    if(!s->mode_logged){
        logf_("PRESENT startup headroom_requested=%d modes_query=%d modes=%u; throughput is render-submit loop iterations; successful submits/requests counted separately; displayed FPS unmeasured",
              s->mailbox_requested,mode_result,mode_count);
        if(mode_result==VK_SUCCESS && modes)for(uint32_t j=0;j<mode_count;++j)logf_("PRESENT supported_mode=%d",modes[j]);
        s->mode_logged=1;
    }
    free(modes);
    uint32_t selected = 0;
    int found_fmt = -1;
    for (i = 0; i < n; ++i) {
        if (fmts[i].colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
        selected = i;
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) { found_fmt = (int)i; break; }
        if (fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM && found_fmt < 0) found_fmt = (int)i;
    }
    if (found_fmt >= 0) selected = (uint32_t)found_fmt;
    s->swap_fmt = fmts[selected].format;
    ci.imageColorSpace = fmts[selected].colorSpace;
    s->extent = cap.currentExtent;
    if (s->extent.width == UINT32_MAX) {
        extern int oa_android_buffer_width(void), oa_android_buffer_height(void);
        uint32_t width = oa_android_buffer_width(), height = oa_android_buffer_height();
        s->extent.width = width < cap.minImageExtent.width ? cap.minImageExtent.width :
            width > cap.maxImageExtent.width ? cap.maxImageExtent.width : width;
        s->extent.height = height < cap.minImageExtent.height ? cap.minImageExtent.height :
            height > cap.maxImageExtent.height ? cap.maxImageExtent.height : height;
    }
    if(!s->extent.width || !s->extent.height)return VK_NOT_READY;
    ci.surface = s->surface;
    uint32_t desired=ci.presentMode==VK_PRESENT_MODE_MAILBOX_KHR?3:2;
    ci.minImageCount = cap.minImageCount < desired ? desired : cap.minImageCount;
    if (cap.maxImageCount && ci.minImageCount > cap.maxImageCount) ci.minImageCount = cap.maxImageCount;
    ci.imageFormat = s->swap_fmt;
    ci.imageExtent = s->extent;
    ci.imageArrayLayers = 1;
    VkImageUsageFlags sdr_usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (cap.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
        sdr_usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageUsage = sdr_usage;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    /* The original engine renders upright Android window coordinates; it does
       not pre-rotate pixels into the display's native portrait orientation. */
    ci.preTransform = (cap.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
        ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : cap.currentTransform;
    logf_("surface transform current=%#x supported=%#x chosen=%#x extent=%ux%u window=%ux%u",
        cap.currentTransform, cap.supportedTransforms, ci.preTransform,
        s->extent.width,s->extent.height,s->w,s->h);
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.clipped = VK_TRUE;
    if(s->present.current){
        EnterCriticalSection(&g_lock);
        VkResult idle=pvkQueueWaitIdle(g_queue);
        LeaveCriticalSection(&g_lock);
        if(idle!=VK_SUCCESS){logf_("PRESENT recreate queue idle failed %d",idle);return idle;}
    }
    VkResult result=oa_present_replace(&s->present,&g_present_ops,g_dev,&ci);
    if(result!=VK_SUCCESS && ci.presentMode==VK_PRESENT_MODE_MAILBOX_KHR &&
       oa_present_startup_retry_allowed(&s->present)){
        logf_("PRESENT MAILBOX creation failed %d; fallback FIFO",result);
        ci.presentMode=VK_PRESENT_MODE_FIFO_KHR;
        ci.minImageCount=cap.minImageCount<2?2:cap.minImageCount;
        if(cap.maxImageCount && ci.minImageCount>cap.maxImageCount)ci.minImageCount=cap.maxImageCount;
        result=oa_present_replace(&s->present,&g_present_ops,g_dev,&ci);
    }
    if(result!=VK_SUCCESS){logf_("PRESENT swapchain failed %d (retired-handle retry forbidden)",result);return result;}
    s->present_mode=ci.presentMode;
    s->configured_transform=ci.preTransform;
    logf_("PRESENT swapchain %ux%u format=%d mode=%d requested_images=%u actual_images=%u caps=%u..%u",
          s->extent.width,s->extent.height,s->swap_fmt,s->present_mode,ci.minImageCount,
          s->present.current->count,cap.minImageCount,cap.maxImageCount);
    return VK_SUCCESS;
}

static VkResult present_check_surface(oa_chain *s)
{
    if(!s->present.recheck || s->present.recreate || g_frame<s->next_surface_check)return VK_SUCCESS;
    s->present.recheck=0;
    VkSurfaceCapabilitiesKHR cap;
    VkResult r=pvkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_phys,s->surface,&cap);
    if(r!=VK_SUCCESS){s->next_surface_check=g_frame+120;logf_("PRESENT capability recheck result=%d",r);return r;}
    extern int oa_android_buffer_width(void),oa_android_buffer_height(void);
    VkExtent2D effective;
    VkSurfaceTransformFlagBitsKHR transform;
    int changed=oa_present_surface_changed(s->extent,s->configured_transform,
        s->present.current?s->present.current->count:0,&cap,
        oa_android_buffer_width(),oa_android_buffer_height(),&effective,&transform);
    if(changed){
        s->present.recreate=1;
        s->next_surface_check=g_frame+120;
        logf_("PRESENT SUBOPTIMAL recheck changed=%d extent=%ux%u->%ux%u chosen_transform=%#x->%#x surface_current=%#x",
            changed,s->extent.width,s->extent.height,effective.width,effective.height,
            s->configured_transform,transform,cap.currentTransform);
    }else{
        s->next_surface_check=g_frame+1800;
    }
    return VK_SUCCESS;
}

static void present_gc_orphans(void)
{
    oa_present_orphan **at=&g_present_orphans;
    while(*at){
        oa_present_orphan *o=*at;
        OaPresentGeneration **g=&o->generations;
        while(*g){
            OaPresentGeneration *candidate=*g;
            if(oa_present_fences_done(candidate,&g_present_ops,g_dev)){
                *g=candidate->next;oa_present_free(&g_present_ops,g_dev,candidate);
            }else g=&candidate->next;
        }
        if(!o->generations){
            *at=o->next;pvkDestroySurfaceKHR(g_instance,o->surface,NULL);
            if(o->native_window)ANativeWindow_release(o->native_window);
            free(o);--g_present_orphan_count;
            logf_("WINDOW old presentation resources collected; retained=%u",g_present_orphan_count);
        }else at=&o->next;
    }
}
static void present_gc_completed(uint64_t frame)
{
    for(oa_chain *s=g_present_chains;s;s=s->present_next)
        oa_present_collect(&s->present,&g_present_ops,g_dev,frame);
    present_gc_orphans();
}
/* Caller has completed the GPU work using this chain. WSI completion is separate. */
static void present_detach_surface(oa_chain *s)
{
    OaPresentGeneration *held=oa_present_release(&s->present,&g_present_ops,g_dev);
    if(held){
        present_gc_orphans();
        if(g_present_orphan_count>=OA_MAX_RETAINED_WINDOWS)
            rt_fatal("Android window retirement limit reached (%u); restart app; WSI fences have not completed",g_present_orphan_count);
        oa_present_orphan *orphan=calloc(1,sizeof(*orphan));
        if(!orphan)rt_fatal("present retirement metadata allocation failed");
        orphan->generations=held;orphan->surface=s->surface;orphan->native_window=s->native_window;
        orphan->next=g_present_orphans;g_present_orphans=orphan;++g_present_orphan_count;
        logf_("WINDOW detached old generation; retained=%u maintenance=%d",g_present_orphan_count,g_present_ops.maintenance);
    }else{
        if(s->surface)pvkDestroySurfaceKHR(g_instance,s->surface,NULL);
        if(s->native_window)ANativeWindow_release(s->native_window);
    }
    s->surface=VK_NULL_HANDLE;s->native_window=NULL;
    memset(&s->present,0,sizeof(s->present));
}
static VkResult present_ensure_window(oa_chain *s,ANativeWindow *window,uint64_t generation)
{
    if(!window)return VK_NOT_READY;
    present_gc_orphans();
    /* A formerly detached window may return before its WSI fences finish.
       Do not create a second independent swapchain on that same native window. */
    for(oa_present_orphan *o=g_present_orphans;o;o=o->next)
        if(o->native_window==window)return VK_NOT_READY;
    if(s->surface_lost && s->window_generation==generation)return VK_NOT_READY;
    if(s->native_window==window && s->surface && !s->surface_lost){
        if(s->window_generation!=generation){
            s->window_generation=generation;s->present.recreate=1;
            logf_("WINDOW same owned window resumed generation=%llu; recreate using oldSwapchain",(unsigned long long)generation);
        }
        return VK_SUCCESS;
    }
    if(s->surface){
        EnterCriticalSection(&g_lock);
        VkResult idle=pvkQueueWaitIdle(g_queue);
        LeaveCriticalSection(&g_lock);
        if(idle!=VK_SUCCESS)return idle;
        present_detach_surface(s);
        present_gc_orphans();
        for(oa_present_orphan *o=g_present_orphans;o;o=o->next)
            if(o->native_window==window)return VK_NOT_READY;
    }
    ANativeWindow_acquire(window);
#ifdef __APPLE__
    VkMetalSurfaceCreateInfoEXT info={VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
    info.pLayer=window->metal_layer;
    VkResult result=pvkCreateMetalSurfaceEXT(g_instance,&info,NULL,&s->surface);
#else
    VkAndroidSurfaceCreateInfoKHR info={VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    info.window=window;
    VkResult result=pvkCreateAndroidSurfaceKHR(g_instance,&info,NULL,&s->surface);
#endif
    if(result!=VK_SUCCESS){ANativeWindow_release(window);return result;}
    s->native_window=window;s->window_generation=generation;s->surface_lost=0;
    s->present.recreate=1;s->next_surface_check=0;s->suboptimal_reported=0;
    logf_("WINDOW attached generation=%llu window=%p new_surface=%p",(unsigned long long)generation,(void*)window,(void*)s->surface);
    return VK_SUCCESS;
}
static void present_idle_and_detach_surface(oa_chain *s)
{
    if (s->surface == VK_NULL_HANDLE) return;
    if (g_ctx) end_rendering(g_ctx);
    EnterCriticalSection(&g_lock);
    pvkQueueWaitIdle(g_queue);
    LeaveCriticalSection(&g_lock);
    present_detach_surface(s);
}
static void present_chain_release(oa_chain *s)
{
    uint64_t generation;
    oa_android_present_lock(&generation);
    (void)generation;
    oa_chain **at=&g_present_chains;
    while(*at && *at!=s)at=&(*at)->present_next;
    if(*at)*at=s->present_next;
    present_idle_and_detach_surface(s);
    oa_android_present_unlock();
    if(s->back)o_release(&s->back->o);
}

static void make_back(oa_chain *s) {
    uint32_t d[11] = {0};
    uint32_t dx_fmt = s->fmt ? s->fmt : 28;
    /* When Android SurfaceFlinger uses RGBA8 (37) and DXGI requests BGRA8 (87),
       allocate and render directly as RGBA8 (DXGI 28 -> VK 37) so Present can
       use hardware 1:1 vkCmdCopyImage instead of a format-converting blit. */
    if (s->swap_fmt == VK_FORMAT_R8G8B8A8_UNORM && dx_fmt == 87)
        dx_fmt = 28;
    d[0] = s->w; d[1] = s->h; d[2] = 1; d[3] = 1; d[4] = dx_fmt; d[5] = 1; d[7] = 0; d[8] = 0x28;
    create_texture(d, NULL, &s->back, 0);
    s->back->is_backbuffer = 1;
    s->back->fmt = s->fmt;
    s->back->desc[4] = s->fmt;
}

static HRESULT COM f_create_chain(obj *f, obj *device, const DXGI_SWAP_CHAIN_DESC *desc, oa_chain **out) {
    oa_chain *s = (oa_chain *)new_obj(sizeof(oa_chain), K_CHAIN);
    (void)f; (void)device;
    extern int oa_present_headroom_mailbox;
    s->mailbox_requested=oa_present_headroom_mailbox;
    s->w=desc->BufferDesc.Width;s->h=desc->BufferDesc.Height;s->fmt=desc->BufferDesc.Format;s->hwnd=desc->OutputWindow;
    if (!s->w || !s->h) {
        UINT sw = 0, sh = 0;
        dxgi_screen_size(&sw, &sh);
        if (!s->w) s->w = sw;
        if (!s->h) s->h = sh;
    }
    region_ceiling_width = s->w;
    region_ceiling_height = s->h;
    render_region_level = OA_RESOLUTION_FULL;
    {
        extern void ogd_android_set_game_size(int w, int h);
        ogd_android_set_game_size((int)s->w, (int)s->h);
    }
    uint64_t generation;
    ANativeWindow *window=oa_android_present_lock(&generation);
    if (window) {
        for (oa_chain *prev = g_present_chains; prev; prev = prev->present_next) {
            if (prev->native_window == window && prev->surface != VK_NULL_HANDLE) {
                if (!s->swap_fmt && prev->swap_fmt) s->swap_fmt = prev->swap_fmt;
                logf_("WINDOW detaching prior swapchain %p before creating new swapchain %ux%u",
                      (void *)prev, s->w, s->h);
                present_idle_and_detach_surface(prev);
                break;
            }
        }
    }
    VkResult attached=present_ensure_window(s,window,generation);
    if(attached==VK_SUCCESS)attached=create_swapchain(s);
    oa_android_present_unlock();
    if(attached!=VK_SUCCESS && attached!=VK_NOT_READY){
        logf_("WINDOW initial attach failed %d",attached);
        present_chain_release(s);free(s);return E_FAIL_;
    }
    s->present_next=g_present_chains;g_present_chains=s;
    make_back(s);
    logf_("chain %ux%u fmt %u hwnd %p", s->w, s->h, s->fmt, (void *)s->hwnd);
    *out = s;
    return S_OK_;
}
static HRESULT COM f_enum_adapters(obj *f, UINT i, obj **out) {
    (void)f;
    if (!out) return E_FAIL_;
    if (i == 0) {
        o_addref(g_adapter);
        *out = g_adapter;
        return S_OK_;
    }
    *out = NULL;
    return DXGI_NOT_FOUND;
}
static HRESULT COM f_window_assoc(obj *f, HWND h, UINT flags) { (void)f; (void)h; (void)flags; return S_OK_; }

static HRESULT COM s_get_buffer(oa_chain *s, UINT i, const GUID *iid, void **out) {
    (void)i; (void)iid;
    o_addref(&s->back->o);
    *out = s->back;
    return S_OK_;
}

static void pipeline_cache_maybe_save(uint64_t frame);
static void ogd_precompile_maybe_save(uint64_t frame);
__attribute__((weak)) extern uint64_t ogd_perf_fuse_opens;
__attribute__((weak)) extern uint64_t ogd_perf_fuse_stats;
__attribute__((weak)) extern uint64_t ogd_perf_fuse_reads;
__attribute__((weak)) extern uint64_t ogd_perf_fuse_read_ns;
static uint64_t g_frames_shown;
static int64_t g_t_wait, g_t_acquire, g_t_submit, g_t_qsub, g_t_qpres;
void oa_perf_frame(uint64_t,unsigned,unsigned);

extern int rt_android_is_foreground(void);
extern int ogd_android_should_pause_render(void);
extern int ogd_android_is_destroying(void);
static int g_fps_cap_reset = 0;

static void update_render_resolution(oa_chain *s, uint64_t now, int presented)
{
    (void)now;
    (void)presented;
    if (render_region_level != OA_RESOLUTION_FULL) {
        render_region_level = OA_RESOLUTION_FULL;
        ++af_generation;
    }
    oa_resolution_reset(&s->resolution_timing);
}

static HRESULT COM s_present(oa_chain *s, UINT sync, UINT flags) {
    LARGE_INTEGER q0, q1, q2;
    oa_frame *f = g_cur;
    oa_context *c = g_ctx;
    uint32_t idx = UINT32_MAX;
    OaPresentAcquired acquired={VK_ERROR_OUT_OF_DATE_KHR,UINT32_MAX,0,0};
    VkResult r;
    VkImageBlit b = {0};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if(!s->sync_logged){
        s->original_sync=sync;s->original_flags=flags;s->sync_logged=1;
        logf_("PRESENT original SyncInterval=%u flags=%#x; backend_mode=%d headroom=%d (simulation cadence not qualified)",
              sync,flags,s->present_mode,s->mailbox_requested);
    }
    end_rendering(c);
    flush_pending_clear(f->cmd, s->back);
    QueryPerformanceCounter(&q0);
    af_poll();
    uint64_t window_generation;
    ANativeWindow *window=oa_android_present_lock(&window_generation);
    r=present_ensure_window(s,window,window_generation);
    if(r!=VK_SUCCESS && r!=VK_NOT_READY)rt_fatal("Vulkan Android window attach failed: %d",r);
    int window_ready=r==VK_SUCCESS;
    if(!window)++g_present_no_window;
    if(window_ready){
        r=present_check_surface(s);
        if(r==VK_ERROR_SURFACE_LOST_KHR){
            s->surface_lost=1;window_ready=0;
            logf_("WINDOW surface lost during capability recheck; wait for next Android generation");
        }else if(r!=VK_SUCCESS)rt_fatal("Vulkan surface capability recheck failed: %d",r);
    }
    if(!window_ready)acquired.result=VK_NOT_READY;
    else {
        extern int ogd_present_mailbox(void);
        int want_mb = ogd_present_mailbox();
        if (s->present.current && want_mb != s->mailbox_requested) {
            s->mailbox_requested = want_mb;
            s->present.recreate = 1;
        }
    }
    for(unsigned attempt=0;window_ready && attempt<2;++attempt){
        if(s->present.recreate || !s->present.current){
            VkResult created=create_swapchain(s);
            if(created!=VK_SUCCESS){
                acquired.result=created;
                acquired.index=UINT32_MAX;
                acquired.valid=0;
                break;
            }
        }
        acquired=oa_present_acquire(&s->present,&g_present_ops,g_dev,f->acquired);
        if(acquired.valid){
            if(acquired.result==VK_SUBOPTIMAL_KHR && !(s->suboptimal_reported&1)){
                s->suboptimal_reported|=1;
                logf_("PRESENT acquire result=%d SUBOPTIMAL usable; recheck capabilities, no unconditional recreation",acquired.result);
            }
            break;
        }
        if(acquired.result!=VK_ERROR_OUT_OF_DATE_KHR)break;
    }
    QueryPerformanceCounter(&q1);
    LARGE_INTEGER q_acq = q1;
    g_t_acquire += q1.QuadPart - q0.QuadPart;
    if(acquired.result==VK_ERROR_SURFACE_LOST_KHR){
        s->surface_lost=1;
        logf_("WINDOW acquire surface lost result=%d; wait for next Android generation",acquired.result);
    }
    if(!acquired.valid && acquired.result!=VK_ERROR_OUT_OF_DATE_KHR &&
       acquired.result!=VK_ERROR_SURFACE_LOST_KHR &&
       acquired.result!=VK_TIMEOUT && acquired.result!=VK_NOT_READY)
        rt_fatal("Vulkan acquire failed before blit/submission: %d",acquired.result);
    if(acquired.valid){
        idx=acquired.index;
    OaViewport viewport = oa_centered_viewport(s->extent.width, s->extent.height, s->w, s->h);
    int src_x = 0, src_w = (int)s->w, src_h = (int)s->h;
    extern int ogd_oled_mode(void);
    extern int ogd_colorblind_mode(void);
    extern int ogd_vmouse_get(float *out_x, float *out_y);
    int upscale_mode = veil_upscaler_mode(NULL);
    int oled_mode = ogd_oled_mode();
    int cb_mode = ogd_colorblind_mode();
    int vmouse_on = ogd_vmouse_get(NULL, NULL);
    if (upscale_mode != OA_UPSCALE_NONE &&
        (src_w != viewport.width || src_h != viewport.height) &&
        oa_upscale_present(s, f, idx, src_x, 0, src_w, src_h, viewport, upscale_mode)) {
        /* Presented via GPU upscaler pass. */
    } else if ((oled_mode > 0 || cb_mode > 0 || vmouse_on) && src_x == 0 && src_w == viewport.width && src_h == viewport.height &&
               viewport.x == 0 && viewport.y == 0 && oa_oled_present(s, f, idx, oled_mode)) {
        /* Presented via single-pass OLED debanding & grading / virtual mouse pointer directly into swapchain. */
    } else {
    flush_pending_clear(f->cmd, s->back);
    transition_tex(f->cmd, s->back, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    image_layout(f->cmd, s->present.current->images[idx], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[0].x = src_x;
    b.srcOffsets[1].x = src_x + src_w;
    b.srcOffsets[1].y = src_h;
    b.srcOffsets[1].z = 1;
    if (viewport.width != (int32_t)s->extent.width || viewport.height != (int32_t)s->extent.height) {
        const VkClearColorValue black = { .float32 = {0, 0, 0, 1} };
        const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        pvkCmdClearColorImage(f->cmd, s->present.current->images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
        VkImageMemoryBarrier clear = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s->present.current->images[idx],
            .subresourceRange = range,
        };
        pvkCmdPipelineBarrier(f->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, NULL, 0, NULL, 1, &clear);
    }
    if (src_x == 0 && src_w == viewport.width && src_h == viewport.height &&
        viewport.x == 0 && viewport.y == 0 && s->back->vkfmt == s->swap_fmt &&
        s->back->w == s->extent.width && s->back->h == s->extent.height) {
        VkImageCopy copy = {0};
        copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.srcSubresource.layerCount = copy.dstSubresource.layerCount = 1;
        copy.extent = (VkExtent3D){s->extent.width, s->extent.height, 1};
        static int logged_copy = 0;
        if (!logged_copy) {
            logged_copy = 1;
            logf_("PRESENT using hardware 1:1 CopyImage (fmt=%d %ux%u)", s->swap_fmt, s->extent.width, s->extent.height);
        }
        pvkCmdCopyImage(f->cmd, s->back->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        s->present.current->images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    } else {
        b.dstOffsets[0] = (VkOffset3D){viewport.x, viewport.y, 0};
        b.dstOffsets[1] = (VkOffset3D){viewport.x + viewport.width, viewport.y + viewport.height, 1};
        pvkCmdBlitImage(f->cmd, s->back->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->present.current->images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    }
    image_layout(f->cmd, s->present.current->images[idx], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
    if (s->present.current && s->present.current->images && s->present.current->views) {
        oa_imgui_render(s, f, idx);
    }
    }else{
        ++g_present_deferred;
        if(window_ready || (g_present_deferred%120)==1)logf_("PRESENT deferred acquire=%d window_ready=%d; offscreen submit only",acquired.result,window_ready);
    }
    if (f->timing_queries)
        pvkCmdWriteTimestamp(f->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f->timing_queries, 1);
    if(pvkEndCommandBuffer(f->cmd)!=VK_SUCCESS)rt_fatal("Vulkan frame command buffer end failed");
    si.waitSemaphoreCount = acquired.valid?1:0;
    si.pWaitSemaphores = &f->acquired;
    si.pWaitDstStageMask = &wait;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &f->cmd;
    si.signalSemaphoreCount = acquired.valid?1:0;
    si.pSignalSemaphores = acquired.valid?&s->present.current->finished[idx]:NULL;
    LARGE_INTEGER qs0 = {0}, qs1 = {0}, qp0 = {0}, qp1 = {0};
    if (acquired.valid) {
        extern int ogd_fps_cap(void);
        int cap = ogd_fps_cap();
        static int64_t next_ns = 0;
        static int prev_cap = 0;
        if (cap != prev_cap || g_fps_cap_reset) {
            next_ns = 0;
            prev_cap = cap;
            g_fps_cap_reset = 0;
        }
        if (cap > 0) {
            const int64_t step_ns = INT64_C(1000000000) / (int64_t)cap;
            struct timespec ts_now;
            clock_gettime(CLOCK_MONOTONIC, &ts_now);
            int64_t now_ns = (int64_t)ts_now.tv_sec * INT64_C(1000000000) + ts_now.tv_nsec;
            if (!next_ns || now_ns >= next_ns) {
                next_ns = now_ns + step_ns;
            } else {
                int64_t rem = next_ns - now_ns;
                if (rem > INT64_C(1500000)) {
                    int64_t slp = rem - INT64_C(800000);
                    struct timespec req = { (time_t)(slp / INT64_C(1000000000)),
                                            (long)(slp % INT64_C(1000000000)) };
                    nanosleep(&req, NULL);
                }
                int64_t t;
                for (;;) {
                    clock_gettime(CLOCK_MONOTONIC, &ts_now);
                    t = (int64_t)ts_now.tv_sec * INT64_C(1000000000) + ts_now.tv_nsec;
                    if (t >= next_ns) break;
                    if (next_ns - t > INT64_C(200000)) sched_yield();
                }
                next_ns = (t - next_ns > INT64_C(500000)) ? (t + step_ns) : (next_ns + step_ns);
            }
        }
    }
    QueryPerformanceCounter(&q1);
    EnterCriticalSection(&g_lock);
    QueryPerformanceCounter(&qs0);
    r=pvkQueueSubmit(g_queue,1,&si,f->fence);
    QueryPerformanceCounter(&qs1);
    g_t_qsub += qs1.QuadPart - qs0.QuadPart;
    if(r!=VK_SUCCESS){
        LeaveCriticalSection(&g_lock);
        rt_fatal("Vulkan queue submit failed; frame fence not armed: %d",r);
    }
    f->submitted=1;
    ++g_present_submitted;
    oa_present_submitted(&s->present,&acquired,g_frame);
    if(acquired.valid){
        pi.waitSemaphoreCount=1;
        pi.pWaitSemaphores=&s->present.current->finished[idx];
        pi.swapchainCount=1;
        pi.pSwapchains=&s->present.current->handle;
        pi.pImageIndices=&idx;
        VkSwapchainPresentFenceInfoEXT present_fence={VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT};
        if(acquired.present_fence){
            present_fence.swapchainCount=1;present_fence.pFences=&acquired.present_fence;
            pi.pNext=&present_fence;
            oa_present_fence_queued(s->present.current,acquired.present_fence);
        }
        QueryPerformanceCounter(&qp0);
        r=pvkQueuePresentKHR(g_queue,&pi);
        QueryPerformanceCounter(&qp1);
        g_t_qpres += qp1.QuadPart - qp0.QuadPart;
        oa_present_result(&s->present,idx,r);
        if(r==VK_SUBOPTIMAL_KHR && !(s->suboptimal_reported&2)){
            s->suboptimal_reported|=2;
            logf_("PRESENT present result=%d SUBOPTIMAL usable; recheck capabilities, no unconditional recreation",r);
        }
        if(r==VK_SUCCESS || r==VK_SUBOPTIMAL_KHR)++g_present_requests;
        else if(r==VK_ERROR_OUT_OF_DATE_KHR)
            logf_("PRESENT out of date after submit; recreate next frame");
        else if(r==VK_ERROR_SURFACE_LOST_KHR){
            s->surface_lost=1;
            logf_("WINDOW present surface lost result=%d; wait for next Android generation",r);
        }else{
            LeaveCriticalSection(&g_lock);
            rt_fatal("Vulkan present failed after valid submission: %d",r);
        }
    }
    LeaveCriticalSection(&g_lock);
    oa_android_present_unlock();
    if (acquired.valid) {
        imgui_update_telemetry(s);
    }
    if (ogd_android_should_pause_render() || (!window_ready && g_frame > 1)) {
        struct timespec tp0, tp1;
        clock_gettime(CLOCK_MONOTONIC, &tp0);
        logf_("PRESENT paused (window_ready=%d paused=%d); idling until foreground resume",
              window_ready, ogd_android_should_pause_render());
        while (!ogd_android_is_destroying()) {
            usleep(50000);
            int paused = ogd_android_should_pause_render();
            uint64_t wg = 0;
            ANativeWindow *w = oa_android_present_lock(&wg);
            int has_win = (w != NULL);
            oa_android_present_unlock();
            if (!paused && has_win) break;
        }
        clock_gettime(CLOCK_MONOTONIC, &tp1);
        uint64_t elapsed_ms = (uint64_t)(tp1.tv_sec - tp0.tv_sec) * 1000ull +
                              (uint64_t)((tp1.tv_nsec - tp0.tv_nsec) / 1000000L);
        logf_("PRESENT resumed after %llu ms", (unsigned long long)elapsed_ms);
        g_fps_cap_reset = 1;
    } else if (!window_ready) {
        usleep(16000); /* Avoid an uncapped render loop during initial startup before window attach. */
    }
    QueryPerformanceCounter(&q2);
    f->submit_time_ns = q2.QuadPart;
    static LARGE_INTEGER hitch_prev_ret = {0};
    static int64_t hitch_prev_wait = 0;
    {
        static uint32_t h_prev_pipes = 0, h_prev_vk_pipes = 0;
        static uint64_t h_prev_tq = 0, h_prev_ts = 0, h_prev_tw = 0, h_prev_fo = 0;
        static uint64_t h_prev_sh = 0, h_prev_fs = 0, h_prev_fr = 0, h_prev_fr_ns = 0;
        static long h_prev_draws = 0;
        static double ticks_to_ms = 0.0;
        if (ticks_to_ms == 0.0) {
            LARGE_INTEGER hfq;
            QueryPerformanceFrequency(&hfq);
            ticks_to_ms = 1000.0 / (double)hfq.QuadPart;
        }
        uint32_t cur_pipes = g_pipes_n;
        uint32_t cur_vk_pipes = __atomic_load_n(&g_pipes_vk_built, __ATOMIC_RELAXED);
        uint64_t cur_sh = __atomic_load_n(&g_shaders_created, __ATOMIC_RELAXED);
        uint64_t cur_tq = __atomic_load_n(&texture_upload_calls, __ATOMIC_RELAXED);
        uint64_t cur_ts = __atomic_load_n(&texture_upload_fallbacks, __ATOMIC_RELAXED);
        uint64_t cur_tw = __atomic_load_n(&texture_upload_fence_waits, __ATOMIC_RELAXED);
        uint64_t cur_fo = (&ogd_perf_fuse_opens) ? __atomic_load_n(&ogd_perf_fuse_opens, __ATOMIC_RELAXED) : 0;
        uint64_t cur_fs = (&ogd_perf_fuse_stats) ? __atomic_load_n(&ogd_perf_fuse_stats, __ATOMIC_RELAXED) : 0;
        uint64_t cur_fr = (&ogd_perf_fuse_reads) ? __atomic_load_n(&ogd_perf_fuse_reads, __ATOMIC_RELAXED) : 0;
        uint64_t cur_fr_ns = (&ogd_perf_fuse_read_ns) ? __atomic_load_n(&ogd_perf_fuse_read_ns, __ATOMIC_RELAXED) : 0;
        long cur_draws = g_n_draw;
        if (hitch_prev_ret.QuadPart && g_frames_shown > 120) {
            int64_t game_cpu_t = q0.QuadPart - hitch_prev_ret.QuadPart;
            int64_t pres_tot_t = q2.QuadPart - q0.QuadPart;
            int64_t acq_t = q_acq.QuadPart - q0.QuadPart;
            int64_t sub_t = qs1.QuadPart - qs0.QuadPart;
            int64_t pres_t = qp1.QuadPart - qp0.QuadPart;
            int64_t rec_t = pres_tot_t - acq_t - sub_t - pres_t;
            double wait_ms = (double)hitch_prev_wait * ticks_to_ms;
            double acq_ms = (double)acq_t * ticks_to_ms;
            double sub_ms = (double)sub_t * ticks_to_ms;
            double pres_ms = (double)pres_t * ticks_to_ms;
            double cpu_ms = (double)(game_cpu_t + rec_t) * ticks_to_ms;
            double dt_ms = wait_ms + acq_ms + sub_ms + pres_ms + cpu_ms;
            if (dt_ms >= 22.0) {
                double rd_ms = (double)(cur_fr_ns - h_prev_fr_ns) * 1e-6;
                rt_log("HITCH frame=%llu dt=%.1fms (wait=%.1f acq=%.1f sub=%.1f pres=%.1f cpu=%.1f) pipes=+%u(vk+%u) sh=+%llu tex_q=%llu tex_sync=%llu tex_wait=%llu fuse_open=%llu stat=%llu rd=%llu(%.1fms) draws=%ld",
                       (unsigned long long)g_frames_shown, dt_ms,
                       wait_ms, acq_ms, sub_ms, pres_ms, cpu_ms,
                       cur_pipes - h_prev_pipes,
                       cur_vk_pipes - h_prev_vk_pipes,
                       (unsigned long long)(cur_sh - h_prev_sh),
                       (unsigned long long)(cur_tq - h_prev_tq),
                       (unsigned long long)(cur_ts - h_prev_ts),
                       (unsigned long long)(cur_tw - h_prev_tw),
                       (unsigned long long)(cur_fo - h_prev_fo),
                       (unsigned long long)(cur_fs - h_prev_fs),
                       (unsigned long long)(cur_fr - h_prev_fr), rd_ms,
                       cur_draws - h_prev_draws);
            }
        }
        h_prev_pipes = cur_pipes;
        h_prev_vk_pipes = cur_vk_pipes;
        h_prev_sh = cur_sh;
        h_prev_tq = cur_tq;
        h_prev_ts = cur_ts;
        h_prev_tw = cur_tw;
        h_prev_fo = cur_fo;
        h_prev_fs = cur_fs;
        h_prev_fr = cur_fr;
        h_prev_fr_ns = cur_fr_ns;
        h_prev_draws = cur_draws;
    }
    int presented = acquired.valid && (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR);
    if (presented && s->displayed_region_level != render_region_level) {
        logf_("DYNAMIC_RESOLUTION presented %ux%u time_ns=%llu ready=1 scaled_passes=%u frame=%llu step_ns=%llu",
              oa_resolution_dimension(s->w, render_region_level),
              oa_resolution_dimension(s->h, render_region_level), (unsigned long long)q2.QuadPart,
              render_scaled_passes, (unsigned long long)g_frame, (unsigned long long)s->region_step_time);
        s->displayed_region_level = render_region_level;
    }
    render_scaled_passes = 0;
    g_t_submit += q2.QuadPart - q1.QuadPart;
    g_sample = (g_frames_shown & 7) == 0;
    if (g_frames_shown % 120 == 0) {
        if (pipeline_timing_log) fflush(pipeline_timing_log);
        pipeline_cache_maybe_save(g_frames_shown);
        ogd_precompile_maybe_save(g_frames_shown);
        if (g_frames_shown % 600 == 0) {
            rt_log("TEXTURE_UPLOAD_COUNTS queued=%llu sync=%llu waits=%llu staging_bytes=%llu",
                   (unsigned long long)__atomic_load_n(&texture_upload_calls,__ATOMIC_RELAXED),
                   (unsigned long long)__atomic_load_n(&texture_upload_fallbacks,__ATOMIC_RELAXED),
                   (unsigned long long)__atomic_load_n(&texture_upload_fence_waits,__ATOMIC_RELAXED),
                   (unsigned long long)__atomic_load_n(&texture_upload_staging_bytes,__ATOMIC_RELAXED));
        }
        static int nocull_checked;
        if (!nocull_checked) {
            nocull_checked = 1;
            int want = GetFileAttributesA("Z:\\storage\\emulated\\0\\Download\\oa\\nocull") == INVALID_FILE_ATTRIBUTES && GetFileAttributesA("nocull") == INVALID_FILE_ATTRIBUTES;
            if (want != g_cull) { g_cull = want; logf_("culling %s at frame %llu", want ? "on" : "off", (unsigned long long)g_frames_shown); }
        }
    }

    static int last_draw_preparation = -1;
    int draw_preparation = __atomic_load_n(&oa_fast_draw_preparation, __ATOMIC_RELAXED);
    if (draw_preparation != last_draw_preparation && g_n_draw) {
        logf_("draw preparation used %s", draw_preparation ? "cached pipeline and lazy descriptor writes" : "full pipeline lookup and eager descriptor writes");
        last_draw_preparation = draw_preparation;
    }
    if (++g_frames_shown % 600 == 1) {
        static DWORD last_tick;
        static long last_draws, last_skipq;
        DWORD now = GetTickCount();
        LARGE_INTEGER fq;
        double ms;
        QueryPerformanceFrequency(&fq);
        ms = 1000.0 / (double)fq.QuadPart / 600.0;
        logf_("frame %llu fps %.1f draws/f %ld skipq/f %ld keptq %ld pipes %u | ms/f gpuwait %.2f acquire %.2f submit %.2f (qsub %.2f qpres %.2f) | uploads %lld %.1f ms total | null srv %ld dim bad %ld", (unsigned long long)g_frames_shown, last_tick && now != last_tick ? 600000.0 / (now - last_tick) : 0.0, (g_n_draw - last_draws) / 600, (g_n_skip_query - last_skipq) / 600, g_n_query_kept, g_pipes_n, g_t_wait * ms, g_t_acquire * ms, g_t_submit * ms, g_t_qsub * ms, g_t_qpres * ms, (long long)__atomic_exchange_n(&g_uploads,0,__ATOMIC_RELAXED), (double)__atomic_exchange_n(&g_t_upload,0,__ATOMIC_RELAXED) * 1000.0 / (double)fq.QuadPart, g_n_null_srv, g_n_dim_bad);
        logf_("  ms/f draw calls %.2f map %.2f unmap %.2f | per frame bindset %ld newset %ld vb %ld pipe %ld ib %ld | sets %u pools %ld | unbound %ld no-view %ld", g_t_draw * ms * 8, g_t_map * ms * 8, g_t_unmap * ms * 8, g_c_push / 600, g_c_set_miss / 600, g_c_vb / 600, g_c_pipe / 600, g_c_ib / 600, g_desc_n, g_c_pools, g_n_null_srv, g_n_no_view);
        g_c_set_miss = 0;
        logf_("PRESENT counts submitted=%llu gpu_completed=%llu accepted_requests=%llu deferred=%llu no_window=%llu window_generation=%llu mode=%d displayed_fps=unmeasured",
              (unsigned long long)g_present_submitted,(unsigned long long)g_present_completed,
              (unsigned long long)g_present_requests,(unsigned long long)g_present_deferred,
              (unsigned long long)g_present_no_window,(unsigned long long)window_generation,s->present_mode);
        logf_("  culling %d: hidden skipped/f %ld tests/f %ld tests saved/f %ld", g_cull, g_n_culled / 600, g_n_tests / 600, g_n_test_skipped / 600);
        g_n_culled = g_n_tests = g_n_test_skipped = 0;
        g_t_draw = g_t_map = g_t_unmap = 0; g_c_push = g_c_vb = g_c_pipe = g_c_ib = 0;
        g_t_wait = g_t_acquire = g_t_submit = g_t_qsub = g_t_qpres = 0;
        last_draws = g_n_draw; last_skipq = g_n_skip_query;
        last_tick = now;
    }
    pass_audit_present();
    g_frame++;
    {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        frame_begin();
        QueryPerformanceCounter(&t1);
        hitch_prev_wait = t1.QuadPart - t0.QuadPart;
        g_t_wait += hitch_prev_wait;
    }
    c->pipeline_valid = 0;
    c->cache_valid = 0;
    oa_perf_frame((uint64_t)g_n_draw, oa_resolution_dimension(s->w, render_region_level),
                  oa_resolution_dimension(s->h, render_region_level));
    update_render_resolution(s, q2.QuadPart, presented);
    QueryPerformanceCounter(&hitch_prev_ret);
    return S_OK_;
}
static HRESULT COM s_get_desc(oa_chain*s,DXGI_SWAP_CHAIN_DESC*d){memset(d,0,sizeof(*d));d->BufferDesc.Width=s->w;d->BufferDesc.Height=s->h;d->BufferDesc.Format=s->fmt;d->SampleDesc.Count=1;d->BufferUsage=0x20;d->BufferCount=1;d->OutputWindow=s->hwnd;d->Windowed=TRUE;return S_OK_;}
static HRESULT COM s_get_output(oa_chain*s,void**out){(void)s;if(!out)return E_INVALIDARG;o_addref(g_output);*out=g_output;return S_OK_;}
static HRESULT COM s_set_fullscreen(oa_chain *s, BOOL f, void *t) { (void)s; (void)f; (void)t; return S_OK_; }
static HRESULT COM s_get_fullscreen(oa_chain *s, BOOL *f, void **t) { (void)s; if (f) *f = FALSE; if (t) *t = NULL; return S_OK_; }
static HRESULT COM s_resize(oa_chain *s, UINT n, UINT w, UINT h, UINT fmt, UINT fl) {
    (void)n; (void)fl;
    if (w) s->w = w;
    if (h) s->h = h;
    if (fmt) s->fmt = fmt;
    logf_("ResizeBuffers %ux%u", s->w, s->h);
    {
        extern void ogd_android_set_game_size(int w, int h);
        ogd_android_set_game_size((int)s->w, (int)s->h);
    }
    end_rendering(g_ctx);
    o_release(&s->back->o);
    make_back(s);
    region_ceiling_width = s->w;
    region_ceiling_height = s->h;
    render_region_level = OA_RESOLUTION_FULL;
    s->displayed_region_level = OA_RESOLUTION_FULL;
    oa_resolution_reset(&s->resolution_timing);
    return S_OK_;
}
static HRESULT COM s_resize_target(oa_chain *s, const void *d) { (void)s; (void)d; return S_OK_; }
