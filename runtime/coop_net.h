// The co-op's small portability layer for sockets, locks, threads and a few file calls (TASK-150: the Windows port).
// coop_relay.c runs both inside the game (linked into the runtime library) and as the stand-alone totk-coop-server, which
// has no runtime and no platform layer, so this is header-only and needs nothing but the OS: POSIX sockets + pthreads on
// Linux, Winsock 2 + Win32 on Windows. coop.c's join path uses the socket part too. On Linux every name maps to the call
// the code made before, so the Linux build does exactly what it did.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <direct.h>
#include <io.h>
#include <process.h>
#undef near   // windows.h's old 16-bit pointer words: the co-op code uses them as names
#undef far
#undef ERROR

typedef SOCKET coop_sock;
typedef int coop_ssize;
#define COOP_SOCK_BAD INVALID_SOCKET
#define COOP_MSG_NOSIGNAL 0        // Winsock never raises SIGPIPE
#define COOP_SHUT_BOTH SD_BOTH
static inline int coop_sock_ok(coop_sock s) { return s != INVALID_SOCKET; }
static inline void coop_sock_close(coop_sock s) { closesocket(s); }
static inline int coop_poll1(coop_sock s, int timeout_ms) {   // > 0: readable (or closed: the recv says which)
    WSAPOLLFD p = {.fd = s, .events = POLLRDNORM};
    return WSAPoll(&p, 1, timeout_ms);
}
static inline coop_ssize coop_send(coop_sock s, const char *b, size_t n) { return send(s, b, n > 0x40000000 ? 0x40000000 : (int)n, 0); }
static inline coop_ssize coop_recv(coop_sock s, char *b, size_t n) { return recv(s, b, n > 0x40000000 ? 0x40000000 : (int)n, 0); }
static inline void coop_sockopt_int(coop_sock s, int level, int name, int v) { setsockopt(s, level, name, (const char *)&v, sizeof v); }
static inline void coop_sock_tune(coop_sock s, int snd_timeout_ms) {
    coop_sockopt_int(s, IPPROTO_TCP, TCP_NODELAY, 1);
    coop_sockopt_int(s, SOL_SOCKET, SO_KEEPALIVE, 1);
    if (snd_timeout_ms > 0) {
        DWORD tv = (DWORD)snd_timeout_ms;
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof tv);
    }
}
// Instant poll wakeup via loopback TCP socketpair (keeps main socket blocking, needs only ws2_32).
typedef struct { coop_sock r, w; volatile LONG pending; } coop_wake_t;
static inline void coop_wake_init(coop_wake_t *wk) {
    wk->r = COOP_SOCK_BAD; wk->w = COOP_SOCK_BAD; wk->pending = 0;
    coop_sock ls = socket(AF_INET, SOCK_STREAM, 0);
    if (!coop_sock_ok(ls)) return;
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = 0, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int alen = sizeof sa;
    if (bind(ls, (struct sockaddr *)&sa, sizeof sa) || listen(ls, 1) ||
        getsockname(ls, (struct sockaddr *)&sa, &alen)) { closesocket(ls); return; }
    coop_sock w = socket(AF_INET, SOCK_STREAM, 0);
    if (!coop_sock_ok(w)) { closesocket(ls); return; }
    if (connect(w, (struct sockaddr *)&sa, sizeof sa)) { closesocket(w); closesocket(ls); return; }
    coop_sock r = accept(ls, NULL, NULL);
    closesocket(ls);
    if (!coop_sock_ok(r)) { closesocket(w); return; }
    u_long nb = 1;
    ioctlsocket(r, FIONBIO, &nb);
    ioctlsocket(w, FIONBIO, &nb);
    coop_sockopt_int(w, IPPROTO_TCP, TCP_NODELAY, 1);
    wk->r = r; wk->w = w;
}
static inline void coop_wake_signal(coop_wake_t *wk) {
    if (!coop_sock_ok(wk->w)) return;
    if (InterlockedExchange(&wk->pending, 1) == 0) { char b = 1; (void)send(wk->w, &b, 1, 0); }
}
static inline void coop_wake_drain(coop_wake_t *wk) {
    if (!coop_sock_ok(wk->r)) return;
    char buf[64];
    while (recv(wk->r, buf, sizeof buf, 0) > 0) {}
    InterlockedExchange(&wk->pending, 0);
}
static inline void coop_wake_close(coop_wake_t *wk) {
    if (coop_sock_ok(wk->r)) closesocket(wk->r);
    if (coop_sock_ok(wk->w)) closesocket(wk->w);
    wk->r = COOP_SOCK_BAD; wk->w = COOP_SOCK_BAD; wk->pending = 0;
}
// Returns: 1 if fd is readable/closed, 0 if woken by wake or timed out, <0 on error.
static inline int coop_poll_wake(coop_sock s, coop_wake_t *wk, int timeout_ms) {
    if (!wk || !coop_sock_ok(wk->r)) return coop_poll1(s, timeout_ms < 5 ? timeout_ms : 5);
    WSAPOLLFD p[2] = {{.fd = s, .events = POLLRDNORM}, {.fd = wk->r, .events = POLLRDNORM}};
    int r = WSAPoll(p, 2, timeout_ms);
    if (r > 0 && (p[1].revents & (POLLRDNORM | POLLHUP | POLLERR))) coop_wake_drain(wk);
    return (r > 0 && (p[0].revents & (POLLRDNORM | POLLHUP | POLLERR))) ? 1 : 0;
}
// Readable (1, also when closed) and writable (2, only when asked for); 0: woken or timed out.
static inline int coop_poll_io(coop_sock s, coop_wake_t *wk, int want_write, int timeout_ms) {
    WSAPOLLFD p[2] = {{.fd = s, .events = (SHORT)(POLLRDNORM | (want_write ? POLLWRNORM : 0))}, {.fd = wk ? wk->r : COOP_SOCK_BAD, .events = POLLRDNORM}};
    int two = wk && coop_sock_ok(wk->r), r = WSAPoll(p, two ? 2 : 1, two || timeout_ms < 5 ? timeout_ms : 5);
    if (r > 0 && two && (p[1].revents & (POLLRDNORM | POLLHUP | POLLERR))) coop_wake_drain(wk);
    if (r <= 0) return 0;
    return ((p[0].revents & (POLLRDNORM | POLLHUP | POLLERR | POLLNVAL)) ? 1 : 0) | ((p[0].revents & POLLWRNORM) ? 2 : 0);
}
static inline int coop_would_block(void) { return WSAGetLastError() == WSAEWOULDBLOCK; }
static inline void coop_sock_nonblock(coop_sock s) { u_long nb = 1; ioctlsocket(s, FIONBIO, &nb); }
// Winsock needs WSAStartup once per process before the first socket; safe to call again (each call counts, never cleaned up:
// the process ends with the sockets)
static inline int coop_net_init(void) {
    static volatile LONG done;
    if (done) return 1;
    WSADATA d;
    if (WSAStartup(MAKEWORD(2, 2), &d)) return 0;
    InterlockedExchange(&done, 1);
    return 1;
}

