/* Grim Dawn Win32 / UI / Audio / Network / Steam / Third-party DLL HLE stubs. */
#include "rt.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define A(i) rt_arg(ctx, (i))
#define RET(v) (ctx->eax = (uint32_t)(v))
#define RET64(v) do { \
    uint64_t r64_ = (uint64_t)(v); \
    ctx->eax = (uint32_t)r64_; \
    ctx->edx = (uint32_t)(r64_ >> 32); \
} while (0)

static void set_err(uint32_t err)
{
    RtThread *t = rt_thread_self();
    if (t && t->teb) st32(t->teb + 0x34, err);
}

static uint32_t w_guest_cstr(const char *s)
{
    if (!s) return 0;
    size_t n = strlen(s) + 1;
    uint32_t p = rt_heap_alloc((uint32_t)n, 0);
    if (p) memcpy(rt_ptr(p), s, n);
    return p;
}

static void w_norm_path(const char *in, char *out, size_t cap)
{
    if (!cap) return;
    if (!in || !*in) { out[0] = '\0'; return; }
    const char *s = in;
    if ((s[0] == 'C' || s[0] == 'c') && s[1] == ':') s += 2;
    while (*s == '\\' || *s == '/') s++;
    if (strncasecmp(s, "GrimDawn\\", 9) == 0 || strncasecmp(s, "GrimDawn/", 9) == 0)
        s += 9;
    const char *root = getenv("OGD_GAME_ROOT");
    size_t pos = 0;
    if (root && *root) {
        int n = snprintf(out, cap, "%s/", root);
        pos = n > 0 && (size_t)n < cap ? (size_t)n : cap - 1;
    }
    for (; *s && pos + 1 < cap; s++)
        out[pos++] = (*s == '\\') ? '/' : *s;
    out[pos] = '\0';
}

/* ---- Host input callbacks required by rt_dinput.c (provided by rt_host_android.c on Android) ---- */
#if !defined(__ANDROID__) && !defined(OGD_USE_VULKAN_BACKEND)
int host_mouse_poll(int32_t *dx, int32_t *dy, uint8_t buttons[3])
{
    if (dx) *dx = 0;
    if (dy) *dy = 0;
    if (buttons) buttons[0] = buttons[1] = buttons[2] = 0;
    return 0;
}

uint32_t host_pad_get(uint32_t index, uint8_t state[16])
{
    (void)index;
    if (state) memset(state, 0, 16);
    return 0;
}

uint32_t host_pad_rumble(uint32_t index, uint16_t left, uint16_t right)
{
    (void)index;
    (void)left;
    (void)right;
    return 0;
}
#endif /* !__ANDROID__ && !OGD_USE_VULKAN_BACKEND */

/* ---- KERNEL32 gaps (files, thread helpers, strings) ---- */
#define OGD_F_MAX 512
#define OGD_F_HANDLE_BASE 0x70000100u
#define OGD_MAP_MAX 256
#define OGD_MAP_HANDLE_BASE 0x70001000u
#define OGD_VIEW_MAX 256

typedef struct { int fd; int writable; char path[512]; } OgdFile;
typedef struct {
    int used;
    int fd;
    int writable;
    uint32_t protect;
    uint64_t size;
    uint64_t file_size;
} OgdMapping;
typedef struct { int used; uint32_t base; uint32_t size; } OgdView;

static OgdFile f_slots[OGD_F_MAX];
static OgdMapping m_slots[OGD_MAP_MAX];
static OgdView v_slots[OGD_VIEW_MAX];
static pthread_mutex_t f_lock = PTHREAD_MUTEX_INITIALIZER;

static int f_lookup(uint32_t h)
{
    if (h < OGD_F_HANDLE_BASE) return -1;
    uint32_t idx = h - OGD_F_HANDLE_BASE;
    if (idx >= OGD_F_MAX || f_slots[idx].fd < 0) return -1;
    return (int)idx;
}

static void k_init_fslots(void)
{
    static int init;
    if (init) return;
    init = 1;
    for (int i = 0; i < OGD_F_MAX; i++) f_slots[i].fd = -1;
    for (int i = 0; i < OGD_MAP_MAX; i++) m_slots[i].fd = -1;
}

void rt_file_close(uint32_t h)
{
    pthread_mutex_lock(&f_lock);
    k_init_fslots();
    if (h >= OGD_F_HANDLE_BASE && h < OGD_F_HANDLE_BASE + OGD_F_MAX) {
        uint32_t idx = h - OGD_F_HANDLE_BASE;
        if (f_slots[idx].fd >= 0) {
            close(f_slots[idx].fd);
            f_slots[idx].fd = -1;
            f_slots[idx].writable = 0;
        }
    } else if (h >= OGD_MAP_HANDLE_BASE && h < OGD_MAP_HANDLE_BASE + OGD_MAP_MAX) {
        uint32_t idx = h - OGD_MAP_HANDLE_BASE;
        if (m_slots[idx].used) {
            if (m_slots[idx].fd >= 0) close(m_slots[idx].fd);
            m_slots[idx].used = 0;
            m_slots[idx].fd = -1;
        }
    }
    pthread_mutex_unlock(&f_lock);
}

static void k_CreateFileA(X86Ctx *ctx)
{
    char path[512];
    const char *raw = rt_str(A(0));
    uint32_t access = A(1), disp = A(4);
    w_norm_path(raw, path, sizeof(path));
    int flags = O_RDONLY;
    int writable = 0;
    if ((access & 0x40000000u) && (access & 0x80000000u)) { flags = O_RDWR; writable = 1; }
    else if (access & 0x40000000u) { flags = O_WRONLY; writable = 1; }
    if (disp == 1) flags |= O_CREAT | O_EXCL;
    else if (disp == 2) flags |= O_CREAT | O_TRUNC;
    else if (disp == 4) flags |= O_CREAT;
    else if (disp == 5) flags |= O_TRUNC;
    int fd = path[0] ? open(path, flags, 0644) : -1;
    if (fd < 0) {
        rt_log("CreateFileA(\"%s\" -> \"%s\", disp=%u) -> INVALID_HANDLE (%s)",
               raw ? raw : "", path, disp, strerror(errno));
        set_err(2); /* ERROR_FILE_NOT_FOUND */
        RET(0xFFFFFFFFu);
        return;
    }
    pthread_mutex_lock(&f_lock);
    k_init_fslots();
    for (int i = 0; i < OGD_F_MAX; i++) {
        if (f_slots[i].fd < 0) {
            f_slots[i].fd = fd;
            f_slots[i].writable = writable;
            snprintf(f_slots[i].path, sizeof(f_slots[i].path), "%s", path);
            pthread_mutex_unlock(&f_lock);
            set_err(0);
            RET(OGD_F_HANDLE_BASE + (uint32_t)i);
            return;
        }
    }
    pthread_mutex_unlock(&f_lock);
    close(fd);
    RET(0xFFFFFFFFu);
}

static void k_ReadFile(X86Ctx *ctx)
{
    int idx = f_lookup(A(0));
    uint32_t buf = A(1), n = A(2), nread = A(3);
    if (idx < 0) {
        if (nread) st32(nread, 0);
        RET(0);
        return;
    }
    ssize_t r = read(f_slots[idx].fd, rt_ptr(buf), n);
    if (r < 0) {
        if (nread) st32(nread, 0);
        RET(0);
        return;
    }
    if (nread) st32(nread, (uint32_t)r);
    RET(1);
}

static void k_SetFilePointerEx(X86Ctx *ctx)
{
    int idx = f_lookup(A(0));
    int64_t dist = (int64_t)(((uint64_t)A(2) << 32) | A(1));
    uint32_t newp = A(3), method = A(4);
    if (idx < 0) { RET(0); return; }
    int whence = method == 1 ? SEEK_CUR : method == 2 ? SEEK_END : SEEK_SET;
    off_t pos = lseek(f_slots[idx].fd, (off_t)dist, whence);
    if (pos < 0) { RET(0); return; }
    if (newp) st64(newp, (uint64_t)pos);
    RET(1);
}

static void k_GetFileSizeEx(X86Ctx *ctx)
{
    int idx = f_lookup(A(0));
    uint32_t out = A(1);
    struct stat st;
    if (idx < 0 || fstat(f_slots[idx].fd, &st) != 0) { RET(0); return; }
    if (out) st64(out, (uint64_t)st.st_size);
    RET(1);
}

static void k_GetFileAttributesExA(X86Ctx *ctx)
{
    char path[512];
    const char *raw = rt_str(A(0));
    uint32_t info = A(2);
    w_norm_path(raw, path, sizeof(path));
    struct stat st;
    if (!path[0] || stat(path, &st) != 0) {
        set_err(2);
        RET(0);
        return;
    }
    if (info) {
        memset(rt_ptr(info), 0, 36);
        st32(info + 0, S_ISDIR(st.st_mode) ? 0x10u : 0x80u);
        st32(info + 28, (uint32_t)((uint64_t)st.st_size >> 32));
        st32(info + 32, (uint32_t)(uint64_t)st.st_size);
    }
    RET(1);
}

static void k_CreateDirectoryA(X86Ctx *ctx)
{
    char path[512];
    w_norm_path(rt_str(A(0)), path, sizeof(path));
    if (path[0] && mkdir(path, 0755) == 0) {
        set_err(0);
        RET(1);
    } else {
        if (errno != EEXIST) {
            rt_log("CreateDirectoryA(\"%s\" -> \"%s\") -> 0 (errno=%d)", rt_str(A(0)), path, errno);
        }
        set_err(errno == EEXIST ? 183u : 3u);
        RET(0);
    }
}

static void k_DeleteFileA(X86Ctx *ctx)
{
    char path[512];
    w_norm_path(rt_str(A(0)), path, sizeof(path));
    RET(path[0] && unlink(path) == 0 ? 1 : 0);
}

static void k_RemoveDirectoryA(X86Ctx *ctx)
{
    char path[512];
    w_norm_path(rt_str(A(0)), path, sizeof(path));
    RET(path[0] && rmdir(path) == 0 ? 1 : 0);
}

static void k_CopyFileA(X86Ctx *ctx) { (void)ctx; RET(0); }
static void k_SetFileAttributesA(X86Ctx *ctx) { (void)ctx; RET(1); }
static void k_CreateFileMappingA(X86Ctx *ctx)
{
    uint32_t hFile = A(0);
    uint32_t protect = A(2);
    uint64_t req_sz = ((uint64_t)A(3) << 32) | A(4);
    int dup_fd = -1, writable = 0;
    uint64_t fsz = 0;

    if (hFile == 0xFFFFFFFFu) {
        if (!req_sz) {
            set_err(87);
            RET(0);
            return;
        }
        fsz = req_sz;
        writable = 1;
    } else {
        struct stat st;
        pthread_mutex_lock(&f_lock);
        int fidx = f_lookup(hFile);
        if (fidx < 0 || fstat(f_slots[fidx].fd, &st) != 0) {
            pthread_mutex_unlock(&f_lock);
            set_err(6);
            RET(0);
            return;
        }
        dup_fd = dup(f_slots[fidx].fd);
        writable = f_slots[fidx].writable;
        pthread_mutex_unlock(&f_lock);
        if (dup_fd < 0) {
            set_err(8);
            RET(0);
            return;
        }
        fsz = (uint64_t)st.st_size;
    }

    uint64_t map_sz = req_sz ? req_sz : fsz;
    if (!map_sz) {
        if (dup_fd >= 0) close(dup_fd);
        set_err(1006); /* ERROR_FILE_INVALID */
        RET(0);
        return;
    }

    pthread_mutex_lock(&f_lock);
    k_init_fslots();
    for (int i = 0; i < OGD_MAP_MAX; i++) {
        if (!m_slots[i].used) {
            m_slots[i].used = 1;
            m_slots[i].fd = dup_fd;
            m_slots[i].writable = writable;
            m_slots[i].protect = protect;
            m_slots[i].size = map_sz;
            m_slots[i].file_size = fsz;
            pthread_mutex_unlock(&f_lock);
            set_err(0);
            RET(OGD_MAP_HANDLE_BASE + (uint32_t)i);
            return;
        }
    }
    pthread_mutex_unlock(&f_lock);
    if (dup_fd >= 0) close(dup_fd);
    set_err(8);
    RET(0);
}

static void k_MapViewOfFile(X86Ctx *ctx)
{
    uint32_t hMap = A(0), access = A(1);
    uint64_t off = ((uint64_t)A(2) << 32) | A(3);
    uint64_t nbytes = A(4);

    if (hMap < OGD_MAP_HANDLE_BASE || hMap >= OGD_MAP_HANDLE_BASE + OGD_MAP_MAX) {
        set_err(6);
        RET(0);
        return;
    }

    int dup_fd = -1, writable = 0;
    uint32_t protect = 0;
    uint64_t map_sz = 0, fsz = 0;
    pthread_mutex_lock(&f_lock);
    OgdMapping *m = &m_slots[hMap - OGD_MAP_HANDLE_BASE];
    if (!m->used) {
        pthread_mutex_unlock(&f_lock);
        set_err(6);
        RET(0);
        return;
    }
    dup_fd = m->fd >= 0 ? dup(m->fd) : -1;
    writable = m->writable;
    protect = m->protect;
    map_sz = m->size;
    fsz = m->file_size;
    int bad_dup = (m->fd >= 0 && dup_fd < 0);
    pthread_mutex_unlock(&f_lock);
    if (bad_dup) {
        set_err(8);
        RET(0);
        return;
    }

    if (off >= map_sz) {
        if (dup_fd >= 0) close(dup_fd);
        set_err(87);
        RET(0);
        return;
    }
    if (!nbytes || nbytes > map_sz - off) nbytes = map_sz - off;
    if (!nbytes || nbytes > 0x7FFF0000ULL) {
        if (dup_fd >= 0) close(dup_fd);
        set_err(8);
        RET(0);
        return;
    }

    uint32_t g = rt_vm_reserve(0, (uint32_t)nbytes);
    if (!g) {
        if (dup_fd >= 0) close(dup_fd);
        set_err(8);
        RET(0);
        return;
    }

    long pg = sysconf(_SC_PAGESIZE);
    uint64_t page_sz = pg > 0 ? (uint64_t)pg : 4096ULL;
    int mapped = 0;
    if (dup_fd >= 0 && (off % page_sz) == 0 && off < fsz) {
        uint64_t avail = fsz - off;
        uint64_t map_len = nbytes <= avail ? nbytes : avail;
        int prot_allows_write = (protect & 0xCCu) != 0;
        int shared = writable && (access & 2u) && !(access & 1u) && ((protect & 0x44u) != 0);
        int mprot = PROT_READ | (prot_allows_write ? PROT_WRITE : 0);
        int mflags = (shared ? MAP_SHARED : MAP_PRIVATE) | MAP_FIXED;
        void *res = mmap(rt_ptr(g), (size_t)map_len, mprot, mflags, dup_fd, (off_t)off);
        if (res != MAP_FAILED) {
            if (map_len < nbytes) {
                uint64_t mapped_end = (map_len + page_sz - 1) & ~(page_sz - 1);
                if (mapped_end < nbytes)
                    rt_vm_commit(g + (uint32_t)mapped_end, (uint32_t)(nbytes - mapped_end));
            }
            mapped = 1;
        }
    }

    if (!mapped) {
        if (!rt_vm_commit(g, (uint32_t)nbytes)) {
            rt_vm_release(g);
            if (dup_fd >= 0) close(dup_fd);
            set_err(8);
            RET(0);
            return;
        }
        if (dup_fd >= 0 && off < fsz) {
            uint64_t to_read = nbytes <= (fsz - off) ? nbytes : (fsz - off);
            uint64_t done = 0;
            uint8_t *dst = (uint8_t *)rt_ptr(g);
            while (done < to_read) {
                ssize_t r = pread(dup_fd, dst + done, (size_t)(to_read - done), (off_t)(off + done));
                if (r <= 0) break;
                done += (uint64_t)r;
            }
        }
    }
    if (dup_fd >= 0) close(dup_fd);

    uint32_t rsize = rt_vm_region_size(g, NULL, NULL);
    pthread_mutex_lock(&f_lock);
    for (int i = 0; i < OGD_VIEW_MAX; i++) {
        if (!v_slots[i].used) {
            v_slots[i].used = 1;
            v_slots[i].base = g;
            v_slots[i].size = rsize;
            break;
        }
    }
    pthread_mutex_unlock(&f_lock);
    set_err(0);
    RET(g);
}

