/* Self-test for the touch layer in touch.c: drives the wrappers with a recording fake app listener.
 * Build: gcc -O1 -Wall -Wno-unused-function $(pkg-config --cflags libdrm) -o selftest gesture-selftest.c \
 *        oma-buffer-allocator-v1-protocol.c -lvulkan -ldl -lwayland-client -lm -pthread
 * Run: ./selftest <scratch dir for the command logs>
 * Checks pass-through scaling, 3-finger cancel, tap3 + double tap, swipe left, pinch out, the top and bottom
 * edge swipes (output 2448x1848 physical, scale 2), and the OMA_TOUCH_FIFO parser (the FIFO thread is driven
 * with a writer and the queue drained by hand). */
#include "omagbm.c"

static int n_down, n_up, n_motion, n_frame, n_cancel;
static double last_down_x, last_down_y;
static void rec_down(void *d, struct wl_proxy *t, uint32_t s, uint32_t tm, struct wl_proxy *sf, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)t; (void)s; (void)tm; (void)sf; (void)id; n_down++; last_down_x = wl_fixed_to_double(x); last_down_y = wl_fixed_to_double(y);
}
static void rec_up(void *d, struct wl_proxy *t, uint32_t s, uint32_t tm, int32_t id) { (void)d; (void)t; (void)s; (void)tm; (void)id; n_up++; }
static void rec_motion(void *d, struct wl_proxy *t, uint32_t tm, int32_t id, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)t; (void)tm; (void)id; (void)x; (void)y; n_motion++; }
static void rec_frame(void *d, struct wl_proxy *t) { (void)d; (void)t; n_frame++; }
static void rec_cancel(void *d, struct wl_proxy *t) { (void)d; (void)t; n_cancel++; }

/* recording wl_pointer listener (the table the backend would register) */
static int p_enter, p_motion, p_press, p_release, p_frame, p_src, p_stop_v, p_stop_h;
static double axis_sum_v;
static void prec_enter(void *d, struct wl_proxy *p, uint32_t s, struct wl_proxy *sf, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)p; (void)s; (void)sf; (void)x; (void)y; p_enter++; }
static void prec_motion(void *d, struct wl_proxy *p, uint32_t tm, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)p; (void)tm; (void)x; (void)y; p_motion++; }
static void prec_button(void *d, struct wl_proxy *p, uint32_t s, uint32_t tm, uint32_t b, uint32_t st) {
    (void)d; (void)p; (void)s; (void)tm;
    if (b == 0x110) { if (st) p_press++; else p_release++; }
}
static void prec_axis(void *d, struct wl_proxy *p, uint32_t tm, uint32_t axis, wl_fixed_t v) { (void)d; (void)p; (void)tm; if (axis == 0) axis_sum_v += wl_fixed_to_double(v); }
static void prec_frame(void *d, struct wl_proxy *p) { (void)d; (void)p; p_frame++; }
static void prec_source(void *d, struct wl_proxy *p, uint32_t src) { (void)d; (void)p; (void)src; p_src++; }
static void prec_stop(void *d, struct wl_proxy *p, uint32_t tm, uint32_t axis) { (void)d; (void)p; (void)tm; if (axis == 0) p_stop_v++; else p_stop_h++; }
static void (*ptbl[16])(void);
static void prec_reset(void) { p_enter = p_motion = p_press = p_release = p_frame = p_src = p_stop_v = p_stop_h = 0; axis_sum_v = 0; }

/* recording native swipe hooks */
static int ns_begins, ns_updates, ns_ends, ns_cancelled;
static uint32_t ns_last_fingers;
static double ns_sum_dx, ns_sum_dy;
static void nrec_begin(uint32_t f) { ns_begins++; ns_last_fingers = f; }
static void nrec_update(uint32_t f, double dx, double dy) { ns_updates++; ns_last_fingers = f; ns_sum_dx += dx; ns_sum_dy += dy; }
static void nrec_end(int cancelled) { ns_ends++; ns_cancelled = cancelled; }
static void nrec_reset(void) { ns_begins = ns_updates = ns_ends = ns_cancelled = 0; ns_last_fingers = 0; ns_sum_dx = ns_sum_dy = 0; }

static int failures;
#define CHECK(cond, msg) do { if (!(cond)) { failures++; printf("FAIL: %s\n", msg); } else printf("ok:   %s\n", msg); } while (0)

