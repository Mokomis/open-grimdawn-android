/* Real POSIX-backed Winsock 2 (ws2_32.dll / wsock32.dll) & iphlpapi.dll bridge for Grim Dawn LAN play. */
#define _GNU_SOURCE
#include "rt.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define A(i) rt_arg(ctx, (i))
#define RET(v) (ctx->eax = (uint32_t)(v))

#define WIN_INVALID_SOCKET 0xFFFFFFFFu
#define WIN_SOCKET_ERROR   0xFFFFFFFFu
#define WIN_AF_INET6       23
#define WIN_SOL_SOCKET     0xFFFF
#define OGD_SOCK_BASE      0x100u
#define OGD_MAX_SOCKS      256u

typedef struct {
    int in_use;
    int fd;
    int nonblock;
    int family;
    int type;
} OgdSock;

static pthread_mutex_t g_sock_mu = PTHREAD_MUTEX_INITIALIZER;
static OgdSock g_socks[OGD_MAX_SOCKS];
static _Thread_local uint32_t tls_wsa_err = 0;

static uint32_t map_errno_to_wsa(int e)
{
    switch (e) {
        case 0:            return 0;
        case EACCES:       return 10013; /* WSAEACCES */
        case EFAULT:       return 10014; /* WSAEFAULT */
        case EINVAL:       return 10022; /* WSAEINVAL */
        case EMFILE:
        case ENFILE:       return 10024; /* WSAEMFILE */
        case EAGAIN:
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
        case EWOULDBLOCK:
#endif
                           return 10035; /* WSAEWOULDBLOCK */
        case EINPROGRESS:  return 10036; /* WSAEINPROGRESS */
        case EALREADY:     return 10037; /* WSAEALREADY */
        case ENOTSOCK:
        case EBADF:        return 10038; /* WSAENOTSOCK */
        case EMSGSIZE:     return 10040; /* WSAEMSGSIZE */
        case EPROTOTYPE:   return 10041; /* WSAEPROTOTYPE */
        case ENOPROTOOPT:  return 10042; /* WSAENOPROTOOPT */
        case EPROTONOSUPPORT: return 10043; /* WSAEPROTONOSUPPORT */
        case EOPNOTSUPP:   return 10045; /* WSAEOPNOTSUPP */
        case EAFNOSUPPORT: return 10047; /* WSAEAFNOSUPPORT */
        case EADDRINUSE:   return 10048; /* WSAEADDRINUSE */
        case EADDRNOTAVAIL:return 10049; /* WSAEADDRNOTAVAIL */
        case ENETDOWN:     return 10050; /* WSAENETDOWN */
        case ENETUNREACH:  return 10051; /* WSAENETUNREACH */
        case ECONNABORTED: return 10053; /* WSAECONNABORTED */
        case ECONNRESET:   return 10054; /* WSAECONNRESET */
        case ENOBUFS:
        case ENOMEM:       return 10055; /* WSAENOBUFS */
        case EISCONN:      return 10056; /* WSAEISCONN */
        case ENOTCONN:     return 10057; /* WSAENOTCONN */
        case ETIMEDOUT:    return 10060; /* WSAETIMEDOUT */
        case ECONNREFUSED: return 10061; /* WSAECONNREFUSED */
        case EHOSTUNREACH:
        case EHOSTDOWN:    return 10065; /* WSAEHOSTUNREACH */
        default:           return 10022;
    }
}

static void set_wsa_err_from_errno(int e)
{
    tls_wsa_err = map_errno_to_wsa(e);
}

static uint32_t alloc_sock(int fd, int family, int type)
{
    pthread_mutex_lock(&g_sock_mu);
    for (uint32_t i = 0; i < OGD_MAX_SOCKS; ++i) {
        if (!g_socks[i].in_use) {
            g_socks[i].in_use = 1;
            g_socks[i].fd = fd;
            g_socks[i].nonblock = 0;
            g_socks[i].family = family;
            g_socks[i].type = type;
            pthread_mutex_unlock(&g_sock_mu);
            return OGD_SOCK_BASE + i;
        }
    }
    pthread_mutex_unlock(&g_sock_mu);
    return WIN_INVALID_SOCKET;
}

static int lookup_sock(uint32_t h, int *out_nonblock)
{
    if (h < OGD_SOCK_BASE || h >= OGD_SOCK_BASE + OGD_MAX_SOCKS) return -1;
    uint32_t idx = h - OGD_SOCK_BASE;
    pthread_mutex_lock(&g_sock_mu);
    int fd = g_socks[idx].in_use ? g_socks[idx].fd : -1;
    if (out_nonblock) *out_nonblock = g_socks[idx].nonblock;
    pthread_mutex_unlock(&g_sock_mu);
    return fd;
}

static int win_af_to_host(int af)
{
    if (af == WIN_AF_INET6) return AF_INET6;
    return af;
}

static int host_af_to_win(int af)
{
    if (af == AF_INET6) return WIN_AF_INET6;
    return af;
}

static socklen_t win_to_host_sa(uint32_t gaddr, int glen, struct sockaddr_storage *ss)
{
    memset(ss, 0, sizeof(*ss));
    if (!gaddr || glen < 2) return 0;
    size_t cpy = (size_t)glen;
    if (cpy > sizeof(*ss)) cpy = sizeof(*ss);
    memcpy(ss, rt_ptr(gaddr), cpy);
    struct sockaddr *sa = (struct sockaddr *)ss;
    sa->sa_family = (sa_family_t)win_af_to_host((int)sa->sa_family);
    if (sa->sa_family == AF_INET) return sizeof(struct sockaddr_in);
    if (sa->sa_family == AF_INET6) return sizeof(struct sockaddr_in6);
    return (socklen_t)cpy;
}

