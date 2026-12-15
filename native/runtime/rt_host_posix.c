/* Portable POSIX host layer for Open Grim Dawn (macOS ARM64 & Android ARM64). */
#if !defined(__APPLE__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "rt.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif

/* ---- memory ---- */
void *host_reserve(size_t size)
{
    int flags = MAP_PRIVATE | MAP_ANON;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE;
#endif
    void *p = mmap(NULL, size, PROT_NONE, flags, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

int host_commit(void *p, size_t size)
{
    return mprotect(p, size, PROT_READ | PROT_WRITE) == 0;
}

int host_decommit(void *p, size_t size)
{
#ifdef MADV_DONTNEED
    madvise(p, size, MADV_DONTNEED);
#endif
    return mprotect(p, size, PROT_NONE) == 0;
}

/* ---- locks, time, threads ---- */
struct HostMutex {
    pthread_mutex_t m;
};

struct HostCond {
    pthread_cond_t c;
};

HostMutex *host_mutex_new(void)
{
    HostMutex *m = malloc(sizeof *m);
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&m->m, &a);
    pthread_mutexattr_destroy(&a);
    return m;
}

void host_lock(HostMutex *m) { pthread_mutex_lock(&m->m); }
int host_trylock(HostMutex *m) { return pthread_mutex_trylock(&m->m) == 0; }
void host_unlock(HostMutex *m) { pthread_mutex_unlock(&m->m); }

uint64_t host_ticks_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

uint64_t host_filetime(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return ((uint64_t)t.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)t.tv_nsec / 100u;
}

void host_sleep_ms(uint32_t ms)
{
    if (!ms) {
        sched_yield();
        return;
    }
    struct timespec t = {(time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L};
    while (nanosleep(&t, &t) && errno == EINTR) {}
}

uint32_t host_thread_id(void)
{
#if defined(__APPLE__)
    uint64_t tid = 0;
    pthread_threadid_np(NULL, &tid);
    return tid ? (uint32_t)tid : (uint32_t)(uintptr_t)pthread_self();
#else
    return (uint32_t)gettid();
#endif
}

HostCond *host_cond_new(void)
{
    HostCond *c = malloc(sizeof *c);
    pthread_condattr_t a;
    pthread_condattr_init(&a);
#if !defined(__APPLE__)
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
#endif
    pthread_cond_init(&c->c, &a);
    pthread_condattr_destroy(&a);
    return c;
}

int host_cond_wait(HostCond *c, HostMutex *m, uint32_t timeout_ms)
{
    if (timeout_ms == 0xFFFFFFFFu) {
        return pthread_cond_wait(&c->c, &m->m) == 0;
    }
    struct timespec t;
#if defined(__APPLE__)
    clock_gettime(CLOCK_REALTIME, &t);
#else
    clock_gettime(CLOCK_MONOTONIC, &t);
#endif
    t.tv_sec += (time_t)(timeout_ms / 1000u);
    t.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(&c->c, &m->m, &t) == 0;
}

void host_cond_broadcast(HostCond *c) { pthread_cond_broadcast(&c->c); }

typedef struct {
    void (*fn)(void *);
    void *arg;
} ThreadStart;

static void *thread_entry(void *p)
{
    ThreadStart s = *(ThreadStart *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}

int host_thread_start(void (*fn)(void *), void *arg)
{
    ThreadStart *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn;
    s->arg = arg;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8u << 20);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    int ok = pthread_create(&t, &a, thread_entry, s) == 0;
    pthread_attr_destroy(&a);
    if (!ok) free(s);
    return ok;
}

/* ---- faults ---- */
uint32_t rt_self_last_target(void), rt_self_last_ret(void);
const char *rt_thunk_name(uint32_t t);

static uintptr_t fault_pc(void *uc)
{
    ucontext_t *ctx = (ucontext_t *)uc;
#if defined(__APPLE__) && defined(__aarch64__)
    return (uintptr_t)ctx->uc_mcontext->__ss.__pc;
#elif defined(__APPLE__) && defined(__x86_64__)
    return (uintptr_t)ctx->uc_mcontext->__ss.__rip;
#elif defined(__aarch64__)
    return (uintptr_t)ctx->uc_mcontext.pc;
#else
    (void)ctx;
    return 0;
#endif
}

static void on_fault(int sig, siginfo_t *si, void *uc)
{
    uintptr_t a = (uintptr_t)si->si_addr;
    uintptr_t base = x86_mem_base;
    uintptr_t pc = fault_pc(uc);
    Dl_info info;
    uintptr_t image = dladdr((void *)pc, &info) ? (uintptr_t)info.dli_fbase : 0;
    if (a >= base && a - base < 0x100000000ull) {
        rt_fatal("host signal %d: guest address %#x, host pc %p (image +%#lx); last dispatch %#x (return %#x)",
                 sig, (uint32_t)(a - base), (void *)pc, (unsigned long)(pc - image),
                 rt_self_last_target(), rt_self_last_ret());
    }
    rt_fatal("host signal %d at host address %p, pc %p (image +%#lx); last dispatch %#x %s (return %#x)",
             sig, (void *)a, (void *)pc, (unsigned long)(pc - image),
             rt_self_last_target(), rt_thunk_name(rt_self_last_target()), rt_self_last_ret());
}

void host_install_fault_handler(void)
{
    static char alt[64 * 1024];
    stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt};
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
}

/* ---- POSIX filesystem ---- */
int host_open(const char *path, int write, int create, int truncate)
{
    int flags = write ? O_RDWR : O_RDONLY;
    if (create) flags |= O_CREAT;
    if (truncate) flags |= O_TRUNC;
    return open(path, flags, 0664);
}

int64_t host_read(int fd, void *buf, uint32_t n) { return (int64_t)read(fd, buf, n); }
int64_t host_pread(int fd, void *buf, uint32_t n, int64_t off) { return (int64_t)pread(fd, buf, n, (off_t)off); }
int64_t host_write(int fd, const void *buf, uint32_t n) { return (int64_t)write(fd, buf, n); }

int64_t host_seek(int fd, int64_t off, int whence)
{
    int w = whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END;
    return (int64_t)lseek(fd, (off_t)off, w);
}

int host_truncate(int fd, int64_t size) { return ftruncate(fd, (off_t)size) == 0; }
void host_close(int fd) { if (fd >= 0) close(fd); }

int host_stat(const char *path, int64_t *size, uint64_t *filetime)
{
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (size) *size = S_ISREG(st.st_mode) ? (int64_t)st.st_size : 0;
    if (filetime) *filetime = ((uint64_t)st.st_mtime + 11644473600ull) * 10000000ull;
    return S_ISDIR(st.st_mode) ? 2 : 1;
}

int host_mkdir(const char *path) { return mkdir(path, 0775) == 0; }
int host_rmdir(const char *path) { return rmdir(path) == 0; }
int host_unlink(const char *path) { return unlink(path) == 0; }
int host_rename(const char *from, const char *to) { return rename(from, to) == 0; }

int host_list_dir(const char *path, void (*fn)(void *u, const char *name), void *u)
{
    DIR *d = opendir(path);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) fn(u, e->d_name);
    }
    closedir(d);
    return 1;
}