static void k_UnmapViewOfFile(X86Ctx *ctx)
{
    uint32_t base = A(0);
    uint32_t rsize = 0;
    pthread_mutex_lock(&f_lock);
    for (int i = 0; i < OGD_VIEW_MAX; i++) {
        if (v_slots[i].used && v_slots[i].base == base) {
            rsize = v_slots[i].size;
            v_slots[i].used = 0;
            break;
        }
    }
    pthread_mutex_unlock(&f_lock);
    if (!rsize) rsize = rt_vm_region_size(base, NULL, NULL);
    if (rsize) {
        mmap(rt_ptr(base), rsize, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
        rt_vm_release(base);
    }
    RET(1);
}
#define OGD_FIND_MAX 64
#define OGD_FIND_HANDLE_BASE 0x70004000u
typedef struct {
    DIR *dir;
    char dir_path[512];
    char pattern[256];
    int dot_stage;
} OgdFind;
static OgdFind find_slots[OGD_FIND_MAX];

static int win_wildcard_match(const char *pat, const char *str)
{
    if (!pat || !str) return 0;
    if (strcmp(pat, "*.*") == 0 || strcmp(pat, "*") == 0) return 1;
    const char *p = pat, *s = str;
    const char *star_p = NULL, *star_s = NULL;
    while (*s) {
        if (*p == '*') {
            star_p = p++;
            star_s = s;
        } else if (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*s)) {
            p++;
            s++;
        } else if (star_p) {
            p = star_p + 1;
            s = ++star_s;
        } else {
            return 0;
        }
    }
    while (*p == '*') p++;
    return *p == '\0';
}

static void split_dir_pattern(const char *path, char *dir_out, size_t dir_cap,
                              char *pat_out, size_t pat_cap)
{
    const char *slash = strrchr(path, '/');
    if (slash) {
        size_t dlen = (size_t)(slash - path);
        if (dlen == 0) {
            snprintf(dir_out, dir_cap, "/");
        } else {
            if (dlen >= dir_cap) dlen = dir_cap - 1;
            memcpy(dir_out, path, dlen);
            dir_out[dlen] = '\0';
        }
        snprintf(pat_out, pat_cap, "%s", slash + 1);
    } else {
        snprintf(dir_out, dir_cap, ".");
        snprintf(pat_out, pat_cap, "%s", path);
    }
    if (!pat_out[0]) snprintf(pat_out, pat_cap, "*");
}

static void fill_win32_find_data(uint32_t dst, const char *dir_path, const char *name)
{
    if (!dst) return;
    memset(rt_ptr(dst), 0, 320);
    char full[1024];
    snprintf(full, sizeof(full), "%s/%s", dir_path, name);
    struct stat st;
    if (stat(full, &st) == 0) {
        st32(dst + 0, S_ISDIR(st.st_mode) ? 0x10u : 0x80u);
        uint64_t ft_c = ((uint64_t)st.st_ctime + 11644473600ULL) * 10000000ULL;
        uint64_t ft_a = ((uint64_t)st.st_atime + 11644473600ULL) * 10000000ULL;
        uint64_t ft_w = ((uint64_t)st.st_mtime + 11644473600ULL) * 10000000ULL;
        st64(dst + 4, ft_c);
        st64(dst + 12, ft_a);
        st64(dst + 20, ft_w);
        uint64_t sz = S_ISDIR(st.st_mode) ? 0ULL : (uint64_t)st.st_size;
        st32(dst + 28, (uint32_t)(sz >> 32));
        st32(dst + 32, (uint32_t)sz);
    } else {
        st32(dst + 0, 0x80u);
    }
    snprintf((char *)rt_ptr(dst + 44), 260, "%s", name);
}