static void host_to_win_sa(const struct sockaddr *sa, socklen_t slen, uint32_t gaddr, uint32_t glen_ptr)
{
    if (!gaddr || !glen_ptr) return;
    int32_t cap = lds32(glen_ptr);
    struct sockaddr_storage tmp;
    memset(&tmp, 0, sizeof(tmp));
    socklen_t actual = slen;
    if (actual > (socklen_t)sizeof(tmp)) actual = (socklen_t)sizeof(tmp);
    memcpy(&tmp, sa, actual);
    ((struct sockaddr *)&tmp)->sa_family = (sa_family_t)host_af_to_win((int)sa->sa_family);
    if (cap > 0) {
        size_t wr = actual < (socklen_t)cap ? actual : (socklen_t)cap;
        memcpy(rt_ptr(gaddr), &tmp, wr);
    }
    st32(glen_ptr, (uint32_t)actual);
}

/* ---- Winsock exports ---- */

static void ws_WSAStartup(X86Ctx *ctx)
{
    uint32_t p = A(1);
    if (p) {
        memset(rt_ptr(p), 0, 400);
        st16(p, (uint16_t)A(0));
        st16(p + 2, 0x0202);
        strcpy((char *)rt_ptr(p + 4), "WinSock 2.0");
        st16(p + 390, 32767);
        st16(p + 392, 65467);
    }
    tls_wsa_err = 0;
    RET(0);
}

static void ws_WSACleanup(X86Ctx *ctx) { (void)ctx; tls_wsa_err = 0; RET(0); }
static void ws_WSAGetLastError(X86Ctx *ctx) { (void)ctx; RET(tls_wsa_err); }
static void ws_WSASetLastError(X86Ctx *ctx) { tls_wsa_err = A(0); RET(0); }

static void ws_htonl(X86Ctx *ctx) { RET(htonl(A(0))); }
static void ws_htons(X86Ctx *ctx) { RET(htons((uint16_t)A(0))); }
static void ws_ntohl(X86Ctx *ctx) { RET(ntohl(A(0))); }
static void ws_ntohs(X86Ctx *ctx) { RET(ntohs((uint16_t)A(0))); }

static void ws_inet_addr(X86Ctx *ctx)
{
    const char *s = rt_str(A(0));
    RET(s ? inet_addr(s) : 0xFFFFFFFFu);
}

static void ws_inet_ntoa(X86Ctx *ctx)
{
    static uint32_t guest_buf;
    if (!guest_buf) guest_buf = rt_heap_alloc(32, 0);
    struct in_addr in;
    in.s_addr = A(0);
    char tmp[32];
    if (inet_ntop(AF_INET, &in, tmp, sizeof(tmp))) {
        snprintf((char *)rt_ptr(guest_buf), 32, "%s", tmp);
    } else {
        strcpy((char *)rt_ptr(guest_buf), "0.0.0.0");
    }
    RET(guest_buf);
}

static void ws_gethostname(X86Ctx *ctx)
{
    uint32_t buf = A(0);
    int len = (int)A(1);
    if (!buf || len <= 0) {
        tls_wsa_err = 10014;
        RET(WIN_SOCKET_ERROR);
        return;
    }
    char host[256] = "Odin3";
    if (gethostname(host, sizeof(host) - 1) != 0 || !host[0] || !strcmp(host, "localhost")) {
        snprintf(host, sizeof(host), "OpenGrimDawn-Android");
    }
    if ((int)strlen(host) + 1 > len) {
        tls_wsa_err = 10014;
        RET(WIN_SOCKET_ERROR);
        return;
    }
    strcpy((char *)rt_ptr(buf), host);
    tls_wsa_err = 0;
    RET(0);
}

static void ws_socket(X86Ctx *ctx)
{
    int af = win_af_to_host((int)A(0));
    int type = (int)A(1) & 0xF;
    int proto = (int)A(2);
    int fd = socket(af, type, proto);
    if (fd < 0) {
        set_wsa_err_from_errno(errno);
        rt_log("OGD_NET: socket(af=%d, type=%d, proto=%d) failed errno=%d", af, type, proto, errno);
        RET(WIN_INVALID_SOCKET);
        return;
    }
    uint32_t h = alloc_sock(fd, af, type);
    if (h == WIN_INVALID_SOCKET) {
        close(fd);
        tls_wsa_err = 10024;
        RET(WIN_INVALID_SOCKET);
        return;
    }
    rt_log("OGD_NET: socket(af=%d, type=%d, proto=%d) -> %#x (fd=%d)", af, type, proto, h, fd);
    tls_wsa_err = 0;
    RET(h);
}

static void ws_closesocket(X86Ctx *ctx)
{
    uint32_t h = A(0);
    if (h < OGD_SOCK_BASE || h >= OGD_SOCK_BASE + OGD_MAX_SOCKS) {
        tls_wsa_err = 10038;
        RET(WIN_SOCKET_ERROR);
        return;
    }
    uint32_t idx = h - OGD_SOCK_BASE;
    pthread_mutex_lock(&g_sock_mu);
    int fd = g_socks[idx].in_use ? g_socks[idx].fd : -1;
    g_socks[idx].in_use = 0;
    g_socks[idx].fd = -1;
    pthread_mutex_unlock(&g_sock_mu);
    if (fd < 0) {
        tls_wsa_err = 10038;
        RET(WIN_SOCKET_ERROR);
        return;
    }
    close(fd);
    tls_wsa_err = 0;
    RET(0);
}

static void ws_shutdown(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    if (shutdown(fd, (int)A(1)) != 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
    tls_wsa_err = 0;
    RET(0);
}

static void ws_bind(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    struct sockaddr_storage ss;
    socklen_t slen = win_to_host_sa(A(1), (int)A(2), &ss);
    if (!slen) { tls_wsa_err = 10022; RET(WIN_SOCKET_ERROR); return; }
    if (bind(fd, (const struct sockaddr *)&ss, slen) != 0) {
        set_wsa_err_from_errno(errno);
        rt_log("OGD_NET: bind(%#x, fd=%d) failed errno=%d (wsa=%u)", A(0), fd, errno, tls_wsa_err);
        RET(WIN_SOCKET_ERROR);
        return;
    }
    if (ss.ss_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)&ss;
        rt_log("OGD_NET: bind(%#x, fd=%d) OK ip=%s port=%u", A(0), fd, inet_ntoa(in->sin_addr), ntohs(in->sin_port));
    }
    tls_wsa_err = 0;
    RET(0);
}

