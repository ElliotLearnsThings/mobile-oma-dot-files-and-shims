// LD_PRELOAD for cage: rewrites xdg_toplevel.set_app_id (opcode 3) on cage's own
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

struct wl_proxy *wl_proxy_marshal_array_flags(struct wl_proxy *proxy, uint32_t opcode,
                                              const struct wl_interface *interface, uint32_t version,
                                              uint32_t flags, union wl_argument *args) {
  static marshal_fn real;
  if (!real) real = (marshal_fn)dlsym(RTLD_NEXT, "wl_proxy_marshal_array_flags");
  const char *id = getenv("OMA_APP_ID");
  if (id && *id && opcode == 3 && strcmp(wl_proxy_get_class(proxy), "xdg_toplevel") == 0)
    args[0].s = id;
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
