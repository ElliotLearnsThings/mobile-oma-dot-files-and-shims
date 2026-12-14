// Hyprland's copy of ~/.local/lib/omazen/appid-shim.c, plus resume (below). LD_PRELOAD for cage: rewrites xdg_toplevel.set_app_id (opcode 3) on cage's own
// window to $OMA_APP_ID, so omalauncher hands the window to the Terminal tile
// with that app_id (it matches tiles to toplevels by app_id). See ~/.local/bin/zen-tile.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <wayland-client-core.h>

typedef struct wl_proxy *(*marshal_fn)(struct wl_proxy *, uint32_t, const struct wl_interface *,
                                       uint32_t, uint32_t, union wl_argument *);

// Hyprland's copy (/opt/omahypr): "resume". SIGUSR2 makes the window take a new app_id, read from
// $OMA_APP_ID_FILE, so a new Terminal tile (the launcher matches tiles to toplevels by app_id) can take
// over a Hyprland whose tile went away. The change is sent with the next request on the connection
// (Hyprland commits every frame), from the thread that makes it, never from the signal handler.
#include <signal.h>
static volatile sig_atomic_t retag;
static struct wl_proxy *toplevel;
static char newid[128];
static void on_usr2(int s) { (void)s; retag = 1; }
__attribute__((constructor)) static void init(void) { signal(SIGUSR2, on_usr2); }

struct wl_proxy *wl_proxy_marshal_array_flags(struct wl_proxy *proxy, uint32_t opcode,
                                              const struct wl_interface *interface, uint32_t version,
                                              uint32_t flags, union wl_argument *args) {
  static marshal_fn real;
  if (!real) real = (marshal_fn)dlsym(RTLD_NEXT, "wl_proxy_marshal_array_flags");
  if (retag && toplevel) {
    retag = 0;
    const char *f = getenv("OMA_APP_ID_FILE");
    FILE *fp = f ? fopen(f, "r") : NULL;
    if (fp) {
      if (fgets(newid, sizeof newid, fp)) {
        newid[strcspn(newid, "\n")] = 0;
        if (*newid) {
          setenv("OMA_APP_ID", newid, 1);
          union wl_argument a[1] = {{.s = newid}};
          real(toplevel, 3, NULL, wl_proxy_get_version(toplevel), 0, a);
        }
      }
      fclose(fp);
    }
  }
  const char *id = getenv("OMA_APP_ID");
  if (opcode == 3 && strcmp(wl_proxy_get_class(proxy), "xdg_toplevel") == 0) {
    toplevel = proxy;
    if (id && *id) args[0].s = id;
  }
  return real(proxy, opcode, interface, version, flags, args);
}

// Also for cage, the server side: wl_display_add_socket_auto tries wayland-0 first, and
// omalauncher's compositor holds no wayland-0.lock, so libwayland-server took the
// launcher's socket for stale, unlinked it, and took the name (and deleted it on exit):
// no new Linux window could open until the launcher restarted. Use a name of our own.
struct wl_display;
int wl_display_add_socket(struct wl_display *display, const char *name);

const char *wl_display_add_socket_auto(struct wl_display *display) {
  static char name[64];
  for (int i = 0; i < 32; i++) {
    snprintf(name, sizeof name, "omazen-%d-%d", (int)getpid(), i);
    if (wl_display_add_socket(display, name) == 0) return name;
  }
  return NULL;
}