static int find_next_match(OgdFind *f, uint32_t dst)
{
    while (f->dot_stage < 2) {
        const char *dot = (f->dot_stage == 0) ? "." : "..";
        f->dot_stage++;
        if (win_wildcard_match(f->pattern, dot)) {
            fill_win32_find_data(dst, f->dir_path, dot);
            return 1;
        }
    }
    struct dirent *de;
    while ((de = readdir(f->dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (!win_wildcard_match(f->pattern, de->d_name)) continue;
        fill_win32_find_data(dst, f->dir_path, de->d_name);
        return 1;
    }
    return 0;
}

static void k_FindFirstFileExA(X86Ctx *ctx)
{
    char norm[512];
    const char *raw = rt_str(A(0));
    uint32_t dst = A(2);
    w_norm_path(raw, norm, sizeof(norm));
    if (!norm[0]) { set_err(2); RET(0xFFFFFFFFu); return; }

    char dir_path[512], pat[256];
    split_dir_pattern(norm, dir_path, sizeof(dir_path), pat, sizeof(pat));
    DIR *d = opendir(dir_path);
    if (!d) {
        rt_log("FindFirstFileExA(\"%s\" -> \"%s\" pat=\"%s\") -> NOT FOUND", raw ? raw : "", dir_path, pat);
        set_err(2);
        RET(0xFFFFFFFFu);
        return;
    }

    pthread_mutex_lock(&f_lock);
    for (int i = 0; i < OGD_FIND_MAX; i++) {
        if (!find_slots[i].dir) {
            find_slots[i].dir = d;
            snprintf(find_slots[i].dir_path, sizeof(find_slots[i].dir_path), "%s", dir_path);
            snprintf(find_slots[i].pattern, sizeof(find_slots[i].pattern), "%s", pat);
            find_slots[i].dot_stage = 0;
            int matched = find_next_match(&find_slots[i], dst);
            if (!matched) {
                closedir(find_slots[i].dir);
                find_slots[i].dir = NULL;
                pthread_mutex_unlock(&f_lock);
                set_err(2);
                RET(0xFFFFFFFFu);
                return;
            }
            pthread_mutex_unlock(&f_lock);
            set_err(0);
            RET(OGD_FIND_HANDLE_BASE + (uint32_t)i);
            return;
        }
    }
    pthread_mutex_unlock(&f_lock);
    closedir(d);
    set_err(8);
    RET(0xFFFFFFFFu);
}

static void k_FindNextFileA(X86Ctx *ctx)
{
    uint32_t h = A(0), dst = A(1);
    if (h < OGD_FIND_HANDLE_BASE || h >= OGD_FIND_HANDLE_BASE + OGD_FIND_MAX) {
        set_err(6);
        RET(0);
        return;
    }
    pthread_mutex_lock(&f_lock);
    OgdFind *f = &find_slots[h - OGD_FIND_HANDLE_BASE];
    if (!f->dir) {
        pthread_mutex_unlock(&f_lock);
        set_err(6);
        RET(0);
        return;
    }
    int matched = find_next_match(f, dst);
    pthread_mutex_unlock(&f_lock);
    if (!matched) {
        set_err(18); /* ERROR_NO_MORE_FILES */
        RET(0);
        return;
    }
    set_err(0);
    RET(1);
}

static void k_FindClose(X86Ctx *ctx)
{
    uint32_t h = A(0);
    if (h >= OGD_FIND_HANDLE_BASE && h < OGD_FIND_HANDLE_BASE + OGD_FIND_MAX) {
        pthread_mutex_lock(&f_lock);
        OgdFind *f = &find_slots[h - OGD_FIND_HANDLE_BASE];
        if (f->dir) {
            closedir(f->dir);
            f->dir = NULL;
        }
        pthread_mutex_unlock(&f_lock);
    }
    RET(1);
}
static void k_CompareFileTime(X86Ctx *ctx)
{
    uint64_t a = A(0) ? ld64(A(0)) : 0;
    uint64_t b = A(1) ? ld64(A(1)) : 0;
    RET(a < b ? (uint32_t)-1 : (a > b ? 1 : 0));
}
static void k_FormatMessageA(X86Ctx *ctx)
{
    uint32_t buf = A(4), sz = A(5);
    if (buf && sz) {
        int n = snprintf((char *)rt_ptr(buf), sz, "Win32 error %u", A(2));
        RET(n > 0 ? (uint32_t)n : 0);
    } else {
        RET(0);
    }
}
static void k_GetDiskFreeSpaceExA(X86Ctx *ctx)
{
    if (A(1)) st64(A(1), 4ULL << 30);
    if (A(2)) st64(A(2), 16ULL << 30);
    if (A(3)) st64(A(3), 4ULL << 30);
    RET(1);
}
static void k_GetModuleHandleExA(X86Ctx *ctx)
{
    uint32_t flags = A(0), name = A(1), out = A(2);
    RtModule *m = (flags & 4u) ? rt_module_at(name) : (name ? rt_find_module(rt_str(name)) : NULL);
    uint32_t base = m ? m->base : (!name ? 0x00400000u : 0u);
    if (out) st32(out, base);
    RET(base != 0 ? 1 : 0);
}
static void k_GetTempPathA(X86Ctx *ctx)
{
    const char *p = "C:\\GrimDawn\\Temp\\";
    uint32_t n = A(0), buf = A(1), len = (uint32_t)strlen(p);
    if (buf && n > len) memcpy(rt_ptr(buf), p, len + 1);
    RET(len);
}
static void k_GetThreadPriority(X86Ctx *ctx) { (void)ctx; RET(0); }
static void k_GetThreadTimes(X86Ctx *ctx)
{
    for (int i = 1; i <= 4; i++) if (A(i)) st64(A(i), 0);
    RET(1);
}
static void k_GetTimeFormatA(X86Ctx *ctx)
{
    const char *t = "12:00:00";
    uint32_t buf = A(4), cch = A(5);
    if (buf && cch >= 9) strcpy((char *)rt_ptr(buf), t);
    RET(9);
}
static void k_GlobalMemoryStatusEx(X86Ctx *ctx)
{
    uint32_t p = A(0);
    if (!p || ld32(p) < 64) { RET(0); return; }
    memset(rt_ptr(p) + 4, 0, 60);
    st32(p + 4, 25); /* dwMemoryLoad */
    st64(p + 8, 8ULL << 30);   /* ullTotalPhys */
    st64(p + 16, 4ULL << 30);  /* ullAvailPhys */
    st64(p + 24, 16ULL << 30); /* ullTotalPageFile */
    st64(p + 32, 8ULL << 30);  /* ullAvailPageFile */
    st64(p + 40, 2ULL << 30);  /* ullTotalVirtual */
    st64(p + 48, 1ULL << 30);  /* ullAvailVirtual */
    RET(1);
}
static void k_IsWow64Process(X86Ctx *ctx) { if (A(1)) st32(A(1), 0); RET(1); }
static void k_OpenThread(X86Ctx *ctx) { (void)ctx; RET(0x70002000u); }
static void k_SwitchToThread(X86Ctx *ctx) { (void)ctx; sched_yield(); RET(1); }
static void k_CreateToolhelp32Snapshot(X86Ctx *ctx) { (void)ctx; RET(0x70003000u); }
static void k_Thread32FirstNext(X86Ctx *ctx) { (void)ctx; set_err(18); RET(0); }
static void k_CreateProcessA(X86Ctx *ctx)
{
    rt_log("CreateProcessA(\"%s\") -> FALSE", A(0) ? rt_str(A(0)) : (A(1) ? rt_str(A(1)) : ""));
    RET(0);
}
static void k_lstrcmpA(X86Ctx *ctx)
{
    const char *a = rt_str(A(0)), *b = rt_str(A(1));
    RET((uint32_t)strcmp(a ? a : "", b ? b : ""));
}
static void k_lstrcpynA(X86Ctx *ctx)
{
    uint32_t dst = A(0), maxc = A(2);
    const char *src = rt_str(A(1));
    if (dst && maxc) {
        size_t len = src ? strlen(src) : 0;
        size_t cp = len < maxc - 1 ? len : maxc - 1;
        if (cp) memcpy(rt_ptr(dst), src, cp);
        st8(dst + (uint32_t)cp, 0);
    }
    RET(dst);
}

/* ---- USER32 / GDI32 ---- */
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
extern int oa_android_buffer_width(void);
extern int oa_android_buffer_height(void);
extern void *host_window_create(int w, int h, const char *title);
extern int host_peek_message(void **hwnd, uint32_t *msg, uint32_t *wp, uint32_t *lp,
                             uint32_t *time, int32_t *x, int32_t *y, int remove);
extern void ogd_android_get_mouse(int *x, int *y, uint8_t buttons[3]);
extern void ogd_android_set_cursor_pos(int x, int y);
extern void rt_android_mouse_button(int button, int down, int x, int y);
extern void rt_android_mouse_wheel(int delta, int x, int y);
extern void rt_android_key(uint32_t vk, uint32_t scan, int extended, int down);
extern int ogd_android_get_key_down(uint32_t vk);
#endif

static uint32_t u_wndproc_guest;
static uint32_t u_gwlp_userdata;
static uint32_t u_win_w = 1920, u_win_h = 1080;
static int u_window_created;

static void ogd_screen_dims(uint32_t *w, uint32_t *h)
{
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
    int bw = oa_android_buffer_width();
    int bh = oa_android_buffer_height();
    *w = bw > 0 ? (uint32_t)bw : 1920u;
    *h = bh > 0 ? (uint32_t)bh : 1080u;
#else
    *w = 1280u;
    *h = 720u;
#endif
}

static void u_RegisterClassA(X86Ctx *ctx)
{
    uint32_t wc = A(0);
    if (wc) u_wndproc_guest = ld32(wc + 4);
    RET(1);
}
static void u_CreateWindowExA(X86Ctx *ctx)
{
    const char *cls = rt_str(A(1)), *title = rt_str(A(2));
    uint32_t w = A(6), h = A(7), param = A(11);
    uint32_t sw = 1280, sh = 720;
    ogd_screen_dims(&sw, &sh);
    if (w == 0 || w == 0x80000000u) w = sw;
    if (h == 0 || h == 0x80000000u) h = sh;
    u_win_w = w;
    u_win_h = h;
    rt_log("USER32 CreateWindowExA(class=\"%s\", title=\"%s\", %ux%u, wndproc=%#x)",
           cls ? cls : "", title ? title : "", u_win_w, u_win_h, u_wndproc_guest);
    u_window_created = 1;
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
    host_window_create((int)u_win_w, (int)u_win_h, title ? title : "Grim Dawn");
#endif
    if (u_wndproc_guest) {
        uint32_t cs = rt_heap_alloc(48, 1);
        st32(cs + 0, param);
        st32(cs + 4, 0x00400000u);
        st32(cs + 16, u_win_h);
        st32(cs + 20, u_win_w);
        uint32_t args[4] = {0x00010001u, 0x0001u /* WM_CREATE */, 0u, cs};
        X86Ctx saved = *ctx;
        rt_call(ctx, u_wndproc_guest, 4, args);
        *ctx = saved;
        rt_heap_free(cs);
    }
    RET(0x00010001u);
}
static void u_DestroyWindow(X86Ctx *ctx) { (void)ctx; RET(1); }
static void u_ShowWindow(X86Ctx *ctx) { (void)ctx; RET(1); }
static int32_t g_cursor_show_count = 0;
static void u_ShowCursor(X86Ctx *ctx)
{
    g_cursor_show_count += A(0) ? 1 : -1;
    RET((uint32_t)g_cursor_show_count);
}
static void u_SetWindowTextA(X86Ctx *ctx)
{
    const char *s = rt_str(A(1));
    rt_log("USER32 SetWindowTextA(\"%s\")", s ? s : "");
    RET(1);
}
static void u_GetClientRect(X86Ctx *ctx)
{
    uint32_t r = A(1);
    if (!u_window_created) ogd_screen_dims(&u_win_w, &u_win_h);
    if (r) { st32(r + 0, 0); st32(r + 4, 0); st32(r + 8, u_win_w); st32(r + 12, u_win_h); }
    RET(1);
}
static void u_GetSystemMetrics(X86Ctx *ctx)
{
    uint32_t sw, sh;
    ogd_screen_dims(&sw, &sh);
    switch (A(0)) {
    case 0: case 78: RET(sw); break;
    case 1: case 79: RET(sh); break;
    case 80: RET(1); break;
    default: RET(0); break;
    }
}
static void u_EnumDisplaySettingsA(X86Ctx *ctx)
{
    uint32_t mode = A(1), dm = A(2);
    uint32_t sw, sh;
    if (!dm || (mode != 0xFFFFFFFFu && mode > 0)) { RET(0); return; }
    ogd_screen_dims(&sw, &sh);
    st16(dm + 36, 156);
    st32(dm + 40, 0x1C0000u);
    st32(dm + 104, 32);
    st32(dm + 108, sw);
    st32(dm + 112, sh);
    st32(dm + 120, 60);
    RET(1);
}
static void u_GetMonitorInfoA(X86Ctx *ctx)
{
    uint32_t mi = A(1), sw, sh;
    if (!mi) { RET(0); return; }
    ogd_screen_dims(&sw, &sh);
    st32(mi + 4, 0); st32(mi + 8, 0); st32(mi + 12, sw); st32(mi + 16, sh);
    st32(mi + 20, 0); st32(mi + 24, 0); st32(mi + 28, sw); st32(mi + 32, sh);
    st32(mi + 36, 1);
    RET(1);
}
static void u_MonitorFrom(X86Ctx *ctx) { (void)ctx; RET(0x00020001u); }
static void u_AdjustWindowRectEx(X86Ctx *ctx) { (void)ctx; RET(1); }
static void u_GetForegroundWindow(X86Ctx *ctx) { (void)ctx; RET(0x00010001u); }
static void u_GetDesktopWindow(X86Ctx *ctx) { (void)ctx; RET(0x00010000u); }
static void u_GetCursorPos(X86Ctx *ctx)
{
    uint32_t p = A(0);
    if (p) {
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
        int mx = 0, my = 0;
        uint32_t bw, bh;
        ogd_screen_dims(&bw, &bh);
        ogd_android_get_mouse(&mx, &my, NULL);
        int32_t gx = bw ? (int32_t)(((int64_t)mx * (int64_t)u_win_w) / (int64_t)bw) : mx;
        int32_t gy = bh ? (int32_t)(((int64_t)my * (int64_t)u_win_h) / (int64_t)bh) : my;
        st32(p + 0, (uint32_t)gx);
        st32(p + 4, (uint32_t)gy);
#else
        st32(p + 0, u_win_w / 2u);
        st32(p + 4, u_win_h / 2u);
#endif
    }
    RET(1);
}
static void u_SetCursorPos(X86Ctx *ctx)
{
    int32_t gx = (int32_t)A(0);
    int32_t gy = (int32_t)A(1);
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
    uint32_t bw, bh;
    ogd_screen_dims(&bw, &bh);
    int mx = (u_win_w && bw) ? (int)(((int64_t)gx * (int64_t)bw) / (int64_t)u_win_w) : gx;
    int my = (u_win_h && bh) ? (int)(((int64_t)gy * (int64_t)bh) / (int64_t)u_win_h) : gy;
    ogd_android_set_cursor_pos(mx, my);
#else
    (void)gx; (void)gy;
#endif
    RET(1);
}
static void u_SendInput(X86Ctx *ctx)
{
    uint32_t cInputs = A(0), pInputs = A(1), cbSize = A(2);
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
    if (!pInputs || cbSize < 28u) { RET(0); return; }
    uint32_t bw, bh;
    ogd_screen_dims(&bw, &bh);
    for (uint32_t i = 0; i < cInputs; ++i) {
        uint32_t addr = pInputs + i * cbSize;
        uint32_t type = ld32(addr);
        if (type == 0u) { /* INPUT_MOUSE */
            int32_t dx = (int32_t)ld32(addr + 4u);
            int32_t dy = (int32_t)ld32(addr + 8u);
            int32_t mdata = (int32_t)ld32(addr + 12u);
            uint32_t flags = ld32(addr + 16u);
            int mx = 0, my = 0;
            ogd_android_get_mouse(&mx, &my, NULL);
            if (flags & 0x0001u) { /* MOUSEEVENTF_MOVE */
                if (flags & 0x8000u) { /* MOUSEEVENTF_ABSOLUTE */
                    mx = (int)(((int64_t)dx * (int64_t)bw) / 65535);
                    my = (int)(((int64_t)dy * (int64_t)bh) / 65535);
                } else {
                    mx += dx;
                    my += dy;
                }
                ogd_android_set_cursor_pos(mx, my);
            }
            if (flags & 0x0002u) rt_android_mouse_button(0, 1, mx, my);
            if (flags & 0x0004u) rt_android_mouse_button(0, 0, mx, my);
            if (flags & 0x0008u) rt_android_mouse_button(1, 1, mx, my);
            if (flags & 0x0010u) rt_android_mouse_button(1, 0, mx, my);
            if (flags & 0x0800u) rt_android_mouse_wheel(mdata, mx, my);
        } else if (type == 1u) { /* INPUT_KEYBOARD */
            uint32_t vk = ld16(addr + 4u);
            uint32_t scan = ld16(addr + 6u);
            uint32_t kflags = ld32(addr + 8u);
            rt_android_key(vk, scan, (kflags & 1u) != 0, (kflags & 2u) == 0);
        }
    }
    RET(cInputs);
#else
    (void)cInputs; (void)pInputs; (void)cbSize;
    RET(0);
#endif
}
static void u_ClientToScreen(X86Ctx *ctx) { (void)ctx; RET(1); }
static void u_ScreenToClient(X86Ctx *ctx) { (void)ctx; RET(1); }
static void u_GetWindowLongA(X86Ctx *ctx)
{
    RET(A(1) == (uint32_t)-21 ? u_gwlp_userdata : 0);
}
static void u_SetWindowLongA(X86Ctx *ctx)
{
    if (A(1) == (uint32_t)-21) {
        uint32_t prev = u_gwlp_userdata;
        u_gwlp_userdata = A(2);
        RET(prev);
        return;
    }
    RET(0);
}
static void u_SetWindowPos(X86Ctx *ctx)
{
    uint32_t w = A(4), h = A(5), flags = A(6);
    if (!(flags & 1u) && w > 0 && h > 0) {
        u_win_w = w;
        u_win_h = h;
    }
    RET(1);
}
static void u_GetKeyState(X86Ctx *ctx)
{
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
    uint32_t vk = A(0);
    uint8_t btns[3] = {0, 0, 0};
    ogd_android_get_mouse(NULL, NULL, btns);
    int down = 0;
    if (vk == 1u) down = btns[0];
    else if (vk == 2u) down = btns[1];
    else if (vk == 4u) down = btns[2];
    else down = ogd_android_get_key_down(vk);
    RET(down ? 0x8000u : 0u);
#else
    (void)ctx;
    RET(0);
#endif
}
static void u_GetKeyboardState(X86Ctx *ctx)
{
    uint32_t lp = A(0);
    if (lp) {
        uint8_t *p = rt_ptr(lp);
        memset(p, 0, 256);
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
        for (uint32_t vk = 0; vk < 256; vk++)
            if (ogd_android_get_key_down(vk)) p[vk] = 0x80u;
        if (p[0xA0] || p[0xA1]) p[0x10] = 0x80u;
#endif
    }
    RET(1);
}
static uint32_t map_vk_scancode(uint32_t code, uint32_t map_type)
{
    static const uint8_t k_az_scan[26] = {
        0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17,
        0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13,
        0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C
    };
    static const uint8_t k_09_scan[10] = {
        0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A
    };
    static const struct { uint32_t vk; uint8_t sc; uint8_t ch; } k_extra[] = {
        {0x20u, 0x39u, ' '},  {0x0Du, 0x1Cu, 0},    {0x09u, 0x0Fu, 0},
        {0x08u, 0x0Eu, 0},    {0x1Bu, 0x01u, 0},    {0x10u, 0x2Au, 0},
        {0x11u, 0x1Du, 0},    {0x12u, 0x38u, 0},    {0xBDu, 0x0Cu, '-'},
        {0xBEu, 0x34u, '.'},  {0xDEu, 0x28u, '\''}, {0x26u, 0x48u, 0},
        {0x28u, 0x50u, 0},    {0x25u, 0x4Bu, 0},    {0x27u, 0x4Du, 0},
    };
    if (map_type == 0u || map_type == 2u) {
        if (code >= 'A' && code <= 'Z')
            return map_type == 0u ? (uint32_t)k_az_scan[code - 'A'] : code;
        if (code >= '0' && code <= '9')
            return map_type == 0u ? (uint32_t)k_09_scan[code - '0'] : code;
        for (size_t i = 0; i < sizeof(k_extra) / sizeof(k_extra[0]); i++)
            if (k_extra[i].vk == code)
                return map_type == 0u ? (uint32_t)k_extra[i].sc : (uint32_t)k_extra[i].ch;
        return 0u;
    }
    if (map_type == 1u || map_type == 3u) {
        for (uint32_t i = 0; i < 26; i++)
            if (k_az_scan[i] == code) return (uint32_t)('A' + i);
        for (uint32_t i = 0; i < 10; i++)
            if (k_09_scan[i] == code) return (uint32_t)('0' + i);
        for (size_t i = 0; i < sizeof(k_extra) / sizeof(k_extra[0]); i++)
            if (k_extra[i].sc == code) return k_extra[i].vk;
    }
    return 0u;
}
static void u_MapVirtualKey(X86Ctx *ctx)
{
    RET(map_vk_scancode(A(0), A(1)));
}
static void u_ToUnicode(X86Ctx *ctx)
{
    uint32_t vk = A(0), ks = A(2), buf = A(3), cch = A(4);
    (void)A(1);
    const uint8_t *ksp = ks ? rt_ptr(ks) : NULL;
    int shift = ksp ? (((ksp[0x10] | ksp[0xA0] | ksp[0xA1]) & 0x80u) != 0) : 0;
    uint16_t ch = 0;
    if (vk >= 'A' && vk <= 'Z') ch = (uint16_t)((shift ? 'A' : 'a') + (vk - 'A'));
    else if (vk >= '0' && vk <= '9') ch = (uint16_t)('0' + (vk - '0'));
    else if (vk == 0x20u) ch = ' ';
    else if (vk == 0xBDu) ch = shift ? '_' : '-';
    else if (vk == 0xBEu) ch = '.';
    else if (vk == 0xDEu) ch = '\'';
    else if (vk == 0x08u) ch = 0x08u;
    else if (vk == 0x0Du) ch = 0x0Du;
    if (ch && buf && cch >= 1) {
        uint16_t w = ch;
        memcpy(rt_ptr(buf), &w, sizeof(w));
        RET(1);
        return;
    }
    RET(0);
}
static void u_PeekMessageA(X86Ctx *ctx)
{
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
    uint32_t lpMsg = A(0), wRemove = A(4);
    void *hwnd = NULL;
    uint32_t msg = 0, wp = 0, lp = 0, tm = 0;
    int32_t px = 0, py = 0;
    if (host_peek_message(&hwnd, &msg, &wp, &lp, &tm, &px, &py, (wRemove & 1u) != 0)) {
        uint32_t bw, bh;
        ogd_screen_dims(&bw, &bh);
        int32_t gx = bw ? (int32_t)(((int64_t)px * (int64_t)u_win_w) / (int64_t)bw) : px;
        int32_t gy = bh ? (int32_t)(((int64_t)py * (int64_t)u_win_h) / (int64_t)bh) : py;
        if (msg >= 0x0200u && msg <= 0x020Au) {
            lp = ((uint32_t)(gx & 0xFFFF)) | (((uint32_t)(gy & 0xFFFF)) << 16);
        }
        if (lpMsg) {
            st32(lpMsg + 0, 0x00010001u);
            st32(lpMsg + 4, msg);
            st32(lpMsg + 8, wp);
            st32(lpMsg + 12, lp);
            st32(lpMsg + 16, tm);
            st32(lpMsg + 20, (uint32_t)gx);
            st32(lpMsg + 24, (uint32_t)gy);
        }
        RET(1);
        return;
    }
    RET(0);
#else
    (void)ctx;
    static int spins;
    if (++spins > 50)
        rt_fatal("entered main PeekMessageA loop cleanly (spins=%d, window=%d)", spins, u_window_created);
    RET(0);
#endif
}
static void u_DispatchMessageA(X86Ctx *ctx)
{
    uint32_t lpMsg = A(0);
    if (lpMsg && u_wndproc_guest) {
        uint32_t args[4] = { ld32(lpMsg + 0), ld32(lpMsg + 4), ld32(lpMsg + 8), ld32(lpMsg + 12) };
        X86Ctx saved = *ctx;
        uint32_t r = rt_call(ctx, u_wndproc_guest, 4, args);
        *ctx = saved;
        RET(r);
        return;
    }
    RET(0);
}
static void u_MessageBoxA(X86Ctx *ctx)
{
    rt_log("MessageBoxA(title=\"%s\", text=\"%s\")",
           A(2) ? rt_str(A(2)) : "", A(1) ? rt_str(A(1)) : "");
    RET(1);
}
static void u_MessageBoxW(X86Ctx *ctx)
{
    (void)ctx;
    rt_log("MessageBoxW invoked");
    RET(1);
}
static void u_GetDC(X86Ctx *ctx) { (void)ctx; RET(0x00030001u); }
static void u_ReleaseDC(X86Ctx *ctx) { (void)ctx; RET(1); }
static void u_user_ret0(X86Ctx *ctx) { (void)ctx; RET(0); }
static void u_user_ret1(X86Ctx *ctx) { (void)ctx; RET(1); }
static void u_user_void(X86Ctx *ctx) { (void)ctx; }
static void g_gdi_obj(X86Ctx *ctx) { (void)ctx; RET(0x00040001u); }
#include "ogd_gdi_font.inc"

/* ---- ADVAPI32 / OLE32 / PSAPI / SHELL32 / WININET / IPHLPAPI / WS2_32 ---- */
static void a_CryptGenRandom(X86Ctx *ctx)
{
    uint32_t len = A(1), buf = A(2);
    static uint32_t s = 0x13572468u;
    if (buf) {
        for (uint32_t i = 0; i < len; i++) {
            s = s * 1664525u + 1013904223u;
            st8(buf + i, (uint8_t)(s >> 24));
        }
    }
    RET(1);
}
static void a_RegOpenKeyExA(X86Ctx *ctx) { (void)ctx; RET(2 /* ERROR_FILE_NOT_FOUND */); }
static void a_RegCreateKeyExA(X86Ctx *ctx) { if (A(7)) st32(A(7), 0x00050001u); RET(0); }
static void o_CoCreateGuid(X86Ctx *ctx)
{
    uint32_t g = A(0);
    if (g) { st64(g, 0x0102030405060708ULL); st64(g + 8, 0x1112131415161718ULL); }
    RET(0);
}
static void p_GetProcessMemoryInfo(X86Ctx *ctx)
{
    uint32_t pmc = A(1);
    if (pmc) { memset(rt_ptr(pmc), 0, 40); st32(pmc, 40); st32(pmc + 12, 128u << 20); }
    RET(1);
}
static void s_ShellExecuteA(X86Ctx *ctx)
{
    const char *op = rt_str(A(1));
    const char *file = rt_str(A(2));
    rt_log("ShellExecuteA(op=%s, file=%s)", op ? op : "", file ? file : "");
    if (file && (!strncasecmp(file, "http://", 7) || !strncasecmp(file, "https://", 8))) {
#if defined(__ANDROID__) || defined(OGD_USE_VULKAN_BACKEND)
        extern void ogd_android_open_url(const char *url);
        ogd_android_open_url(file);
#endif
    }
    RET(33); /* > 32 indicates Win32 ShellExecute success */
}

/* ---- CrashReport / StatReport / SteamAPI / GalaxyAPI ---- */
static uint32_t galaxy_iface_user, galaxy_iface_friends, galaxy_iface_stats;
static uint32_t galaxy_iface_matchmaking, galaxy_iface_networking, galaxy_iface_listener;
static void galaxy_init(X86Ctx *ctx) { (void)ctx; rt_log("galaxy_api: Init() stub"); RET(0); }
static uint32_t steam_iface_generic, steam_iface_utils, steam_iface_client, steam_iface_mm_servers;
static uint32_t steam_iface_user, steam_iface_friends, steam_iface_apps, steam_iface_controller;
static uint32_t steam_iface_userstats, steam_iface_remotestorage, steam_iface_networking;
static void steam_ret0(X86Ctx *ctx) { (void)ctx; RET(0); }
static void steam_ret64_0(X86Ctx *ctx) { (void)ctx; RET64(0); }
static void steam_utils_api_completed(X86Ctx *ctx)
{
    if (A(2)) st8(A(2), 0);
    RET(0);
}
static void steam_net_is_avail(X86Ctx *ctx)
{
    if (A(0)) st32(A(0), 0);
    RET(0);
}
static void steam_friends_get_by_index(X86Ctx *ctx)
{
    uint32_t sret = A(0);
    if (sret) st64(sret, 0);
    RET(sret);
}
static void steam_ret_empty_cstr(X86Ctx *ctx)
{
    static uint32_t s;
    (void)ctx;
    if (!s) s = w_guest_cstr("");
    RET(s);
}
static void steam_us_get_stat(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), 0);
    RET(0);
}
static void steam_us_get_ach(X86Ctx *ctx)
{
    if (A(1)) st8(A(1), 0);
    RET(0);
}
static void steam_us_get_ach_time(X86Ctx *ctx)
{
    if (A(1)) st8(A(1), 0);
    if (A(2)) st32(A(2), 0);
    RET(0);
}
static void steam_rs_get_quota(X86Ctx *ctx)
{
    (void)ctx;
    RET(0);
}
static void steam_rs_file_write(X86Ctx *ctx)
{
    rt_log("steam_api: RemoteStorage::FileWrite(\"%s\", %u) -> 0 (cloud disabled)", rt_str(A(0)), A(2));
    RET(0);
}
static void steam_ctrl_analog_data(X86Ctx *ctx)
{
    uint32_t sret = A(0);
    if (sret) memset(rt_ptr(sret), 0, 12);
    RET(sret);
}
static void steam_ret1(X86Ctx *ctx) { (void)ctx; RET(1); }
static void steam_get_appid(X86Ctx *ctx) { (void)ctx; RET(219990u); }
static void steam_apps_english(X86Ctx *ctx)
{
    static uint32_t s;
    (void)ctx;
    if (!s) s = w_guest_cstr("english");
    RET(s);
}
static void steam_user_get_steamid(X86Ctx *ctx)
{
    uint32_t sret = A(0);
    if (sret) st64(sret, 0x0110000100000001ULL);
    RET(sret);
}
static void steam_friends_get_name(X86Ctx *ctx)
{
    static uint32_t nm;
    (void)ctx;
    if (!nm) nm = w_guest_cstr("Player");
    RET(nm);
}

