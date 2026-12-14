// LD_PRELOAD for Firefox/Zen running directly on omalauncher (no cage).
//
// Firefox draws its page into subsurfaces with native-resolution buffers and sizes
// them with wp_viewporter alone, never wl_surface.set_buffer_scale. omalauncher's
// compositor has no wp_viewporter, so those buffers were shown at 1:1 logical size:
// the page at 2x, cut off, with touches landing at half position.
//
// This shim gives every subsurface that commits without having set a buffer scale of
// its own the output scale ($OMA_SCALE, default 2: omalauncher sends density rounded
// down), which is exactly what the missing viewport would have done.
//
// With $OMA_APP_ID set (~/.local/bin/zen-tile), the first toplevel's app_id becomes
// that id, so omalauncher hands Zen's main window to the owl Terminal tile with it.
// Later windows (dialogs, a second browser window) keep their own app_id.
// See ~/.local/bin/ff.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client-core.h>

typedef struct wl_proxy *(*marshal_fn)(struct wl_proxy *, uint32_t, const struct wl_interface *,
                                       uint32_t, uint32_t, union wl_argument *);

#define SLOTS 4096
enum { FREE = 0, NEEDS = 1, OWN = 2 };
static struct { void *p; int state; } table[SLOTS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int *slot(void *p, int create) {
  size_t h = ((uintptr_t)p >> 4) % SLOTS;
  for (size_t i = 0; i < SLOTS; i++) {
    size_t k = (h + i) % SLOTS;
    if (table[k].p == p) return &table[k].state;
    if (table[k].p == NULL) {
      if (!create) return NULL;
      table[k].p = p;
      return &table[k].state;
    }
  }
  return NULL;
}

static void forget(void *p) {
  // keep the probe chain intact: mark as a tombstone that never matches a live proxy
  int *s = slot(p, 0);
  if (s) *s = FREE;
}

static int scale(void) {
  static int v;
  if (!v) {
    const char *e = getenv("OMA_SCALE");
    v = e && atoi(e) > 0 ? atoi(e) : 2;
  }
  return v;
}

struct wl_proxy *wl_proxy_marshal_array_flags(struct wl_proxy *proxy, uint32_t opcode,
                                              const struct wl_interface *interface, uint32_t version,
                                              uint32_t flags, union wl_argument *args) {
  static marshal_fn real;
  if (!real) real = (marshal_fn)dlsym(RTLD_NEXT, "wl_proxy_marshal_array_flags");
  const char *cls = wl_proxy_get_class(proxy);

  if (opcode == 3 && strcmp(cls, "xdg_toplevel") == 0) { // set_app_id
    static void *first;
    const char *id = getenv("OMA_APP_ID");
    pthread_mutex_lock(&lock);
    if (!first) first = proxy;
    int mine = first == proxy;
    pthread_mutex_unlock(&lock);
    if (id && *id && mine) args[0].s = id;
  } else if (strcmp(cls, "wl_subcompositor") == 0 && opcode == 1 && args[1].o) {
    // get_subsurface(new_id, surface, parent)
    pthread_mutex_lock(&lock);
    int *s = slot(args[1].o, 1);
    if (s && *s != OWN) *s = NEEDS;
    pthread_mutex_unlock(&lock);
  } else if (strcmp(cls, "wl_surface") == 0) {
    if (opcode == 8) { // set_buffer_scale: the client manages this surface itself
      pthread_mutex_lock(&lock);
      int *s = slot(proxy, 1);
      if (s) *s = OWN;
      pthread_mutex_unlock(&lock);
    } else if (opcode == 6) { // commit
      pthread_mutex_lock(&lock);
      int *s = slot(proxy, 0);
      int needs = s && *s == NEEDS;
      pthread_mutex_unlock(&lock);
      if (needs && wl_proxy_get_version(proxy) >= 3) {
        union wl_argument a[1];
        a[0].i = scale();
        real(proxy, 8, NULL, wl_proxy_get_version(proxy), 0, a);
      }
    } else if (opcode == 0) { // destroy
      pthread_mutex_lock(&lock);
      forget(proxy);
      pthread_mutex_unlock(&lock);
    }
  }
  return real(proxy, opcode, interface, version, flags, args);
}
