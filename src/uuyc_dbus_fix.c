#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef DEFAULT_PRELOAD_PATH
#define DEFAULT_PRELOAD_PATH "/usr/lib/uuyc-wayland-bridge/libuuyc_dbus_fix.so"
#endif

static char saved_preload[512] = DEFAULT_PRELOAD_PATH;
static uid_t bus_fd_uid[65536];
static unsigned char wayland_fd[65536];

static void dbg_log(const char *fmt, ...) {
    const char *env = getenv("UUYC_DBUS_FIX_DEBUG");
    if (!env || env[0] != '1') return;
    FILE *f = fopen("/tmp/uuyc_dbus_fix.log", "a");
    if (!f) return;
    fchmod(fileno(f), 0644);
    va_list ap;
    va_start(ap, fmt);
    fprintf(f, "[pid=%d uid=%d euid=%d] ", getpid(), getuid(), geteuid());
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    va_end(ap);
    fclose(f);
}

__attribute__((constructor))
static void init_preload(void) {
    const char *p = getenv("LD_PRELOAD");
    if (p && *p) {
        snprintf(saved_preload, sizeof(saved_preload), "%s", p);
    }
    dbg_log("loaded");
}

static int parse_run_user_uid(const char *path, uid_t *out_uid) {
    if (!path || strncmp(path, "/run/user/", 10) != 0)
        return 0;
    const char *p = path + 10;
    char *end = NULL;
    unsigned long val = strtoul(p, &end, 10);
    if (end == p || (*end != '/' && *end != '\0'))
        return 0;
    if (val == 0)
        return 0;
    *out_uid = (uid_t)val;
    return 1;
}

static uid_t detect_session_uid(void) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    uid_t u = 0;
    if (xdg && parse_run_user_uid(xdg, &u))
        return u;
    const char *dbus = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (dbus) {
        const char *p = strstr(dbus, "/run/user/");
        if (p && parse_run_user_uid(p, &u))
            return u;
    }
    return 0;
}

uid_t geteuid(void) {
    static uid_t (*real_geteuid)(void) = NULL;
    if (!real_geteuid)
        real_geteuid = dlsym(RTLD_NEXT, "geteuid");

    uid_t real_uid = real_geteuid();
    if (real_uid == 0) {
        void *ret_addr = __builtin_return_address(0);
        Dl_info info;
        if (dladdr(ret_addr, &info) && info.dli_fbase) {
            uintptr_t off = (uintptr_t)ret_addr - (uintptr_t)info.dli_fbase;
            if (off > 0x3fd000 && off < 0x401000) {
                uid_t sess_uid = detect_session_uid();
                dbg_log("geteuid() @ %s+0x%lx -> returning %u (real=%u)", info.dli_fname ? info.dli_fname : "?", (unsigned long)off, sess_uid > 0 ? sess_uid : real_uid, real_uid);
                if (sess_uid > 0) return sess_uid;
            }
        }
    }
    return real_uid;
}

int connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    static int (*real_connect)(int, const struct sockaddr *, socklen_t) = NULL;
    if (!real_connect)
        real_connect = dlsym(RTLD_NEXT, "connect");

    if (addr && addr->sa_family == AF_UNIX && addrlen > sizeof(sa_family_t)) {
        const struct sockaddr_un *un = (const struct sockaddr_un *)addr;
        uid_t target_uid = 0;
        if (sockfd >= 0 && sockfd < 65536) {
            wayland_fd[sockfd] = 0;
            bus_fd_uid[sockfd] = 0;
        }
        if (strstr(un->sun_path, "/wayland-") || strstr(un->sun_path, "/pipewire-")) {
            int ret = real_connect(sockfd, addr, addrlen);
            int saved = errno;
            if (ret == 0 && sockfd >= 0 && sockfd < 65536 && strstr(un->sun_path, "/wayland-")) {
                wayland_fd[sockfd] = 1;
            }
            dbg_log("connect(%s) fd=%d -> ret=%d errno=%d", un->sun_path, sockfd, ret, ret < 0 ? saved : 0);
            errno = saved;
            return ret;
        }
        if (geteuid() == 0 && parse_run_user_uid(un->sun_path, &target_uid)) {
            if (syscall(SYS_setresuid, (uid_t)-1, target_uid, (uid_t)-1) == 0) {
                int ret = real_connect(sockfd, addr, addrlen);
                int saved = errno;
                syscall(SYS_setresuid, (uid_t)-1, (uid_t)0, (uid_t)-1);
                if (ret == 0 && sockfd >= 0 && sockfd < 65536 && strstr(un->sun_path, "/bus")) {
                    bus_fd_uid[sockfd] = target_uid;
                    void *bt[12];
                    int nbt = backtrace(bt, 12);
                    for (int i = 0; i < nbt; i++) {
                        Dl_info bi;
                        if (dladdr(bt[i], &bi) && bi.dli_fbase) {
                            dbg_log("  bt[%d]: %s+0x%lx", i, bi.dli_fname ? bi.dli_fname : "?",
                                    (unsigned long)((uintptr_t)bt[i] - (uintptr_t)bi.dli_fbase));
                        }
                    }
                }
                dbg_log("connect(%s) fd=%d -> ret=%d errno=%d", un->sun_path, sockfd, ret, ret < 0 ? saved : 0);
                errno = saved;
                return ret;
            }
        }
    }
    return real_connect(sockfd, addr, addrlen);
}

int close(int fd) {
    static int (*real_close)(int) = NULL;
    if (!real_close)
        real_close = dlsym(RTLD_NEXT, "close");
    if (fd >= 0 && fd < 65536) {
        if (bus_fd_uid[fd] > 0) {
            dbg_log("close(bus fd=%d)", fd);
            bus_fd_uid[fd] = 0;
        }
        wayland_fd[fd] = 0;
    }
    return real_close(fd);
}

int getsockopt(int sockfd, int level, int optname, void *optval, socklen_t *optlen) {
    static int (*real_getsockopt)(int, int, int, void *, socklen_t *) = NULL;
    if (!real_getsockopt)
        real_getsockopt = dlsym(RTLD_NEXT, "getsockopt");

    int ret = real_getsockopt(sockfd, level, optname, optval, optlen);
    if (ret == 0 && level == SOL_SOCKET && optname == SO_PEERCRED &&
        sockfd >= 0 && sockfd < 65536 && wayland_fd[sockfd] &&
        optval && optlen && *optlen >= sizeof(struct ucred)) {
        FILE *f = fopen("/tmp/mutter-wayland-bridge.pid", "r");
        if (f) {
            int bpid = 0;
            if (fscanf(f, "%d", &bpid) == 1 && bpid > 0) {
                struct ucred *uc = (struct ucred *)optval;
                dbg_log("getsockopt(SO_PEERCRED wayland fd=%d) spoofed pid %d -> %d", sockfd, uc->pid, bpid);
                uc->pid = (pid_t)bpid;
            }
            fclose(f);
        }
    }
    return ret;
}