static void ws_listen(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    if (listen(fd, (int)A(1)) != 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
    tls_wsa_err = 0;
    RET(0);
}

static void ws_accept(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_INVALID_SOCKET); return; }
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    int cfd = accept(fd, (struct sockaddr *)&ss, &slen);
    if (cfd < 0) { set_wsa_err_from_errno(errno); RET(WIN_INVALID_SOCKET); return; }
    uint32_t h = alloc_sock(cfd, ss.ss_family, SOCK_STREAM);
    if (h == WIN_INVALID_SOCKET) { close(cfd); tls_wsa_err = 10024; RET(WIN_INVALID_SOCKET); return; }
    if (A(1) && A(2)) host_to_win_sa((const struct sockaddr *)&ss, slen, A(1), A(2));
    tls_wsa_err = 0;
    RET(h);
}

static void ws_connect(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    struct sockaddr_storage ss;
    socklen_t slen = win_to_host_sa(A(1), (int)A(2), &ss);
    if (!slen) { tls_wsa_err = 10022; RET(WIN_SOCKET_ERROR); return; }
    if (connect(fd, (const struct sockaddr *)&ss, slen) != 0) {
        set_wsa_err_from_errno(errno);
        RET(WIN_SOCKET_ERROR);
        return;
    }
    tls_wsa_err = 0;
    RET(0);
}

static void ws_getsockname(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getsockname(fd, (struct sockaddr *)&ss, &slen) != 0) {
        set_wsa_err_from_errno(errno);
        RET(WIN_SOCKET_ERROR);
        return;
    }
    host_to_win_sa((const struct sockaddr *)&ss, slen, A(1), A(2));
    tls_wsa_err = 0;
    RET(0);
}

static void ws_getpeername(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getpeername(fd, (struct sockaddr *)&ss, &slen) != 0) {
        set_wsa_err_from_errno(errno);
        RET(WIN_SOCKET_ERROR);
        return;
    }
    host_to_win_sa((const struct sockaddr *)&ss, slen, A(1), A(2));
    tls_wsa_err = 0;
    RET(0);
}