static uint32_t make_steam_vtbl(const char *tag, uint32_t nslots,
                                const HleDef *overrides, size_t noverrides)
{
    uint32_t def_fn = rt_hle_thunk("steam_api.dll", "__steam_ret0_0");
    uint32_t vtbl = rt_heap_alloc(nslots * 4u, 1);
    for (uint32_t i = 0; i < nslots; i++)
        st32(vtbl + i * 4u, def_fn);
    if (overrides && noverrides) {
        rt_hle_register(overrides, noverrides);
        for (size_t k = 0; k < noverrides; k++) {
            uint32_t slot = (uint32_t)strtoul(overrides[k].name + strlen(tag), NULL, 10);
            if (slot < nslots)
                st32(vtbl + slot * 4u, rt_hle_thunk(overrides[k].dll, overrides[k].name));
        }
    }
    uint32_t obj = rt_heap_alloc(16, 1);
    st32(obj, vtbl);
    return obj;
}

typedef struct {
    uint32_t req;
    uint32_t resp;
    int pending;
} SteamMmReq;

static SteamMmReq g_mm_reqs[8];
static uint32_t g_mm_next_req;

static uint32_t mm_queue_req(uint32_t resp)
{
    uint32_t req = ++g_mm_next_req;
    if (!req) req = ++g_mm_next_req;
    for (int i = 0; i < 8; ++i) {
        if (!g_mm_reqs[i].pending) {
            g_mm_reqs[i].req = req;
            g_mm_reqs[i].resp = resp;
            g_mm_reqs[i].pending = 1;
            return req;
        }
    }
    g_mm_reqs[0].req = req;
    g_mm_reqs[0].resp = resp;
    g_mm_reqs[0].pending = 1;
    return req;
}

static void steam_mm_req_list(X86Ctx *ctx)
{
    uint32_t resp = A(3);
    RET(mm_queue_req(resp));
}

static void steam_mm_req_lan(X86Ctx *ctx)
{
    uint32_t resp = A(1);
    RET(mm_queue_req(resp));
}

static void steam_mm_cancel(X86Ctx *ctx)
{
    uint32_t req = A(0);
    for (int i = 0; i < 8; ++i) {
        if (g_mm_reqs[i].req == req) g_mm_reqs[i].pending = 0;
    }
    RET(0);
}

static void steam_mm_is_refreshing(X86Ctx *ctx)
{
    uint32_t req = A(0);
    int p = 0;
    for (int i = 0; i < 8; ++i) {
        if (g_mm_reqs[i].pending && g_mm_reqs[i].req == req) { p = 1; break; }
    }
    RET(p);
}

static void steam_run_callbacks(X86Ctx *ctx)
{
    for (int i = 0; i < 8; ++i) {
        if (!g_mm_reqs[i].pending) continue;
        uint32_t req = g_mm_reqs[i].req;
        uint32_t resp = g_mm_reqs[i].resp;
        g_mm_reqs[i].pending = 0;
        if (resp >= 0x10000u && resp < 0xE0000000u) {
            uint32_t vtbl = ld32(resp);
            if (vtbl >= 0x10000u && vtbl < 0xE0000000u) {
                uint32_t fn = ld32(vtbl + 8u); /* RefreshComplete(HServerListRequest, EMatchMakingServerResponse) */
                if (fn >= 0x10000u) {
                    X86Ctx saved = *ctx;
                    ctx->ecx = resp;
                    uint32_t args[2] = {req, 0u};
                    rt_call(ctx, fn, 2, args);
                    *ctx = saved;
                }
            }
        }
    }
}

static void init_steam_ifaces(void)
{
    if (steam_iface_generic) return;
    static const HleDef base_defs[] = {
        {"steam_api.dll", "__steam_ret0_0", steam_ret0, 0},
    };
    rt_hle_register(base_defs, 1);
    steam_iface_generic = make_steam_vtbl("__sg_", 64, NULL, 0);

    static const HleDef utils_defs[] = {
        {"steam_api.dll", "__su_6",  steam_utils_api_completed, 3}, /* IsAPICallCompleted */
        {"steam_api.dll", "__su_9",  steam_get_appid,           0}, /* GetAppID() */
        {"steam_api.dll", "__su_27", steam_ret0,                2}, /* ShowGamepadTextInput / SetOverlay */
    };
    steam_iface_utils = make_steam_vtbl("__su_", 64, utils_defs, sizeof(utils_defs) / sizeof(*utils_defs));

    static const HleDef client_defs[] = {
        {"steam_api.dll", "__sc_22", steam_ret0, 1}, /* SetWarningMessageHook(fn) */
    };
    steam_iface_client = make_steam_vtbl("__sc_", 64, client_defs, sizeof(client_defs) / sizeof(*client_defs));

    static const HleDef mm_defs[] = {
        {"steam_api.dll", "__smm_0",  steam_mm_req_list,      4}, /* RequestInternetServerList */
        {"steam_api.dll", "__smm_1",  steam_mm_req_lan,       2}, /* RequestLANServerList */
        {"steam_api.dll", "__smm_2",  steam_mm_req_list,      4}, /* RequestFriendsServerList */
        {"steam_api.dll", "__smm_3",  steam_mm_req_list,      4}, /* RequestFavoritesServerList */
        {"steam_api.dll", "__smm_4",  steam_mm_req_list,      4}, /* RequestHistoryServerList */
        {"steam_api.dll", "__smm_5",  steam_mm_req_list,      4}, /* RequestSpectatorServerList */
        {"steam_api.dll", "__smm_6",  steam_mm_cancel,        1}, /* ReleaseRequest */
        {"steam_api.dll", "__smm_7",  steam_ret0,             2}, /* GetServerDetails */
        {"steam_api.dll", "__smm_8",  steam_mm_cancel,        1}, /* CancelQuery */
        {"steam_api.dll", "__smm_9",  steam_ret0,             1}, /* RefreshQuery */
        {"steam_api.dll", "__smm_10", steam_mm_is_refreshing, 1}, /* IsRefreshing */
        {"steam_api.dll", "__smm_11", steam_ret0,             1}, /* GetServerCount */
        {"steam_api.dll", "__smm_12", steam_ret0,             2}, /* RefreshServer */
        {"steam_api.dll", "__smm_13", steam_ret0,             3}, /* PingServer */
        {"steam_api.dll", "__smm_14", steam_ret0,             3}, /* PlayerDetails */
        {"steam_api.dll", "__smm_15", steam_ret0,             3}, /* ServerRules */
        {"steam_api.dll", "__smm_16", steam_ret0,             1}, /* CancelServerQuery */
    };
    steam_iface_mm_servers = make_steam_vtbl("__smm_", 32, mm_defs, sizeof(mm_defs) / sizeof(*mm_defs));

    static const HleDef user_defs[] = {
        {"steam_api.dll", "__suser_1", steam_ret1, 0},             /* BLoggedOn */
        {"steam_api.dll", "__suser_2", steam_user_get_steamid, 1}, /* GetSteamID(sret) */
    };
    steam_iface_user = make_steam_vtbl("__suser_", 32, user_defs, sizeof(user_defs) / sizeof(*user_defs));

    static const HleDef friends_defs[] = {
        {"steam_api.dll", "__sf_0",  steam_friends_get_name,     0}, /* GetPersonaName */
        {"steam_api.dll", "__sf_1",  steam_ret64_0,              1}, /* SetPersonaName */
        {"steam_api.dll", "__sf_2",  steam_ret0,                 0}, /* GetPersonaState */
        {"steam_api.dll", "__sf_3",  steam_ret0,                 1}, /* GetFriendCount(iFriendFlags) */
        {"steam_api.dll", "__sf_4",  steam_friends_get_by_index, 3}, /* GetFriendByIndex(sret, iFriend, iFlags) */
        {"steam_api.dll", "__sf_5",  steam_ret0,                 2}, /* GetFriendRelationship(CSteamID) */
        {"steam_api.dll", "__sf_6",  steam_ret0,                 2}, /* GetFriendPersonaState(CSteamID) */
        {"steam_api.dll", "__sf_7",  steam_ret_empty_cstr,       2}, /* GetFriendPersonaName(CSteamID) */
        {"steam_api.dll", "__sf_8",  steam_ret0,                 3}, /* GetFriendGamePlayed(CSteamID, out*) */
        {"steam_api.dll", "__sf_9",  steam_ret_empty_cstr,       3}, /* GetFriendPersonaNameHistory(CSteamID, idx) */
        {"steam_api.dll", "__sf_10", steam_ret0,                 2}, /* GetFriendSteamLevel(CSteamID) */
        {"steam_api.dll", "__sf_11", steam_ret_empty_cstr,       2}, /* GetPlayerNickname(CSteamID) */
        {"steam_api.dll", "__sf_24", steam_ret0,                 1}, /* ActivateGameOverlay */
        {"steam_api.dll", "__sf_25", steam_ret0,                 3}, /* ActivateGameOverlayToUser */
        {"steam_api.dll", "__sf_26", steam_ret0,                 2}, /* ActivateGameOverlayToWebPage */
        {"steam_api.dll", "__sf_27", steam_ret0,                 2}, /* ActivateGameOverlayToStore */
        {"steam_api.dll", "__sf_28", steam_ret0,                 1}, /* ActivateGameOverlay / SetPlayedWith */
        {"steam_api.dll", "__sf_29", steam_ret0,                 2}, /* ActivateGameOverlayInviteDialog */
        {"steam_api.dll", "__sf_30", steam_ret0,                 2}, /* GetSmallFriendAvatar */
        {"steam_api.dll", "__sf_31", steam_ret0,                 2}, /* GetMediumFriendAvatar */
        {"steam_api.dll", "__sf_32", steam_ret0,                 2}, /* GetLargeFriendAvatar */
        {"steam_api.dll", "__sf_33", steam_ret0,                 2},
        {"steam_api.dll", "__sf_34", steam_ret0,                 2},
        {"steam_api.dll", "__sf_35", steam_ret0,                 2},
        {"steam_api.dll", "__sf_42", steam_ret0,                 2}, /* SetRichPresence */
        {"steam_api.dll", "__sf_43", steam_ret0,                 0}, /* ClearRichPresence */
    };
    steam_iface_friends = make_steam_vtbl("__sf_", 64, friends_defs, sizeof(friends_defs) / sizeof(*friends_defs));

    static const HleDef net_defs[] = {
        {"steam_api.dll", "__sn_0", steam_ret0,         6}, /* SendP2PPacket */
        {"steam_api.dll", "__sn_1", steam_net_is_avail, 2}, /* IsP2PPacketAvailable */
        {"steam_api.dll", "__sn_2", steam_ret0,         5}, /* ReadP2PPacket */
        {"steam_api.dll", "__sn_3", steam_ret0,         2}, /* AcceptP2PSessionWithUser */
        {"steam_api.dll", "__sn_4", steam_ret0,         2}, /* CloseP2PSessionWithUser */
        {"steam_api.dll", "__sn_5", steam_ret0,         3}, /* CloseP2PChannelWithUser */
        {"steam_api.dll", "__sn_6", steam_ret0,         3}, /* GetP2PSessionState */
        {"steam_api.dll", "__sn_7", steam_ret0,         1}, /* AllowP2PPacketRelay */
    };
    steam_iface_networking = make_steam_vtbl("__sn_", 32, net_defs, sizeof(net_defs) / sizeof(*net_defs));

    static const HleDef apps_defs[] = {
        {"steam_api.dll", "__sa_0", steam_ret1, 0},         /* BIsSubscribed */
        {"steam_api.dll", "__sa_1", steam_ret0, 0},         /* BIsLowViolence */
        {"steam_api.dll", "__sa_2", steam_ret0, 0},         /* BIsCybercafe */
        {"steam_api.dll", "__sa_3", steam_ret0, 0},         /* BIsVACBanned */
        {"steam_api.dll", "__sa_4", steam_apps_english, 0}, /* GetCurrentGameLanguage */
        {"steam_api.dll", "__sa_5", steam_apps_english, 0}, /* GetAvailableGameLanguages */
        {"steam_api.dll", "__sa_6", steam_ret1, 1},         /* BIsSubscribedApp */
        {"steam_api.dll", "__sa_7", steam_ret0, 1},         /* BIsDlcInstalled */
        {"steam_api.dll", "__sa_8", steam_ret0, 1},         /* GetEarliestPurchaseUnixTime */
        {"steam_api.dll", "__sa_10", steam_ret0, 0},        /* GetDLCCount */
        {"steam_api.dll", "__sa_11", steam_ret0, 5},        /* BGetDLCDataByIndex */
        {"steam_api.dll", "__sa_19", steam_ret0, 3},        /* GetAppInstallDir */
    };
    steam_iface_apps = make_steam_vtbl("__sa_", 64, apps_defs, sizeof(apps_defs) / sizeof(*apps_defs));

    static const HleDef ctrl_defs[] = {
        {"steam_api.dll", "__sctrl_0",  steam_ret0,             0}, /* Init */
        {"steam_api.dll", "__sctrl_1",  steam_ret0,             0}, /* Shutdown */
        {"steam_api.dll", "__sctrl_2",  steam_ret0,             0}, /* RunFrame */
        {"steam_api.dll", "__sctrl_3",  steam_ret0,             1}, /* GetConnectedControllers */
        {"steam_api.dll", "__sctrl_4",  steam_ret64_0,          1}, /* GetActionSetHandle */
        {"steam_api.dll", "__sctrl_5",  steam_ret0,             4}, /* ActivateActionSet */
        {"steam_api.dll", "__sctrl_6",  steam_ret64_0,          2}, /* GetCurrentActionSet */
        {"steam_api.dll", "__sctrl_7",  steam_ret0,             4}, /* ActivateActionSetLayer */
        {"steam_api.dll", "__sctrl_8",  steam_ret0,             4}, /* DeactivateActionSetLayer */
        {"steam_api.dll", "__sctrl_9",  steam_ret0,             2}, /* DeactivateAllActionSetLayers */
        {"steam_api.dll", "__sctrl_10", steam_ret0,             3}, /* GetActiveActionSetLayers */
        {"steam_api.dll", "__sctrl_11", steam_ret64_0,          1}, /* GetDigitalActionHandle */
        {"steam_api.dll", "__sctrl_12", steam_ret0,             4}, /* GetDigitalActionData */
        {"steam_api.dll", "__sctrl_13", steam_ret0,             7}, /* GetDigitalActionOrigins */
        {"steam_api.dll", "__sctrl_14", steam_ret64_0,          1}, /* GetAnalogActionHandle */
        {"steam_api.dll", "__sctrl_15", steam_ctrl_analog_data, 5}, /* GetAnalogActionData */
        {"steam_api.dll", "__sctrl_16", steam_ret0,             7}, /* GetAnalogActionOrigins */
        {"steam_api.dll", "__sctrl_17", steam_ret0,             1},
        {"steam_api.dll", "__sctrl_18", steam_ret0,             1},
        {"steam_api.dll", "__sctrl_19", steam_ret0,             4},
        {"steam_api.dll", "__sctrl_25", steam_ret0,             2},
        {"steam_api.dll", "__sctrl_26", steam_ret0,             2},
        {"steam_api.dll", "__sctrl_27", steam_ret0,             1},
        {"steam_api.dll", "__sctrl_28", steam_ret0,             2},
    };
    steam_iface_controller = make_steam_vtbl("__sctrl_", 64, ctrl_defs, sizeof(ctrl_defs) / sizeof(*ctrl_defs));

    static const HleDef userstats_defs[] = {
        {"steam_api.dll", "__sus_0",  steam_ret1,            0}, /* RequestCurrentStats */
        {"steam_api.dll", "__sus_1",  steam_us_get_stat,     2}, /* GetStat(int32*) */
        {"steam_api.dll", "__sus_2",  steam_us_get_stat,     2}, /* GetStat(float*) */
        {"steam_api.dll", "__sus_3",  steam_ret0,            2}, /* SetStat(int32) */
        {"steam_api.dll", "__sus_4",  steam_ret0,            2}, /* SetStat(float) */
        {"steam_api.dll", "__sus_5",  steam_ret0,            4}, /* UpdateAvgRateStat */
        {"steam_api.dll", "__sus_6",  steam_us_get_ach,      2}, /* GetAchievement */
        {"steam_api.dll", "__sus_7",  steam_ret1,            1}, /* SetAchievement */
        {"steam_api.dll", "__sus_8",  steam_ret1,            1}, /* ClearAchievement */
        {"steam_api.dll", "__sus_9",  steam_us_get_ach_time, 3}, /* GetAchievementAndUnlockTime */
        {"steam_api.dll", "__sus_10", steam_ret1,            0}, /* StoreStats */
        {"steam_api.dll", "__sus_11", steam_ret0,            1}, /* GetAchievementIcon */
        {"steam_api.dll", "__sus_12", steam_ret_empty_cstr,  2}, /* GetAchievementDisplayAttribute */
        {"steam_api.dll", "__sus_13", steam_ret0,            3}, /* IndicateAchievementProgress */
        {"steam_api.dll", "__sus_14", steam_ret0,            0}, /* GetNumAchievements */
        {"steam_api.dll", "__sus_15", steam_ret_empty_cstr,  1}, /* GetAchievementName */
        {"steam_api.dll", "__sus_16", steam_ret64_0,         2}, /* RequestUserStats */
        {"steam_api.dll", "__sus_21", steam_ret0,            1}, /* ResetAllStats */
    };
    steam_iface_userstats = make_steam_vtbl("__sus_", 64, userstats_defs, sizeof(userstats_defs) / sizeof(*userstats_defs));

    static const HleDef rs_defs[] = {
        {"steam_api.dll", "__srs_0",  steam_rs_file_write,  3}, /* FileWrite */
        {"steam_api.dll", "__srs_1",  steam_ret0,           3}, /* FileRead */
        {"steam_api.dll", "__srs_2",  steam_ret64_0,        3}, /* FileWriteAsync */
        {"steam_api.dll", "__srs_3",  steam_ret64_0,        3}, /* FileReadAsync */
        {"steam_api.dll", "__srs_4",  steam_ret0,           4}, /* FileReadAsyncComplete */
        {"steam_api.dll", "__srs_5",  steam_ret0,           1}, /* FileForget */
        {"steam_api.dll", "__srs_6",  steam_ret0,           1}, /* FileDelete */
        {"steam_api.dll", "__srs_7",  steam_ret64_0,        1}, /* FileShare */
        {"steam_api.dll", "__srs_8",  steam_ret0,           2}, /* SetSyncPlatforms */
        {"steam_api.dll", "__srs_9",  steam_ret64_0,        1}, /* FileWriteStreamOpen */
        {"steam_api.dll", "__srs_10", steam_ret0,           4}, /* FileWriteStreamWriteChunk */
        {"steam_api.dll", "__srs_11", steam_ret0,           2}, /* FileWriteStreamClose */
        {"steam_api.dll", "__srs_12", steam_ret0,           2}, /* FileWriteStreamCancel */
        {"steam_api.dll", "__srs_13", steam_ret0,           1}, /* FileExists */
        {"steam_api.dll", "__srs_14", steam_ret0,           1}, /* FilePersisted */
        {"steam_api.dll", "__srs_15", steam_ret0,           1}, /* GetFileSize */
        {"steam_api.dll", "__srs_16", steam_ret64_0,        1}, /* GetFileTimestamp */
        {"steam_api.dll", "__srs_17", steam_ret0,           1}, /* GetSyncPlatforms */
        {"steam_api.dll", "__srs_18", steam_ret0,           0}, /* GetFileCount */
        {"steam_api.dll", "__srs_19", steam_ret_empty_cstr, 2}, /* GetFileNameAndSize */
        {"steam_api.dll", "__srs_20", steam_rs_get_quota,   2}, /* GetQuota */
        {"steam_api.dll", "__srs_21", steam_ret0,           0}, /* IsCloudEnabledForAccount */
        {"steam_api.dll", "__srs_22", steam_ret0,           0}, /* IsCloudEnabledForApp */
        {"steam_api.dll", "__srs_23", steam_ret0,           1}, /* SetCloudEnabledForApp */
    };
    steam_iface_remotestorage = make_steam_vtbl("__srs_", 64, rs_defs, sizeof(rs_defs) / sizeof(*rs_defs));

    static const HleDef guser_defs[] = {
        {"galaxy.dll", "__guser_2",  steam_user_get_steamid, 1}, /* GetGalaxyID */
        {"galaxy.dll", "__guser_6",  steam_ret0,             2},
        {"galaxy.dll", "__guser_21", steam_ret0,             0}, /* IsLoggedOn */
    };
    galaxy_iface_user = make_steam_vtbl("__guser_", 32, guser_defs, sizeof(guser_defs) / sizeof(*guser_defs));

    static const HleDef glr_defs[] = {
        {"galaxy.dll", "__glr_1", steam_ret0, 2}, /* Register */
        {"galaxy.dll", "__glr_2", steam_ret0, 2}, /* Unregister */
    };
    galaxy_iface_listener = make_steam_vtbl("__glr_", 16, glr_defs, sizeof(glr_defs) / sizeof(*glr_defs));

    static const HleDef gfr_defs[] = {
        {"galaxy.dll", "__gfr_16", steam_ret0, 1},
        {"galaxy.dll", "__gfr_18", steam_ret0, 0},
    };
    galaxy_iface_friends = make_steam_vtbl("__gfr_", 32, gfr_defs, sizeof(gfr_defs) / sizeof(*gfr_defs));

    static const HleDef gst_defs[] = {
        {"galaxy.dll", "__gst_1",  steam_ret0, 3},
        {"galaxy.dll", "__gst_8",  steam_ret0, 1},
        {"galaxy.dll", "__gst_10", steam_ret0, 1},
        {"galaxy.dll", "__gst_11", steam_ret0, 1},
    };
    galaxy_iface_stats = make_steam_vtbl("__gst_", 32, gst_defs, sizeof(gst_defs) / sizeof(*gst_defs));

    static const HleDef gmm_defs[] = {
        {"galaxy.dll", "__gmm_1",  steam_ret0, 6}, /* CreateLobby */
        {"galaxy.dll", "__gmm_2",  steam_ret0, 2}, /* RequestLobbyList */
        {"galaxy.dll", "__gmm_4",  steam_ret0, 3}, /* AddRequestLobbyListStringFilter */
        {"galaxy.dll", "__gmm_7",  steam_ret0, 2},
        {"galaxy.dll", "__gmm_8",  steam_ret0, 3}, /* JoinLobby(GalaxyID, listener) */
        {"galaxy.dll", "__gmm_9",  steam_ret0, 3}, /* LeaveLobby */
        {"galaxy.dll", "__gmm_21", steam_ret0, 5}, /* SetLobbyData(GalaxyID, key, val, listener) */
    };
    galaxy_iface_matchmaking = make_steam_vtbl("__gmm_", 32, gmm_defs, sizeof(gmm_defs) / sizeof(*gmm_defs));

    static const HleDef gnet_defs[] = {
        {"galaxy.dll", "__gnet_1", steam_ret0, 6}, /* SendP2PPacket */
        {"galaxy.dll", "__gnet_3", steam_ret0, 2}, /* IsP2PPacketAvailable */
        {"galaxy.dll", "__gnet_4", steam_ret0, 5}, /* ReadP2PPacket */
    };
    galaxy_iface_networking = make_steam_vtbl("__gnet_", 16, gnet_defs, sizeof(gnet_defs) / sizeof(*gnet_defs));
}