static ssize_t rewrite_auth_if_needed(int fd, const void *buf, size_t count,
                                      ssize_t (*send_fn)(int, const void *, size_t, void *),
                                      void *ctx, const char *op) {
    uid_t target_uid = bus_fd_uid[fd];
    // Log first 64 bytes of any bus write/send
    char preview[65];
    size_t plen = count < 64 ? count : 64;
    for (size_t i = 0; i < plen; i++) {
        unsigned char c = ((const unsigned char *)buf)[i];
        preview[i] = (c >= 32 && c < 127) ? (char)c : '.';
    }
    preview[plen] = '\0';
    dbg_log("%s(fd=%d, len=%zu) [%s]", op, fd, count, preview);

    // Check for "AUTH EXTERNAL 30\r\n" or "\0AUTH EXTERNAL 30\r\n"
    const char *needle = "AUTH EXTERNAL 30\r\n";
    if (count >= 18) {
        for (size_t off = 0; off + 18 <= count && off <= 1; off++) {
            if (memcmp((const char *)buf + off, needle, 18) == 0) {
                char uid_str[32];
                char auth_buf[128];
                if (off == 1) auth_buf[0] = ((const char *)buf)[0];
                int n = snprintf(uid_str, sizeof(uid_str), "%u", target_uid);
                int pos = (int)off + snprintf(auth_buf + off, sizeof(auth_buf) - off, "AUTH EXTERNAL ");
                for (int i = 0; i < n; i++) {
                    pos += snprintf(auth_buf + pos, sizeof(auth_buf) - pos, "%02x", (unsigned char)uid_str[i]);
                }
                pos += snprintf(auth_buf + pos, sizeof(auth_buf) - pos, "\r\n");
                dbg_log("%s(fd=%d) rewrote AUTH EXTERNAL to uid=%u", op, fd, target_uid);
                ssize_t r = send_fn(fd, auth_buf, (size_t)pos, ctx);
                return (r == (ssize_t)pos) ? (ssize_t)count : r;
            }
        }
    }
    return send_fn(fd, buf, count, ctx);
}

static ssize_t do_write(int fd, const void *buf, size_t count, void *ctx) {
    ssize_t (*real_write)(int, const void *, size_t) = ctx;
    return real_write(fd, buf, count);
}

ssize_t write(int fd, const void *buf, size_t count) {
    static ssize_t (*real_write)(int, const void *, size_t) = NULL;
    if (!real_write)
        real_write = dlsym(RTLD_NEXT, "write");

    if (geteuid() == 0 && fd >= 0 && fd < 65536 && bus_fd_uid[fd] > 0 && buf) {
        return rewrite_auth_if_needed(fd, buf, count, do_write, real_write, "write");
    }
    return real_write(fd, buf, count);
}

struct sendto_ctx {
    ssize_t (*real_sendto)(int, const void *, size_t, int, const struct sockaddr *, socklen_t);
    int flags;
    const struct sockaddr *dest_addr;
    socklen_t addrlen;
};

static ssize_t do_sendto(int fd, const void *buf, size_t count, void *vctx) {
    struct sendto_ctx *c = vctx;
    return c->real_sendto(fd, buf, count, c->flags, c->dest_addr, c->addrlen);
}

ssize_t sendto(int fd, const void *buf, size_t count, int flags,
               const struct sockaddr *dest_addr, socklen_t addrlen) {
    static ssize_t (*real_sendto)(int, const void *, size_t, int, const struct sockaddr *, socklen_t) = NULL;
    if (!real_sendto)
        real_sendto = dlsym(RTLD_NEXT, "sendto");

    if (geteuid() == 0 && fd >= 0 && fd < 65536 && bus_fd_uid[fd] > 0 && buf) {
        struct sendto_ctx ctx = { real_sendto, flags, dest_addr, addrlen };
        return rewrite_auth_if_needed(fd, buf, count, do_sendto, &ctx, "sendto");
    }
    return real_sendto(fd, buf, count, flags, dest_addr, addrlen);
}

ssize_t send(int fd, const void *buf, size_t count, int flags) {
    return sendto(fd, buf, count, flags, NULL, 0);
}

