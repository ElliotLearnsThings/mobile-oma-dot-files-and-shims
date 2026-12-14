#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/*
 * Proot compatibility shim for xdg-desktop-portal:
 * Under proot, /proc/<pid>/root is a symlink whose target is the untranslated
 * Android host path (e.g. /data/data/dev.omalauncher.dev/files/arch), so
 * opening /proc/<pid>/root inside the guest fails with ENOENT/EBADF.
 * When a caller opens /proc/<pid>/root (or openat(proc_pid_fd, "root", ...))
 * for an existing process and the real call fails, open "/" instead.
 */

static int is_proc_pid_root_path(const char *path) {
    if (!path || strncmp(path, "/proc/", 6) != 0)
        return 0;
    const char *p = path + 6;
    if (strncmp(p, "self/root", 9) == 0 && p[9] == '\0')
        return 1;
    if (*p < '0' || *p > '9')
        return 0;
    while (*p >= '0' && *p <= '9')
        p++;
    return strcmp(p, "/root") == 0;
}

static int proc_pid_exists_for_root(const char *path) {
    size_t len = strlen(path);
    if (len <= 5 || len >= 64)
        return 0;
    char dir[64];
    memcpy(dir, path, len - 5);
    dir[len - 5] = '\0';
    return access(dir, F_OK) == 0;
}

static int is_proc_pid_dirfd(int dirfd) {
    if (dirfd < 0)
        return 0;
    char fdpath[64], target[256];
    snprintf(fdpath, sizeof(fdpath), "/proc/self/fd/%d", dirfd);
    ssize_t n = readlink(fdpath, target, sizeof(target) - 1);
    if (n <= 6)
        return 0;
    target[n] = '\0';
    if (strncmp(target, "/proc/", 6) != 0)
        return 0;
    const char *p = target + 6;
    if (strcmp(p, "self") == 0)
        return 1;
    if (*p < '0' || *p > '9')
        return 0;
    while (*p >= '0' && *p <= '9')
        p++;
    return *p == '\0';
}

typedef int (*open_fn)(const char *, int, ...);
typedef int (*open2_fn)(const char *, int);
typedef int (*openat_fn)(int, const char *, int, ...);
typedef int (*openat2_fn)(int, const char *, int);

static int call_real_open(const char *sym, const char *path, int flags, mode_t mode) {
    open_fn real_fn = (open_fn)dlsym(RTLD_NEXT, sym);
    int fd = real_fn(path, flags, mode);
    if (fd < 0 && is_proc_pid_root_path(path) && proc_pid_exists_for_root(path)) {
        int saved = errno;
        fd = real_fn("/", flags & ~O_NOFOLLOW, mode);
        if (fd < 0)
            errno = saved;
    }
    return fd;
}

static int call_real_openat(const char *sym, int dirfd, const char *path, int flags, mode_t mode) {
    openat_fn real_fn = (openat_fn)dlsym(RTLD_NEXT, sym);
    int fd = real_fn(dirfd, path, flags, mode);
    if (fd < 0 && path &&
        ((strcmp(path, "root") == 0 && is_proc_pid_dirfd(dirfd)) ||
         (is_proc_pid_root_path(path) && proc_pid_exists_for_root(path)))) {
        int saved = errno;
        fd = real_fn(AT_FDCWD, "/", flags & ~O_NOFOLLOW, mode);
        if (fd < 0)
            errno = saved;
    }
    return fd;
}

int open(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return call_real_open("open", path, flags, mode);
}

int open64(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return call_real_open("open64", path, flags, mode);
}

int __open_2(const char *path, int flags) {
    open2_fn real_fn = (open2_fn)dlsym(RTLD_NEXT, "__open_2");
    int fd = real_fn(path, flags);
    if (fd < 0 && is_proc_pid_root_path(path) && proc_pid_exists_for_root(path)) {
        int saved = errno;
        fd = real_fn("/", flags & ~O_NOFOLLOW);
        if (fd < 0)
            errno = saved;
    }
    return fd;
}

int __open64_2(const char *path, int flags) {
    open2_fn real_fn = (open2_fn)dlsym(RTLD_NEXT, "__open64_2");
    int fd = real_fn(path, flags);
    if (fd < 0 && is_proc_pid_root_path(path) && proc_pid_exists_for_root(path)) {
        int saved = errno;
        fd = real_fn("/", flags & ~O_NOFOLLOW);
        if (fd < 0)
            errno = saved;
    }
    return fd;
}

int openat(int dirfd, const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return call_real_openat("openat", dirfd, path, flags, mode);
}

int openat64(int dirfd, const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return call_real_openat("openat64", dirfd, path, flags, mode);
}

int __openat_2(int dirfd, const char *path, int flags) {
    openat2_fn real_fn = (openat2_fn)dlsym(RTLD_NEXT, "__openat_2");
    int fd = real_fn(dirfd, path, flags);
    if (fd < 0 && path &&
        ((strcmp(path, "root") == 0 && is_proc_pid_dirfd(dirfd)) ||
         (is_proc_pid_root_path(path) && proc_pid_exists_for_root(path)))) {
        int saved = errno;
        fd = real_fn(AT_FDCWD, "/", flags & ~O_NOFOLLOW);
        if (fd < 0)
            errno = saved;
    }
    return fd;
}

int __openat64_2(int dirfd, const char *path, int flags) {
    openat2_fn real_fn = (openat2_fn)dlsym(RTLD_NEXT, "__openat64_2");
    int fd = real_fn(dirfd, path, flags);
    if (fd < 0 && path &&
        ((strcmp(path, "root") == 0 && is_proc_pid_dirfd(dirfd)) ||
         (is_proc_pid_root_path(path) && proc_pid_exists_for_root(path)))) {
        int saved = errno;
        fd = real_fn(AT_FDCWD, "/", flags & ~O_NOFOLLOW);
        if (fd < 0)
            errno = saved;
    }
    return fd;
}
