/* ---------- touch layer ----------
 * Included from omagbm.c (after out_scale/proxy_class). Wraps the wl_touch listener of the
 * wayland backend's app (wlroots 0.20 inside mangowm) so that 3-finger gestures are recognised
 * and turned into shell commands, while 1-2 finger input passes through unchanged (scaled).
 *
 * Events arrive in logical px and are multiplied by out_scale() before reaching the app, the
 * same as the pointer wrapper; gesture thresholds are in those scaled (physical) px.
 *
 * Test injection: OMA_TOUCH_FIFO=<path> creates a FIFO whose text lines are fed through the
 * same wrappers as real events (see inject_main). Main-thread state is only touched from the
 * dispatch thread; the injector thread only queues lines and sends wl_display.sync to wake it.
 */
#include <math.h>
#include <sys/wait.h>
#include <time.h>

enum { TS_DOWN, TS_UP, TS_MOTION, TS_FRAME, TS_CANCEL, TS_SHAPE, TS_ORIENTATION, TS_COUNT };

typedef void (*td_down_fn)(void *, struct wl_proxy *, uint32_t, uint32_t, struct wl_proxy *, int32_t, wl_fixed_t, wl_fixed_t);
typedef void (*td_up_fn)(void *, struct wl_proxy *, uint32_t, uint32_t, int32_t);
typedef void (*td_motion_fn)(void *, struct wl_proxy *, uint32_t, int32_t, wl_fixed_t, wl_fixed_t);
typedef void (*td_frame_fn)(void *, struct wl_proxy *);

static void (*touch_orig[TS_COUNT])(void); /* copy of the app's listener table */
static void *touch_impl[TS_COUNT];         /* what we hand to libwayland */
static void *touch_src;                    /* the app table we wrapped (only one is wrapped) */
static void *touch_data;                   /* app data of the latest wl_touch listener */
static struct wl_proxy *touch_proxy;       /* latest wl_touch proxy */
static struct wl_proxy *touch_surf;        /* surface of the last down, real or synthetic */
static struct wl_proxy *touch_xdg_surf;    /* first surface given an xdg_surface: synthetic fallback */
static uint32_t touch_serial;

/* ---- finger tracking (scaled px, main thread) ---- */
#define TOUCH_MAX_FINGERS 10
/* kbd fingers landed inside a keyboard pass-through region: they go straight to the app and are
 * not counted in tf_count (gesture fingers), tf_stats or the top-edge arming. */
struct tfinger { int32_t id; int used; int kbd; double x, y; };
static struct tfinger tf[TOUCH_MAX_FINGERS];
static int tf_count;                   /* gesture fingers (kbd == 0) */
static int tf_kbd;                     /* pass-through fingers (kbd == 1) */

static int tf_find(int32_t id) {
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++)
        if (tf[i].used && tf[i].id == id) return i;
    return -1;
}

static int tf_add(int32_t id, double x, double y, int kbd) {
    int i = tf_find(id);
    if (i < 0) {
        for (i = 0; i < TOUCH_MAX_FINGERS && tf[i].used; i++) ;
        if (i == TOUCH_MAX_FINGERS) return -1;
        tf[i].used = 1;
        tf[i].id = id;
        tf[i].kbd = kbd;
        if (kbd) tf_kbd++; else tf_count++;
    }
    tf[i].x = x;
    tf[i].y = y;
    return i;
}

static void tf_del(int32_t id) {
    int i = tf_find(id);
    if (i >= 0) {
        if (tf[i].kbd) tf_kbd--; else tf_count--;
        tf[i].used = 0;
        tf[i].kbd = 0;
    }
}

static void tf_clear(void) { memset(tf, 0, sizeof tf); tf_count = 0; tf_kbd = 0; }

static int tf_none_down(void) {
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++) if (tf[i].used) return 0;
    return 1;
}

/* centroid of the gesture fingers and the mean pairwise distance (the "spread") */
static void tf_stats(double *cx, double *cy, double *spread) {
    double sx = 0, sy = 0, sum = 0;
    int n = 0, pairs = 0;
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++) if (tf[i].used && !tf[i].kbd) { sx += tf[i].x; sy += tf[i].y; n++; }
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
        if (!tf[i].used || tf[i].kbd) continue;
        for (int j = i + 1; j < TOUCH_MAX_FINGERS; j++) {
            if (!tf[j].used || tf[j].kbd) continue;
            double dx = tf[i].x - tf[j].x, dy = tf[i].y - tf[j].y;
            sum += sqrt(dx * dx + dy * dy);
            pairs++;
        }
    }
    *cx = n ? sx / n : 0;
    *cy = n ? sy / n : 0;
    *spread = pairs ? sum / pairs : 0;
}

/* ---- gesture state (main thread) ---- */
enum { GM_UNDECIDED, GM_NATIVE_SWIPE, GM_PINCH };
static int gesture_on;
static int g_mode;
static int64_t g_t0;                   /* monotonic ms when the 3rd finger went down */
static double g_c0x, g_c0y, g_s0;      /* centroid and spread at entry */
static double g_cx, g_cy, g_s;         /* last sample taken while >= 3 fingers were down */
static int g_fmax;                     /* most gesture fingers seen during this gesture */
static int tap_pending;                /* a tap ended at last_tap_ms */
static int64_t last_tap_ms;
static int64_t last_nontap_end_ms = -1000000000LL; /* when the last swipe, pinch or ignored gesture ended */

/* ---- native live gestures (fed directly into mango's wlr_cursor->events.swipe_*) ----
 * Captures mango's struct wlr_cursor via wlr_cursor_create() and emits wlr_pointer_swipe_*
 * events directly on cursor->events so mango's SwipeDrive animates tag switches and
 * workspace_overview 1:1 with the finger (with rubber-band cancel on pullback).
 * Disable with OMA_NATIVE_GESTURES=0 to fall back to shell commands. */
static struct wlr_cursor *mango_cursor;
typedef void (*wl_sig_emit_fn)(struct wl_signal *, void *);
static wl_sig_emit_fn real_wl_signal_emit;
static int native_gestures_force = -1; /* selftest override: 0 or 1; -1 = env */
static int native_gestures_env = -1;

/* optional selftest hooks for verifying native swipe events without a real wlr_cursor */
static void (*selftest_swipe_begin_cb)(uint32_t fingers);
static void (*selftest_swipe_update_cb)(uint32_t fingers, double dx, double dy);
static void (*selftest_swipe_end_cb)(int cancelled);

static int nswipe_active;
static uint32_t nswipe_fingers;
static double nswipe_lx, nswipe_ly;
static double nswipe_gain = 1.0;
static int nswipe_is_up;
static double nswipe_total_dy;
static int wsov_open;                  /* 1 after bottom-edge swipe-up opens workspace overview */

static int native_gestures_on(void) {
    if (native_gestures_force >= 0) return native_gestures_force;
    if (native_gestures_env < 0) {
        const char *e = getenv("OMA_NATIVE_GESTURES");
        native_gestures_env = !(e && !strcmp(e, "0"));
    }
    return native_gestures_env && (mango_cursor != NULL || selftest_swipe_begin_cb != NULL);
}

static void native_emit(struct wl_signal *sig, void *ev) {
    if (!real_wl_signal_emit)
        real_wl_signal_emit = (wl_sig_emit_fn)dlsym(RTLD_DEFAULT, "wl_signal_emit_mutable");
    if (real_wl_signal_emit && sig) real_wl_signal_emit(sig, ev);
}

EXPORT struct wlr_cursor *wlr_cursor_create(void) {
    REAL(struct wlr_cursor *, wlr_cursor_create, void);
    struct wlr_cursor *c = real_wlr_cursor_create();
    if (c && !mango_cursor) {
        mango_cursor = c;
        dbg("touch: captured wlr_cursor %p for live gestures", (void *)c);
    }
    return c;
}