ssize_t sendmsg(int sockfd, const struct msghdr *msg, int flags) {
    static ssize_t (*real_sendmsg)(int, const struct msghdr *, int) = NULL;
    if (!real_sendmsg)
        real_sendmsg = dlsym(RTLD_NEXT, "sendmsg");

    if (geteuid() == 0 && sockfd >= 0 && sockfd < 65536 && bus_fd_uid[sockfd] > 0 && msg) {
        uid_t target_uid = bus_fd_uid[sockfd];
        // Rewrite SCM_CREDENTIALS if present
        if (msg->msg_controllen > 0) {
            struct cmsghdr *cmsg;
            for (cmsg = CMSG_FIRSTHDR((struct msghdr *)msg); cmsg != NULL;
                 cmsg = CMSG_NXTHDR((struct msghdr *)msg, cmsg)) {
                if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_CREDENTIALS &&
                    cmsg->cmsg_len >= CMSG_LEN(sizeof(struct ucred))) {
                    struct ucred *uc = (struct ucred *)CMSG_DATA(cmsg);
                    if (uc->uid == 0) {
                        uc->uid = target_uid;
                        uc->gid = target_uid;
                        dbg_log("sendmsg(fd=%d) rewrote SCM_CREDENTIALS to uid=%u", sockfd, target_uid);
                    }
                }
            }
        }
        // Rewrite AUTH EXTERNAL 30\r\n if present in single iov
        if (msg->msg_iovlen == 1 && msg->msg_iov && msg->msg_iov[0].iov_len == 18 &&
            memcmp(msg->msg_iov[0].iov_base, "AUTH EXTERNAL 30\r\n", 18) == 0) {
            char uid_str[32];
            char auth_buf[96];
            int n = snprintf(uid_str, sizeof(uid_str), "%u", target_uid);
            int pos = snprintf(auth_buf, sizeof(auth_buf), "AUTH EXTERNAL ");
            for (int i = 0; i < n; i++) {
                pos += snprintf(auth_buf + pos, sizeof(auth_buf) - pos, "%02x", (unsigned char)uid_str[i]);
            }
            pos += snprintf(auth_buf + pos, sizeof(auth_buf) - pos, "\r\n");

            struct iovec new_iov = { .iov_base = auth_buf, .iov_len = (size_t)pos };
            struct msghdr new_msg = *msg;
            new_msg.msg_iov = &new_iov;
            new_msg.msg_iovlen = 1;
            dbg_log("sendmsg(fd=%d) rewrote AUTH EXTERNAL to uid=%u", sockfd, target_uid);
            if (syscall(SYS_setresuid, (uid_t)-1, target_uid, (uid_t)-1) == 0) {
                ssize_t r = real_sendmsg(sockfd, &new_msg, flags);
                int saved = errno;
                syscall(SYS_setresuid, (uid_t)-1, (uid_t)0, (uid_t)-1);
                errno = saved;
                return (r == (ssize_t)pos) ? 18 : r;
            }
        }
        if (syscall(SYS_setresuid, (uid_t)-1, target_uid, (uid_t)-1) == 0) {
            ssize_t r = real_sendmsg(sockfd, msg, flags);
            int saved = errno;
            syscall(SYS_setresuid, (uid_t)-1, (uid_t)0, (uid_t)-1);
            errno = saved;
            return r;
        }
    }
    return real_sendmsg(sockfd, msg, flags);
}

void *g_bus_get_sync(int bus_type, void *cancellable, void **error) {
    static void *(*real_fn)(int, void *, void **) = NULL;
    if (!real_fn)
        real_fn = dlsym(RTLD_NEXT, "g_bus_get_sync");

    if (geteuid() == 0 && bus_type == 2) { // G_BUS_TYPE_SESSION
        uid_t target_uid = detect_session_uid();
        if (target_uid > 0 && syscall(SYS_setresuid, (uid_t)-1, target_uid, (uid_t)-1) == 0) {
            void *ret = real_fn(bus_type, cancellable, error);
            syscall(SYS_setresuid, (uid_t)-1, (uid_t)0, (uid_t)-1);
            dbg_log("g_bus_get_sync(SESSION, uid=%u) -> %p", target_uid, ret);
            return ret;
        }
    }
    return real_fn(bus_type, cancellable, error);
}