static void galaxy_user(X86Ctx *ctx)         { (void)ctx; init_steam_ifaces(); RET(galaxy_iface_user); }
static void galaxy_friends(X86Ctx *ctx)      { (void)ctx; init_steam_ifaces(); RET(galaxy_iface_friends); }
static void galaxy_stats(X86Ctx *ctx)        { (void)ctx; init_steam_ifaces(); RET(galaxy_iface_stats); }
static void galaxy_matchmaking(X86Ctx *ctx)  { (void)ctx; init_steam_ifaces(); RET(galaxy_iface_matchmaking); }
static void galaxy_networking(X86Ctx *ctx)   { (void)ctx; init_steam_ifaces(); RET(galaxy_iface_networking); }
static void galaxy_listener(X86Ctx *ctx)     { (void)ctx; init_steam_ifaces(); RET(galaxy_iface_listener); }

static uint32_t pick_steam_iface(const char *ver)
{
    init_steam_ifaces();
    if (!ver) return steam_iface_generic;
    rt_log("steam_api: resolve interface \"%s\"", ver);
    if (strstr(ver, "SteamUtils")) return steam_iface_utils;
    if (strstr(ver, "SteamClient")) return steam_iface_client;
    if (strstr(ver, "SteamMatchMakingServers")) return steam_iface_mm_servers;
    if (strstr(ver, "STEAMUSERSTATS_INTERFACE_VERSION") || strstr(ver, "SteamUserStats")) return steam_iface_userstats;
    if (strstr(ver, "STEAMREMOTESTORAGE_INTERFACE_VERSION") || strstr(ver, "SteamRemoteStorage")) return steam_iface_remotestorage;
    if (strstr(ver, "SteamUser0")) return steam_iface_user;
    if (strstr(ver, "SteamFriends")) return steam_iface_friends;
    if (strstr(ver, "SteamNetworking")) return steam_iface_networking;
    if (strstr(ver, "SteamController")) return steam_iface_controller;
    if (strstr(ver, "STEAMAPPS_INTERFACE_VERSION") || strstr(ver, "SteamApps")) return steam_iface_apps;
    return steam_iface_generic;
}

static void steam_init(X86Ctx *ctx)
{
    (void)ctx;
    rt_log("steam_api: SteamInternal_SteamAPI_Init -> 0 (OK)");
    RET(0);
}
static void steam_create_iface(X86Ctx *ctx) { RET(pick_steam_iface(rt_str(A(0)))); }
static void steam_find_user_iface(X86Ctx *ctx) { RET(pick_steam_iface(rt_str(A(1)))); }
static void steam_ctx_init(X86Ctx *ctx)
{
    uint32_t c = A(0);
    if (!c) { RET(0); return; }
    uint32_t init_fn = ld32(c + 0);
    if (ld32(c + 4) == 0 && init_fn) {
        st32(c + 4, 1);
        uint32_t out_ptr = c + 8;
        X86Ctx saved = *ctx;
        rt_call(ctx, init_fn, 1, &out_ptr);
        *ctx = saved;
    }
    RET(c + 8);
}
static void sr_ctor(X86Ctx *ctx) { RET(ctx->ecx); }
static void sr_noop(X86Ctx *ctx) { (void)ctx; }
static void sr_send(X86Ctx *ctx) { (void)ctx; RET(1); }

/* ---- Audio / Image / Vorbis / ZlibWAPI ---- */
#include "ogd_freeimage.inc"
static void ov_ret0(X86Ctx *ctx) { (void)ctx; RET(0); }
static void ov_ret_m1(X86Ctx *ctx) { (void)ctx; RET((uint32_t)-1); }
static void z_adler32(X86Ctx *ctx)
{
    uLong a = adler32(A(0), A(1) ? (const Bytef *)rt_ptr(A(1)) : NULL, A(2));
    RET((uint32_t)a);
}
static void z_uncompress(X86Ctx *ctx)
{
    uint32_t dst = A(0), dlen_p = A(1), src = A(2), slen = A(3);
    if (!dst || !dlen_p || !src) { RET((uint32_t)-2); return; }
    uLongf dlen = ld32(dlen_p);
    int rc = uncompress(rt_ptr(dst), &dlen, rt_ptr(src), slen);
    st32(dlen_p, (uint32_t)dlen);
    RET((uint32_t)rc);
}
static void z_compress2(X86Ctx *ctx)
{
    uint32_t dst = A(0), dlen_p = A(1), src = A(2), slen = A(3);
    int level = (int)A(4);
    if (!dst || !dlen_p || !src) { RET((uint32_t)-2); return; }
    uLongf dlen = ld32(dlen_p);
    int rc = compress2(rt_ptr(dst), &dlen, rt_ptr(src), slen, level);
    st32(dlen_p, (uint32_t)dlen);
    RET((uint32_t)rc);
}

#ifndef OGD_USE_VULKAN_BACKEND
/* ---- Full DXGI / D3D11 / D3DCompiler COM vtables (aligned with d3d11_smoke_test) ---- */
typedef struct {
    int slot;
    const char *name;
    void (*fn)(X86Ctx *);
    uint8_t nargs;
} DxSlotDef;

enum {
    DX_TAG_FACTORY = 1,
    DX_TAG_ADAPTER,
    DX_TAG_OUTPUT,
    DX_TAG_DXGIDEV,
    DX_TAG_SWAPCHAIN,
    DX_TAG_DEVICE,
    DX_TAG_CTX,
    DX_TAG_RES,
    DX_TAG_BLOB,
    DX_TAG_SREF,
    DX_TAG_CBREF,
    DX_TAG_GENERIC,
};

static uint32_t vt_dx_factory, vt_dx_adapter, vt_dx_output, vt_dx_dxgidev;
static uint32_t vt_dx_swapchain, vt_dx_dev, vt_dx_ctx, vt_dx_res;
static uint32_t vt_dx_blob, vt_dx_sref, vt_dx_cbref, vt_dx_generic;

static uint32_t make_dx_obj(uint32_t vtbl, uint32_t tag, uint32_t extra0, uint32_t extra1)
{
    uint32_t obj = rt_heap_alloc(20, 1);
    st32(obj + 0, vtbl);
    st32(obj + 4, 1);
    st32(obj + 8, tag);
    st32(obj + 12, extra0);
    st32(obj + 16, extra1);
    return obj;
}

static void dx_com_unimpl(X86Ctx *ctx) { (void)ctx; RET(0); }

static void dx_com_addref(X86Ctx *ctx)
{
    uint32_t obj = A(0);
    uint32_t rc = obj ? ld32(obj + 4) + 1 : 1;
    if (obj) st32(obj + 4, rc);
    RET(rc);
}

static void dx_com_release(X86Ctx *ctx)
{
    uint32_t obj = A(0);
    uint32_t rc = (obj && ld32(obj + 4) > 0) ? ld32(obj + 4) - 1 : 0;
    if (obj) st32(obj + 4, rc);
    RET(rc);
}

static void dx_com_qi(X86Ctx *ctx)
{
    uint32_t obj = A(0), riid = A(1), ppv = A(2);
    if (!ppv) { RET(0x80004003u); return; } /* E_POINTER */
    uint32_t d1 = riid ? ld32(riid) : 0;
    uint32_t ret_obj = obj;
    if (d1 == 0x54ec77fau || d1 == 0x77db970fu) { /* IDXGIDevice / IDXGIDevice1 */
        ret_obj = make_dx_obj(vt_dx_dxgidev, DX_TAG_DXGIDEV, obj, 0);
    } else if (d1 == 0x7b7166ecu || d1 == 0x770aae78u) { /* IDXGIFactory / 1 */
        ret_obj = make_dx_obj(vt_dx_factory, DX_TAG_FACTORY, obj, 0);
    } else if (d1 == 0x2411e7e1u || d1 == 0x29038f61u) { /* IDXGIAdapter / 1 */
        ret_obj = make_dx_obj(vt_dx_adapter, DX_TAG_ADAPTER, obj, 0);
    } else if (obj) {
        st32(obj + 4, ld32(obj + 4) + 1);
    }
    st32(ppv, ret_obj);
    RET(0);
}