/* ---- Compatibility symbols for copied Amalur runtime modules ---- */
int oa_diagnostics_enabled = 0;

__attribute__((weak))
int rt_stub_for(const char *dll, const char *name, HleFn *fn, uint8_t *nargs, int *is_data)
{
    (void)dll; (void)name; (void)fn; (void)nargs; (void)is_data;
    return 0;
}

__attribute__((weak)) void oa_initialize_new_thread_tls(RtThread *t) { (void)t; }
__attribute__((weak)) void rt_file_close(uint32_t h) { (void)h; }
__attribute__((weak)) void rt_ue_fov_tick(void) {}
__attribute__((weak)) void rt_ue_bones_tick(void) {}
__attribute__((weak)) void rt_ue_achievements_tick(void) {}
__attribute__((weak)) void rt_ue_font_tick(void) {}
__attribute__((weak)) void rt_ue_aspect_tick(void) {}
__attribute__((weak)) void rt_ue_debug_throw(X86Ctx *ctx) { (void)ctx; }
__attribute__((weak)) void rt_ue_dump_names(const char *pattern) { (void)pattern; }
__attribute__((weak)) void rt_ue_fov_probe(void) {}
__attribute__((weak)) void rt_ue_script_call(X86Ctx *ctx) { (void)ctx; }
__attribute__((weak)) int rt_ue_font_page(X86Ctx *ctx) { (void)ctx; return 0; }
