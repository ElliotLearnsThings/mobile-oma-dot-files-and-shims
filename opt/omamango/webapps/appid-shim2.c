// LD_PRELOAD shim: rewrites xdg_toplevel.set_app_id (opcode 3) to $OMA_APP_ID, so the
// launcher matches the window to the tile with that app_id. Modeled on
// /root/.local/lib/omazen/appid-shim.c, without its wl_display_add_socket_auto override.
//
// Interposes both wl_proxy_marshal_array_flags (copy-free rewrite) and the variadic
// wl_proxy_marshal_flags. The variadic one reads its arguments by walking the request
// signature of the proxy's interface and then forwards them as a union wl_argument array.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client-core.h>

#define OMA_MAX_ARGS 20 /* WL_CLOSURE_MAX_ARGS in libwayland */

typedef struct wl_proxy *(*array_flags_fn)(struct wl_proxy *, uint32_t, const struct wl_interface *,
                                           uint32_t, uint32_t, union wl_argument *);

static array_flags_fn real_array_flags(void) {
  static array_flags_fn real;
  if (!real) real = (array_flags_fn)dlsym(RTLD_NEXT, "wl_proxy_marshal_array_flags");
  if (!real) fprintf(stderr, "appid-shim2: cannot resolve wl_proxy_marshal_array_flags\n");
  return real;
}

// The app_id to send for this request, or NULL when the request must pass unchanged.
static const char *app_id_for(struct wl_proxy *proxy, uint32_t opcode) {
  if (!proxy || opcode != 3) return NULL;
  const char *id = getenv("OMA_APP_ID");
  if (!id || !*id) return NULL;
  const char *cls = wl_proxy_get_class(proxy);
  if (!cls || strcmp(cls, "xdg_toplevel") != 0) return NULL;
  return id;
}

// Request description of opcode for this proxy. The proxy's first member is its
// struct wl_object, whose first member is the interface pointer (libwayland-private).
// The class name is checked against it so a layout mismatch cannot pick a wrong message.
static const struct wl_message *request_for(struct wl_proxy *proxy, uint32_t opcode) {
  const struct wl_interface *iface = *(const struct wl_interface *const *)proxy;
  if (!iface || !iface->name) return NULL;
  const char *cls = wl_proxy_get_class(proxy);
  if (!cls || strcmp(cls, iface->name) != 0) return NULL;
  if (opcode >= (uint32_t)iface->method_count) return NULL;
  return &iface->methods[opcode];
}

struct wl_proxy *wl_proxy_marshal_array_flags(struct wl_proxy *proxy, uint32_t opcode,
                                              const struct wl_interface *interface, uint32_t version,
                                              uint32_t flags, union wl_argument *args) {
  array_flags_fn real = real_array_flags();
  if (!real) return NULL;
  const char *id = app_id_for(proxy, opcode);
  if (id) {
    union wl_argument rewritten;
    rewritten.s = id;
    return real(proxy, opcode, interface, version, flags, &rewritten);
  }
  return real(proxy, opcode, interface, version, flags, args);
}

struct wl_proxy *wl_proxy_marshal_flags(struct wl_proxy *proxy, uint32_t opcode,
                                        const struct wl_interface *interface, uint32_t version,
                                        uint32_t flags, ...) {
  array_flags_fn real = real_array_flags();
  if (!real) return NULL;

  const struct wl_message *msg = request_for(proxy, opcode);
  if (!msg || !msg->signature) {
    fprintf(stderr, "appid-shim2: no request signature for opcode %u\n", (unsigned)opcode);
    return NULL;
  }

  union wl_argument args[OMA_MAX_ARGS];
  memset(args, 0, sizeof args);
  int n = 0;
  int ok = 1;

  va_list ap;
  va_start(ap, flags);
  for (const char *p = msg->signature; *p && ok; p++) {
    if ((*p >= '0' && *p <= '9') || *p == '?') continue; /* version prefix, nullable marker */
    if (n >= OMA_MAX_ARGS) { ok = 0; break; }
    switch (*p) {
      case 'i': args[n].i = va_arg(ap, int32_t); break;
      case 'f': args[n].f = va_arg(ap, int32_t); break; /* wl_fixed_t */
      case 'h': args[n].h = va_arg(ap, int); break;     /* fd */
      case 'u': args[n].u = va_arg(ap, uint32_t); break;
      case 's': args[n].s = va_arg(ap, const char *); break;
      case 'o': args[n].o = va_arg(ap, struct wl_object *); break;
      case 'n': args[n].o = va_arg(ap, struct wl_object *); break; /* new_id: NULL from the caller */
      case 'a': args[n].a = va_arg(ap, struct wl_array *); break;
      default:
        fprintf(stderr, "appid-shim2: unknown signature char '%c'\n", *p);
        ok = 0;
        break;
    }
    n++;
  }
  va_end(ap);
  if (!ok) return NULL;

  const char *id = app_id_for(proxy, opcode);
  if (id) {
    // set_app_id(string): only rewrite when the first argument really is a string.
    const char *first = msg->signature;
    while (*first && ((*first >= '0' && *first <= '9') || *first == '?')) first++;
    if (n < 1 || *first != 's') return NULL;
    args[0].s = id;
  }
  return real(proxy, opcode, interface, version, flags, args);
}