static struct wl_proxy *fake_touch = (struct wl_proxy *)&fake_touch;
static struct wl_proxy *fake_surf = (struct wl_proxy *)&fake_surf;
static void D(int id, int x, int y) { tc_down(NULL, fake_touch, 1, 0, fake_surf, id, wl_fixed_from_int(x), wl_fixed_from_int(y)); }
static void M(int id, int x, int y) { tc_motion(NULL, fake_touch, 0, id, wl_fixed_from_int(x), wl_fixed_from_int(y)); }
static void U(int id) { tc_up(NULL, fake_touch, 1, 0, id); }

/* the command runs in a detached grandchild, so give it time to write before counting */
static int count_lines(const char *path) {
    FILE *f; int n = 0; char b[128];
    usleep(400000);
    f = fopen(path, "r");
    if (!f) return 0;
    while (fgets(b, sizeof b, f)) n++;
    fclose(f);
    return n;
}

/* a 3-finger tap (instant) and a 3-finger swipe left of 200 logical px (instant) */
static void tap3_gesture(void) { D(1, 100, 100); D(2, 150, 100); D(3, 125, 150); U(1); U(2); U(3); }
static void swipe3_gesture(void) {
    D(1, 100, 300); D(2, 150, 300); D(3, 125, 340);
    for (int s = 1; s <= 10; s++) { M(1, 100 - 20 * s, 300); M(2, 150 - 20 * s, 300); M(3, 125 - 20 * s, 340); }
    U(1); U(2); U(3);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char tap[512], left[512], pout[512], pin[512];
    snprintf(tap, sizeof tap, "echo tap >> %s/tap.log", dir);
    snprintf(left, sizeof left, "echo left >> %s/left.log", dir);
    snprintf(pout, sizeof pout, "echo out >> %s/pout.log", dir);
    snprintf(pin, sizeof pin, "echo in >> %s/pin.log", dir);
    setenv("OMAGBM_SCALE", "2", 1);
    setenv("OMA_TAP3_CMD", tap, 1);
    setenv("OMA_SWIPE_LEFT_CMD", left, 1);
    setenv("OMA_PINCH_OUT_CMD", pout, 1);
    setenv("OMA_PINCH_IN_CMD", pin, 1);
    char edge[512];
    snprintf(edge, sizeof edge, "echo edge >> %s/edge.log", dir);
    setenv("OMA_EDGE_TOP_CMD", edge, 1);
    char bl[512], br[512];
    snprintf(bl, sizeof bl, "echo bl >> %s/bedge_left.log", dir);
    snprintf(br, sizeof br, "echo br >> %s/bedge_right.log", dir);
    setenv("OMA_EDGE_BOTTOM_LEFT_CMD", bl, 1);
    setenv("OMA_EDGE_BOTTOM_RIGHT_CMD", br, 1);
    out_w = 2448; out_h = 1848; /* physical output size; bottom band is y > 1848 - 28*2 */
    char ep[600];
    snprintf(ep, sizeof ep, "%s/edge.log", dir); remove(ep);
    snprintf(ep, sizeof ep, "%s/bedge_left.log", dir); remove(ep);
    snprintf(ep, sizeof ep, "%s/bedge_right.log", dir); remove(ep);
    char p[600];
    snprintf(p, sizeof p, "%s/tap.log", dir); remove(p);
    snprintf(p, sizeof p, "%s/left.log", dir); remove(p);
    snprintf(p, sizeof p, "%s/pout.log", dir); remove(p);
    snprintf(p, sizeof p, "%s/pin.log", dir); remove(p);

    touch_orig[TS_DOWN] = (void (*)(void))rec_down;
    touch_orig[TS_UP] = (void (*)(void))rec_up;
    touch_orig[TS_MOTION] = (void (*)(void))rec_motion;
    touch_orig[TS_FRAME] = (void (*)(void))rec_frame;
    touch_orig[TS_CANCEL] = (void (*)(void))rec_cancel;
    touch_proxy = fake_touch;

    /* keyboard pass-through region, read on the first tc_down: must be set before it */
    setenv("OMA_SELFTEST", "1", 1);
    unsetenv("OMA_TOUCH_POINTER");
    char rg[600];
    snprintf(rg, sizeof rg, "%s/regions.txt", dir);
    FILE *rf = fopen(rg, "w");
    if (rf) { fputs("3000 3000 3200 3200\n", rf); fclose(rf); }
    setenv("OMA_TOUCH_REGIONS", rg, 1);

    /* the cases up to 9 check touch pass-through: mode 0 (off) forced explicitly */
    touch_pointer_force = 0;

    /* 1. pass-through with two fingers, scaled x2 */
    D(1, 10, 10); D(2, 20, 20);
    CHECK(n_down == 2 && last_down_x == 40 && last_down_y == 40, "two fingers forwarded and scaled (x2)");
    U(1); U(2);
    CHECK(n_up == 2 && n_cancel == 0, "two fingers up forwarded, no cancel");

    /* 2. tap3 twice -> OMA_TAP3_CMD once */
    for (int round = 0; round < 2; round++) {
        if (round) usleep(100000); /* the second tap must start >= 60 ms after the first ended */
        D(1, 100, 100); D(2, 150, 100); D(3, 125, 150);
        CHECK(n_cancel == round + 1, round ? "2nd gesture: cancel sent once" : "3rd finger: cancel sent once");
        U(1); U(2); U(3);
    }
    snprintf(p, sizeof p, "%s/tap.log", dir);
    CHECK(count_lines(p) == 1, "double tap runs OMA_TAP3_CMD exactly once");

    /* 3. swipe left: centroid moves 200 logical px left, mostly horizontal */
    D(1, 100, 300); D(2, 150, 300); D(3, 125, 340);
    for (int s = 1; s <= 10; s++) { M(1, 100 - 20 * s, 300); M(2, 150 - 20 * s, 300); M(3, 125 - 20 * s, 340); }
    U(1); U(2); U(3);
    snprintf(p, sizeof p, "%s/left.log", dir);
    CHECK(count_lines(p) == 1, "swipe left runs OMA_SWIPE_LEFT_CMD");

    /* 4. pinch out: spread grows by ~133 logical px, centroid barely moves */
    D(1, 150, 500); D(2, 200, 500); D(3, 175, 600);
    M(1, 0, 500); M(2, 300, 500); M(3, 150, 650);
    U(1); U(2); U(3);
    snprintf(p, sizeof p, "%s/pout.log", dir);
    CHECK(count_lines(p) == 1, "pinch out runs OMA_PINCH_OUT_CMD");

    /* 5. pinch in: reverse */
    D(1, 0, 500); D(2, 300, 500); D(3, 150, 650);
    M(1, 150, 500); M(2, 200, 500); M(3, 175, 600);
    U(1); U(2); U(3);
    snprintf(p, sizeof p, "%s/pin.log", dir);
    CHECK(count_lines(p) == 1, "pinch in runs OMA_PINCH_IN_CMD");

    /* 6. injection queue path: tq_push + touch_drain (no display: no sync sent) */
    int before = n_down;
    struct tev e = {TE_DOWN, 7, 30, 30};
    tq_push(e);
    e.type = TE_FRAME; tq_push(e);
    touch_drain();
    CHECK(n_down == before + 1 && last_down_x == 60, "queued synthetic down delivered scaled");
    e.type = TE_UP; e.id = 7; tq_push(e);
    touch_drain();
    CHECK(n_up == 3, "queued synthetic up delivered");

    /* 7. OMA_TOUCH_FIFO: the injector thread parses lines, drained on the dispatch thread */
    snprintf(p, sizeof p, "%s/inject.fifo", dir);
    remove(p);
    setenv("OMA_TOUCH_FIFO", p, 1);
    touch_init();
    usleep(100000);
    before = n_down;
    int before_up = n_up;
    FILE *w = fopen(p, "w");
    if (w) { fputs("down 9 10 10\nsleep 50\nmove 9 20 10\nup 9\n", w); fclose(w); }
    usleep(300000);
    touch_drain();
    CHECK(n_down == before + 1 && n_up == before_up + 1, "FIFO lines parsed and delivered (down, move, up)");

    /* 8. top-edge swipe down: lone finger from y=10 logical, dragged down 40 logical px (80 physical) */
    int c0 = n_cancel, m0 = n_motion;
    D(11, 50, 10);
    M(11, 50, 50);
    CHECK(n_cancel == c0 + 1, "top-edge swipe: app gets cancel at trigger");
    int m1 = n_motion;
    M(11, 50, 80); U(11);
    CHECK(n_motion == m1, "top-edge swipe: drag swallowed after trigger");
    snprintf(p, sizeof p, "%s/edge.log", dir);
    CHECK(count_lines(p) == 1, "top-edge swipe runs OMA_EDGE_TOP_CMD once");
    (void)m0;

    /* 9. same via the FIFO parser; a horizontal-ish move on a top finger must not trigger */
    snprintf(p, sizeof p, "%s/inject.fifo", dir);
    c0 = n_cancel;
    FILE *w2 = fopen(p, "w");
    if (w2) { fputs("down 12 50 10\nmove 12 50 50\nmove 12 50 60\nup 12\nsleep 20\ndown 13 10 10\nmove 13 200 30\nup 13\n", w2); fclose(w2); }
    usleep(300000);
    touch_drain();
    CHECK(n_cancel == c0 + 1, "FIFO top-edge swipe: cancel once, horizontal finger ignored");
    snprintf(p, sizeof p, "%s/edge.log", dir);
    CHECK(count_lines(p) == 2, "FIFO top-edge swipe runs OMA_EDGE_TOP_CMD (total 2 runs)");

    /* 9b. bottom edge: logical y 915 = physical 1830, inside the band (> 1792). Inputs are logical, scaled by the wrapper. */
    int bc0 = n_cancel;
    D(21, 600, 915);
    for (int s = 1; s <= 4; s++) M(21, 600 - 20 * s, 915); /* 160 physical px: not yet past 80*scale */
    M(21, 500, 915);                                       /* 200 physical px: trigger */
    int bm1 = n_motion;
    for (int s = 6; s <= 10; s++) M(21, 600 - 20 * s, 915); /* swallowed */
    U(21);
    snprintf(p, sizeof p, "%s/bedge_left.log", dir);
    CHECK(n_cancel == bc0 + 1, "bottom-edge swipe left: app gets cancel at trigger");
    CHECK(n_motion == bm1, "bottom-edge swipe left: drag swallowed after trigger");
    CHECK(count_lines(p) == 1, "bottom-edge swipe left runs OMA_EDGE_BOTTOM_LEFT_CMD once");

    snprintf(p, sizeof p, "%s/bedge_right.log", dir);
    bc0 = n_cancel;
    D(22, 600, 915); M(22, 700, 915); M(22, 800, 915); U(22);
    CHECK(n_cancel == bc0 + 1, "bottom-edge swipe right: app gets cancel at trigger");
    CHECK(count_lines(p) == 1, "bottom-edge swipe right runs OMA_EDGE_BOTTOM_RIGHT_CMD once");

    snprintf(p, sizeof p, "%s/bedge_left.log", dir);
    int bl_before = count_lines(p);
    bc0 = n_cancel;
    D(23, 600, 500); /* physical 1000: mid-screen */
    for (int s = 1; s <= 10; s++) M(23, 600 - 20 * s, 500);
    U(23);
    CHECK(n_cancel == bc0 && count_lines(p) == bl_before, "mid-screen finger, same swipe -> no bottom command, no cancel");

    bc0 = n_cancel;
    D(24, 600, 915); D(25, 300, 300);
    M(24, 500, 915); M(24, 400, 915);
    U(24); U(25);
    CHECK(n_cancel == bc0 && count_lines(p) == bl_before, "bottom finger with a second finger down -> arming cancelled, no bottom command");

    /* 10. pointer emulation: mode 1 forced; the backend's wl_pointer table is registered */
    ptbl[PT_ENTER] = (void (*)(void))prec_enter;
    ptbl[PT_MOTION] = (void (*)(void))prec_motion;
    ptbl[PT_BUTTON] = (void (*)(void))prec_button;
    ptbl[PT_AXIS] = (void (*)(void))prec_axis;
    ptbl[PT_FRAME] = (void (*)(void))prec_frame;
    ptbl[PT_AXIS_SOURCE] = (void (*)(void))prec_source;
    ptbl[PT_AXIS_STOP] = (void (*)(void))prec_stop;
    static struct wl_proxy *fake_ptr;
    fake_ptr = (struct wl_proxy *)&fake_ptr;
    touch_note_pointer(fake_ptr, ptbl, NULL);
    touch_pointer_force = 1;

    /* 10a. one-finger tap: one press, one release, nothing to the app */
    prec_reset();
    int td0 = n_down, tu0 = n_up, tm0 = n_motion;
    D(1, 100, 100); U(1);
    CHECK(p_enter == 1 && p_press == 1 && p_release == 1, "pointer: tap -> enter, 1 press, 1 release");
    CHECK(n_down == td0 && n_up == tu0, "pointer: tap sends no touch down/up to app");

    /* 10b. one-finger drag: motions go out as pointer motion */
    prec_reset(); td0 = n_down; tm0 = n_motion;
    D(1, 100, 100);
    for (int s = 1; s <= 5; s++) M(1, 100 + 10 * s, 100);
    U(1);
    CHECK(p_motion == 6 && p_press == 1 && p_release == 1, "pointer: drag -> 6 pointer motions (down + 5), button held");
    CHECK(n_motion == tm0 && n_down == td0, "pointer: drag sends no touch motion to app");

    /* 10c. two fingers moving up 100 logical px: vertical scroll sum +100, axis stop at the end */
    prec_reset(); td0 = n_down; tm0 = n_motion;
    D(1, 100, 400); D(2, 160, 400);
    CHECK(p_press == 1 && p_release == 1, "pointer: second finger releases the button");
    for (int s = 1; s <= 10; s++) { M(1, 100, 400 - 10 * s); M(2, 160, 400 - 10 * s); }
    U(1); U(2);
    CHECK(fabs(axis_sum_v - 100.0) < 0.5, "pointer: two fingers up 100 px -> vertical axis sum +100");
    CHECK(p_stop_v == 1 && p_stop_h == 1 && p_src >= 1, "pointer: scroll ends with axis_source + axis_stop on both axes");
    CHECK(n_down == td0 && n_motion == tm0, "pointer: two-finger scroll sends no touch to app");

    /* 10d. keyboard pass-through region: the finger goes to the app as touch, not to the pointer */
    prec_reset(); td0 = n_down; tu0 = n_up;
    D(20, 1550, 1550);
    CHECK(n_down == td0 + 1 && p_press == 0, "keyboard region finger goes to app as touch down");
    U(20);
    CHECK(n_up == tu0 + 1 && p_press == 0, "keyboard region finger up forwarded, no pointer press");

    /* 10e. three fingers still a swipe left, with the pointer stopped first and no cancel to the app */
    char left2[600];
    snprintf(left2, sizeof left2, "%s/left2.log", dir);
    remove(left2);
    snprintf(left2, sizeof left2, "echo left2 >> %s/left2.log", dir);
    setenv("OMA_SWIPE_LEFT_CMD", left2, 1);
    prec_reset(); td0 = n_down; int tc0 = n_cancel;
    D(1, 100, 300); D(2, 150, 300); D(3, 125, 340);
    CHECK(p_release == 1 && n_cancel == tc0 && n_down == td0, "3 fingers: pointer stopped, no cancel or touch to app");
    for (int s = 1; s <= 10; s++) { M(1, 100 - 20 * s, 300); M(2, 150 - 20 * s, 300); M(3, 125 - 20 * s, 340); }
    U(1); U(2); U(3);
    snprintf(p, sizeof p, "%s/left2.log", dir);
    CHECK(count_lines(p) == 1, "3 fingers: swipe left still runs its command");

    /* 11. focus mode: mode 2 forced; the app keeps native touch, the pointer only enters and moves (no buttons) */
    touch_pointer_force = 2;

    /* 11a. one-finger tap: app gets touch down+up; pointer gets 1 enter + 1 motion, 0 buttons */
    prec_reset(); td0 = n_down; tu0 = n_up;
    D(1, 100, 100); U(1);
    CHECK(n_down == td0 + 1 && n_up == tu0 + 1, "focus: tap -> app gets touch down and up");
    CHECK(p_enter == 1 && p_motion == 1 && p_press == 0 && p_release == 0, "focus: tap -> pointer 1 enter, 1 motion, 0 buttons");

    /* 11b. keyboard pass-through finger: touch down to the app, no pointer enter */
    prec_reset(); td0 = n_down; tu0 = n_up;
    D(20, 1550, 1550);
    CHECK(n_down == td0 + 1 && p_enter == 0 && p_motion == 0, "focus: keyboard region finger -> touch down, 0 enter");
    U(20);
    CHECK(n_up == tu0 + 1 && p_press == 0 && p_release == 0, "focus: keyboard region finger up forwarded, no buttons");

    /* 11c. three fingers: swipe left still runs; the first finger's warp is the only pointer traffic */
    snprintf(p, sizeof p, "%s/left2.log", dir);
    remove(p);
    prec_reset(); td0 = n_down; tc0 = n_cancel;
    D(1, 100, 300); D(2, 150, 300); D(3, 125, 340);
    CHECK(n_cancel == tc0 + 1 && p_press == 0 && p_release == 0, "focus: 3 fingers -> gesture cancel to app, no buttons");
    for (int s = 1; s <= 10; s++) { M(1, 100 - 20 * s, 300); M(2, 150 - 20 * s, 300); M(3, 125 - 20 * s, 340); }
    U(1); U(2); U(3);
    CHECK(count_lines(p) == 1, "focus: 3 fingers -> swipe left still runs its command");

    /* 12. 3-finger double tap after swipes (OMA_TAP3_QUIET_MS default 600): a finger bounce is no double tap.
     * The sleeps keep the quiet rule from deciding the case being tested. */
    char tapf[600];
    snprintf(tapf, sizeof tapf, "%s/tap.log", dir);
    remove(tapf);
    usleep(700000);
    swipe3_gesture(); swipe3_gesture();
    CHECK(count_lines(tapf) == 0, "12a: swipe, swipe -> no tap3 command");

    remove(tapf);
    swipe3_gesture(); tap3_gesture(); tap3_gesture();
    CHECK(count_lines(tapf) == 0, "12b: swipe, then immediate tap, tap -> no tap3 command");

    remove(tapf);
    usleep(700000);
    tap3_gesture();
    swipe3_gesture();
    CHECK(tap_pending == 0, "12c: swipe clears tap_pending");
    usleep(700000);
    tap3_gesture();
    CHECK(count_lines(tapf) == 0, "12c: tap, swipe, tap -> no tap3 command");

    remove(tapf);
    usleep(700000);
    tap3_gesture(); usleep(150000); tap3_gesture();
    CHECK(count_lines(tapf) == 1, "12d: after 700 ms quiet, tap, 150 ms, tap -> tap3 command once");

    /* 13. focus mode pointer regions: a first finger inside a "ptr" region drives the pointer, not the app */
    touch_pointer_force = 2;
    FILE *rf2 = fopen(rg, "w");
    if (rf2) { fputs("ptr 0 0 2448 80\n3000 3000 3200 3200\n", rf2); fclose(rf2); }
    prec_reset(); td0 = n_down; tu0 = n_up;
    D(1, 66, 18); U(1);
    CHECK(p_press == 1 && p_release == 1 && n_down == td0 && n_up == tu0, "focus ptr region: tap at (66,18) -> 1 press, 1 release, no touch to app");
    prec_reset(); td0 = n_down; tu0 = n_up;
    D(2, 300, 300); U(2);
    CHECK(n_down == td0 + 1 && n_up == tu0 + 1 && p_press == 0 && p_release == 0, "focus outside ptr region: touch to app, no buttons");

    /* 14. top-edge pull-down starting inside top waybar ptr region: triggers edge-top with ZERO stray waybar clicks */
    snprintf(ep, sizeof ep, "%s/edge.log", dir);
    remove(ep);
    prec_reset();
    D(1, 66, 12);
    for (int s = 1; s <= 6; s++) M(1, 66, 12 + 12 * s);
    U(1);
    CHECK(p_press == 0 && p_release == 0, "14: top-edge pull-down over waybar ptr sends 0 button press/release");
    CHECK(count_lines(ep) == 1, "14: top-edge pull-down over waybar ptr still runs OMA_EDGE_TOP_CMD");

    /* 15-17. native live gestures (enabled with selftest hooks) */
    selftest_swipe_begin_cb = nrec_begin;
    selftest_swipe_update_cb = nrec_update;
    selftest_swipe_end_cb = nrec_end;
    native_gestures_force = 1;

    /* 15. 3-finger live horizontal swipe -> fingers=3, negative dx sum, clean end */
    nrec_reset();
    D(1, 300, 300); D(2, 350, 300); D(3, 325, 340);
    for (int s = 1; s <= 8; s++) { M(1, 300 - 15 * s, 300); M(2, 350 - 15 * s, 300); M(3, 325 - 15 * s, 340); }
    U(1); U(2); U(3);
    CHECK(ns_begins == 1 && ns_ends == 1 && ns_last_fingers == 3 && ns_sum_dx < -100.0 && ns_cancelled == 0,
          "15: native 3-finger swipe left streams live swipe_begin/update/end (fingers=3)");

    /* 16. bottom-edge 1-finger live horizontal swipe -> fingers=4, positive dx sum */
    nrec_reset();
    D(1, 300, 912);
    for (int s = 1; s <= 8; s++) M(1, 300 + 15 * s, 912);
    U(1);
    CHECK(ns_begins == 1 && ns_ends == 1 && ns_last_fingers == 4 && ns_sum_dx > 100.0 && ns_cancelled == 0,
          "16: native bottom-edge swipe right streams live swipe (fingers=4)");

    /* 17. bottom-edge 1-finger live swipe UP -> workspace overview (fingers=4, negative dy) + tap selects card */
    nrec_reset();
    wsov_open = 0;
    D(1, 300, 912);
    for (int s = 1; s <= 8; s++) M(1, 300, 912 - 15 * s);
    U(1);
    CHECK(ns_begins == 1 && ns_ends == 1 && ns_last_fingers == 4 && ns_sum_dy < -100.0 && wsov_open == 1,
          "17a: native bottom-edge swipe up streams live overview swipe and sets wsov_open");
    /* 17b */
    prec_reset();
    D(1, 300, 400); U(1);
    CHECK(p_press == 1 && p_release == 1 && wsov_open == 0,
          "17b: tap while wsov_open sends pointer click and clears wsov_open");

    /* 18. 3-finger vertical swipe up & down (including swipe down starting inside keyboard region!) */
    char sup[512], sdn[512], upf[600], dnf[600];
    snprintf(sup, sizeof sup, "echo up >> %s/up.log", dir);
    snprintf(sdn, sizeof sdn, "echo dn >> %s/dn.log", dir);
    snprintf(upf, sizeof upf, "%s/up.log", dir); remove(upf);
    snprintf(dnf, sizeof dnf, "%s/dn.log", dir); remove(dnf);
    setenv("OMA_SWIPE_UP_CMD", sup, 1);
    setenv("OMA_SWIPE_DOWN_CMD", sdn, 1);
    D(1, 300, 500); D(2, 350, 500); D(3, 400, 500);
    for (int s = 1; s <= 6; s++) { M(1, 300, 500 - 20 * s); M(2, 350, 500 - 20 * s); M(3, 400, 500 - 20 * s); }
    U(1); U(2); U(3);
    CHECK(count_lines(upf) == 1, "18a: 3-finger swipe up fires OMA_SWIPE_UP_CMD immediately");

    /* Keyboard covers bottom half (0 928 2448 1848 physical = y >= 464 logical); 3 fingers inside kbd swiping down must dismiss! */
    FILE *rf3 = fopen(rg, "w");
    if (rf3) { fputs("0 928 2448 1848\n", rf3); fclose(rf3); }
    kr_checked = 0;
    D(1, 300, 550); D(2, 360, 560); D(3, 420, 550);
    for (int s = 1; s <= 6; s++) { M(1, 300, 550 + 20 * s); M(2, 360, 560 + 20 * s); M(3, 420, 550 + 20 * s); }
    U(1); U(2); U(3);
    CHECK(count_lines(dnf) == 1, "18b: 3-finger swipe down starting over keyboard region fires OMA_SWIPE_DOWN_CMD");

    /* 18c. Immediate 3-finger pinch-in with slight centroid drift fires OMA_PINCH_IN_CMD without waiting for lift */
    char pinf[600];
    snprintf(pinf, sizeof pinf, "%s/pin.log", dir); remove(pinf);
    FILE *rf4 = fopen(rg, "w");
    if (rf4) { fputs("3000 3000 3200 3200\n", rf4); fclose(rf4); }
    kr_checked = 0;
    D(1, 200, 300); D(2, 420, 300); D(3, 310, 480);
    for (int s = 1; s <= 5; s++) {
        M(1, 200 + 18 * s, 300 + 8 * s);
        M(2, 420 - 16 * s, 300 + 8 * s);
        M(3, 310 + 4 * s, 480 - 18 * s);
    }
    CHECK(count_lines(pinf) == 1, "18c: 3-finger pinch-in with slight drift fires OMA_PINCH_IN_CMD immediately");
    U(1); U(2); U(3);
    CHECK(count_lines(pinf) == 1, "18c: lifting after immediate pinch does not double-fire");

    printf(failures ? "RESULT: %d failure(s)\n" : "RESULT: all passed\n", failures);
    return failures != 0;
}