static void ws_send(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    uint32_t buf = A(1);
    int len = (int)A(2);
    int flags = (int)A(3) | MSG_NOSIGNAL;
    ssize_t rc = send(fd, buf ? rt_ptr(buf) : NULL, (size_t)(len > 0 ? len : 0), flags);
    if (rc < 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
    tls_wsa_err = 0;
    RET((uint32_t)rc);
}

static void ws_sendto(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    uint32_t buf = A(1);
    int len = (int)A(2);
    int flags = (int)A(3) | MSG_NOSIGNAL;
    struct sockaddr_storage ss;
    socklen_t slen = 0;
    if (A(4) && (int)A(5) > 0) slen = win_to_host_sa(A(4), (int)A(5), &ss);
    ssize_t rc = sendto(fd, buf ? rt_ptr(buf) : NULL, (size_t)(len > 0 ? len : 0), flags,
                        slen ? (const struct sockaddr *)&ss : NULL, slen);
    if (rc < 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
    tls_wsa_err = 0;
    RET((uint32_t)rc);
}

static void ws_recv(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    uint32_t buf = A(1);
    int len = (int)A(2);
    int flags = (int)A(3);
    ssize_t rc = recv(fd, buf ? rt_ptr(buf) : NULL, (size_t)(len > 0 ? len : 0), flags);
    if (rc < 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
    tls_wsa_err = 0;
    RET((uint32_t)rc);
}

static void ws_recvfrom(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    uint32_t buf = A(1);
    int len = (int)A(2);
    int flags = (int)A(3);
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    ssize_t rc = recvfrom(fd, buf ? rt_ptr(buf) : NULL, (size_t)(len > 0 ? len : 0), flags,
                          A(4) ? (struct sockaddr *)&ss : NULL, A(4) ? &slen : NULL);
    if (rc < 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
    if (A(4) && A(5)) host_to_win_sa((const struct sockaddr *)&ss, slen, A(4), A(5));
    tls_wsa_err = 0;
    RET((uint32_t)rc);
}

static int translate_sockopt(int wlevel, int wopt, int *hlevel, int *hopt)
{
    if (wlevel == WIN_SOL_SOCKET) {
        *hlevel = SOL_SOCKET;
        switch (wopt) {
            case 0x0001: *hopt = SO_DEBUG;     return 1;
            case 0x0004: *hopt = SO_REUSEADDR; return 1;
            case 0x0008: *hopt = SO_KEEPALIVE; return 1;
            case 0x0010: *hopt = SO_DONTROUTE; return 1;
            case 0x0020: *hopt = SO_BROADCAST; return 1;
            case 0x0080: *hopt = SO_LINGER;    return 1;
            case 0x0100: *hopt = SO_OOBINLINE; return 1;
            case 0x1001: *hopt = SO_SNDBUF;    return 1;
            case 0x1002: *hopt = SO_RCVBUF;    return 1;
            case 0x1005: *hopt = SO_SNDTIMEO;  return 1;
            case 0x1006: *hopt = SO_RCVTIMEO;  return 1;
            case 0x1007: *hopt = SO_ERROR;     return 1;
            case 0x1008: *hopt = SO_TYPE;      return 1;
            default:     return 0;
        }
    }
    if (wlevel == IPPROTO_TCP) {
        *hlevel = IPPROTO_TCP;
        if (wopt == 1) { *hopt = TCP_NODELAY; return 1; }
        return 0;
    }
    if (wlevel == IPPROTO_IP) {
        *hlevel = IPPROTO_IP;
        switch (wopt) {
            case 4:  *hopt = IP_TTL;             return 1;
            case 9:  *hopt = IP_MULTICAST_IF;    return 1;
            case 10: *hopt = IP_MULTICAST_TTL;   return 1;
            case 11: *hopt = IP_MULTICAST_LOOP;  return 1;
            case 12: *hopt = IP_ADD_MEMBERSHIP;  return 1;
            case 13: *hopt = IP_DROP_MEMBERSHIP; return 1;
#ifdef IP_MTU_DISCOVER
            case 14: *hopt = IP_MTU_DISCOVER;    return 1;
#elif defined(IP_DONTFRAG)
            case 14: *hopt = IP_DONTFRAG;        return 1;
#endif
            default: return 0;
        }
    }
    return 0;
}

static void ws_setsockopt(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    int wlevel = (int)A(1), wopt = (int)A(2);
    uint32_t optval = A(3);
    int optlen = (int)A(4);
    int hlevel = 0, hopt = 0;
    if (!translate_sockopt(wlevel, wopt, &hlevel, &hopt)) {
        tls_wsa_err = 0;
        RET(0);
        return;
    }
    if (wlevel == WIN_SOL_SOCKET && (wopt == 0x1005 || wopt == 0x1006) && optval && optlen >= 4) {
        uint32_t ms = ld32(optval);
        struct timeval tv = {(long)(ms / 1000u), (long)((ms % 1000u) * 1000u)};
        if (setsockopt(fd, hlevel, hopt, &tv, sizeof(tv)) != 0) {
            set_wsa_err_from_errno(errno);
            RET(WIN_SOCKET_ERROR);
            return;
        }
        tls_wsa_err = 0;
        RET(0);
        return;
    }
    if (wlevel == WIN_SOL_SOCKET && wopt == 0x0080 && optval && optlen >= 4) {
        struct linger lg = {(int)ld16(optval), (int)ld16(optval + 2)};
        if (setsockopt(fd, hlevel, hopt, &lg, sizeof(lg)) != 0) {
            set_wsa_err_from_errno(errno);
            RET(WIN_SOCKET_ERROR);
            return;
        }
        tls_wsa_err = 0;
        RET(0);
        return;
    }
#ifdef IP_MTU_DISCOVER
    if (wlevel == IPPROTO_IP && wopt == 14 && optval && optlen >= 4) {
        int val = ld32(optval) ? IP_PMTUDISC_DO : IP_PMTUDISC_DONT;
        if (setsockopt(fd, IPPROTO_IP, IP_MTU_DISCOVER, &val, sizeof(val)) != 0) {
            set_wsa_err_from_errno(errno);
            RET(WIN_SOCKET_ERROR);
            return;
        }
        tls_wsa_err = 0;
        RET(0);
        return;
    }
#elif defined(IP_DONTFRAG)
    if (wlevel == IPPROTO_IP && wopt == 14 && optval && optlen >= 4) {
        int val = ld32(optval) ? 1 : 0;
        if (setsockopt(fd, IPPROTO_IP, IP_DONTFRAG, &val, sizeof(val)) != 0) {
            set_wsa_err_from_errno(errno);
            RET(WIN_SOCKET_ERROR);
            return;
        }
        tls_wsa_err = 0;
        RET(0);
        return;
    }
#endif
    if (setsockopt(fd, hlevel, hopt, optval ? rt_ptr(optval) : NULL, (socklen_t)(optlen > 0 ? optlen : 0)) != 0) {
        set_wsa_err_from_errno(errno);
        RET(WIN_SOCKET_ERROR);
        return;
    }
    tls_wsa_err = 0;
    RET(0);
}

static void ws_getsockopt(X86Ctx *ctx)
{
    int fd = lookup_sock(A(0), NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    int wlevel = (int)A(1), wopt = (int)A(2);
    uint32_t optval = A(3), optlen_p = A(4);
    int hlevel = 0, hopt = 0;
    if (!optval || !optlen_p) { tls_wsa_err = 10014; RET(WIN_SOCKET_ERROR); return; }
    if (!translate_sockopt(wlevel, wopt, &hlevel, &hopt)) {
        tls_wsa_err = 10042;
        RET(WIN_SOCKET_ERROR);
        return;
    }
    if (wlevel == WIN_SOL_SOCKET && (wopt == 0x1005 || wopt == 0x1006)) {
        struct timeval tv = {0, 0};
        socklen_t sl = sizeof(tv);
        if (getsockopt(fd, hlevel, hopt, &tv, &sl) != 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
        uint32_t ms = (uint32_t)(tv.tv_sec * 1000L + tv.tv_usec / 1000L);
        st32(optval, ms);
        st32(optlen_p, 4);
        tls_wsa_err = 0;
        RET(0);
        return;
    }
    socklen_t sl = (socklen_t)lds32(optlen_p);
    int rc = getsockopt(fd, hlevel, hopt, rt_ptr(optval), &sl);
    if (rc != 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
    if (wlevel == WIN_SOL_SOCKET && wopt == 0x1007 && sl >= 4) {
        int herr = lds32(optval);
        st32(optval, map_errno_to_wsa(herr));
    }
    st32(optlen_p, (uint32_t)sl);
    tls_wsa_err = 0;
    RET(0);
}

static int sock_set_nonblock(uint32_t h, int fd, int nb)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, nb ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK)) < 0) {
        set_wsa_err_from_errno(errno);
        return -1;
    }
    pthread_mutex_lock(&g_sock_mu);
    g_socks[h - OGD_SOCK_BASE].nonblock = nb ? 1 : 0;
    pthread_mutex_unlock(&g_sock_mu);
    return 0;
}

static void ws_ioctlsocket(X86Ctx *ctx)
{
    uint32_t h = A(0);
    int fd = lookup_sock(h, NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    uint32_t cmd = A(1), argp = A(2);
    if (!argp) { tls_wsa_err = 10014; RET(WIN_SOCKET_ERROR); return; }
    if (cmd == 0x8004667Eu) { /* FIONBIO */
        if (sock_set_nonblock(h, fd, ld32(argp) != 0) != 0) {
            RET(WIN_SOCKET_ERROR);
            return;
        }
        tls_wsa_err = 0;
        RET(0);
        return;
    }
    if (cmd == 0x4004667Fu) { /* FIONREAD */
        int avail = 0;
        if (ioctl(fd, FIONREAD, &avail) != 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
        st32(argp, (uint32_t)avail);
        tls_wsa_err = 0;
        RET(0);
        return;
    }
    tls_wsa_err = 10022;
    RET(WIN_SOCKET_ERROR);
}

static void ws_WSAIoctl(X86Ctx *ctx)
{
    uint32_t h = A(0);
    int fd = lookup_sock(h, NULL);
    if (fd < 0) { tls_wsa_err = 10038; RET(WIN_SOCKET_ERROR); return; }
    uint32_t code = A(1), inb = A(2), outb = A(4), cb = A(6);
    if (cb) st32(cb, 0);
    if (code == 0x9800000Cu) { /* SIO_UDP_CONNRESET */
        tls_wsa_err = 0;
        RET(0);
        return;
    }
    if (code == 0x8004667Eu && inb) { /* FIONBIO */
        if (sock_set_nonblock(h, fd, ld32(inb) != 0) != 0) {
            RET(WIN_SOCKET_ERROR);
            return;
        }
        tls_wsa_err = 0;
        RET(0);
        return;
    }
    if (code == 0x4004667Fu && outb) { /* FIONREAD */
        int avail = 0;
        if (ioctl(fd, FIONREAD, &avail) != 0) { set_wsa_err_from_errno(errno); RET(WIN_SOCKET_ERROR); return; }
        st32(outb, (uint32_t)avail);
        if (cb) st32(cb, 4);
        tls_wsa_err = 0;
        RET(0);
        return;
    }
    tls_wsa_err = 0;
    RET(0);
}

static void ws_select(X86Ctx *ctx)
{
    uint32_t r_p = A(1), w_p = A(2), e_p = A(3), tv_p = A(4);
    int timeout_ms = -1;
    if (tv_p) {
        int32_t sec = lds32(tv_p);
        int32_t usec = lds32(tv_p + 4);
        if (sec < 0) sec = 0;
        if (usec < 0) usec = 0;
        int64_t ms64 = (int64_t)sec * 1000LL + (int64_t)(usec / 1000);
        timeout_ms = (ms64 > 0x7FFFFFFFLL) ? 0x7FFFFFFF : (int)ms64;
    }

    struct pollfd pfds[192];
    uint32_t handles[192];
    uint8_t set_mask[192]; /* bit0=R, bit1=W, bit2=E */
    int npfds = 0;

    uint32_t set_ptrs[3] = {r_p, w_p, e_p};
    for (int s = 0; s < 3; ++s) {
        if (!set_ptrs[s]) continue;
        uint32_t cnt = ld32(set_ptrs[s]);
        if (cnt > 64) cnt = 64;
        for (uint32_t i = 0; i < cnt; ++i) {
            uint32_t h = ld32(set_ptrs[s] + 4 + 4 * i);
            int fd = lookup_sock(h, NULL);
            if (fd < 0) {
                tls_wsa_err = 10038;
                RET(WIN_SOCKET_ERROR);
                return;
            }
            int found = -1;
            for (int j = 0; j < npfds; ++j) {
                if (handles[j] == h) { found = j; break; }
            }
            if (found < 0 && npfds < 192) {
                found = npfds++;
                handles[found] = h;
                pfds[found].fd = fd;
                pfds[found].events = 0;
                pfds[found].revents = 0;
                set_mask[found] = 0;
            }
            if (found >= 0) {
                set_mask[found] |= (uint8_t)(1u << s);
                if (s == 0) pfds[found].events |= POLLIN;
                else if (s == 1) pfds[found].events |= POLLOUT;
            }
        }
    }

    if (npfds == 0) {
        if (timeout_ms > 0) usleep((useconds_t)(timeout_ms > 1000 ? 1000000 : timeout_ms * 1000));
        if (r_p) st32(r_p, 0);
        if (w_p) st32(w_p, 0);
        if (e_p) st32(e_p, 0);
        tls_wsa_err = 0;
        RET(0);
        return;
    }

    int rc = poll(pfds, (nfds_t)npfds, timeout_ms);
    if (rc < 0) {
        set_wsa_err_from_errno(errno);
        RET(WIN_SOCKET_ERROR);
        return;
    }

    uint32_t r_out = 0, w_out = 0, e_out = 0;
    uint32_t ready_total = 0;
    for (int i = 0; i < npfds; ++i) {
        short rev = pfds[i].revents;
        if ((set_mask[i] & 1u) && (rev & (POLLIN | POLLHUP | POLLERR))) {
            st32(r_p + 4 + 4 * r_out++, handles[i]);
            ready_total++;
        }
        if ((set_mask[i] & 2u) && (rev & POLLOUT)) {
            st32(w_p + 4 + 4 * w_out++, handles[i]);
            ready_total++;
        }
        if ((set_mask[i] & 4u) && (rev & (POLLERR | POLLNVAL))) {
            st32(e_p + 4 + 4 * e_out++, handles[i]);
            ready_total++;
        }
    }
    if (r_p) st32(r_p, r_out);
    if (w_p) st32(w_p, w_out);
    if (e_p) st32(e_p, e_out);
    tls_wsa_err = 0;
    RET(ready_total);
}

static void ws_WSAAddressToStringA(X86Ctx *ctx)
{
    uint32_t sa_p = A(0), buf_p = A(3), len_p = A(4);
    if (!sa_p || !buf_p || !len_p) { tls_wsa_err = 10014; RET(WIN_SOCKET_ERROR); return; }
    struct sockaddr_storage ss;
    socklen_t sl = win_to_host_sa(sa_p, (int)A(1), &ss);
    if (!sl) { tls_wsa_err = 10022; RET(WIN_SOCKET_ERROR); return; }
    char tmp[128] = "";
    if (ss.ss_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)&ss;
        char ip[64];
        inet_ntop(AF_INET, &in->sin_addr, ip, sizeof(ip));
        if (in->sin_port) snprintf(tmp, sizeof(tmp), "%s:%u", ip, ntohs(in->sin_port));
        else snprintf(tmp, sizeof(tmp), "%s", ip);
    } else if (ss.ss_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)&ss;
        char ip[64];
        inet_ntop(AF_INET6, &in6->sin6_addr, ip, sizeof(ip));
        if (in6->sin6_port) snprintf(tmp, sizeof(tmp), "[%s]:%u", ip, ntohs(in6->sin6_port));
        else snprintf(tmp, sizeof(tmp), "%s", ip);
    }
    uint32_t need = (uint32_t)strlen(tmp) + 1u;
    uint32_t cap = ld32(len_p);
    st32(len_p, need);
    if (cap < need) { tls_wsa_err = 10014; RET(WIN_SOCKET_ERROR); return; }
    memcpy(rt_ptr(buf_p), tmp, need);
    tls_wsa_err = 0;
    RET(0);
}

static void ws_getaddrinfo(X86Ctx *ctx)
{
    const char *node = A(0) ? rt_str(A(0)) : NULL;
    const char *service = A(1) ? rt_str(A(1)) : NULL;
    uint32_t hints_p = A(2), res_p = A(3);
    if (!res_p) { RET(10014); return; }
    st32(res_p, 0);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    if (hints_p) {
        hints.ai_flags = lds32(hints_p + 0);
        hints.ai_family = win_af_to_host(lds32(hints_p + 4));
        hints.ai_socktype = lds32(hints_p + 8);
        hints.ai_protocol = lds32(hints_p + 12);
    }

    struct addrinfo *host_res = NULL;
    int rc = getaddrinfo(node, service, hints_p ? &hints : NULL, &host_res);
    if (rc != 0 || !host_res) {
        uint32_t werr = 11001; /* WSAHOST_NOT_FOUND */
        tls_wsa_err = werr;
        RET(werr);
        return;
    }

    uint32_t head = 0, prev = 0;
    for (struct addrinfo *it = host_res; it; it = it->ai_next) {
        uint32_t gnode = rt_heap_alloc(32, 0);
        uint32_t gsa = (it->ai_addr && it->ai_addrlen > 0) ? rt_heap_alloc((uint32_t)it->ai_addrlen, 0) : 0;
        if (gsa) {
            memcpy(rt_ptr(gsa), it->ai_addr, it->ai_addrlen);
            st16(gsa, (uint16_t)host_af_to_win((int)it->ai_addr->sa_family));
        }
        uint32_t gcanon = 0;
        if (it->ai_canonname) {
            size_t cn = strlen(it->ai_canonname) + 1;
            gcanon = rt_heap_alloc((uint32_t)cn, 0);
            memcpy(rt_ptr(gcanon), it->ai_canonname, cn);
        }
        st32(gnode + 0,  (uint32_t)it->ai_flags);
        st32(gnode + 4,  (uint32_t)host_af_to_win(it->ai_family));
        st32(gnode + 8,  (uint32_t)it->ai_socktype);
        st32(gnode + 12, (uint32_t)it->ai_protocol);
        st32(gnode + 16, (uint32_t)it->ai_addrlen);
        st32(gnode + 20, gcanon);
        st32(gnode + 24, gsa);
        st32(gnode + 28, 0);
        if (!head) head = gnode;
        if (prev) st32(prev + 28, gnode);
        prev = gnode;
    }
    freeaddrinfo(host_res);
    st32(res_p, head);
    tls_wsa_err = 0;
    RET(0);
}

static void ws_freeaddrinfo(X86Ctx *ctx) { (void)ctx; RET(0); }

static void ws_getnameinfo(X86Ctx *ctx)
{
    uint32_t sa_p = A(0), host_p = A(2), serv_p = A(4);
    int slen = (int)A(1);
    socklen_t hl = (socklen_t)A(3), sl = (socklen_t)A(5);
    int flags = (int)A(6);
    struct sockaddr_storage ss;
    socklen_t hsl = win_to_host_sa(sa_p, slen, &ss);
    if (!hsl) { RET(10022); return; }
    int rc = getnameinfo((const struct sockaddr *)&ss, hsl,
                         host_p ? (char *)rt_ptr(host_p) : NULL, hl,
                         serv_p ? (char *)rt_ptr(serv_p) : NULL, sl, flags);
    if (rc != 0) {
        tls_wsa_err = 11001;
        RET(11001);
        return;
    }
    tls_wsa_err = 0;
    RET(0);
}

/* ---- iphlpapi.dll real interface enumeration ---- */

typedef struct {
    uint32_t addr;
    uint32_t mask;
    uint32_t bcast;
    uint32_t index;
    int is_loopback;
    char name[32];
} OgdIpv4If;

static int collect_ipv4_ifs(OgdIpv4If *out, int cap)
{
    struct ifaddrs *ifa = NULL;
    if (getifaddrs(&ifa) != 0 || !ifa) return 0;

    int count = 0;
    /* Pass 0: active non-loopback IPv4 interfaces; Pass 1: loopback */
    for (int pass = 0; pass < 2 && count < cap; ++pass) {
        for (struct ifaddrs *p = ifa; p && count < cap; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
            if (!(p->ifa_flags & IFF_UP)) continue;
            int is_lo = (p->ifa_flags & IFF_LOOPBACK) != 0;
            if ((pass == 0 && is_lo) || (pass == 1 && !is_lo)) continue;
            const struct sockaddr_in *in = (const struct sockaddr_in *)p->ifa_addr;
            uint32_t mask = 0x00FFFFFFu;
            if (p->ifa_netmask && p->ifa_netmask->sa_family == AF_INET) {
                mask = ((const struct sockaddr_in *)p->ifa_netmask)->sin_addr.s_addr;
            }
            out[count].addr = in->sin_addr.s_addr;
            out[count].mask = mask;
            out[count].bcast = in->sin_addr.s_addr | ~mask;
            out[count].index = (uint32_t)(count + 1);
            out[count].is_loopback = is_lo;
            snprintf(out[count].name, sizeof(out[count].name), "%s", p->ifa_name ? p->ifa_name : "eth0");
            count++;
        }
    }
    freeifaddrs(ifa);
    return count;
}

static void ip_GetIpAddrTable(X86Ctx *ctx)
{
    uint32_t tbl_p = A(0), size_p = A(1);
    if (!size_p) { RET(87 /* ERROR_INVALID_PARAMETER */); return; }

    OgdIpv4If ifs[16];
    int n = collect_ipv4_ifs(ifs, 16);
    uint32_t need = 4u + (uint32_t)n * 24u;
    uint32_t avail = ld32(size_p);
    st32(size_p, need);
    if (!tbl_p || avail < need) {
        RET(122 /* ERROR_INSUFFICIENT_BUFFER */);
        return;
    }

    st32(tbl_p, (uint32_t)n);
    for (int i = 0; i < n; ++i) {
        uint32_t row = tbl_p + 4u + (uint32_t)i * 24u;
        st32(row + 0,  ifs[i].addr);
        st32(row + 4,  ifs[i].index);
        st32(row + 8,  ifs[i].mask);
        st32(row + 12, ifs[i].bcast);
        st32(row + 16, 65535u); /* dwReasmSize */
        st16(row + 20, 0);
        st16(row + 22, 0x0001u); /* MIB_IPADDR_PRIMARY */
    }
    RET(0);
}

static void ip_GetAdaptersAddresses(X86Ctx *ctx)
{
    uint32_t buf_p = A(3), size_p = A(4);
    if (!size_p) { RET(87); return; }

    OgdIpv4If ifs[16];
    int n = collect_ipv4_ifs(ifs, 16);
    if (n == 0) {
        RET(232 /* ERROR_NO_DATA */);
        return;
    }

    /* Per adapter in guest memory: IP_ADAPTER_ADDRESSES_LH (168) + IP_ADAPTER_UNICAST_ADDRESS_LH (64) + sockaddr_in (16) + strings (64) = 312 bytes */
    const uint32_t stride = 320u;
    uint32_t need = (uint32_t)n * stride;
    uint32_t avail = ld32(size_p);
    st32(size_p, need);
    if (!buf_p || avail < need) {
        RET(111 /* ERROR_BUFFER_OVERFLOW */);
        return;
    }

    memset(rt_ptr(buf_p), 0, need);
    for (int i = 0; i < n; ++i) {
        uint32_t aa = buf_p + (uint32_t)i * stride;
        uint32_t next_aa = (i + 1 < n) ? (aa + stride) : 0u;
        uint32_t ua = aa + 168u;
        uint32_t sa = ua + 64u;
        uint32_t name_a = sa + 16u;
        uint32_t name_w = name_a + 32u;

        snprintf((char *)rt_ptr(name_a), 32, "%s", ifs[i].name);
        for (int c = 0; c < 15 && ifs[i].name[c]; ++c) {
            st16(name_w + (uint32_t)c * 2u, (uint16_t)(unsigned char)ifs[i].name[c]);
        }

        st16(sa + 0, AF_INET);
        st32(sa + 4, ifs[i].addr);

        /* Minimal Win32 IP_ADAPTER_UNICAST_ADDRESS (32-bit) */
        st32(ua + 0, 48);               /* Length */
        st32(ua + 4, 0x00000004u);      /* Flags = IP_ADAPTER_ADDRESS_DNS_ELIGIBLE */
        st32(ua + 8, 0);                /* Next */
        st32(ua + 12, sa);              /* Address.lpSockaddr */
        st32(ua + 16, 16);              /* Address.iSockaddrLength */
        st32(ua + 20, 4);               /* PrefixOrigin = Manual */
        st32(ua + 24, 4);               /* SuffixOrigin = Manual */
        st32(ua + 28, 4);               /* DadState = IpDadStatePreferred */
        st32(ua + 32, 86400);
        st32(ua + 36, 86400);
        st32(ua + 40, 86400);

        /* Minimal Win32 IP_ADAPTER_ADDRESSES (32-bit) */
        st32(aa + 0,  168);             /* Length */
        st32(aa + 4,  ifs[i].index);    /* IfIndex */
        st32(aa + 8,  next_aa);         /* Next */
        st32(aa + 12, name_a);          /* AdapterName */
        st32(aa + 16, ua);              /* FirstUnicastAddress */
        st32(aa + 40, name_w);          /* Description */
        st32(aa + 44, name_w);          /* FriendlyName */
        st32(aa + 64, 0x00000008u);     /* Flags = IPV4_ENABLED */
        st32(aa + 68, 1500);            /* Mtu */
        st32(aa + 72, ifs[i].is_loopback ? 24u : 71u); /* IfType: SOFTWARE_LOOPBACK / IEEE80211 */
        st32(aa + 76, 1u);              /* OperStatus = IfOperStatusUp */
    }
    RET(0);
}

static void ip_GetBestRoute(X86Ctx *ctx)
{
    uint32_t route_p = A(2);
    if (!route_p) { RET(87); return; }
    memset(rt_ptr(route_p), 0, 56);
    OgdIpv4If ifs[4];
    int n = collect_ipv4_ifs(ifs, 4);
    if (n > 0) {
        st32(route_p + 12, ifs[0].index); /* dwForwardIfIndex */
        st32(route_p + 16, 3);            /* dwForwardType = DIRECT */
    }
    RET(0);
}

static const HleDef ogd_winsock_defs[] = {
    /* ws2_32.dll by ordinal */
    {"ws2_32.dll", "#1",   ws_accept,          3},
    {"ws2_32.dll", "#2",   ws_bind,            3},
    {"ws2_32.dll", "#3",   ws_closesocket,     1},
    {"ws2_32.dll", "#4",   ws_connect,         3},
    {"ws2_32.dll", "#5",   ws_getpeername,     3},
    {"ws2_32.dll", "#6",   ws_getsockname,     3},
    {"ws2_32.dll", "#7",   ws_getsockopt,      5},
    {"ws2_32.dll", "#8",   ws_htonl,           1},
    {"ws2_32.dll", "#9",   ws_htons,           1},
    {"ws2_32.dll", "#10",  ws_ioctlsocket,     3},
    {"ws2_32.dll", "#11",  ws_inet_addr,       1},
    {"ws2_32.dll", "#12",  ws_inet_ntoa,       1},
    {"ws2_32.dll", "#13",  ws_listen,          2},
    {"ws2_32.dll", "#14",  ws_ntohl,           1},
    {"ws2_32.dll", "#15",  ws_ntohs,           1},
    {"ws2_32.dll", "#16",  ws_recv,            4},
    {"ws2_32.dll", "#17",  ws_recvfrom,        6},
    {"ws2_32.dll", "#18",  ws_select,          5},
    {"ws2_32.dll", "#19",  ws_send,            4},
    {"ws2_32.dll", "#20",  ws_sendto,          6},
    {"ws2_32.dll", "#21",  ws_setsockopt,      5},
    {"ws2_32.dll", "#22",  ws_shutdown,        2},
    {"ws2_32.dll", "#23",  ws_socket,          3},
    {"ws2_32.dll", "#57",  ws_gethostname,     2},
    {"ws2_32.dll", "#111", ws_WSAGetLastError, 0},
    {"ws2_32.dll", "#112", ws_WSASetLastError, 1},
    {"ws2_32.dll", "#115", ws_WSAStartup,      2},
    {"ws2_32.dll", "#116", ws_WSACleanup,      0},

    /* ws2_32.dll by name */
    {"ws2_32.dll", "WSAAddressToStringA", ws_WSAAddressToStringA, 5},
    {"ws2_32.dll", "WSACleanup",          ws_WSACleanup,          0},
    {"ws2_32.dll", "WSAGetLastError",     ws_WSAGetLastError,     0},
    {"ws2_32.dll", "WSAIoctl",            ws_WSAIoctl,            9},
    {"ws2_32.dll", "WSASetLastError",     ws_WSASetLastError,     1},
    {"ws2_32.dll", "WSAStartup",          ws_WSAStartup,          2},
    {"ws2_32.dll", "accept",              ws_accept,              3},
    {"ws2_32.dll", "bind",                ws_bind,                3},
    {"ws2_32.dll", "closesocket",         ws_closesocket,         1},
    {"ws2_32.dll", "connect",             ws_connect,             3},
    {"ws2_32.dll", "freeaddrinfo",        ws_freeaddrinfo,        1},
    {"ws2_32.dll", "getaddrinfo",         ws_getaddrinfo,         4},
    {"ws2_32.dll", "gethostname",         ws_gethostname,         2},
    {"ws2_32.dll", "getnameinfo",         ws_getnameinfo,         7},
    {"ws2_32.dll", "getpeername",         ws_getpeername,         3},
    {"ws2_32.dll", "getsockname",         ws_getsockname,         3},
    {"ws2_32.dll", "getsockopt",          ws_getsockopt,          5},
    {"ws2_32.dll", "htonl",               ws_htonl,               1},
    {"ws2_32.dll", "htons",               ws_htons,               1},
    {"ws2_32.dll", "inet_addr",           ws_inet_addr,           1},
    {"ws2_32.dll", "inet_ntoa",           ws_inet_ntoa,           1},
    {"ws2_32.dll", "ioctlsocket",         ws_ioctlsocket,         3},
    {"ws2_32.dll", "listen",              ws_listen,              2},
    {"ws2_32.dll", "ntohl",               ws_ntohl,               1},
    {"ws2_32.dll", "ntohs",               ws_ntohs,               1},
    {"ws2_32.dll", "recv",                ws_recv,                4},
    {"ws2_32.dll", "recvfrom",            ws_recvfrom,            6},
    {"ws2_32.dll", "select",              ws_select,              5},
    {"ws2_32.dll", "send",                ws_send,                4},
    {"ws2_32.dll", "sendto",              ws_sendto,              6},
    {"ws2_32.dll", "setsockopt",          ws_setsockopt,          5},
    {"ws2_32.dll", "shutdown",            ws_shutdown,            2},
    {"ws2_32.dll", "socket",              ws_socket,              3},

    /* wsock32.dll core ordinals */
    {"wsock32.dll", "#2",   ws_bind,            3},
    {"wsock32.dll", "#3",   ws_closesocket,     1},
    {"wsock32.dll", "#4",   ws_connect,         3},
    {"wsock32.dll", "#6",   ws_getsockname,     3},
    {"wsock32.dll", "#7",   ws_getsockopt,      5},
    {"wsock32.dll", "#8",   ws_htonl,           1},
    {"wsock32.dll", "#9",   ws_htons,           1},
    {"wsock32.dll", "#10",  ws_ioctlsocket,     3},
    {"wsock32.dll", "#11",  ws_inet_addr,       1},
    {"wsock32.dll", "#12",  ws_inet_ntoa,       1},
    {"wsock32.dll", "#14",  ws_ntohl,           1},
    {"wsock32.dll", "#15",  ws_ntohs,           1},
    {"wsock32.dll", "#16",  ws_recv,            4},
    {"wsock32.dll", "#17",  ws_recvfrom,        6},
    {"wsock32.dll", "#18",  ws_select,          5},
    {"wsock32.dll", "#19",  ws_send,            4},
    {"wsock32.dll", "#20",  ws_sendto,          6},
    {"wsock32.dll", "#21",  ws_setsockopt,      5},
    {"wsock32.dll", "#22",  ws_shutdown,        2},
    {"wsock32.dll", "#23",  ws_socket,          3},
    {"wsock32.dll", "#57",  ws_gethostname,     2},
    {"wsock32.dll", "#111", ws_WSAGetLastError, 0},
    {"wsock32.dll", "#115", ws_WSAStartup,      2},
    {"wsock32.dll", "#116", ws_WSACleanup,      0},

    /* iphlpapi.dll */
    {"iphlpapi.dll", "GetAdaptersAddresses", ip_GetAdaptersAddresses, 5},
    {"iphlpapi.dll", "GetBestRoute",         ip_GetBestRoute,         3},
    {"iphlpapi.dll", "GetIpAddrTable",       ip_GetIpAddrTable,       3},
};

void ogd_winsock_register(void)
{
    rt_hle_register(ogd_winsock_defs, sizeof(ogd_winsock_defs) / sizeof(*ogd_winsock_defs));
}