static void dx_get_parent(X86Ctx *ctx)
{
    uint32_t obj = A(0), ppParent = A(2);
    if (!ppParent) { RET(0x80004003u); return; }
    uint32_t tag = obj ? ld32(obj + 8) : 0;
    if (tag == DX_TAG_OUTPUT || tag == DX_TAG_DXGIDEV) {
        st32(ppParent, make_dx_obj(vt_dx_adapter, DX_TAG_ADAPTER, 0, 0));
    } else {
        st32(ppParent, make_dx_obj(vt_dx_factory, DX_TAG_FACTORY, 0, 0));
    }
    RET(0);
}

static void dx_factory_enum_adapters(X86Ctx *ctx)
{
    uint32_t idx = A(1), pp = A(2);
    if (idx == 0) {
        if (pp) st32(pp, make_dx_obj(vt_dx_adapter, DX_TAG_ADAPTER, A(0), 0));
        RET(0);
    } else {
        if (pp) st32(pp, 0);
        RET(0x887A0002u); /* DXGI_ERROR_NOT_FOUND */
    }
}

static void dx_factory_make_window_assoc(X86Ctx *ctx) { (void)ctx; RET(0); }
static void dx_factory_get_window_assoc(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), 0);
    RET(0);
}

static void dx_factory_create_swapchain(X86Ctx *ctx)
{
    uint32_t pDesc = A(2), ppSC = A(3);
    uint32_t desc_copy = rt_heap_alloc(60, 1);
    if (pDesc) {
        memcpy(rt_ptr(desc_copy), rt_ptr(pDesc), 60);
    } else {
        st32(desc_copy + 0, 1024);
        st32(desc_copy + 4, 768);
        st32(desc_copy + 16, 28);
    }
    if (ppSC) st32(ppSC, make_dx_obj(vt_dx_swapchain, DX_TAG_SWAPCHAIN, desc_copy, 0));
    RET(0);
}

static void dx_adapter_enum_outputs(X86Ctx *ctx)
{
    uint32_t idx = A(1), pp = A(2);
    if (idx == 0) {
        if (pp) st32(pp, make_dx_obj(vt_dx_output, DX_TAG_OUTPUT, A(0), 0));
        RET(0);
    } else {
        if (pp) st32(pp, 0);
        RET(0x887A0002u);
    }
}

static void dx_fill_adapter_desc(uint32_t pDesc, size_t sz)
{
    if (!pDesc) return;
    uint8_t *d = rt_ptr(pDesc);
    memset(d, 0, sz);
    const char *name = "Open Grim Dawn Vulkan Adapter";
    for (int i = 0; name[i] && i < 127; i++) {
        d[i * 2] = (uint8_t)name[i];
        d[i * 2 + 1] = 0;
    }
    st32(pDesc + 256, 0x5143u);      /* VendorId */
    st32(pDesc + 260, 1u);           /* DeviceId */
    st32(pDesc + 272, 0x80000000u);  /* DedicatedVideoMemory = 2GB */
    st32(pDesc + 280, 0x40000000u);  /* SharedSystemMemory = 1GB */
}

static void dx_adapter_get_desc(X86Ctx *ctx)  { dx_fill_adapter_desc(A(1), 292); RET(0); }
static void dx_adapter_get_desc1(X86Ctx *ctx) { dx_fill_adapter_desc(A(1), 296); RET(0); }

static void dx_output_get_desc(X86Ctx *ctx)
{
    uint32_t pDesc = A(1);
    if (pDesc) {
        uint8_t *d = rt_ptr(pDesc);
        memset(d, 0, 92);
        const char *dn = "\\\\.\\DISPLAY1";
        for (int i = 0; dn[i] && i < 31; i++) {
            d[i * 2] = (uint8_t)dn[i];
            d[i * 2 + 1] = 0;
        }
        st32(pDesc + 72, 1280);
        st32(pDesc + 76, 720);
        st32(pDesc + 80, 1); /* AttachedToDesktop */
        st32(pDesc + 84, 1); /* Rotation = IDENTITY */
        st32(pDesc + 88, 0x10001u);
    }
    RET(0);
}

static void dx_output_get_display_mode_list(X86Ctx *ctx)
{
    uint32_t fmt = A(1), pNum = A(3), pDesc = A(4);
    if (!pNum) { RET(0x80070057u); return; }
    if (!pDesc) {
        st32(pNum, 1);
        RET(0);
        return;
    }
    uint32_t cap = ld32(pNum);
    if (cap >= 1) {
        memset(rt_ptr(pDesc), 0, 28);
        st32(pDesc + 0, 1280);
        st32(pDesc + 4, 720);
        st32(pDesc + 8, 60);
        st32(pDesc + 12, 1);
        st32(pDesc + 16, fmt ? fmt : 87u);
    }
    st32(pNum, cap >= 1 ? 1u : 0u);
    RET(0);
}

static void dx_dxgidev_get_adapter(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), make_dx_obj(vt_dx_adapter, DX_TAG_ADAPTER, 0, 0));
    RET(0);
}

static void dx_sc_present(X86Ctx *ctx) { (void)ctx; RET(0); }
static void dx_sc_get_buffer(X86Ctx *ctx)
{
    uint32_t obj = A(0), ppSurf = A(3);
    uint32_t sc_desc = obj ? ld32(obj + 12) : 0;
    uint32_t tex_desc = rt_heap_alloc(44, 1);
    st32(tex_desc + 0, sc_desc ? ld32(sc_desc + 0) : 1024u);
    st32(tex_desc + 4, sc_desc ? ld32(sc_desc + 4) : 768u);
    st32(tex_desc + 8, 1);
    st32(tex_desc + 12, 1);
    st32(tex_desc + 16, sc_desc ? ld32(sc_desc + 16) : 28u);
    st32(tex_desc + 20, 1);
    st32(tex_desc + 32, 0x20u); /* D3D11_BIND_RENDER_TARGET */
    if (ppSurf) st32(ppSurf, make_dx_obj(vt_dx_res, DX_TAG_RES, tex_desc, 0));
    RET(0);
}
static void dx_sc_set_fullscreen(X86Ctx *ctx) { (void)ctx; RET(0); }
static void dx_sc_get_desc(X86Ctx *ctx)
{
    uint32_t obj = A(0), pDesc = A(1);
    uint32_t sc_desc = obj ? ld32(obj + 12) : 0;
    if (pDesc) {
        if (sc_desc) memcpy(rt_ptr(pDesc), rt_ptr(sc_desc), 60);
        else memset(rt_ptr(pDesc), 0, 60);
    }
    RET(0);
}
static void dx_sc_resize_buffers(X86Ctx *ctx)
{
    uint32_t obj = A(0), w = A(2), h = A(3), fmt = A(4);
    uint32_t sc_desc = obj ? ld32(obj + 12) : 0;
    if (sc_desc) {
        if (w) st32(sc_desc + 0, w);
        if (h) st32(sc_desc + 4, h);
        if (fmt) st32(sc_desc + 16, fmt);
    }
    RET(0);
}
static void dx_sc_get_containing_output(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), make_dx_obj(vt_dx_output, DX_TAG_OUTPUT, 0, 0));
    RET(0);
}

static void dx_dev_create_buffer(X86Ctx *ctx)
{
    uint32_t pDesc = A(1), ppBuf = A(3);
    uint32_t dc = rt_heap_alloc(44, 1);
    if (pDesc) memcpy(rt_ptr(dc), rt_ptr(pDesc), 24);
    if (ppBuf) st32(ppBuf, make_dx_obj(vt_dx_res, DX_TAG_RES, dc, 0));
    RET(0);
}
static void dx_dev_create_tex2d(X86Ctx *ctx)
{
    uint32_t pDesc = A(1), ppTex = A(3);
    uint32_t dc = rt_heap_alloc(44, 1);
    if (pDesc) memcpy(rt_ptr(dc), rt_ptr(pDesc), 44);
    if (ppTex) st32(ppTex, make_dx_obj(vt_dx_res, DX_TAG_RES, dc, 0));
    RET(0);
}
static void dx_dev_create_obj3(X86Ctx *ctx)
{
    if (A(3)) st32(A(3), make_dx_obj(vt_dx_generic, DX_TAG_GENERIC, 0, 0));
    RET(0);
}
static void dx_dev_create_obj5(X86Ctx *ctx)
{
    if (A(5)) st32(A(5), make_dx_obj(vt_dx_generic, DX_TAG_GENERIC, 0, 0));
    RET(0);
}
static void dx_dev_create_obj4(X86Ctx *ctx)
{
    if (A(4)) st32(A(4), make_dx_obj(vt_dx_generic, DX_TAG_GENERIC, 0, 0));
    RET(0);
}
static void dx_dev_create_obj2(X86Ctx *ctx)
{
    if (A(2)) st32(A(2), make_dx_obj(vt_dx_generic, DX_TAG_GENERIC, 0, 0));
    RET(0);
}
static void dx_dev_check_fmt(X86Ctx *ctx) { if (A(2)) st32(A(2), 0xFFFFFFFFu); RET(0); }
static void dx_dev_check_msaa(X86Ctx *ctx) { if (A(3)) st32(A(3), 1u); RET(0); }
static void dx_dev_get_priv(X86Ctx *ctx) { (void)ctx; RET(0x887A0002u); }
static void dx_dev_set_priv(X86Ctx *ctx) { (void)ctx; RET(0); }
static void dx_dev_get_fl(X86Ctx *ctx) { (void)ctx; RET(0xB000u); }
static void dx_dev_get_ctx(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), make_dx_obj(vt_dx_ctx, DX_TAG_CTX, A(0), 0));
    RET(0);
}

static uint32_t dx_map_scratch;
static void dx_ctx_noop(X86Ctx *ctx) { (void)ctx; RET(0); }
static void dx_ctx_map(X86Ctx *ctx)
{
    uint32_t pMapped = A(5);
    if (!dx_map_scratch) dx_map_scratch = rt_heap_alloc(1048576, 1);
    if (pMapped) {
        st32(pMapped + 0, dx_map_scratch);
        st32(pMapped + 4, 4096u);
        st32(pMapped + 8, 65536u);
    }
    RET(0);
}

static void dx_res_get_type(X86Ctx *ctx) { if (A(1)) st32(A(1), 3u); RET(0); } /* D3D11_RESOURCE_DIMENSION_TEXTURE2D */
static void dx_res_get_desc(X86Ctx *ctx)
{
    uint32_t obj = A(0), pDesc = A(1);
    uint32_t dc = obj ? ld32(obj + 12) : 0;
    if (pDesc) {
        if (dc) {
            memcpy(rt_ptr(pDesc), rt_ptr(dc), 44);
        } else {
            memset(rt_ptr(pDesc), 0, 44);
            st32(pDesc + 0, 1024u);
            st32(pDesc + 4, 768u);
            st32(pDesc + 8, 1u);
            st32(pDesc + 12, 1u);
            st32(pDesc + 16, 28u);
            st32(pDesc + 20, 1u);
        }
    }
    RET(0);
}

static void dx_blob_get_ptr(X86Ctx *ctx)  { RET(A(0) ? ld32(A(0) + 12) : 0); }
static void dx_blob_get_size(X86Ctx *ctx) { RET(A(0) ? ld32(A(0) + 16) : 0); }

static void dx_sref_get_desc(X86Ctx *ctx)
{
    if (A(1)) memset(rt_ptr(A(1)), 0, 152);
    RET(0);
}
static void dx_sref_get_cb_idx(X86Ctx *ctx)
{
    (void)ctx;
    RET(make_dx_obj(vt_dx_cbref, DX_TAG_CBREF, 0, 0));
}
static void dx_sref_fail(X86Ctx *ctx) { (void)ctx; RET(0x80004005u); }
static void dx_cbref_get_desc(X86Ctx *ctx)
{
    if (A(1)) memset(rt_ptr(A(1)), 0, 16);
    RET(0x80004005u);
}

static uint32_t build_com_vtable(const char *tag, const DxSlotDef *slots, size_t nslots, int total_slots)
{
    static int init_unimpl;
    static uint32_t unimpl_thunk;
    if (!init_unimpl) {
        static const HleDef d = {"ogd-win32-com", "__dx_unimpl", dx_com_unimpl, 1};
        rt_hle_register(&d, 1);
        unimpl_thunk = rt_hle_thunk("ogd-win32-com", "__dx_unimpl");
        init_unimpl = 1;
    }
    size_t n = nslots;
    HleDef *defs = (HleDef *)calloc(n, sizeof(*defs));
    if (!defs) return 0;
    for (size_t i = 0; i < n; i++) {
        defs[i].dll = "ogd-win32-com";
        defs[i].name = slots[i].name;
        defs[i].fn = slots[i].fn;
        defs[i].nargs = slots[i].nargs;
    }
    rt_hle_register(defs, n);
    (void)tag;
    uint32_t vtbl = rt_heap_alloc((uint32_t)(total_slots * 4), 1);
    for (int s = 0; s < total_slots; s++) st32(vtbl + (uint32_t)(s * 4), unimpl_thunk);
    for (size_t i = 0; i < n; i++) {
        uint32_t th = rt_hle_thunk("ogd-win32-com", slots[i].name);
        if (th && slots[i].slot >= 0 && slots[i].slot < total_slots)
            st32(vtbl + (uint32_t)(slots[i].slot * 4), th);
    }
    return vtbl;
}