typedef SRWLOCK coop_mutex;
#define COOP_MUTEX_INIT SRWLOCK_INIT
static inline void coop_mutex_init(coop_mutex *m) { InitializeSRWLock(m); }
static inline void coop_mutex_lock(coop_mutex *m) { AcquireSRWLockExclusive(m); }
static inline void coop_mutex_unlock(coop_mutex *m) { ReleaseSRWLockExclusive(m); }

typedef struct { void (*fn)(void *); void *arg; } CoopStart_;
static inline DWORD WINAPI coop_thread_main_(LPVOID p) {
    CoopStart_ s = *(CoopStart_ *)p;
    HeapFree(GetProcessHeap(), 0, p);
    s.fn(s.arg);
    return 0;
}
// a detached thread running fn(arg); 1 on success
static inline int coop_thread_detached(void (*fn)(void *), void *arg) {
    CoopStart_ *s = HeapAlloc(GetProcessHeap(), 0, sizeof *s);
    if (!s) return 0;
    s->fn = fn, s->arg = arg;
    HANDLE h = CreateThread(NULL, 0, coop_thread_main_, s, 0, NULL);
    if (!h) { HeapFree(GetProcessHeap(), 0, s); return 0; }
    CloseHandle(h);
    return 1;
}
static inline void coop_sleep_ms(unsigned ms) { Sleep(ms); }
static inline double coop_mono_s(void) {
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c), QueryPerformanceFrequency(&f);
    return (double)c.QuadPart / (double)f.QuadPart;
}
static inline void coop_now_real(time_t *sec, long *ms) {   // wall clock, seconds + milliseconds
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    *sec = ts.tv_sec, *ms = ts.tv_nsec / 1000000;
}
static inline struct tm *coop_localtime(const time_t *t, struct tm *out) { return localtime_s(out, t) ? NULL : out; }
static inline int coop_mkdir(const char *p) { return _mkdir(p); }
// rename that replaces an existing to (Windows' rename refuses one); 0 on success like rename
static inline int coop_rename_over(const char *from, const char *to) {
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}
static inline unsigned coop_pid(void) { return (unsigned)GetCurrentProcessId(); }
static inline int coop_random(void *out, size_t n) {   // 1 on success (bcrypt: the game links it already)
    return BCryptGenRandom(NULL, out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}
#define COOP_PATH_LIST_SEP 0       // a state dir is one path ("C:\..." has a colon)

#else   // POSIX
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

typedef int coop_sock;
typedef ssize_t coop_ssize;
#define COOP_SOCK_BAD (-1)
#define COOP_MSG_NOSIGNAL MSG_NOSIGNAL
#define COOP_SHUT_BOTH SHUT_RDWR
static inline int coop_sock_ok(coop_sock s) { return s >= 0; }
static inline void coop_sock_close(coop_sock s) { close(s); }
static inline int coop_poll1(coop_sock s, int timeout_ms) {
    struct pollfd p = {.fd = s, .events = POLLIN};
    return poll(&p, 1, timeout_ms);
}
static inline coop_ssize coop_send(coop_sock s, const char *b, size_t n) { return send(s, b, n, MSG_NOSIGNAL); }
static inline coop_ssize coop_recv(coop_sock s, char *b, size_t n) { return recv(s, b, n, 0); }
static inline void coop_sockopt_int(coop_sock s, int level, int name, int v) { setsockopt(s, level, name, &v, sizeof v); }
static inline void coop_sock_tune(coop_sock s, int snd_timeout_ms) {
    coop_sockopt_int(s, IPPROTO_TCP, TCP_NODELAY, 1);
    coop_sockopt_int(s, SOL_SOCKET, SO_KEEPALIVE, 1);
    if (snd_timeout_ms > 0) {
        struct timeval tv = {.tv_sec = snd_timeout_ms / 1000, .tv_usec = (snd_timeout_ms % 1000) * 1000};
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    }
}
typedef struct { int r, w; int pending; } coop_wake_t;
static inline void coop_wake_init(coop_wake_t *wk) {
    wk->r = -1; wk->w = -1; wk->pending = 0;
    int fds[2];
    if (pipe(fds) != 0) return;
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(fds[i], F_GETFL, 0);
        if (fl >= 0) fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    wk->r = fds[0]; wk->w = fds[1];
}
static inline void coop_wake_signal(coop_wake_t *wk) {
    if (wk->w < 0) return;
    if (__atomic_exchange_n(&wk->pending, 1, __ATOMIC_ACQ_REL) == 0) {
        char b = 1;
        ssize_t r = write(wk->w, &b, 1);
        (void)r;
    }
}
static inline void coop_wake_drain(coop_wake_t *wk) {
    if (wk->r < 0) return;
    char buf[64];
    while (read(wk->r, buf, sizeof buf) > 0) {}
    __atomic_store_n(&wk->pending, 0, __ATOMIC_RELEASE);
}
static inline void coop_wake_close(coop_wake_t *wk) {
    if (wk->r >= 0) close(wk->r);
    if (wk->w >= 0) close(wk->w);
    wk->r = -1; wk->w = -1; wk->pending = 0;
}
static inline int coop_poll_wake(coop_sock s, coop_wake_t *wk, int timeout_ms) {
    if (!wk || wk->r < 0) return coop_poll1(s, timeout_ms < 5 ? timeout_ms : 5);
    struct pollfd p[2] = {{.fd = s, .events = POLLIN}, {.fd = wk->r, .events = POLLIN}};
    int r = poll(p, 2, timeout_ms);
    if (r > 0 && (p[1].revents & (POLLIN | POLLHUP | POLLERR))) coop_wake_drain(wk);
    return (r > 0 && (p[0].revents & (POLLIN | POLLHUP | POLLERR))) ? 1 : 0;
}
// Readable (1, also when closed) and writable (2, only when asked for); 0: woken or timed out.
static inline int coop_poll_io(coop_sock s, coop_wake_t *wk, int want_write, int timeout_ms) {
    struct pollfd p[2] = {{.fd = s, .events = (short)(POLLIN | (want_write ? POLLOUT : 0))}, {.fd = wk ? wk->r : -1, .events = POLLIN}};
    int two = wk && wk->r >= 0, r = poll(p, two ? 2 : 1, two || timeout_ms < 5 ? timeout_ms : 5);
    if (r > 0 && two && (p[1].revents & (POLLIN | POLLHUP | POLLERR))) coop_wake_drain(wk);
    if (r <= 0) return 0;
    return ((p[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) ? 1 : 0) | ((p[0].revents & POLLOUT) ? 2 : 0);
}
static inline int coop_would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static inline void coop_sock_nonblock(coop_sock s) {
    int fl = fcntl(s, F_GETFL, 0);
    if (fl >= 0) fcntl(s, F_SETFL, fl | O_NONBLOCK);
}
static inline int coop_net_init(void) { return 1; }

typedef pthread_mutex_t coop_mutex;
#define COOP_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
static inline void coop_mutex_init(coop_mutex *m) { pthread_mutex_init(m, NULL); }
static inline void coop_mutex_lock(coop_mutex *m) { pthread_mutex_lock(m); }
static inline void coop_mutex_unlock(coop_mutex *m) { pthread_mutex_unlock(m); }

typedef struct { void (*fn)(void *); void *arg; } CoopStart_;
static inline void *coop_thread_main_(void *p) {
    CoopStart_ s = *(CoopStart_ *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}
static inline int coop_thread_detached(void (*fn)(void *), void *arg) {
    CoopStart_ *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn, s->arg = arg;
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int ok = !pthread_create(&t, &a, coop_thread_main_, s);
    pthread_attr_destroy(&a);
    if (!ok) free(s);
    return ok;
}
static inline void coop_sleep_ms(unsigned ms) { usleep((useconds_t)ms * 1000u); }
static inline double coop_mono_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
static inline void coop_now_real(time_t *sec, long *ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    *sec = ts.tv_sec, *ms = ts.tv_nsec / 1000000;
}
static inline struct tm *coop_localtime(const time_t *t, struct tm *out) { return localtime_r(t, out); }
static inline int coop_mkdir(const char *p) { return mkdir(p, 0700); }
static inline int coop_rename_over(const char *from, const char *to) { return rename(from, to); }
static inline unsigned coop_pid(void) { return (unsigned)getpid(); }
static inline int coop_random(void *out, size_t n) {
    FILE *u = fopen("/dev/urandom", "rb");
    int ok = u && fread(out, n, 1, u) == 1;
    if (u) fclose(u);
    return ok;
}
#define COOP_PATH_LIST_SEP ':'     // systemd's $STATE_DIRECTORY may list several, ':'-separated (the first is used)
#endif

// A session's socket: never waited for (coop_outbox.h queues), little in the system's own buffers, where a pose that is out of date
// can't be replaced any more, and given up when the other side has taken nothing for COOP_DEAD_MS.
enum { COOP_DEAD_MS = 10000, COOP_SNDBUF = 65536, COOP_UNSENT = 16384 };
static inline void coop_sock_session(coop_sock s) {
    coop_sock_nonblock(s);
    coop_sockopt_int(s, IPPROTO_TCP, TCP_NODELAY, 1);
    coop_sockopt_int(s, SOL_SOCKET, SO_KEEPALIVE, 1);
    coop_sockopt_int(s, SOL_SOCKET, SO_SNDBUF, COOP_SNDBUF);
#ifdef TCP_NOTSENT_LOWAT
    coop_sockopt_int(s, IPPROTO_TCP, TCP_NOTSENT_LOWAT, COOP_UNSENT);
#endif
#ifdef TCP_USER_TIMEOUT
    coop_sockopt_int(s, IPPROTO_TCP, TCP_USER_TIMEOUT, COOP_DEAD_MS);
#endif
}

// A listening TCP socket on port (all addresses, or 127.0.0.1 only); COOP_SOCK_BAD when it cannot bind. SO_REUSEADDR only on
// POSIX (a restarted server binds again at once); on Windows it would let another program take a port in use, so it is left off.
static inline coop_sock coop_listen_tcp(int port, int loopback_only) {
    if (!coop_net_init()) return COOP_SOCK_BAD;
    coop_sock ls = socket(AF_INET, SOCK_STREAM, 0);
    if (!coop_sock_ok(ls)) return COOP_SOCK_BAD;
#ifndef _WIN32
    coop_sockopt_int(ls, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                             .sin_addr.s_addr = htonl(loopback_only ? INADDR_LOOPBACK : INADDR_ANY)};
    if (bind(ls, (struct sockaddr *)&sa, sizeof sa) || listen(ls, 16)) {
        coop_sock_close(ls);
        return COOP_SOCK_BAD;
    }
    return ls;
}

// A connected TCP socket to addr:port (an IPv4 address or a host name, looked up for IPv4); COOP_SOCK_BAD when it can't connect
// now (try again later). *bad = 1 when addr can never work (not an address and no such name), 0 otherwise.
static inline coop_sock coop_connect_tcp(const char *addr, int port, int *bad) {
    *bad = 0;
    if (!coop_net_init()) return COOP_SOCK_BAD;
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (inet_pton(AF_INET, addr, &sa.sin_addr) != 1) {   // a name (TASK-150: players may use a dynamic-DNS name)
        struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
        int e = getaddrinfo(addr, NULL, &hints, &res);
        if (e || !res) {
            *bad = e != EAI_AGAIN;   // EAI_AGAIN: the lookup failed for now (no network yet)
            return COOP_SOCK_BAD;
        }
        sa.sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    coop_sock fd = socket(AF_INET, SOCK_STREAM, 0);
    if (!coop_sock_ok(fd)) return COOP_SOCK_BAD;
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa)) {
        coop_sock_close(fd);
        return COOP_SOCK_BAD;
    }
    coop_sock_tune(fd, 5000);
    return fd;
}

// the length of a state dir's first path (the whole string where a list has no separator)
static inline int coop_first_path_len(const char *s) {
    int n = 0;
    while (s[n] && s[n] != COOP_PATH_LIST_SEP) n++;
    return n;
}
