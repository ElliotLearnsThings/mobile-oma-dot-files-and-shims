/* haptic-bridge: tiny zero-overhead UDP -> stdout bridge for omalauncher's owl `stream()`.
 * Listens on 127.0.0.1:47391 (fallback ephemeral), writes port to $XDG_RUNTIME_DIR/haptic.port,
 * and prints "light", "medium", or "strong" (line-buffered) for mango.owl's `on hap each { haptic(value) }`.
 * Used by wvkbd-mobintl (key taps & opacity ticks) and oma-dictate.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PORT 47391

static volatile sig_atomic_t running = 1;
static char port_path[256];

static void on_sig(int s) {
    (void)s;
    running = 0;
}

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(void) {
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 1;

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(DEFAULT_PORT);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        addr.sin_port = 0;
        if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            close(fd);
            return 1;
        }
    }

    socklen_t alen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &alen) != 0) {
        close(fd);
        return 1;
    }
    int port = ntohs(addr.sin_port);

    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !rt[0]) rt = "/run/user/0";
    snprintf(port_path, sizeof(port_path), "%s/haptic.port", rt);

    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", port_path, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (f) {
        fprintf(f, "%d\n", port);
        fclose(f);
        rename(tmp, port_path);
    }

    /* Emit initial line so owl `on hap { ... }` arms cleanly without buzzing on start */
    fputs("0 ready\n", stdout);
    fflush(stdout);

    FILE *logf = fopen("/tmp/haptic-bridge.log", "a");
    if (logf) {
        fprintf(logf, "start pid=%d port=%d t=%lld\n", (int)getpid(), port, (long long)mono_ms());
        fflush(logf);
    }

    /* Rate-limit bursts slightly (min 18ms between ticks) so swipes feel crisp without flooding */
    int64_t last_ms = 0;
    unsigned long seq = 0;
    char buf[16];
    while (running) {
        ssize_t n = recvfrom(fd, buf, sizeof(buf) - 1, 0, NULL, NULL);
        if (n <= 0) {
            if (errno == EINTR) continue;
            if (logf) { fprintf(logf, "recv_end pid=%d n=%zd errno=%d\n", (int)getpid(), n, errno); fflush(logf); }
            break;
        }
        int64_t now = mono_ms();
        char c = buf[0];
        /* Map key taps to crisp Android feedback: '1'->medium (normal key), '2'/'3'/'4'->strong (special key) */
        const char *lvl = "medium";
        if (c == '2' || c == '3' || c == '4') lvl = "strong";
        else if (c == '1') lvl = "medium";
        else if (c == '0') lvl = "light";
        else continue;

        /* Allow strong immediately; throttle rapid ticks to >=18ms */
        if (c == '1' && (now - last_ms) < 18) continue;
        last_ms = now;
        seq++;

        if (logf && seq <= 50) {
            fprintf(logf, "rx pid=%d c=%c -> %lu %s\n", (int)getpid(), c, seq, lvl);
            fflush(logf);
        }

        if (fprintf(stdout, "%lu %s\n", seq, lvl) < 0 || fflush(stdout) == EOF) {
            if (logf) { fprintf(logf, "stdout_eof pid=%d\n", (int)getpid()); fflush(logf); }
            break;
        }
    }

    if (logf) {
        fprintf(logf, "exit pid=%d running=%d\n", (int)getpid(), (int)running);
        fclose(logf);
    }
    unlink(port_path);
    close(fd);
    return 0;
}