static void init_dx_com_vtables(void)
{
    if (vt_dx_factory) return;

    static const DxSlotDef factory_slots[] = {
        {0,  "dx_fac_qi",       dx_com_qi,                    3},
        {1,  "dx_fac_addref",   dx_com_addref,                1},
        {2,  "dx_fac_rel",      dx_com_release,               1},
        {6,  "dx_fac_parent",   dx_get_parent,                3},
        {7,  "dx_fac_enum",     dx_factory_enum_adapters,     3},
        {8,  "dx_fac_mwa",      dx_factory_make_window_assoc, 3},
        {9,  "dx_fac_gwa",      dx_factory_get_window_assoc,  2},
        {10, "dx_fac_csc",      dx_factory_create_swapchain,  4},
        {12, "dx_fac_enum1",    dx_factory_enum_adapters,     3},
    };
    static const DxSlotDef adapter_slots[] = {
        {0,  "dx_adp_qi",       dx_com_qi,                    3},
        {1,  "dx_adp_addref",   dx_com_addref,                1},
        {2,  "dx_adp_rel",      dx_com_release,               1},
        {6,  "dx_adp_parent",   dx_get_parent,                3},
        {7,  "dx_adp_enum",     dx_adapter_enum_outputs,      3},
        {8,  "dx_adp_desc",     dx_adapter_get_desc,          2},
        {10, "dx_adp_desc1",    dx_adapter_get_desc1,         2},
    };
    static const DxSlotDef output_slots[] = {
        {0,  "dx_out_qi",       dx_com_qi,                    3},
        {1,  "dx_out_addref",   dx_com_addref,                1},
        {2,  "dx_out_rel",      dx_com_release,               1},
        {6,  "dx_out_parent",   dx_get_parent,                3},
        {7,  "dx_out_desc",     dx_output_get_desc,           2},
        {8,  "dx_out_modes",    dx_output_get_display_mode_list, 5},
        {9,  "dx_out_closest",  dx_com_unimpl,                4},
        {10, "dx_out_vblank",   dx_com_unimpl,                1},
        {11, "dx_out_takeown",  dx_com_unimpl,                3},
        {12, "dx_out_relown",   dx_com_unimpl,                1},
        {13, "dx_out_gamcap",   dx_com_unimpl,                2},
        {14, "dx_out_setgam",   dx_com_unimpl,                2},
        {15, "dx_out_getgam",   dx_com_unimpl,                2},
        {16, "dx_out_setdisp",  dx_com_unimpl,                2},
        {17, "dx_out_getdisp",  dx_com_unimpl,                2},
    };
    static const DxSlotDef dxgidev_slots[] = {
        {0,  "dx_dgd_qi",       dx_com_qi,                    3},
        {1,  "dx_dgd_addref",   dx_com_addref,                1},
        {2,  "dx_dgd_rel",      dx_com_release,               1},
        {6,  "dx_dgd_parent",   dx_get_parent,                3},
        {7,  "dx_dgd_adp",      dx_dxgidev_get_adapter,       2},
    };
    static const DxSlotDef swapchain_slots[] = {
        {0,  "dx_sc_qi",        dx_com_qi,                    3},
        {1,  "dx_sc_addref",    dx_com_addref,                1},
        {2,  "dx_sc_rel",       dx_com_release,               1},
        {6,  "dx_sc_parent",    dx_get_parent,                3},
        {8,  "dx_sc_pres",      dx_sc_present,                3},
        {9,  "dx_sc_getbuf",    dx_sc_get_buffer,             4},
        {10, "dx_sc_setfs",     dx_sc_set_fullscreen,         3},
        {12, "dx_sc_desc",      dx_sc_get_desc,               2},
        {13, "dx_sc_resize",    dx_sc_resize_buffers,         6},
        {15, "dx_sc_output",    dx_sc_get_containing_output,  2},
    };
    static const DxSlotDef dev_slots[] = {
        {0,  "dx_dev_qi",       dx_com_qi,                    3},
        {1,  "dx_dev_addref",   dx_com_addref,                1},
        {2,  "dx_dev_rel",      dx_com_release,               1},
        {3,  "dx_dev_cbuf",     dx_dev_create_buffer,         4},
        {4,  "dx_dev_ctex1d",   dx_dev_create_tex2d,          4},
        {5,  "dx_dev_ctex2d",   dx_dev_create_tex2d,          4},
        {6,  "dx_dev_ctex3d",   dx_dev_create_tex2d,          4},
        {7,  "dx_dev_csrv",     dx_dev_create_obj3,           4},
        {8,  "dx_dev_cuav",     dx_dev_create_obj3,           4},
        {9,  "dx_dev_crtv",     dx_dev_create_obj3,           4},
        {10, "dx_dev_cdsv",     dx_dev_create_obj3,           4},
        {11, "dx_dev_cil",      dx_dev_create_obj5,           6},
        {12, "dx_dev_cvs",      dx_dev_create_obj4,           5},
        {13, "dx_dev_cgs",      dx_dev_create_obj4,           5},
        {14, "dx_dev_cgss",     dx_dev_create_obj5,           6},
        {15, "dx_dev_cps",      dx_dev_create_obj4,           5},
        {16, "dx_dev_chs",      dx_dev_create_obj4,           5},
        {17, "dx_dev_cds",      dx_dev_create_obj4,           5},
        {18, "dx_dev_ccs",      dx_dev_create_obj4,           5},
        {20, "dx_dev_cbs",      dx_dev_create_obj2,           3},
        {21, "dx_dev_cdss",     dx_dev_create_obj2,           3},
        {22, "dx_dev_crs",      dx_dev_create_obj2,           3},
        {23, "dx_dev_css",      dx_dev_create_obj2,           3},
        {24, "dx_dev_cq",       dx_dev_create_obj2,           3},
        {29, "dx_dev_chkfmt",   dx_dev_check_fmt,             3},
        {30, "dx_dev_chkmsaa",  dx_dev_check_msaa,            4},
        {34, "dx_dev_getpriv",  dx_dev_get_priv,              4},
        {35, "dx_dev_setpriv",  dx_dev_set_priv,              4},
        {37, "dx_dev_getfl",    dx_dev_get_fl,                1},
        {40, "dx_dev_getctx",   dx_dev_get_ctx,               2},
    };
    static const DxSlotDef ctx_slots[] = {
        {0,   "dx_ctx_qi",      dx_com_qi,                    3},
        {1,   "dx_ctx_addref",  dx_com_addref,                1},
        {2,   "dx_ctx_rel",     dx_com_release,               1},
        {7,   "dx_ctx_vscb",    dx_ctx_noop,                  4},
        {8,   "dx_ctx_pssrv",   dx_ctx_noop,                  4},
        {9,   "dx_ctx_pssh",    dx_ctx_noop,                  4},
        {10,  "dx_ctx_pssmp",   dx_ctx_noop,                  4},
        {11,  "dx_ctx_vssh",    dx_ctx_noop,                  4},
        {12,  "dx_ctx_drawi",   dx_ctx_noop,                  4},
        {13,  "dx_ctx_draw",    dx_ctx_noop,                  3},
        {14,  "dx_ctx_map",     dx_ctx_map,                   6},
        {15,  "dx_ctx_unmap",   dx_ctx_noop,                  3},
        {16,  "dx_ctx_pscb",    dx_ctx_noop,                  4},
        {17,  "dx_ctx_iail",    dx_ctx_noop,                  2},
        {18,  "dx_ctx_iavb",    dx_ctx_noop,                  6},
        {19,  "dx_ctx_iaib",    dx_ctx_noop,                  4},
        {24,  "dx_ctx_iatop",   dx_ctx_noop,                  2},
        {25,  "dx_ctx_vssrv",   dx_ctx_noop,                  4},
        {26,  "dx_ctx_vssmp",   dx_ctx_noop,                  4},
        {33,  "dx_ctx_omrt",    dx_ctx_noop,                  4},
        {35,  "dx_ctx_ombs",    dx_ctx_noop,                  4},
        {36,  "dx_ctx_omdss",   dx_ctx_noop,                  3},
        {43,  "dx_ctx_rsset",   dx_ctx_noop,                  2},
        {44,  "dx_ctx_rsvp",    dx_ctx_noop,                  3},
        {45,  "dx_ctx_rssc",    dx_ctx_noop,                  3},
        {46,  "dx_ctx_copysub", dx_ctx_noop,                  9},
        {47,  "dx_ctx_copyres", dx_ctx_noop,                  3},
        {48,  "dx_ctx_updsub",  dx_ctx_noop,                  7},
        {50,  "dx_ctx_clrrtv",  dx_ctx_noop,                  3},
        {53,  "dx_ctx_clrdsv",  dx_ctx_noop,                  5},
        {54,  "dx_ctx_genmips", dx_ctx_noop,                  2},
        {57,  "dx_ctx_resolve", dx_ctx_noop,                  6},
        {110, "dx_ctx_clrstat", dx_ctx_noop,                  1},
        {111, "dx_ctx_flush",   dx_ctx_noop,                  1},
    };
    static const DxSlotDef res_slots[] = {
        {0,  "dx_res_qi",       dx_com_qi,                    3},
        {1,  "dx_res_addref",   dx_com_addref,                1},
        {2,  "dx_res_rel",      dx_com_release,               1},
        {7,  "dx_res_type",     dx_res_get_type,              2},
        {10, "dx_res_desc",     dx_res_get_desc,              2},
    };
    static const DxSlotDef blob_slots[] = {
        {0,  "dx_blb_qi",       dx_com_qi,                    3},
        {1,  "dx_blb_addref",   dx_com_addref,                1},
        {2,  "dx_blb_rel",      dx_com_release,               1},
        {3,  "dx_blb_ptr",      dx_blob_get_ptr,              1},
        {4,  "dx_blb_size",     dx_blob_get_size,             1},
    };
    static const DxSlotDef sref_slots[] = {
        {0,  "dx_sr_qi",        dx_com_qi,                    3},
        {1,  "dx_sr_addref",    dx_com_addref,                1},
        {2,  "dx_sr_rel",       dx_com_release,               1},
        {3,  "dx_sr_desc",      dx_sref_get_desc,             2},
        {4,  "dx_sr_cbidx",     dx_sref_get_cb_idx,           2},
        {6,  "dx_sr_rbd",       dx_sref_fail,                 3},
        {8,  "dx_sr_opd",       dx_sref_fail,                 3},
        {11, "dx_sr_rbdn",      dx_sref_fail,                 3},
    };
    static const DxSlotDef cbref_slots[] = {
        {0,  "dx_cb_desc",      dx_cbref_get_desc,            2},
    };
    static const DxSlotDef generic_slots[] = {
        {0,  "dx_gen_qi",       dx_com_qi,                    3},
        {1,  "dx_gen_addref",   dx_com_addref,                1},
        {2,  "dx_gen_rel",      dx_com_release,               1},
    };

    vt_dx_factory   = build_com_vtable("factory",   factory_slots,   sizeof(factory_slots) / sizeof(*factory_slots),     13);
    vt_dx_adapter   = build_com_vtable("adapter",   adapter_slots,   sizeof(adapter_slots) / sizeof(*adapter_slots),     11);
    vt_dx_output    = build_com_vtable("output",    output_slots,    sizeof(output_slots) / sizeof(*output_slots),       19);
    vt_dx_dxgidev   = build_com_vtable("dxgidev",   dxgidev_slots,   sizeof(dxgidev_slots) / sizeof(*dxgidev_slots),     12);
    vt_dx_swapchain = build_com_vtable("swapchain", swapchain_slots, sizeof(swapchain_slots) / sizeof(*swapchain_slots), 18);
    vt_dx_dev       = build_com_vtable("dev",       dev_slots,       sizeof(dev_slots) / sizeof(*dev_slots),             43);
    vt_dx_ctx       = build_com_vtable("ctx",       ctx_slots,       sizeof(ctx_slots) / sizeof(*ctx_slots),             115);
    vt_dx_res       = build_com_vtable("res",       res_slots,       sizeof(res_slots) / sizeof(*res_slots),             12);
    vt_dx_blob      = build_com_vtable("blob",      blob_slots,      sizeof(blob_slots) / sizeof(*blob_slots),           5);
    vt_dx_sref      = build_com_vtable("sref",      sref_slots,      sizeof(sref_slots) / sizeof(*sref_slots),           12);
    vt_dx_cbref     = build_com_vtable("cbref",     cbref_slots,     sizeof(cbref_slots) / sizeof(*cbref_slots),         4);
    vt_dx_generic   = build_com_vtable("generic",   generic_slots,   sizeof(generic_slots) / sizeof(*generic_slots),     16);
}

static void d3d11_create_device_stub(X86Ctx *ctx)
{
    uint32_t dev = make_dx_obj(vt_dx_dev, DX_TAG_DEVICE, 0, 0);
    if (A(7)) st32(A(7), dev);
    if (A(8)) st32(A(8), 0xB000u);
    if (A(9)) st32(A(9), make_dx_obj(vt_dx_ctx, DX_TAG_CTX, dev, 0));
    RET(0);
}
static void dxgi_create_factory1_stub(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), make_dx_obj(vt_dx_factory, DX_TAG_FACTORY, 0, 0));
    RET(0);
}
static void d3dcompile_stub(X86Ctx *ctx)
{
    uint32_t code = rt_heap_alloc(32, 1);
    uint8_t *b = rt_ptr(code);
    b[0] = 'D'; b[1] = 'X'; b[2] = 'B'; b[3] = 'C';
    st32(code + 20, 1);
    st32(code + 24, 32);
    if (A(9)) st32(A(9), make_dx_obj(vt_dx_blob, DX_TAG_BLOB, code, 32));
    if (A(10)) st32(A(10), 0);
    RET(0);
}
static void d3dreflect_stub(X86Ctx *ctx)
{
    if (A(3)) st32(A(3), make_dx_obj(vt_dx_sref, DX_TAG_SREF, 0, 0));
    RET(0);
}
#endif /* !OGD_USE_VULKAN_BACKEND */