void *g_dbus_connection_new_sync(void *stream, const char *guid, int flags,
                                 void *observer, void *cancellable, void **error) {
    static void *(*real_fn)(void *, const char *, int, void *, void *, void **) = NULL;
    if (!real_fn)
        real_fn = dlsym(RTLD_NEXT, "g_dbus_connection_new_sync");

    if (geteuid() == 0) {
        uid_t target_uid = detect_session_uid();
        if (target_uid > 0 && syscall(SYS_setresuid, (uid_t)-1, target_uid, (uid_t)-1) == 0) {
            void *ret = real_fn(stream, guid, flags, observer, cancellable, error);
            syscall(SYS_setresuid, (uid_t)-1, (uid_t)0, (uid_t)-1);
            dbg_log("g_dbus_connection_new_sync(uid=%u) -> %p", target_uid, ret);
            return ret;
        }
    }
    return real_fn(stream, guid, flags, observer, cancellable, error);
}

void *g_dbus_connection_new_for_address_sync(const char *address, int flags,
                                             void *observer, void *cancellable, void **error) {
    static void *(*real_fn)(const char *, int, void *, void *, void **) = NULL;
    if (!real_fn)
        real_fn = dlsym(RTLD_NEXT, "g_dbus_connection_new_for_address_sync");

    dbg_log("g_dbus_connection_new_for_address_sync ENTER addr=%s euid=%d", address ? address : "(null)", geteuid());
    if (geteuid() == 0 && address && strstr(address, "/run/user/")) {
        uid_t target_uid = 0;
        const char *p = strstr(address, "/run/user/");
        if (p && parse_run_user_uid(p, &target_uid) &&
            syscall(SYS_setresuid, (uid_t)-1, target_uid, (uid_t)-1) == 0) {
            void *ret = real_fn(address, flags, observer, cancellable, error);
            syscall(SYS_setresuid, (uid_t)-1, (uid_t)0, (uid_t)-1);
            dbg_log("g_dbus_connection_new_for_address_sync(%s) -> %p", address, ret);
            return ret;
        }
    }
    return real_fn(address, flags, observer, cancellable, error);
}

void *g_dbus_connection_call_sync(void *conn, const char *bus_name, const char *obj_path,
                                 const char *iface_name, const char *method_name,
                                 void *params, const void *reply_type, int flags,
                                 int timeout_msec, void *cancellable, void **error) {
    static void *(*real_fn)(void *, const char *, const char *, const char *, const char *,
                            void *, const void *, int, int, void *, void **) = NULL;
    if (!real_fn)
        real_fn = dlsym(RTLD_NEXT, "g_dbus_connection_call_sync");

    void *ret = real_fn(conn, bus_name, obj_path, iface_name, method_name,
                        params, reply_type, flags, timeout_msec, cancellable, error);
    if (iface_name && strstr(iface_name, "Mutter")) {
        const char *err_msg = (error && *error) ? *(const char **)((char *)(*error) + 8) : "ok";
        dbg_log("call_sync(%s.%s) -> ret=%p err=%s", iface_name, method_name ? method_name : "", ret, err_msg);
    }
    return ret;
}

int execve(const char *pathname, char *const argv[], char *const envp[]) {
    static int (*real_execve)(const char *, char *const[], char *const[]) = NULL;
    if (!real_execve)
        real_execve = dlsym(RTLD_NEXT, "execve");

    if (strstr(pathname, "uuyc_server")) {
        const char *preload = saved_preload;
        if (preload && *preload) {
            size_t count = 0;
            int has_preload = 0;
            while (envp && envp[count]) {
                if (strncmp(envp[count], "LD_PRELOAD=", 11) == 0)
                    has_preload = 1;
                count++;
            }
            if (!has_preload) {
                char **new_env = malloc((count + 2) * sizeof(char *));
                if (new_env) {
                    size_t len = strlen(preload) + 12;
                    char *entry = malloc(len);
                    if (entry) {
                        snprintf(entry, len, "LD_PRELOAD=%s", preload);
                        for (size_t i = 0; i < count; i++)
                            new_env[i] = envp[i];
                        new_env[count] = entry;
                        new_env[count + 1] = NULL;
                        int ret = real_execve(pathname, argv, new_env);
                        int saved = errno;
                        free(entry);
                        free(new_env);
                        errno = saved;
                        return ret;
                    }
                    free(new_env);
                }
            }
        }
    }
    return real_execve(pathname, argv, envp);
}
