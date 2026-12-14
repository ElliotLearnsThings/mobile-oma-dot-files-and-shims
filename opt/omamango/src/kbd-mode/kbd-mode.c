/* kbd-mode: fast, race-free live keyboard mode switcher for omamango.
 * Replaces the old kill-and-respawn Python script with <5ms live switching:
 *   1. flock($OMA_STATE/kbd-mode.lock) serializes rapid taps
 *   2. atomic write to $OMA_STATE/kbd-mode
 *   3. Mango IPC `set kbd-pan <off|auto|full>` over UNIX socket
 *   4. SIGRTMIN+2 to running wvkbd-mobintl (live exclusive_zone + alpha + label update)
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static const char *VALID[] = {
    "translucent", "pan", "pan-full", "pan-translucent", "resize", NULL
};
static const char *CYCLE[] = {
    "translucent", "pan", "pan-full", "resize", NULL
};

static bool is_valid_mode(const char *m) {
    for (int i = 0; VALID[i]; i++)
        if (strcmp(m, VALID[i]) == 0) return true;
    return false;
}

static const char *pan_cmd_for(const char *m) {
    if (strcmp(m, "pan") == 0 || strcmp(m, "pan-translucent") == 0)
        return "set kbd-pan auto";
    if (strcmp(m, "pan-full") == 0)
        return "set kbd-pan full";
    return "set kbd-pan off";
}

static void state_dir(char *buf, size_t sz) {
    const char *sd = getenv("OMA_STATE");
    if (sd && sd[0]) {
        snprintf(buf, sz, "%s", sd);
    } else {
        const char *home = getenv("HOME");
        snprintf(buf, sz, "%s/.cache/omamango/state", (home && home[0]) ? home : "/root");
    }
    mkdir(buf, 0755);
}

static void read_current_mode(const char *sd, char *out, size_t sz) {
    char p[512], tmp[64] = "";
    snprintf(p, sizeof(p), "%s/kbd-mode", sd);
    FILE *f = fopen(p, "r");
    if (f) {
        if (fscanf(f, "%63s", tmp) != 1) tmp[0] = '\0';
        fclose(f);
    }
    if (is_valid_mode(tmp))
        snprintf(out, sz, "%s", tmp);
    else
        snprintf(out, sz, "translucent");
}

static bool write_mode_atomic(const char *sd, const char *mode) {
    char tmp[512], dst[512];
    snprintf(tmp, sizeof(tmp), "%s/kbd-mode.tmp.%d", sd, (int)getpid());
    snprintf(dst, sizeof(dst), "%s/kbd-mode", sd);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    fprintf(f, "%s\n", mode);
    if (fclose(f) != 0) {
        unlink(tmp);
        return false;
    }
    if (rename(tmp, dst) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

static bool pid_is_wvkbd(pid_t pid) {
    if (pid <= 1) return false;
    char p[64], comm[64] = "";
    snprintf(p, sizeof(p), "/proc/%d/comm", (int)pid);
    FILE *f = fopen(p, "r");
    if (!f) return false;
    if (fgets(comm, sizeof(comm), f)) {
        comm[strcspn(comm, "\r\n")] = '\0';
    }
    fclose(f);
    return strncmp(comm, "wvkbd", 5) == 0;
}

static pid_t find_wvkbd_pid(const char *sd) {
    char p[512];
    snprintf(p, sizeof(p), "%s/wvkbd.pid", sd);
    FILE *f = fopen(p, "r");
    if (f) {
        long v = 0;
        if (fscanf(f, "%ld", &v) == 1 && pid_is_wvkbd((pid_t)v)) {
            fclose(f);
            return (pid_t)v;
        }
        fclose(f);
    }
    DIR *d = opendir("/proc");
    if (!d) return -1;
    struct dirent *de;
    pid_t found = -1;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid_is_wvkbd(pid)) {
            found = pid;
            break;
        }
    }
    closedir(d);
    return found;
}

static bool find_mango_sock(char *out, size_t sz) {
    const char *sig = getenv("MANGO_INSTANCE_SIGNATURE");
    struct stat st;
    if (sig && sig[0] && stat(sig, &st) == 0) {
        snprintf(out, sz, "%s", sig);
        return true;
    }
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !rt[0]) rt = "/run/user/0";
    char pat[512];
    snprintf(pat, sizeof(pat), "%s/mango-*.sock", rt);
    glob_t g;
    if (glob(pat, 0, NULL, &g) != 0) return false;
    time_t best_mt = 0;
    const char *best = NULL;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        if (stat(g.gl_pathv[i], &st) == 0 && (!best || st.st_mtime >= best_mt)) {
            best_mt = st.st_mtime;
            best = g.gl_pathv[i];
        }
    }
    bool ok = false;
    if (best) {
        snprintf(out, sz, "%s", best);
        ok = true;
    }
    globfree(&g);
    return ok;
}

static bool mango_ipc(const char *cmd, char *resp, size_t rsz) {
    if (resp && rsz) resp[0] = '\0';
    char sp[256];
    if (!find_mango_sock(sp, sizeof(sp))) return false;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct timeval tv = { .tv_sec = 1, .tv_usec = 500000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sp);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return false;
    }
    char line[256];
    int n = snprintf(line, sizeof(line), "%s\n", cmd);
    if (send(fd, line, (size_t)n, MSG_NOSIGNAL) != n) {
        close(fd);
        return false;
    }
    shutdown(fd, SHUT_WR);
    if (resp && rsz > 1) {
        size_t off = 0;
        while (off + 1 < rsz) {
            ssize_t r = recv(fd, resp + off, rsz - 1 - off, 0);
            if (r <= 0) break;
            off += (size_t)r;
        }
        resp[off] = '\0';
    } else {
        char drain[256];
        while (recv(fd, drain, sizeof(drain), 0) > 0) {}
    }
    close(fd);
    return true;
}

static void usage(void) {
    puts("Switch on-screen keyboard fullscreen/layout compatibility mode live.\n"
         "\n"
         "Modes:\n"
         "  translucent      glass overlay, no window resize (works in fullscreen & tiled)\n"
         "  pan              smart zero-resize GPU screen pan up (follows cursor rect)\n"
         "  pan-full         always pan screen up full keyboard height without resizing\n"
         "  pan-translucent  both smart pan + translucent glass overlay\n"
         "  resize           legacy exclusive-zone window resize (opaque)\n"
         "  cycle            cycle translucent -> pan -> pan-full -> resize\n"
         "  status           print current mode & compositor pan support");
}

int main(int argc, char **argv) {
    const char *arg = (argc > 1) ? argv[1] : "status";
    if (!strcmp(arg, "-h") || !strcmp(arg, "--help") || !strcmp(arg, "help")) {
        usage();
        return 0;
    }

    char sd[512];
    state_dir(sd, sizeof(sd));

    if (!strcmp(arg, "status")) {
        char cur[64];
        read_current_mode(sd, cur, sizeof(cur));
        char resp[512] = "";
        printf("mode: %s\n", cur);
        if (mango_ipc("get kbd-pan", resp, sizeof(resp)) && strstr(resp, "\"mode\"")) {
            printf("compositor kbd-pan: %s\n", resp);
        } else {
            puts("compositor kbd-pan: unavailable");
        }
        return 0;
    }

    char lockp[512];
    snprintf(lockp, sizeof(lockp), "%s/kbd-mode.lock", sd);
    int lfd = open(lockp, O_CREAT | O_RDWR, 0644);
    if (lfd >= 0) (void)flock(lfd, LOCK_EX);

    char cur[64];
    read_current_mode(sd, cur, sizeof(cur));

    const char *target = NULL;
    if (!strcmp(arg, "cycle")) {
        int idx = -1;
        for (int i = 0; CYCLE[i]; i++) {
            if (!strcmp(cur, CYCLE[i])) { idx = i; break; }
        }
        int next = (idx < 0) ? 0 : (idx + 1);
        if (!CYCLE[next]) next = 0;
        target = CYCLE[next];
    } else if (is_valid_mode(arg)) {
        target = arg;
    } else {
        fprintf(stderr, "Unknown mode '%s'. Valid: translucent, pan, pan-full, pan-translucent, resize, cycle, status\n", arg);
        if (lfd >= 0) close(lfd);
        return 2;
    }

    if (!write_mode_atomic(sd, target)) {
        fprintf(stderr, "kbd-mode: failed writing mode file\n");
        if (lfd >= 0) close(lfd);
        return 1;
    }

    pid_t kpid = find_wvkbd_pid(sd);
    const char *pcmd = pan_cmd_for(target);
    char resp[256] = "";
    bool ipc_ok = false;

    /* Order updates cleanly when crossing exclusive <-> pan:
     *  - leaving resize -> pan: signal wvkbd first to clear exclusive_zone, then pan
     *  - entering resize: clear pan first, then signal wvkbd to claim exclusive_zone */
    bool leaving_resize_to_pan = (!strcmp(cur, "resize") && strncmp(target, "pan", 3) == 0);
    if (leaving_resize_to_pan) {
        if (kpid > 0) kill(kpid, SIGRTMIN + 2);
        ipc_ok = mango_ipc(pcmd, resp, sizeof(resp));
    } else {
        ipc_ok = mango_ipc(pcmd, resp, sizeof(resp));
        if (kpid > 0) kill(kpid, SIGRTMIN + 2);
    }

    if (lfd >= 0) close(lfd);

    if (strncmp(target, "pan", 3) == 0 && (!ipc_ok || strstr(resp, "\"error\""))) {
        printf("kbd-mode -> %s (compositor kbd-pan unavailable)\n", target);
    } else {
        printf("kbd-mode -> %s\n", target);
    }
    return 0;
}