static const HleDef ogd_win32_defs[] = {
    /* kernel32 missing from rt_kernel32 / rt_sync / ogd_ucrt */
    {"kernel32.dll", "CompareFileTime", k_CompareFileTime, 2},
    {"kernel32.dll", "CopyFileA", k_CopyFileA, 3},
    {"kernel32.dll", "CreateDirectoryA", k_CreateDirectoryA, 2},
    {"kernel32.dll", "CreateFileA", k_CreateFileA, 7},
    {"kernel32.dll", "CreateFileMappingA", k_CreateFileMappingA, 6},
    {"kernel32.dll", "CreateProcessA", k_CreateProcessA, 10},
    {"kernel32.dll", "CreateToolhelp32Snapshot", k_CreateToolhelp32Snapshot, 2},
    {"kernel32.dll", "DeleteFileA", k_DeleteFileA, 1},
    {"kernel32.dll", "FindClose", k_FindClose, 1},
    {"kernel32.dll", "FindFirstFileExA", k_FindFirstFileExA, 6},
    {"kernel32.dll", "FindNextFileA", k_FindNextFileA, 2},
    {"kernel32.dll", "FormatMessageA", k_FormatMessageA, 7},
    {"kernel32.dll", "GetDiskFreeSpaceExA", k_GetDiskFreeSpaceExA, 4},
    {"kernel32.dll", "GetFileAttributesExA", k_GetFileAttributesExA, 3},
    {"kernel32.dll", "GetFileSizeEx", k_GetFileSizeEx, 2},
    {"kernel32.dll", "GetModuleHandleExA", k_GetModuleHandleExA, 3},
    {"kernel32.dll", "GetTempPathA", k_GetTempPathA, 2},
    {"kernel32.dll", "GetThreadPriority", k_GetThreadPriority, 1},
    {"kernel32.dll", "GetThreadTimes", k_GetThreadTimes, 5},
    {"kernel32.dll", "GetTimeFormatA", k_GetTimeFormatA, 6},
    {"kernel32.dll", "GlobalMemoryStatusEx", k_GlobalMemoryStatusEx, 1},
    {"kernel32.dll", "IsWow64Process", k_IsWow64Process, 2},
    {"kernel32.dll", "MapViewOfFile", k_MapViewOfFile, 5},
    {"kernel32.dll", "OpenThread", k_OpenThread, 3},
    {"kernel32.dll", "ReadFile", k_ReadFile, 5},
    {"kernel32.dll", "RemoveDirectoryA", k_RemoveDirectoryA, 1},
    {"kernel32.dll", "SetFileAttributesA", k_SetFileAttributesA, 2},
    {"kernel32.dll", "SetFilePointerEx", k_SetFilePointerEx, 5},
    {"kernel32.dll", "SwitchToThread", k_SwitchToThread, 0},
    {"kernel32.dll", "Thread32First", k_Thread32FirstNext, 2},
    {"kernel32.dll", "Thread32Next", k_Thread32FirstNext, 2},
    {"kernel32.dll", "UnmapViewOfFile", k_UnmapViewOfFile, 1},
    {"kernel32.dll", "lstrcmpA", k_lstrcmpA, 2},
    {"kernel32.dll", "lstrcpynA", k_lstrcpynA, 3},

    /* user32 */
    {"user32.dll", "AdjustWindowRectEx", u_AdjustWindowRectEx, 4},
    {"user32.dll", "CallNextHookEx", u_user_ret0, 4},
    {"user32.dll", "ClientToScreen", u_ClientToScreen, 2},
    {"user32.dll", "ClipCursor", u_user_ret1, 1},
    {"user32.dll", "CloseClipboard", u_user_ret1, 0},
    {"user32.dll", "CloseWindow", u_user_ret1, 1},
    {"user32.dll", "CreateIconIndirect", u_user_ret0, 1},
    {"user32.dll", "CreateWindowExA", u_CreateWindowExA, 12},
    {"user32.dll", "DefWindowProcA", u_user_ret0, 4},
    {"user32.dll", "DestroyIcon", u_user_ret1, 1},
    {"user32.dll", "DestroyWindow", u_DestroyWindow, 1},
    {"user32.dll", "DialogBoxIndirectParamA", u_user_ret0, 5},
    {"user32.dll", "DispatchMessageA", u_DispatchMessageA, 1},
    {"user32.dll", "EmptyClipboard", u_user_ret1, 0},
    {"user32.dll", "EndDialog", u_user_ret1, 2},
    {"user32.dll", "EnumDisplaySettingsA", u_EnumDisplaySettingsA, 3},
    {"user32.dll", "FillRect", u_FillRect, 3},
    {"user32.dll", "GetAsyncKeyState", u_GetKeyState, 1},
    {"user32.dll", "GetClientRect", u_GetClientRect, 2},
    {"user32.dll", "GetClipboardData", u_user_ret0, 1},
    {"user32.dll", "GetCursorPos", u_GetCursorPos, 1},
    {"user32.dll", "GetDC", u_GetDC, 1},
    {"user32.dll", "GetDesktopWindow", u_GetDesktopWindow, 0},
    {"user32.dll", "GetDlgItem", u_user_ret0, 2},
    {"user32.dll", "GetForegroundWindow", u_GetForegroundWindow, 0},
    {"user32.dll", "GetKeyNameTextW", u_user_ret0, 3},
    {"user32.dll", "GetKeyState", u_GetKeyState, 1},
    {"user32.dll", "GetKeyboardLayout", u_user_ret0, 1},
    {"user32.dll", "GetKeyboardState", u_GetKeyboardState, 1},
    {"user32.dll", "GetMonitorInfoA", u_GetMonitorInfoA, 2},
    {"user32.dll", "GetSystemMetrics", u_GetSystemMetrics, 1},
    {"user32.dll", "GetWindowLongA", u_GetWindowLongA, 2},
    {"user32.dll", "GetWindowRect", u_GetClientRect, 2},
    {"user32.dll", "IsIconic", u_user_ret0, 1},
    {"user32.dll", "IsWindowVisible", u_user_ret1, 1},
    {"user32.dll", "LoadIconA", u_user_ret0, 2},
    {"user32.dll", "MapVirtualKeyA", u_MapVirtualKey, 2},
    {"user32.dll", "MapVirtualKeyExA", u_MapVirtualKey, 3},
    {"user32.dll", "MessageBoxA", u_MessageBoxA, 4},
    {"user32.dll", "MessageBoxW", u_MessageBoxW, 4},
    {"user32.dll", "MonitorFromPoint", u_MonitorFrom, 3},
    {"user32.dll", "MonitorFromWindow", u_MonitorFrom, 2},
    {"user32.dll", "OpenClipboard", u_user_ret0, 1},
    {"user32.dll", "PeekMessageA", u_PeekMessageA, 5},
    {"user32.dll", "PostQuitMessage", u_user_void, 1},
    {"user32.dll", "RegisterClassA", u_RegisterClassA, 1},
    {"user32.dll", "ReleaseDC", u_ReleaseDC, 2},
    {"user32.dll", "ScreenToClient", u_ScreenToClient, 2},
    {"user32.dll", "SendInput", u_SendInput, 3},
    {"user32.dll", "SetClipboardData", u_user_ret0, 2},
    {"user32.dll", "SetCursor", u_user_ret0, 1},
    {"user32.dll", "SetCursorPos", u_SetCursorPos, 2},
    {"user32.dll", "SetForegroundWindow", u_user_ret1, 1},
    {"user32.dll", "SetWindowLongA", u_SetWindowLongA, 3},
    {"user32.dll", "SetWindowPos", u_SetWindowPos, 7},
    {"user32.dll", "SetWindowTextA", u_SetWindowTextA, 2},
    {"user32.dll", "SetWindowsHookExA", u_user_ret0, 4},
    {"user32.dll", "ShowCursor", u_ShowCursor, 1},
    {"user32.dll", "ShowWindow", u_ShowWindow, 2},
    {"user32.dll", "SystemParametersInfoA", u_user_ret1, 4},
    {"user32.dll", "ToUnicode", u_ToUnicode, 6},
    {"user32.dll", "TranslateMessage", u_user_ret1, 1},
    {"user32.dll", "UnhookWindowsHookEx", u_user_ret1, 1},
    {"user32.dll", "VkKeyScanExA", u_user_ret0, 2},

    /* gdi32 */
    {"gdi32.dll", "AddFontMemResourceEx", g_AddFontMemResourceEx, 4},
    {"gdi32.dll", "CreateBitmap", g_CreateBitmap, 5},
    {"gdi32.dll", "CreateCompatibleBitmap", g_CreateCompatibleBitmap, 3},
    {"gdi32.dll", "CreateCompatibleDC", g_CreateCompatibleDC, 1},
    {"gdi32.dll", "CreateFontIndirectA", g_CreateFontIndirectA, 1},
    {"gdi32.dll", "CreateSolidBrush", g_gdi_obj, 1},
    {"gdi32.dll", "DeleteDC", g_DeleteDC, 1},
    {"gdi32.dll", "DeleteObject", g_DeleteObject, 1},
    {"gdi32.dll", "GetCharABCWidthsW", g_GetCharABCWidthsW, 4},
    {"gdi32.dll", "GetDIBits", g_GetDIBits, 7},
    {"gdi32.dll", "GetKerningPairsW", u_user_ret0, 3},
    {"gdi32.dll", "GetStockObject", g_gdi_obj, 1},
    {"gdi32.dll", "GetTextExtentPoint32W", g_GetTextExtentPoint32W, 4},
    {"gdi32.dll", "GetTextMetricsW", g_GetTextMetricsW, 2},
    {"gdi32.dll", "SelectObject", g_SelectObject, 2},
    {"gdi32.dll", "SetBkMode", u_user_ret1, 2},
    {"gdi32.dll", "SetDIBits", u_user_ret0, 7},
    {"gdi32.dll", "SetDeviceGammaRamp", u_user_ret1, 2},
    {"gdi32.dll", "SetTextAlign", u_user_ret0, 2},
    {"gdi32.dll", "SetTextColor", u_user_ret0, 2},
    {"gdi32.dll", "TextOutW", g_TextOutW, 5},

    /* advapi32, shell32, ole32, psapi, wininet, iphlpapi */
    {"advapi32.dll", "CryptAcquireContextW", u_user_ret1, 5},
    {"advapi32.dll", "CryptGenRandom", a_CryptGenRandom, 3},
    {"advapi32.dll", "CryptReleaseContext", u_user_ret1, 2},
    {"advapi32.dll", "RegCloseKey", u_user_ret0, 1},
    {"advapi32.dll", "RegCreateKeyExA", a_RegCreateKeyExA, 9},
    {"advapi32.dll", "RegOpenKeyExA", a_RegOpenKeyExA, 5},
    {"advapi32.dll", "RegQueryValueExA", a_RegOpenKeyExA, 6},
    {"advapi32.dll", "RegSetValueExA", u_user_ret0, 6},
    {"shell32.dll", "SHFileOperationA", u_user_ret0, 1},
    {"shell32.dll", "ShellExecuteA", s_ShellExecuteA, 6},
    {"ole32.dll", "CoCreateGuid", o_CoCreateGuid, 1},
    {"psapi.dll", "GetProcessMemoryInfo", p_GetProcessMemoryInfo, 3},
    {"wininet.dll", "InternetCloseHandle", u_user_ret1, 1},
    {"wininet.dll", "InternetOpenA", u_user_ret0, 5},
    {"wininet.dll", "InternetOpenUrlA", u_user_ret0, 6},
    {"wininet.dll", "InternetReadFile", u_user_ret0, 4},
    {"wininet.dll", "InternetReadFileExA", u_user_ret0, 4},
    {"wininet.dll", "InternetSetOptionA", u_user_ret1, 4},
    {"wininet.dll", "InternetSetStatusCallback", u_user_ret0, 2},
    {"wininet.dll", "HttpQueryInfoA", u_user_ret0, 5},

    /* crashreport & statreport */
    {"crashreport.dll", "?AddFile@CrashReport@CRASHREPORT@@SAXPBD@Z", sr_noop, 0},
    {"crashreport.dll", "?AddOSVersion@CrashReport@CRASHREPORT@@SAXXZ", sr_noop, 0},
    {"crashreport.dll", "?AddProperty@CrashReport@CRASHREPORT@@SAXPBD0@Z", sr_noop, 0},
    {"crashreport.dll", "?HookProcessAndThread@CrashReport@CRASHREPORT@@SAXABUInitParams@12@@Z", sr_noop, 0},
    {"crashreport.dll", "?UnhookProcessAndThread@CrashReport@CRASHREPORT@@SAXXZ", sr_noop, 0},
    {"statreport.dll", "??0StatReporter@STATREPORT@@QAE@XZ", sr_ctor, 0},
    {"statreport.dll", "??1StatReporter@STATREPORT@@QAE@XZ", sr_noop, 0},
    {"statreport.dll", "?AddDxdiag@StatReporter@STATREPORT@@QAEXPBD@Z", sr_noop, 1},
    {"statreport.dll", "?AddProperty@StatReporter@STATREPORT@@QAEXPBD0@Z", sr_noop, 2},
    {"statreport.dll", "?Initialize@StatReporter@STATREPORT@@QAEXABUInitParams@12@@Z", sr_noop, 1},
    {"statreport.dll", "?Send@StatReporter@STATREPORT@@QAE_NXZ", sr_send, 0},
    {"statreport.dll", "?Send@StatReporter@STATREPORT@@QAE_N_N@Z", sr_send, 1},

    /* galaxy.dll (GOG Galaxy SDK, all __cdecl nargs=0) */
    {"galaxy.dll", "?Init@api@galaxy@@YAXABUInitOptions@12@@Z", galaxy_init, 0},
    {"galaxy.dll", "?Shutdown@api@galaxy@@YAXXZ", sr_noop, 0},
    {"galaxy.dll", "?ProcessData@api@galaxy@@YAXXZ", sr_noop, 0},
    {"galaxy.dll", "?User@api@galaxy@@YAPAVIUser@12@XZ", galaxy_user, 0},
    {"galaxy.dll", "?Friends@api@galaxy@@YAPAVIFriends@12@XZ", galaxy_friends, 0},
    {"galaxy.dll", "?Stats@api@galaxy@@YAPAVIStats@12@XZ", galaxy_stats, 0},
    {"galaxy.dll", "?Matchmaking@api@galaxy@@YAPAVIMatchmaking@12@XZ", galaxy_matchmaking, 0},
    {"galaxy.dll", "?Networking@api@galaxy@@YAPAVINetworking@12@XZ", galaxy_networking, 0},
    {"galaxy.dll", "?ListenerRegistrar@api@galaxy@@YAPAVIListenerRegistrar@12@XZ", galaxy_listener, 0},

    /* steam_api (all __cdecl, nargs=0) */
    {"steam_api.dll", "SteamAPI_GetHSteamUser", u_user_ret1, 0},
    {"steam_api.dll", "SteamAPI_Init", u_user_ret1, 0},
    {"steam_api.dll", "SteamAPI_RegisterCallback", sr_noop, 0},
    {"steam_api.dll", "SteamAPI_RunCallbacks", steam_run_callbacks, 0},
    {"steam_api.dll", "SteamAPI_Shutdown", sr_noop, 0},
    {"steam_api.dll", "SteamAPI_UnregisterCallback", sr_noop, 0},
    {"steam_api.dll", "SteamGameServer_GetHSteamUser", u_user_ret0, 0},
    {"steam_api.dll", "SteamGameServer_RunCallbacks", sr_noop, 0},
    {"steam_api.dll", "SteamGameServer_Shutdown", sr_noop, 0},
    {"steam_api.dll", "SteamInternal_ContextInit", steam_ctx_init, 0},
    {"steam_api.dll", "SteamInternal_CreateInterface", steam_create_iface, 0},
    {"steam_api.dll", "SteamInternal_FindOrCreateGameServerInterface", steam_find_user_iface, 0},
    {"steam_api.dll", "SteamInternal_FindOrCreateUserInterface", steam_find_user_iface, 0},
    {"steam_api.dll", "SteamInternal_GameServer_Init", u_user_ret1, 0},
    {"steam_api.dll", "SteamInternal_GameServer_Init_V2", u_user_ret0, 0},
    {"steam_api.dll", "SteamInternal_SteamAPI_Init", steam_init, 0},

    /* freeimage, libvorbisfile, zlibwapi, fallback D3D11 */
    {"freeimage.dll", "_FreeImage_CloseMemory@4", fi_CloseMemory, 1},
    {"freeimage.dll", "_FreeImage_ConvertFromRawBits@36", fi_ConvertFromRawBits, 9},
    {"freeimage.dll", "_FreeImage_ConvertTo24Bits@4", fi_ConvertTo24Bits, 1},
    {"freeimage.dll", "_FreeImage_ConvertTo32Bits@4", fi_ConvertTo32Bits, 1},
    {"freeimage.dll", "_FreeImage_ConvertTo8Bits@4", fi_ConvertTo8Bits, 1},
    {"freeimage.dll", "_FreeImage_ConvertToRawBits@32", fi_ConvertToRawBits, 8},
    {"freeimage.dll", "_FreeImage_GetBPP@4", fi_GetBPP, 1},
    {"freeimage.dll", "_FreeImage_GetBits@4", fi_GetBits, 1},
    {"freeimage.dll", "_FreeImage_GetFileTypeFromMemory@8", fi_GetFileTypeFromMemory, 2},
    {"freeimage.dll", "_FreeImage_GetHeight@4", fi_GetHeight, 1},
    {"freeimage.dll", "_FreeImage_GetImageType@4", fi_GetImageType, 1},
    {"freeimage.dll", "_FreeImage_GetLine@4", fi_GetLine, 1},
    {"freeimage.dll", "_FreeImage_GetPitch@4", fi_GetPitch, 1},
    {"freeimage.dll", "_FreeImage_GetWidth@4", fi_GetWidth, 1},
    {"freeimage.dll", "_FreeImage_LoadFromMemory@12", fi_LoadFromMemory, 3},
    {"freeimage.dll", "_FreeImage_OpenMemory@8", fi_OpenMemory, 2},
    {"freeimage.dll", "_FreeImage_Save@16", fi_Save, 4},
    {"freeimage.dll", "_FreeImage_Unload@4", fi_Unload, 1},
    {"libvorbisfile.dll", "ov_clear", ov_ret0, 0},
    {"libvorbisfile.dll", "ov_info", ov_ret0, 0},
    {"libvorbisfile.dll", "ov_open_callbacks", ov_ret_m1, 0},
    {"libvorbisfile.dll", "ov_pcm_total", ov_ret0, 0},
    {"libvorbisfile.dll", "ov_read", ov_ret0, 0},
    {"libvorbisfile.dll", "ov_time_seek", ov_ret_m1, 0},
    {"libvorbisfile.dll", "ov_time_tell", ov_ret0, 0},
    {"zlibwapi.dll", "#1", z_adler32, 3},
    {"zlibwapi.dll", "#26", z_uncompress, 4},
    {"zlibwapi.dll", "#39", z_compress2, 5},
#ifndef OGD_USE_VULKAN_BACKEND
    {"d3d11.dll", "D3D11CreateDevice", d3d11_create_device_stub, 10},
    {"dxgi.dll", "CreateDXGIFactory", dxgi_create_factory1_stub, 2},
    {"dxgi.dll", "CreateDXGIFactory1", dxgi_create_factory1_stub, 2},
    {"d3dcompiler_43.dll", "D3DCompile", d3dcompile_stub, 11},
    {"d3dcompiler_43.dll", "D3DReflect", d3dreflect_stub, 4},
#endif
};

void ogd_win32_register(void)
{
    extern void ogd_winsock_register(void);
    rt_hle_register(ogd_win32_defs, sizeof(ogd_win32_defs) / sizeof(*ogd_win32_defs));
    ogd_winsock_register();
#ifndef OGD_USE_VULKAN_BACKEND
    init_dx_com_vtables();
#endif
}

/* ---- PE Static TLS (.tls directory / TEB+0x2C) ---- */
typedef struct {
    uint32_t raw_start;
    uint32_t raw_size;
    uint32_t zero_fill;
} PeTlsMod;

static PeTlsMod g_pe_tls[16];
static uint32_t g_pe_tls_count;

void ogd_register_pe_tls(uint32_t base)
{
    if (!base || g_pe_tls_count >= 16) return;
    uint32_t pe = ld32(base + 0x3Cu);
    uint32_t tls_rva = ld32(base + pe + 24u + 96u + 9u * 8u);
    if (!tls_rva) return;
    uint32_t td = base + tls_rva;
    uint32_t s_va = ld32(td + 0u);
    uint32_t e_va = ld32(td + 4u);
    uint32_t idx_va = ld32(td + 8u);
    uint32_t zf = ld32(td + 16u);
    uint32_t slot = g_pe_tls_count++;
    g_pe_tls[slot].raw_start = s_va;
    g_pe_tls[slot].raw_size = (e_va > s_va) ? (e_va - s_va) : 0;
    g_pe_tls[slot].zero_fill = zf;
    if (idx_va) st32(idx_va, slot);
    rt_log("PE TLS registered slot %u for base %#x (raw=%#x..%#x, zf=%#x)",
           slot, base, s_va, e_va, zf);
}

void oa_initialize_new_thread_tls(RtThread *t)
{
    if (!t || !t->teb) return;
    uint32_t arr = rt_heap_alloc(16u * 4u, 1);
    for (uint32_t i = 0; i < g_pe_tls_count; i++) {
        uint32_t tot = g_pe_tls[i].raw_size + g_pe_tls[i].zero_fill;
        uint32_t blk = rt_heap_alloc(tot ? tot : 16u, 1);
        if (blk && g_pe_tls[i].raw_size && g_pe_tls[i].raw_start)
            memcpy(rt_ptr(blk), rt_ptr(g_pe_tls[i].raw_start), g_pe_tls[i].raw_size);
        st32(arr + i * 4u, blk);
    }
    st32(t->teb + 0x2Cu, arr);
}