static void glog(const char *fmt, ...);

static void native_swipe_begin(uint32_t time, uint32_t fingers, double x0, double y0, double gain, int is_up) {
    if (nswipe_active) return;
    nswipe_active = 1;
    nswipe_fingers = fingers;
    nswipe_lx = x0;
    nswipe_ly = y0;
    nswipe_gain = gain;
    nswipe_is_up = is_up;
    nswipe_total_dy = 0.0;
    if (selftest_swipe_begin_cb) {
        selftest_swipe_begin_cb(fingers);
    } else if (mango_cursor) {
        struct wlr_pointer_swipe_begin_event ev = { .pointer = NULL, .time_msec = time, .fingers = fingers };
        native_emit(&mango_cursor->events.swipe_begin, &ev);
    }
    dbg("touch: native swipe begin (fingers=%u, up=%d)", fingers, is_up);
}

static void native_swipe_update(uint32_t time, double nx, double ny) {
    if (!nswipe_active) return;
    double s = out_scale();
    double dx = ((nx - nswipe_lx) / s) * nswipe_gain;
    double dy = ((ny - nswipe_ly) / s) * nswipe_gain;
    nswipe_lx = nx;
    nswipe_ly = ny;
    nswipe_total_dy += dy;
    if (dx == 0.0 && dy == 0.0) return;
    if (selftest_swipe_update_cb) {
        selftest_swipe_update_cb(nswipe_fingers, dx, dy);
    } else if (mango_cursor) {
        struct wlr_pointer_swipe_update_event ev = {
            .pointer = NULL, .time_msec = time, .fingers = nswipe_fingers, .dx = dx, .dy = dy
        };
        native_emit(&mango_cursor->events.swipe_update, &ev);
    }
}

static void native_swipe_end(uint32_t time, int cancelled) {
    if (!nswipe_active) return;
    uint32_t f = nswipe_fingers;
    int is_up = nswipe_is_up;
    double tdy = nswipe_total_dy;
    nswipe_active = 0;
    nswipe_is_up = 0;
    if (selftest_swipe_end_cb) {
        selftest_swipe_end_cb(cancelled);
    } else if (mango_cursor) {
        struct wlr_pointer_swipe_end_event ev = {
            .pointer = NULL, .time_msec = time, .cancelled = cancelled ? true : false
        };
        native_emit(&mango_cursor->events.swipe_end, &ev);
    }
    if (!cancelled && is_up && tdy < -20.0) wsov_open = 1;
    glog("native-swipe fingers=%u up=%d cancelled=%d total_dy=%.1f", f, is_up, cancelled, tdy);
    dbg("touch: native swipe end (fingers=%u, cancelled=%d, wsov=%d)", f, cancelled, wsov_open);
}

/* OMA_TAP3_QUIET_MS, read once; default 600. A 3-finger tap that starts this soon after a non-tap gesture is a bounce. */
static int64_t tap3_quiet_ms(void) {
    static int64_t q;
    static int inited;
    if (!inited) {
        inited = 1;
        q = 600;
        const char *e = getenv("OMA_TAP3_QUIET_MS");
        if (e && *e) {
            char *end;
            long v = strtol(e, &end, 10);
            if (end != e && v >= 0) q = v;
        }
    }
    return q;
}

/* ---- top-edge swipe-down (OMA_EDGE_TOP_CMD, optional OMA_EDGE_TOP_LEFT_CMD / OMA_EDGE_TOP_RIGHT_CMD) ----
 * A lone finger that lands in the top OMA_EDGE_TOP_PX logical px (default 32) and moves down more than
 * 30 logical px (mostly vertically) runs the command once. If the finger also landed in a pointer region
 * (top waybar), the pointer press is deferred until lift or horizontal move, so pulling down the shade
 * never clicks a waybar button by mistake. */
static int edge_id = -1;
static int edge_armed;
static int edge_swallow;
static double edge_x0, edge_y0;
static int edge_ptr_defer;
static struct wl_proxy *edge_defer_surf;
static wl_fixed_t edge_defer_sx, edge_defer_sy;
static uint32_t edge_defer_time;

static int edge_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("OMA_EDGE_TOP");
        v = !(e && !strcmp(e, "0"));
    }
    return v;
}

static double edge_px(void) {
    static double px;
    static int inited;
    if (!inited) {
        inited = 1;
        px = 32.0;
        const char *e = getenv("OMA_EDGE_TOP_PX");
        if (e && *e) {
            char *end;
            double v = strtod(e, &end);
            if (end != e && isfinite(v) && v >= 0) px = v;
        }
    }
    return px;
}

static int edge_in_band(double py) {
    return edge_on() && py < edge_px() * out_scale();
}

static void edge_disarm(void) {
    edge_id = -1; edge_armed = 0; edge_swallow = 0; edge_ptr_defer = 0;
}

/* ---- bottom-edge mobile gestures (horizontal tag slide + swipe-up workspace overview) ----
 * A lone finger that lands in the bottom OMA_EDGE_BOTTOM_PX logical px (default 28, outside keyboard):
 *  - Horizontal swipe: drives mango's native live tag swipe (fingers=4) when OMA_NATIVE_GESTURES!=0,
 *    or runs OMA_EDGE_BOTTOM_LEFT_CMD / OMA_EDGE_BOTTOM_RIGHT_CMD in fallback mode.
 *  - Upward swipe: runs OMA_EDGE_BOTTOM_UP_CMD if set, else drives mango's native live workspace_overview
 *    (fingers=4) when OMA_EDGE_BOTTOM_UP!=0 and native gestures are active. */
enum { BM_NONE, BM_NATIVE_H, BM_NATIVE_UP };
static int bedge_id = -1;
static int bedge_armed;
static int bedge_swallow;
static int bedge_mode;
static double bedge_x0, bedge_y0;

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* OMA_EDGE_BOTTOM (0 disables), OMA_EDGE_BOTTOM_UP (0 disables), OMA_EDGE_BOTTOM_PX (logical px, default 28) */
static int bedge_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("OMA_EDGE_BOTTOM");
        v = !(e && !strcmp(e, "0"));
    }
    return v;
}

static int bedge_up_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("OMA_EDGE_BOTTOM_UP");
        v = !(e && !strcmp(e, "0"));
    }
    return v;
}

static double bedge_px(void) {
    static double px;
    static int inited;
    if (!inited) {
        inited = 1;
        px = 28.0;
        const char *e = getenv("OMA_EDGE_BOTTOM_PX");
        if (e && *e) {
            char *end;
            double v = strtod(e, &end);
            if (end != e && isfinite(v) && v >= 0) px = v;
        }
    }
    return px;
}

/* py is physical px; no band until the output size is known */
static int bedge_in_band(double py) {
    return bedge_on() && out_h > 0 && py > out_h - bedge_px() * out_scale();
}

static void bedge_disarm(void) { bedge_id = -1; bedge_armed = 0; bedge_swallow = 0; bedge_mode = BM_NONE; }

/* ---- left/right bezel edge touch deadzone (OMA_EDGE_SIDE_PX, default 10 logical px; 0 disables) ----
 * Ignores accidental palm/grip touches that land right on the left or right glass edges. */
static struct { int32_t id; int used; } side_rej[TOUCH_MAX_FINGERS];

static double side_deadzone_px(void) {
    static double px;
    static int inited;
    if (!inited) {
        inited = 1;
        const char *st = getenv("OMA_SELFTEST");
        px = (st && strcmp(st, "1") == 0) ? 0.0 : 10.0;
        const char *e = getenv("OMA_EDGE_SIDE_PX");
        if (e && *e) {
            char *end;
            double v = strtod(e, &end);
            if (end != e && isfinite(v) && v >= 0) px = v;
        }
    }
    return px;
}

static int side_deadzone_hit(double px) {
    double dz = side_deadzone_px() * out_scale();
    return dz > 0 && out_w > 0 && ((px >= 0 && px < dz) || (px > out_w - dz && px <= out_w + 1.0));
}

static void side_rej_add(int32_t id) {
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++)
        if (side_rej[i].used && side_rej[i].id == id) return;
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++)
        if (!side_rej[i].used) { side_rej[i].used = 1; side_rej[i].id = id; return; }
}

static int side_rej_has(int32_t id) {
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++)
        if (side_rej[i].used && side_rej[i].id == id) return 1;
    return 0;
}

static void side_rej_del(int32_t id) {
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++)
        if (side_rej[i].used && side_rej[i].id == id) { side_rej[i].used = 0; return; }
}

static void side_rej_clear(void) {
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++) side_rej[i].used = 0;
}

/* ---- gesture log (OMA_GESTURE_LOG), read once ---- */
static const char *glog_path(void) {
    static const char *p;
    static int inited;
    if (!inited) {
        inited = 1;
        const char *e = getenv("OMA_GESTURE_LOG");
        if (e && *e) p = e;
    }
    return p;
}

/* Appends one line, "<HH:MM:SS.mmm> <fmt...>"; the file is opened and closed per line. */
static void glog(const char *fmt, ...) {
    const char *p = glog_path();
    if (!p) return;
    FILE *f = fopen(p, "a");
    if (!f) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t sec = ts.tv_sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    fprintf(f, "%02d:%02d:%02d.%03ld ", tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* ---- swipe direction ratio (OMA_SWIPE_RATIO), read once; default 1.3, clamped to [1, 5] ---- */
static double swipe_ratio(void) {
    static double r;
    static int inited;
    if (!inited) {
        inited = 1;
        r = 1.3;
        const char *e = getenv("OMA_SWIPE_RATIO");
        if (e && *e) {
            char *end;
            double v = strtod(e, &end);
            if (end != e && isfinite(v)) r = v;
        }
        if (r < 1.0) r = 1.0;
        if (r > 5.0) r = 5.0;
    }
    return r;
}

/* ---- keyboard pass-through regions (OMA_TOUCH_REGIONS or $XDG_RUNTIME_DIR/omamango-touch-regions) ---- */
struct kreg { int x0, y0, x1, y1; };
#define KR_MAX 8
static struct kreg kr[KR_MAX];
static int kr_n;
static struct kreg pr[KR_MAX];         /* "ptr x0 y0 x1 y1" lines: focus-mode pointer regions */
static int pr_n;
static int kr_checked;
static time_t kr_sec;
static long kr_nsec;
static off_t kr_size;

static const char *kr_path_get(void) {
    static char buf[512];
    static const char *p;
    static int inited;
    if (!inited) {
        inited = 1;
        const char *e = getenv("OMA_TOUCH_REGIONS");
        if (e && *e) {
            p = e;
        } else {
            const char *xdg = getenv("XDG_RUNTIME_DIR");
            if (xdg && *xdg && snprintf(buf, sizeof buf, "%s/omamango-touch-regions", xdg) < (int)sizeof buf) p = buf;
        }
    }
    return p;
}

/* appends a region (corners in any order) up to KR_MAX entries */
static void kreg_add(struct kreg *arr, int *n, int x0, int y0, int x1, int y1) {
    if (*n >= KR_MAX) return;
    arr[*n].x0 = x0 < x1 ? x0 : x1;
    arr[*n].x1 = x0 < x1 ? x1 : x0;
    arr[*n].y0 = y0 < y1 ? y0 : y1;
    arr[*n].y1 = y0 < y1 ? y1 : y0;
    (*n)++;
}

/* Re-reads the regions file only when its mtime or size changed (or it appeared/vanished). */
static void kbd_refresh(void) {
    const char *path = kr_path_get();
    if (!path) return;
    struct stat st;
    int ok = stat(path, &st) == 0;
    time_t sec = ok ? st.st_mtim.tv_sec : 0;
    long nsec = ok ? st.st_mtim.tv_nsec : 0;
    off_t size = ok ? st.st_size : 0;
    if (kr_checked && sec == kr_sec && nsec == kr_nsec && size == kr_size) return;
    kr_checked = 1;
    kr_sec = sec;
    kr_nsec = nsec;
    kr_size = size;
    kr_n = 0;
    pr_n = 0;
    FILE *f = ok ? fopen(path, "r") : NULL;
    if (!f) { dbg("touch: no regions file %s, no keyboard pass-through", path); return; }
    char line[128];
    while (fgets(line, sizeof line, f)) {
        int x0, y0, x1, y1;
        if (sscanf(line, "ptr %d %d %d %d", &x0, &y0, &x1, &y1) == 4) kreg_add(pr, &pr_n, x0, y0, x1, y1);
        else if (sscanf(line, "kbd %d %d %d %d", &x0, &y0, &x1, &y1) == 4) kreg_add(kr, &kr_n, x0, y0, x1, y1);
        else if (sscanf(line, "%d %d %d %d", &x0, &y0, &x1, &y1) == 4) kreg_add(kr, &kr_n, x0, y0, x1, y1);
    }
    fclose(f);
    dbg("touch: loaded %d keyboard pass-through and %d pointer region(s) from %s", kr_n, pr_n, path);
}

static int kbd_hit(double x, double y) {
    for (int i = 0; i < kr_n; i++)
        if (x >= kr[i].x0 && x <= kr[i].x1 && y >= kr[i].y0 && y <= kr[i].y1) return 1;
    return 0;
}

static int pr_hit(double x, double y) {
    for (int i = 0; i < pr_n; i++)
        if (x >= pr[i].x0 && x <= pr[i].x1 && y >= pr[i].y0 && y <= pr[i].y1) return 1;
    return 0;
}

/* Runs a command without leaving a zombie: the shell is a grandchild, reparented to init. */
static void spawn_sh(const char *cmd) {
    pid_t p = fork();
    if (p < 0) { dbg("touch: fork failed"); return; }
    if (p == 0) {
        if (fork() == 0) {
            execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    int st;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR) ;
}

static int env_set(const char *var) {
    const char *cmd = getenv(var);
    return cmd && *cmd;
}

/* Runs the command in $var. With OMA_GESTURE_LOG set, its output and exit status go to the log. */
static void run_env(const char *var) {
    const char *cmd = getenv(var);
    if (!cmd || !*cmd) { dbg("touch: %s unset, nothing to run", var); return; }
    dbg("touch: running %s = %s", var, cmd);
    const char *lp = glog_path();
    if (lp) {
        char buf[4096];
        int n = snprintf(buf, sizeof buf, "( %s ) >>'%s' 2>&1; echo \"    exit $? : %s\" >>'%s'", cmd, lp, var, lp);
        if (n > 0 && (size_t)n < sizeof buf) { spawn_sh(buf); return; }
        dbg("touch: %s too long for the gesture log, run unlogged", var);
    }
    spawn_sh(cmd);
}

static void gesture_sample(uint32_t time) {
    tf_stats(&g_cx, &g_cy, &g_s);
    if (tf_count > g_fmax) g_fmax = tf_count;
    if (g_mode == GM_NATIVE_SWIPE) {
        native_swipe_update(time, g_cx, g_c0y);
        return;
    }
    if (g_mode != GM_UNDECIDED || !native_gestures_on()) return;
    double dx = g_cx - g_c0x, dy = g_cy - g_c0y;
    double ads = fabs(g_s - g_s0);
    double s = out_scale();
    if (fabs(dx) > 18.0 * s && fabs(dx) > swipe_ratio() * fabs(dy) && ads < fabs(dx) * 0.85) {
        g_mode = GM_NATIVE_SWIPE;
        native_swipe_begin(time, 3, g_c0x, g_c0y, 1.0, 0);
        native_swipe_update(time, g_cx, g_c0y);
    }
}

static void gesture_end(uint32_t time) {
    gesture_on = 0;
    int64_t now = mono_ms();
    if (g_mode == GM_NATIVE_SWIPE) {
        g_mode = GM_UNDECIDED;
        native_swipe_end(time, 0);
        last_nontap_end_ms = now;
        tap_pending = 0;
        return;
    }
    g_mode = GM_UNDECIDED;
    int64_t dur = now - g_t0;
    double dx = g_cx - g_c0x, dy = g_cy - g_c0y;
    double move = sqrt(dx * dx + dy * dy);
    double ds = g_s - g_s0, ads = fabs(ds);
    double speed = (double)(dur > 0 ? dur : 1);
    const char *kind = "ignored", *dir = "-", *var = NULL;

    if (dur < 350 && move < 40 && ads < 40) {
        if (g_t0 - last_nontap_end_ms < tap3_quiet_ms()) {
            /* finger bounce after a swipe, pinch or ignored gesture: nothing runs */
            tap_pending = 0;
            kind = "tap3-bounce";
            dbg("touch: tap3 bounce (dur %lld ms, %lld ms after a non-tap gesture)", (long long)dur,
                (long long)(g_t0 - last_nontap_end_ms));
        } else if (tap_pending && now - last_tap_ms < 500) {
            if (g_t0 - last_tap_ms < 60) {
                /* the second tap starts right after the first: bounce, and the pair is not a double tap */
                tap_pending = 0;
                kind = "tap3-bounce";
                dbg("touch: tap3 bounce (second tap %lld ms after the first)", (long long)(g_t0 - last_tap_ms));
            } else {
                tap_pending = 0;
                kind = "tap3-double";
                var = "OMA_TAP3_CMD";
                dbg("touch: tap3 double (dur %lld ms, move %.1f, spread %.1f)", (long long)dur, move, ds);
            }
        } else {
            tap_pending = 1;
            last_tap_ms = now;
            kind = "tap3";
            dbg("touch: tap3 (dur %lld ms, move %.1f, spread %.1f)", (long long)dur, move, ds);
        }
    } else if (ads > 80 && ads > move) {
        const char *pv = ds > 0 ? "OMA_PINCH_OUT_CMD" : "OMA_PINCH_IN_CMD";
        kind = ds > 0 ? "pinch-out" : "pinch-in";
        var = env_set(pv) ? pv : "OMA_PINCH_CMD";
        last_nontap_end_ms = now;
        tap_pending = 0;
        dbg("touch: pinch %s (spread %+.1f, move %.1f)", ds > 0 ? "out" : "in", ds, move);
    } else if (move > 120 || (move > 60 && move / speed > 0.5)) {
        double r = swipe_ratio();
        dir = "diagonal";
        if (fabs(dx) > r * fabs(dy)) { dir = dx < 0 ? "left" : "right"; }
        else if (fabs(dy) > r * fabs(dx)) { dir = dy < 0 ? "up" : "down"; }
        if (!strcmp(dir, "left")) var = "OMA_SWIPE_LEFT_CMD";
        else if (!strcmp(dir, "right")) var = "OMA_SWIPE_RIGHT_CMD";
        else if (!strcmp(dir, "up")) var = "OMA_SWIPE_UP_CMD";
        else if (!strcmp(dir, "down")) var = "OMA_SWIPE_DOWN_CMD";
        kind = "swipe";
        last_nontap_end_ms = now;
        tap_pending = 0;
        dbg("touch: swipe %s (move %.1f, dx %.1f, dy %.1f, %lld ms)", dir, move, dx, dy, (long long)dur);
    } else {
        last_nontap_end_ms = now;
        tap_pending = 0;
        dbg("touch: gesture ignored (dur %lld ms, move %.1f, spread %+.1f)", (long long)dur, move, ds);
    }
    glog("%s %s dur=%lld move=%.1f dx=%.1f dy=%.1f spread=%+.1f fingers_max=%d cmd=%s",
         kind, dir, (long long)dur, move, dx, dy, ds, g_fmax, var && env_set(var) ? var : "-");
    if (var) run_env(var);
}

/* ---- touch modes (OMA_TOUCH_POINTER, read once; unset, empty or unknown = focus) ----
 *   "0"              off: legacy pass-through, every finger goes to the app as wl_touch.
 *   "1" or "pointer" pointer emulation: gesture fingers (not keyboard pass-through) never reach the app as
 *                    wl_touch. One finger: wl_pointer enter, motion and a BTN_LEFT press, then it drags like a
 *                    mouse; lifted without moving, it is a tap. Two fingers: the button is released and the pair
 *                    scrolls by its centroid movement (finger source axis events). Three fingers: the gesture layer.
 *   "focus"          legacy pass-through plus a focus warp: when a gesture finger is the only one down, the
 *                    wl_pointer gets enter and motion at its position (no button events), so the
 *                    compositor (sloppy focus) focuses the window under it; the app still gets the touch as in "0".
 *                    Three fingers: as in "0".
 * The pointer calls go to the wl_pointer table the backend registered (captured before any scaling wrap);
 * coordinates are in physical px, as the scaled wrappers would have given. Keyboard pass-through fingers go to
 * the app as touch in every mode and never warp the pointer. */
#define TP_BTN_LEFT 0x110u          /* linux/input-event-codes.h BTN_LEFT */
#define TP_AXIS_VERTICAL 0u
#define TP_AXIS_HORIZONTAL 1u
#define TP_SOURCE_FINGER 1u

typedef void (*ptr_enter_fn)(void *, struct wl_proxy *, uint32_t, struct wl_proxy *, wl_fixed_t, wl_fixed_t);
typedef void (*ptr_motion_fn)(void *, struct wl_proxy *, uint32_t, wl_fixed_t, wl_fixed_t);
typedef void (*ptr_button_fn)(void *, struct wl_proxy *, uint32_t, uint32_t, uint32_t, uint32_t);
typedef void (*ptr_axis_fn)(void *, struct wl_proxy *, uint32_t, uint32_t, wl_fixed_t);
typedef void (*ptr_source_fn)(void *, struct wl_proxy *, uint32_t);
typedef void (*ptr_stop_fn)(void *, struct wl_proxy *, uint32_t, uint32_t);

/* wl_pointer listener slots */
enum { PT_ENTER, PT_LEAVE, PT_MOTION, PT_BUTTON, PT_AXIS, PT_FRAME, PT_AXIS_SOURCE, PT_AXIS_STOP };
/* pointer states for the gesture fingers */
enum { PS_NONE, PS_PRESS, PS_SCROLL, PS_DEAD };  /* DEAD: fingers down, pointer ignores them until all lift */

static int touch_pointer_force = -1; /* selftest override: 0, 1 or 2 (mode); -1 = OMA_TOUCH_POINTER */
static int touch_pointer_env = -1;   /* OMA_TOUCH_POINTER as a mode (0, 1, 2), read once */
static void *ptr_src;                /* the wl_pointer table captured (only the first one) */
static void (*ptr_orig[16])(void);   /* copy of its original functions */
static struct wl_proxy *ptr_proxy;   /* latest wl_pointer proxy and its app data */
static void *ptr_data;
static int ps = PS_NONE;
static int32_t tp_id = -1;           /* the finger that holds the button */
static int64_t tp_t0;                /* monotonic ms when it went down */
static double tp_x0, tp_y0;          /* its down position (scaled px) */
static double tp_lx, tp_ly;          /* its last position (scaled px) */
static double tp_cx, tp_cy;          /* scroll: centroid at the last sample (scaled px) */
static int tp_sc_n;                  /* scroll: events sent */
static double tp_sc_dx, tp_sc_dy;    /* scroll: total centroid movement (logical px) */

/* the touch mode: 0 off, 1 pointer emulation, 2 focus (default) */
static int touch_mode(void) {
    if (touch_pointer_force >= 0) return touch_pointer_force;
    if (touch_pointer_env < 0) {
        const char *e = getenv("OMA_TOUCH_POINTER");
        touch_pointer_env = 2;
        if (e && !strcmp(e, "0")) touch_pointer_env = 0;
        else if (e && (!strcmp(e, "1") || !strcmp(e, "pointer"))) touch_pointer_env = 1;
        else if (e && *e && strcmp(e, "focus")) dbg("touch: OMA_TOUCH_POINTER=%s unknown, using focus", e);
    }
    return touch_pointer_env;
}

/* focus mode: the first gesture finger went down inside a "ptr" region, so this interaction is pointer emulation
 * (the touch never reaches the app). Set in tc_down, cleared when all gesture fingers are up, on cancel and on
 * gesture enter. */
static int ptr_session;
static int ptr_on(void) { return (touch_mode() == 1 || ptr_session) && ptr_src != NULL; }
static int focus_on(void) { return touch_mode() == 2 && ptr_src != NULL; }

/* the selftest's fake proxy cannot answer wl_proxy_get_version, so it reports version 5 */
static uint32_t ptr_version(void) {
    static int selftest = -1;
    if (selftest < 0) selftest = getenv("OMA_SELFTEST") != NULL;
    return selftest ? 5 : proxy_version(ptr_proxy);
}

/* OMA_SCROLL_FACTOR (finger scroll multiplier), read once; default 1.0 */
static double scroll_factor(void) {
    static double f = 1.0;
    static int inited;
    if (!inited) {
        inited = 1;
        const char *e = getenv("OMA_SCROLL_FACTOR");
        if (e && *e) {
            char *end;
            double v = strtod(e, &end);
            if (end != e && isfinite(v)) f = v;
        }
    }
    return f;
}

static void pev_enter(uint32_t serial, struct wl_proxy *s, wl_fixed_t x, wl_fixed_t y) {
    if (ptr_orig[PT_ENTER]) ((ptr_enter_fn)ptr_orig[PT_ENTER])(ptr_data, ptr_proxy, serial, s, x, y);
}
static void pev_motion(uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    if (ptr_orig[PT_MOTION]) ((ptr_motion_fn)ptr_orig[PT_MOTION])(ptr_data, ptr_proxy, t, x, y);
}
static void pev_button(uint32_t serial, uint32_t t, uint32_t button, uint32_t state) {
    if (ptr_orig[PT_BUTTON]) ((ptr_button_fn)ptr_orig[PT_BUTTON])(ptr_data, ptr_proxy, serial, t, button, state);
}
static void pev_axis(uint32_t t, uint32_t axis, wl_fixed_t v) {
    if (ptr_orig[PT_AXIS]) ((ptr_axis_fn)ptr_orig[PT_AXIS])(ptr_data, ptr_proxy, t, axis, v);
}
static void pev_frame(void) {
    if (ptr_orig[PT_FRAME]) ((td_frame_fn)ptr_orig[PT_FRAME])(ptr_data, ptr_proxy);
}
static void pev_source(void) {
    if (ptr_version() >= 5 && ptr_orig[PT_AXIS_SOURCE])
        ((ptr_source_fn)ptr_orig[PT_AXIS_SOURCE])(ptr_data, ptr_proxy, TP_SOURCE_FINGER);
}
static void pev_stop(uint32_t t, uint32_t axis) {
    if (ptr_version() >= 5 && ptr_orig[PT_AXIS_STOP]) ((ptr_stop_fn)ptr_orig[PT_AXIS_STOP])(ptr_data, ptr_proxy, t, axis);
}

static void pt_reset(void) { ps = PS_NONE; tp_id = -1; }

/* with no finger left, nothing is pending any more */
static void pt_settle(void) { if (tf_count == 0) { pt_reset(); ptr_session = 0; } }

/* releases the button and logs the press as a tap (moved < 10 logical px) or a drag */
static void pt_release_press(uint32_t t) {
    pev_button(++touch_serial, t, TP_BTN_LEFT, 0);
    pev_frame();
    double s = out_scale();
    double dx = (tp_lx - tp_x0) / s, dy = (tp_ly - tp_y0) / s;
    int64_t dur = mono_ms() - tp_t0;
    if (sqrt(dx * dx + dy * dy) < 10.0) {
        wsov_open = 0; /* a tap in workspace overview selects the target and closes it */
        glog("tap x=%.1f y=%.1f dur=%lld", tp_x0 / s, tp_y0 / s, (long long)dur);
        dbg("touch: pointer tap (dur %lld ms)", (long long)dur);
    } else {
        glog("drag dx=%.1f dy=%.1f dur=%lld", dx, dy, (long long)dur);
        dbg("touch: pointer drag (dx %.1f, dy %.1f, dur %lld ms)", dx, dy, (long long)dur);
    }
}

static void pt_end_scroll(uint32_t t) {
    pev_source();
    pev_stop(t, TP_AXIS_VERTICAL);
    pev_stop(t, TP_AXIS_HORIZONTAL);
    pev_frame();
    glog("scroll total_dx=%.1f total_dy=%.1f events=%d", tp_sc_dx, tp_sc_dy, tp_sc_n);
    dbg("touch: pointer scroll ended (%d events)", tp_sc_n);
}

/* ends the running pointer interaction (before a 3-finger gesture); the rest of the fingers do nothing */
static void pt_stop(uint32_t t) {
    if (ps == PS_PRESS) pt_release_press(t);
    else if (ps == PS_SCROLL) pt_end_scroll(t);
    ps = PS_DEAD;
}

/* a gesture finger went down; tf_count already includes it */
static void pt_down(uint32_t t, struct wl_proxy *surf, int32_t id, wl_fixed_t sx, wl_fixed_t sy) {
    if (tf_count == 1) {
        struct wl_proxy *s = surf ? surf : touch_surf;
        if (!s) { ps = PS_DEAD; dbg("touch: pointer press dropped, no surface yet"); return; }
        ps = PS_PRESS;
        tp_id = id;
        tp_t0 = mono_ms();
        tp_x0 = tp_lx = wl_fixed_to_double(sx);
        tp_y0 = tp_ly = wl_fixed_to_double(sy);
        pev_enter(++touch_serial, s, sx, sy);
        pev_motion(t, sx, sy);
        pev_button(++touch_serial, t, TP_BTN_LEFT, 1);
        pev_frame();
        dbg("touch: pointer press at %.1f,%.1f", tp_x0, tp_y0);
    } else if (tf_count == 2) {
        if (ps == PS_PRESS) pt_release_press(t);
        double cx, cy, sp;
        tf_stats(&cx, &cy, &sp);
        ps = PS_SCROLL;
        tp_cx = cx; tp_cy = cy;
        tp_sc_n = 0; tp_sc_dx = 0; tp_sc_dy = 0;
        dbg("touch: pointer scroll started");
    }
}

static void pt_motion(uint32_t t, int32_t id, wl_fixed_t sx, wl_fixed_t sy) {
    if (ps == PS_PRESS && id == tp_id) {
        tp_lx = wl_fixed_to_double(sx);
        tp_ly = wl_fixed_to_double(sy);
        pev_motion(t, sx, sy);
        pev_frame();
    } else if (ps == PS_SCROLL) {
        double cx, cy, sp;
        tf_stats(&cx, &cy, &sp);
        double s = out_scale(), f = scroll_factor();
        double dxl = (cx - tp_cx) / s, dyl = (cy - tp_cy) / s;
        tp_cx = cx; tp_cy = cy;
        tp_sc_dx += dxl; tp_sc_dy += dyl;
        double vx = -dxl * f, vy = -dyl * f; /* content follows the fingers: moving up scrolls down */
        if (vx == 0 && vy == 0) return;
        tp_sc_n++;
        pev_source();
        if (vy != 0) pev_axis(t, TP_AXIS_VERTICAL, wl_fixed_from_double(vy));
        if (vx != 0) pev_axis(t, TP_AXIS_HORIZONTAL, wl_fixed_from_double(vx));
        pev_frame();
    }
}

/* a gesture finger was lifted (already removed from tf); id had a pointer state when fi >= 0 */
static void pt_up(uint32_t t, int32_t id) {
    if (ps == PS_PRESS && id == tp_id) { pt_release_press(t); ps = PS_DEAD; }
    else if (ps == PS_SCROLL) { pt_end_scroll(t); ps = PS_DEAD; }
}

static void gesture_enter(void *data, struct wl_proxy *t) {
    gesture_on = 1;
    g_mode = GM_UNDECIDED;
    wsov_open = 0;
    g_t0 = mono_ms();
    tf_stats(&g_c0x, &g_c0y, &g_s0);
    g_cx = g_c0x; g_cy = g_c0y; g_s = g_s0;
    g_fmax = tf_count;
    dbg("touch: 3 fingers down, gesture mode");
    /* in pointer mode the app never saw the gesture fingers: only keyboard fingers need the cancel */
    if (!ptr_on() || tf_kbd > 0) {
        if (touch_orig[TS_CANCEL]) ((td_frame_fn)touch_orig[TS_CANCEL])(data, t);
        if (touch_orig[TS_FRAME]) ((td_frame_fn)touch_orig[TS_FRAME])(data, t);
    }
    ptr_session = 0; /* after the check above: a focus-mode pointer session never sent the app a touch */
}

/* focus mode: the first gesture finger down moves the pointer under it (enter + motion, no button), so the
 * compositor focuses the window there; the touch itself is then forwarded to the app as in mode 0. */
static void focus_warp(uint32_t t, struct wl_proxy *surf, wl_fixed_t sx, wl_fixed_t sy) {
    struct wl_proxy *s = surf ? surf : touch_surf;
    if (!s) { dbg("touch: focus warp skipped, no surface yet"); return; }
    pev_enter(++touch_serial, s, sx, sy);
    pev_motion(t, sx, sy);
    pev_frame();
    dbg("touch: focus warp to %.1f,%.1f", wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}

/* ---- wrappers: same signatures as wl_touch_listener ---- */

static wl_fixed_t scale_fixed(wl_fixed_t v) { return (wl_fixed_t)((int64_t)v * out_scale()); }

static void cancel_app_touch(void *data, struct wl_proxy *t, uint32_t time) {
    if (ptr_on()) {
        pt_stop(time);
    } else {
        if (touch_orig[TS_CANCEL]) ((td_frame_fn)touch_orig[TS_CANCEL])(data, t);
        if (touch_orig[TS_FRAME]) ((td_frame_fn)touch_orig[TS_FRAME])(data, t);
    }
}

static void tc_down(void *data, struct wl_proxy *t, uint32_t serial, uint32_t time, struct wl_proxy *surf, int32_t id,
                    wl_fixed_t x, wl_fixed_t y) {
    wl_fixed_t sx = scale_fixed(x), sy = scale_fixed(y);
    double px = wl_fixed_to_double(sx), py = wl_fixed_to_double(sy);
    if (surf) touch_surf = surf;
    if (side_deadzone_hit(px)) {
        side_rej_add(id);
        dbg("touch: side deadzone rejected id=%d at %.1f,%.1f (out_w=%d)", id, px, py, out_w);
        return;
    }
    if (tf_none_down()) kbd_refresh();
    if (!gesture_on && kbd_hit(px, py)) {
        tf_add(id, px, py, 1);
        if (touch_orig[TS_DOWN]) ((td_down_fn)touch_orig[TS_DOWN])(data, t, serial, time, surf, id, sx, sy);
        return;
    }
    if (tf_count == 0) ptr_session = 0; /* no gesture finger was down: any earlier session is over */
    tf_add(id, px, py, 0);
    int hit_pr = (!gesture_on && tf_count == 1 && focus_on() && pr_hit(px, py));
    if (hit_pr || (!gesture_on && tf_count == 1 && focus_on() && wsov_open)) {
        ptr_session = 1;
        dbg("touch: focus pointer session (%s) at %.1f,%.1f", hit_pr ? "ptr-region" : "wsov", px, py);
    }
    if (tf_count == 1 && !gesture_on && edge_in_band(py)) {
        edge_id = id; edge_armed = 1; edge_swallow = 0;
        edge_x0 = px; edge_y0 = py;
        if (hit_pr && ptr_on()) {
            edge_ptr_defer = 1;
            edge_defer_surf = surf;
            edge_defer_sx = sx;
            edge_defer_sy = sy;
            edge_defer_time = time;
        }
    } else if (tf_count >= 2) {
        if (edge_ptr_defer) {
            edge_ptr_defer = 0;
            /* flush deferred first finger before second finger starts scroll/gesture */
            if (ptr_on()) pt_down(edge_defer_time, edge_defer_surf, edge_id, edge_defer_sx, edge_defer_sy);
        }
        edge_armed = 0;
    }
    if (tf_count == 1 && !gesture_on) {
        if (bedge_in_band(py)) { bedge_id = id; bedge_armed = 1; bedge_swallow = 0; bedge_mode = BM_NONE; bedge_x0 = px; bedge_y0 = py; }
        else bedge_disarm();
    } else if (tf_count >= 2) {
        bedge_armed = 0;
    }
    if (gesture_on) { if (tf_count >= 3) gesture_sample(time); return; }
    if (tf_count >= 3) {
        if (nswipe_active) native_swipe_end(time, 1);
        edge_disarm();
        bedge_disarm();
        if (ptr_on()) pt_stop(time);
        gesture_enter(data, t);
        return;
    }
    if (edge_ptr_defer) return; /* hold waybar press until lift or non-pull-down move */
    if (ptr_on()) { pt_down(time, surf, id, sx, sy); return; }
    if (focus_on() && tf_count == 1) focus_warp(time, surf, sx, sy);
    if (touch_orig[TS_DOWN]) ((td_down_fn)touch_orig[TS_DOWN])(data, t, serial, time, surf, id, sx, sy);
}

static void tc_up(void *data, struct wl_proxy *t, uint32_t serial, uint32_t time, int32_t id) {
    if (side_rej_has(id)) { side_rej_del(id); return; }
    int fi = tf_find(id);
    if (fi >= 0 && tf[fi].kbd) {
        tf_del(id);
        if (touch_orig[TS_UP]) ((td_up_fn)touch_orig[TS_UP])(data, t, serial, time, id);
        return;
    }
    if (id == edge_id) {
        int sw = edge_swallow;
        int def = edge_ptr_defer;
        struct wl_proxy *dsurf = edge_defer_surf;
        wl_fixed_t dsx = edge_defer_sx, dsy = edge_defer_sy;
        uint32_t dtime = edge_defer_time;
        edge_disarm();
        if (def) {
            /* clean tap on waybar inside top-edge band: synthesize full press + release */
            if (ptr_on()) {
                pt_down(dtime, dsurf, id, dsx, dsy);
                tf_del(id);
                pt_up(time, id);
                pt_settle();
            } else {
                tf_del(id);
            }
            return;
        }
        if (sw) { tf_del(id); if (ptr_on()) pt_settle(); return; }
    }
    if (id == bedge_id) {
        int sw = bedge_swallow;
        int bm = bedge_mode;
        bedge_disarm();
        if (sw) {
            if (bm != BM_NONE) native_swipe_end(time, 0);
            tf_del(id);
            if (ptr_on()) pt_settle();
            return;
        }
    }
    tf_del(id);
    if (gesture_on) { if (tf_count == 0) gesture_end(time); return; }
    if (ptr_on()) {
        if (fi >= 0) pt_up(time, id);
        pt_settle();
        return;
    }
    if (touch_orig[TS_UP]) ((td_up_fn)touch_orig[TS_UP])(data, t, serial, time, id);
}

static void tc_motion(void *data, struct wl_proxy *t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    if (side_rej_has(id)) return;
    wl_fixed_t sx = scale_fixed(x), sy = scale_fixed(y);
    double px = wl_fixed_to_double(sx), py = wl_fixed_to_double(sy);
    int i = tf_find(id);
    if (i >= 0) { tf[i].x = px; tf[i].y = py; }
    if (i >= 0 && tf[i].kbd) {
        if (touch_orig[TS_MOTION]) ((td_motion_fn)touch_orig[TS_MOTION])(data, t, time, id, sx, sy);
        return;
    }
    if (id == edge_id && edge_swallow) return;
    if (id == edge_id && edge_armed) {
        double dx = px - edge_x0, dy = py - edge_y0;
        double s = out_scale();
        if (dy > 30.0 * s && fabs(dy) > 1.8 * fabs(dx)) {
            int was_defer = edge_ptr_defer;
            edge_armed = 0;
            edge_swallow = 1;
            edge_ptr_defer = 0;
            const char *var = "OMA_EDGE_TOP_CMD";
            if (out_w > 0) {
                const char *side = edge_x0 < out_w / 2.0 ? "OMA_EDGE_TOP_LEFT_CMD" : "OMA_EDGE_TOP_RIGHT_CMD";
                if (env_set(side)) var = side;
            }
            dbg("touch: top-edge swipe down (dy %.1f, dx %.1f, defer %d)", dy, dx, was_defer);
            glog("edge-top down dur=- move=- dx=%.1f dy=%.1f spread=- fingers_max=1 cmd=%s",
                 dx, dy, env_set(var) ? var : "-");
            if (!was_defer) cancel_app_touch(data, t, time);
            run_env(var);
            return;
        }
        if (edge_ptr_defer) {
            if (fabs(dx) > 14.0 * s || dy < -14.0 * s) {
                /* horizontal drag on waybar: disarm edge pull-down and start normal pointer drag */
                edge_armed = 0;
                edge_ptr_defer = 0;
                if (ptr_on()) {
                    pt_down(edge_defer_time, edge_defer_surf, id, edge_defer_sx, edge_defer_sy);
                    pt_motion(time, id, sx, sy);
                }
            }
            return;
        }
    }
    if (id == bedge_id && bedge_swallow) {
        if (bedge_mode == BM_NATIVE_H) native_swipe_update(time, px, bedge_y0);
        else if (bedge_mode == BM_NATIVE_UP) native_swipe_update(time, bedge_x0, py);
        return;
    }
    if (id == bedge_id && bedge_armed) {
        double dx = px - bedge_x0, dy = py - bedge_y0;
        double s = out_scale();
        if (native_gestures_on() && fabs(dx) > 18.0 * s && fabs(dx) > 1.5 * fabs(dy)) {
            bedge_armed = 0;
            bedge_swallow = 1;
            bedge_mode = BM_NATIVE_H;
            cancel_app_touch(data, t, time);
            native_swipe_begin(time, 4, bedge_x0, bedge_y0, 1.35, 0);
            native_swipe_update(time, px, bedge_y0);
            return;
        }
        if (!native_gestures_on() && fabs(dx) > 80.0 * s && fabs(dx) > 2.0 * fabs(dy)) {
            int left = dx < 0;
            bedge_armed = 0;
            bedge_swallow = 1;
            dbg("touch: bottom-edge swipe %s (dx %.1f, dy %.1f)", left ? "left" : "right", dx, dy);
            glog("edge-bottom %s dx=%.1f dy=%.1f", left ? "left" : "right", dx, dy);
            cancel_app_touch(data, t, time);
            run_env(left ? "OMA_EDGE_BOTTOM_LEFT_CMD" : "OMA_EDGE_BOTTOM_RIGHT_CMD");
            return;
        }
        if (bedge_up_on() && dy < 0 && fabs(dy) > 1.8 * fabs(dx)) {
            if (env_set("OMA_EDGE_BOTTOM_UP_CMD")) {
                if (dy < -55.0 * s) {
                    bedge_armed = 0;
                    bedge_swallow = 1;
                    dbg("touch: bottom-edge swipe up cmd (dy %.1f, dx %.1f)", dy, dx);
                    glog("edge-bottom up dx=%.1f dy=%.1f cmd=OMA_EDGE_BOTTOM_UP_CMD", dx, dy);
                    cancel_app_touch(data, t, time);
                    run_env("OMA_EDGE_BOTTOM_UP_CMD");
                    return;
                }
            } else if (native_gestures_on() && dy < -22.0 * s) {
                bedge_armed = 0;
                bedge_swallow = 1;
                bedge_mode = BM_NATIVE_UP;
                cancel_app_touch(data, t, time);
                native_swipe_begin(time, 4, bedge_x0, bedge_y0, 1.15, 1);
                native_swipe_update(time, bedge_x0, py);
                return;
            }
        }
    }
    if (gesture_on) { if (tf_count >= 3) gesture_sample(time); return; }
    if (ptr_on()) {
        if (i >= 0) pt_motion(time, id, sx, sy);
        return;
    }
    if (touch_orig[TS_MOTION]) ((td_motion_fn)touch_orig[TS_MOTION])(data, t, time, id, sx, sy);
}

static void tc_frame(void *data, struct wl_proxy *t) {
    if (gesture_on && tf_kbd == 0) return;
    if (ptr_on() && tf_kbd == 0) return; /* pointer frames are sent by the pointer path */
    if (touch_orig[TS_FRAME]) ((td_frame_fn)touch_orig[TS_FRAME])(data, t);
}

static void tc_cancel(void *data, struct wl_proxy *t) {
    side_rej_clear();
    if (nswipe_active) native_swipe_end((uint32_t)mono_ms(), 1);
    edge_disarm();
    bedge_disarm(); /* the compositor dropped every touch: no edge arming survives it */
    g_mode = GM_UNDECIDED;
    wsov_open = 0;
    if (gesture_on) { /* compositor dropped every touch: abandon the gesture unclassified */
        gesture_on = 0;
        glog("cancel - dur=%lld move=- dx=- dy=- spread=- fingers_max=%d cmd=-",
             (long long)(mono_ms() - g_t0), g_fmax);
        tf_clear();
        tap_pending = 0;
        ptr_session = 0;
        dbg("touch: cancel during gesture, gesture dropped");
        return;
    }
    if (ptr_on()) { /* the pointer ends; the app gets the cancel only for keyboard fingers it has */
        int kbd = tf_kbd;
        pt_stop((uint32_t)mono_ms());
        pt_reset();
        tf_clear();
        ptr_session = 0;
        if (kbd && touch_orig[TS_CANCEL]) ((td_frame_fn)touch_orig[TS_CANCEL])(data, t);
        return;
    }
    tf_clear();
    ptr_session = 0;
    if (touch_orig[TS_CANCEL]) ((td_frame_fn)touch_orig[TS_CANCEL])(data, t);
}

/* Called from wl_proxy_add_listener for every listener; returns the table libwayland should get. */
static void (**touch_wrap_listener(struct wl_proxy *proxy, void (**impl)(void), void *data))(void) {
    pthread_mutex_lock(&lock);
    if (!touch_src) {
        touch_src = (void *)impl;
        memcpy(touch_orig, impl, sizeof touch_orig);
        touch_impl[TS_DOWN] = (void *)tc_down;
        touch_impl[TS_UP] = (void *)tc_up;
        touch_impl[TS_MOTION] = (void *)tc_motion;
        touch_impl[TS_FRAME] = (void *)tc_frame;
        touch_impl[TS_CANCEL] = (void *)tc_cancel;
        touch_impl[TS_SHAPE] = (void *)impl[TS_SHAPE];
        touch_impl[TS_ORIENTATION] = (void *)impl[TS_ORIENTATION];
        dbg("touch: wl_touch listener wrapped");
    }
    int same = touch_src == (void *)impl;
    touch_proxy = proxy;
    touch_data = data;
    pthread_mutex_unlock(&lock);
    if (!same) { dbg("touch: second wl_touch table not wrapped"); return impl; }
    return (void (**)(void))touch_impl;
}

/* Called from wl_proxy_add_listener for every wl_pointer listener, before any scaling wrap. Keeps a copy of the
 * first table (its functions are the backend's own) and the latest proxy and data to call them with. */
static void touch_note_pointer(struct wl_proxy *proxy, void (**impl)(void), void *data) {
    pthread_mutex_lock(&lock);
    if (!ptr_src) {
        ptr_src = (void *)impl;
        memcpy(ptr_orig, impl, sizeof ptr_orig);
        dbg("touch: wl_pointer listener captured");
    }
    ptr_proxy = proxy;
    ptr_data = data;
    pthread_mutex_unlock(&lock);
}

static void touch_note_request(struct wl_proxy *proxy, const char *cls, uint32_t opcode, union wl_argument *args) {
    (void)proxy;
    if (!touch_xdg_surf && !strcmp(cls, "xdg_wm_base") && opcode == 2) /* get_xdg_surface(id, surface) */
        touch_xdg_surf = (struct wl_proxy *)args[1].o;
}

/* ---- injection (OMA_TOUCH_FIFO) ---- */

enum { TE_DOWN, TE_UP, TE_MOVE, TE_FRAME };
struct tev { int type; int32_t id; int x, y; };
#define TQ_MAX 4096
static struct tev tq[TQ_MAX];
static int tq_head, tq_tail;
static pthread_mutex_t tq_lock = PTHREAD_MUTEX_INITIALIZER;
static struct wl_display *touch_display;   /* the app's display; never the shim's own connection */
static __thread int touch_own_conn;        /* set while the shim opens its own launcher connection */
static int touch_inited;

static void touch_own_connect(int on) { touch_own_conn = on; }

/* Queue one event and wake the dispatch thread with a sync round trip. */
static void tq_push(struct tev e) {
    pthread_mutex_lock(&tq_lock);
    int next = (tq_tail + 1) % TQ_MAX;
    if (next == tq_head) { pthread_mutex_unlock(&tq_lock); dbg("touch: inject queue full"); return; }
    tq[tq_tail] = e;
    tq_tail = next;
    struct wl_display *d = touch_display;
    pthread_mutex_unlock(&tq_lock);
    if (d) {
        wl_display_sync(d); /* callback needs no listener: only its arrival matters */
        wl_display_flush(d);
    }
}

static void *inject_main(void *arg) {
    const char *path = arg;
    for (;;) {
        FILE *f = fopen(path, "r"); /* blocks until a writer opens the FIFO */
        if (!f) { sleep(1); continue; }
        char line[256];
        while (fgets(line, sizeof line, f)) {
            struct tev e;
            int id, x, y, ms;
            if (sscanf(line, "down %d %d %d", &id, &x, &y) == 3) {
                e = (struct tev){TE_DOWN, id, x, y};
                tq_push(e);
                e.type = TE_FRAME;
                tq_push(e);
            } else if (sscanf(line, "move %d %d %d", &id, &x, &y) == 3) {
                e = (struct tev){TE_MOVE, id, x, y};
                tq_push(e);
                e.type = TE_FRAME;
                tq_push(e);
            } else if (sscanf(line, "up %d", &id) == 1) {
                e = (struct tev){TE_UP, id, 0, 0};
                tq_push(e);
                e.type = TE_FRAME;
                tq_push(e);
            } else if (sscanf(line, "sleep %d", &ms) == 1) {
                if (ms > 0 && ms < 60000) usleep((useconds_t)ms * 1000);
            } else if (line[0] != '\n' && line[0] != '#') {
                dbg("touch: bad inject line: %s", line);
            }
        }
        fclose(f);
    }
    return NULL;
}

/* Delivers one queued event through the same wrappers as real input (main thread). */
static void touch_deliver(const struct tev *e) {
    uint32_t t = (uint32_t)mono_ms();
    switch (e->type) {
    case TE_DOWN: {
        struct wl_proxy *s = touch_surf ? touch_surf : touch_xdg_surf;
        if (!s) { dbg("touch: synthetic down dropped, no surface yet"); return; }
        tc_down(touch_data, touch_proxy, ++touch_serial, t, s, e->id, wl_fixed_from_int(e->x), wl_fixed_from_int(e->y));
        break;
    }
    case TE_UP:
        tc_up(touch_data, touch_proxy, ++touch_serial, t, e->id);
        break;
    case TE_MOVE:
        tc_motion(touch_data, touch_proxy, t, e->id, wl_fixed_from_int(e->x), wl_fixed_from_int(e->y));
        break;
    case TE_FRAME:
        tc_frame(touch_data, touch_proxy);
        break;
    }
}

static int touch_draining;

static void touch_drain(void) {
    if (!touch_proxy || touch_draining) return;
    touch_draining = 1;
    for (;;) {
        struct tev e;
        pthread_mutex_lock(&tq_lock);
        if (tq_head == tq_tail) { pthread_mutex_unlock(&tq_lock); break; }
        e = tq[tq_head];
        tq_head = (tq_head + 1) % TQ_MAX;
        pthread_mutex_unlock(&tq_lock);
        touch_deliver(&e);
    }
    touch_draining = 0;
}

static void touch_init(void) {
    if (touch_inited) return;
    touch_inited = 1;
    const char *fifo = getenv("OMA_TOUCH_FIFO");
    if (!fifo || !*fifo) return;
    if (mkfifo(fifo, 0600) < 0 && errno != EEXIST) { dbg("touch: mkfifo %s failed", fifo); return; }
    pthread_t th;
    if (pthread_create(&th, NULL, inject_main, (void *)strdup(fifo)) == 0) pthread_detach(th);
}

static void touch_note_display(struct wl_display *d) {
    if (!d) return;
    if (!touch_own_conn) {
        pthread_mutex_lock(&tq_lock);
        if (!touch_display) touch_display = d;
        pthread_mutex_unlock(&tq_lock);
    }
    touch_init();
}

EXPORT struct wl_display *wl_display_connect(const char *name) {
    REAL(struct wl_display *, wl_display_connect, const char *);
    struct wl_display *d = real_wl_display_connect(name);
    touch_note_display(d);
    return d;
}

EXPORT struct wl_display *wl_display_connect_to_fd(int fd) {
    REAL(struct wl_display *, wl_display_connect_to_fd, int);
    struct wl_display *d = real_wl_display_connect_to_fd(fd);
    touch_note_display(d);
    return d;
}

EXPORT int wl_display_dispatch_pending(struct wl_display *d) {
    REAL(int, wl_display_dispatch_pending, struct wl_display *);
    if (d && d == touch_display) touch_drain();
    return real_wl_display_dispatch_pending(d);
}

EXPORT int wl_display_dispatch(struct wl_display *d) {
    REAL(int, wl_display_dispatch, struct wl_display *);
    if (d && d == touch_display) touch_drain();
    return real_wl_display_dispatch(d);
}
