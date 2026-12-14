/*
 * popupfix.c - LD_PRELOAD shim for wvkbd under the mango compositor.
 *
 * wvkbd creates a layer surface A (zwlr_layer_shell_v1) and then a popup
 * surface B (xdg_popup parented to the layer surface via
 * zwlr_layer_surface_v1.get_popup) and commits B before A has ever been
 * mapped (A has no buffer yet). mango destroys a popup whose initial commit
 * happens while its parent layer surface is unmapped, so wvkbd never gets a
 * configure for B and ignores touch/pointer input.
 *
 * Fix: a buffer-less commit of popup B is held back while its parent layer
 * surface A is unmapped. When A commits with a buffer (= mapped), A's commit
 * is forwarded first and then B's deferred commit is sent.
 *
 * Interception:
 *  - wl_proxy_marshal_array_flags: called by generated code through the PLT.
 *  - wl_proxy_marshal_flags: the inline wrappers in wayland-client-protocol.h
 *    call this, and libwayland calls its own marshal_array_flags internally
 *    without going through the PLT, so this one must be overridden too.
 *    Its varargs are unpacked by the message signature of the proxy's
 *    interface and then forwarded to the real marshal_array_flags.
 *
 * Environment:
 *  WVKBD_POPUPFIX=0        pure pass-through (no tracking, no deferral)
 *  WVKBD_POPUPFIX_DEBUG=1  one line per decision on stderr
 */

#define _GNU_SOURCE

#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client-core.h>

#define MAX_TABLE 16
#define MAX_ARGS 20

/* Request opcodes (from the protocol XML). */
#define XDG_WM_BASE_GET_XDG_SURFACE 2
#define XDG_SURFACE_DESTROY 0
#define XDG_SURFACE_GET_POPUP 2
#define XDG_POPUP_DESTROY 0
#define WL_SURFACE_DESTROY 0
#define WL_SURFACE_ATTACH 1
#define WL_SURFACE_COMMIT 6
#define ZWLR_LAYER_SHELL_GET_LAYER_SURFACE 0
#define ZWLR_LAYER_SURFACE_GET_POPUP 5
#define ZWLR_LAYER_SURFACE_DESTROY 7

struct layer_rec {
	void *layer;   /* zwlr_layer_surface_v1 */
	void *parent;  /* wl_surface A */
};

struct xdg_rec {
	void *xdg;     /* xdg_surface X */
	void *surface; /* wl_surface B */
	int nil_parent_popup;
};

struct popup_rec {
	void *popup;   /* xdg_popup P */
	void *surface; /* wl_surface B */
};

struct surf_rec {
	void *surface;
	int used;
	int is_layer;    /* a layer parent (A) */
	int is_popup;    /* a popup surface (B) */
	int has_buffer;  /* last attach was non-NULL */
	int mapped;      /* layer: last commit had a buffer */
	int xdg_nil;     /* popup created with nil xdg parent */
	void *parent;    /* popup: layer parent A, or NULL */
	int deferred;    /* popup: a commit is held back */
};

static struct layer_rec layers[MAX_TABLE];
static struct xdg_rec xdgs[MAX_TABLE];
static struct popup_rec popups[MAX_TABLE];
static struct surf_rec surfs[MAX_TABLE];

typedef struct wl_proxy *(*marshal_array_flags_fn)(struct wl_proxy *, uint32_t,
		const struct wl_interface *, uint32_t, uint32_t,
		union wl_argument *);

static marshal_array_flags_fn real_marshal_array_flags;
static int disabled;
static int debug;
static int initialised;

static void init(void)
{
	if (initialised)
		return;
	initialised = 1;
	const char *e = getenv("WVKBD_POPUPFIX");
	disabled = (e && strcmp(e, "0") == 0);
	e = getenv("WVKBD_POPUPFIX_DEBUG");
	debug = (e && strcmp(e, "1") == 0);
	real_marshal_array_flags = (marshal_array_flags_fn)
		dlsym(RTLD_NEXT, "wl_proxy_marshal_array_flags");
	if (!real_marshal_array_flags) {
		fprintf(stderr, "popupfix: dlsym wl_proxy_marshal_array_flags: %s\n",
			dlerror());
		abort();
	}
}

#define DBG(...) do { if (debug) { \
	fprintf(stderr, "popupfix: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* ---- table helpers ---------------------------------------------------- */

static struct layer_rec *find_layer(void *layer)
{
	for (int i = 0; i < MAX_TABLE; i++)
		if (layers[i].layer == layer)
			return &layers[i];
	return NULL;
}

static struct xdg_rec *find_xdg(void *xdg)
{
	for (int i = 0; i < MAX_TABLE; i++)
		if (xdgs[i].xdg == xdg)
			return &xdgs[i];
	return NULL;
}

static struct popup_rec *find_popup(void *popup)
{
	for (int i = 0; i < MAX_TABLE; i++)
		if (popups[i].popup == popup)
			return &popups[i];
	return NULL;
}

static struct surf_rec *find_surf(void *surface)
{
	if (!surface)
		return NULL;
	for (int i = 0; i < MAX_TABLE; i++)
		if (surfs[i].used && surfs[i].surface == surface)
			return &surfs[i];
	return NULL;
}

static struct surf_rec *add_surf(void *surface)
{
	struct surf_rec *s = find_surf(surface);
	if (s)
		return s;
	for (int i = 0; i < MAX_TABLE; i++) {
		if (!surfs[i].used) {
			memset(&surfs[i], 0, sizeof(surfs[i]));
			surfs[i].used = 1;
			surfs[i].surface = surface;
			return &surfs[i];
		}
	}
	DBG("surface table full, not tracking %p", surface);
	return NULL;
}

static void forget_surf(void *surface)
{
	struct surf_rec *s = find_surf(surface);
	if (s)
		memset(s, 0, sizeof(*s));
}

/* ---- request handling --------------------------------------------------- */

static void flush_deferred(void *parent)
{
	for (int i = 0; i < MAX_TABLE; i++) {
		struct surf_rec *p = &surfs[i];
		if (!p->used || !p->is_popup || p->parent != parent || !p->deferred)
			continue;
		p->deferred = 0;
		DBG("sending deferred commit for popup %p (parent %p mapped)",
			p->surface, parent);
		real_marshal_array_flags((struct wl_proxy *)p->surface, WL_SURFACE_COMMIT,
			NULL, wl_proxy_get_version((struct wl_proxy *)p->surface), 0, NULL);
	}
}

/* Returns 1 if the request must be forwarded to libwayland, 0 if it is
 * swallowed. Called before the real request for destroys and commits, and
 * after it for requests that create objects (post=1). */
static void handle_pre(struct wl_proxy *proxy, const char *cls, uint32_t opcode,
		union wl_argument *args, int *forward)
{
	*forward = 1;

	if (strcmp(cls, "wl_surface") == 0) {
		struct surf_rec *s = find_surf(proxy);
		if (opcode == WL_SURFACE_DESTROY) {
			forget_surf(proxy);
		} else if (opcode == WL_SURFACE_ATTACH) {
			if (s)
				s->has_buffer = args[0].o != NULL;
		} else if (opcode == WL_SURFACE_COMMIT) {
			if (!s)
				return;
			if (s->is_layer) {
				s->mapped = s->has_buffer;
				DBG("layer parent %p commit: mapped=%d", proxy, s->mapped);
				return;
			}
			if (!s->is_popup)
				return;
			struct surf_rec *parent = s->parent ? find_surf(s->parent) : NULL;
			int hold;
			if (s->parent)
				hold = !(parent && parent->mapped);
			else
				hold = s->xdg_nil;
			if (hold) {
				s->deferred = 1;
				*forward = 0;
				DBG("popup %p commit deferred (parent %p %s)", proxy, s->parent,
					s->parent ? "unmapped" : "not yet known");
			} else {
				DBG("popup %p commit forwarded (parent %p mapped)", proxy,
					s->parent);
			}
		}
		return;
	}

	if (strcmp(cls, "xdg_surface") == 0) {
		if (opcode == XDG_SURFACE_DESTROY) {
			for (int i = 0; i < MAX_TABLE; i++)
				if (xdgs[i].xdg == proxy)
					memset(&xdgs[i], 0, sizeof(xdgs[i]));
		}
		return;
	}

	if (strcmp(cls, "xdg_popup") == 0) {
		if (opcode == XDG_POPUP_DESTROY) {
			for (int i = 0; i < MAX_TABLE; i++)
				if (popups[i].popup == proxy)
					memset(&popups[i], 0, sizeof(popups[i]));
		}
		return;
	}

	if (strcmp(cls, "zwlr_layer_surface_v1") == 0) {
		if (opcode == ZWLR_LAYER_SURFACE_DESTROY) {
			struct layer_rec *l = find_layer(proxy);
			if (l) {
				struct surf_rec *a = find_surf(l->parent);
				if (a) {
					a->is_layer = 0;
					a->mapped = 0;
					DBG("layer %p destroyed, parent %p unmapped", proxy,
						l->parent);
				}
				memset(l, 0, sizeof(*l));
			}
		}
		return;
	}
}

/* Requests whose results are needed (recorded after the real call). */
static void handle_post(struct wl_proxy *proxy, const char *cls, uint32_t opcode,
		union wl_argument *args, struct wl_proxy *result)
{
	if (strcmp(cls, "zwlr_layer_shell_v1") == 0 &&
			opcode == ZWLR_LAYER_SHELL_GET_LAYER_SURFACE && result) {
		void *a = args[1].o;
		for (int i = 0; i < MAX_TABLE; i++) {
			if (!layers[i].layer) {
				layers[i].layer = result;
				layers[i].parent = a;
				add_surf(a)->is_layer = 1;
				DBG("layer surface %p -> parent %p", (void *)result, a);
				return;
			}
		}
		DBG("layer table full, layer %p not tracked", (void *)result);
		return;
	}

	if (strcmp(cls, "xdg_wm_base") == 0 && opcode == XDG_WM_BASE_GET_XDG_SURFACE
			&& result) {
		for (int i = 0; i < MAX_TABLE; i++) {
			if (!xdgs[i].xdg) {
				xdgs[i].xdg = result;
				xdgs[i].surface = args[1].o;
				xdgs[i].nil_parent_popup = 0;
				return;
			}
		}
		DBG("xdg table full, xdg %p not tracked", (void *)result);
		return;
	}

	if (strcmp(cls, "xdg_surface") == 0 && opcode == XDG_SURFACE_GET_POPUP &&
			result) {
		struct xdg_rec *x = find_xdg(proxy);
		if (!x)
			return;
		struct surf_rec *s = add_surf(x->surface);
		if (s) {
			s->is_popup = 1;
			/* get_popup(new_id, parent (nullable), positioner) */
			s->xdg_nil = (args[1].o == NULL);
			s->parent = NULL;
		}
		for (int i = 0; i < MAX_TABLE; i++) {
			if (!popups[i].popup) {
				popups[i].popup = result;
				popups[i].surface = x->surface;
				DBG("popup %p on surface %p (xdg parent nil=%d)", (void *)result,
					x->surface, s ? s->xdg_nil : -1);
				return;
			}
		}
		DBG("popup table full, popup %p not tracked", (void *)result);
		return;
	}
}

/* The popup link: zwlr_layer_surface_v1.get_popup(P). */
static void link_popup(struct wl_proxy *proxy, union wl_argument *args)
{
	struct layer_rec *l = find_layer(proxy);
	struct popup_rec *p = find_popup(args[0].o);
	if (!l || !p) {
		DBG("layer %p get_popup: unknown layer or popup", proxy);
		return;
	}
	struct surf_rec *b = find_surf(p->surface);
	if (!b)
		return;
	b->parent = l->parent;
	DBG("popup %p (surface %p) parent is layer %p (surface %p)", p->popup,
		p->surface, proxy, l->parent);
}

/* ---- marshalling --------------------------------------------------------- */

static struct wl_proxy *do_marshal(struct wl_proxy *proxy, uint32_t opcode,
		const struct wl_interface *interface, uint32_t version, uint32_t flags,
		union wl_argument *args)
{
	init();
	if (disabled)
		return real_marshal_array_flags(proxy, opcode, interface, version,
			flags, args);

	const char *cls = wl_proxy_get_class(proxy);
	if (!cls)
		return real_marshal_array_flags(proxy, opcode, interface, version,
			flags, args);

	int forward = 1;
	if (strcmp(cls, "zwlr_layer_surface_v1") == 0 &&
			opcode == ZWLR_LAYER_SURFACE_GET_POPUP) {
		/* Link first so the popup has its parent when a commit follows. */
		struct wl_proxy *ret = real_marshal_array_flags(proxy, opcode, interface,
			version, flags, args);
		link_popup(proxy, args);
		/* If the parent is already mapped, release a commit held back before
		 * the parent was known. */
		struct layer_rec *l = find_layer(proxy);
		struct surf_rec *a = l ? find_surf(l->parent) : NULL;
		if (a && a->mapped)
			flush_deferred(l->parent);
		return ret;
	}

	handle_pre(proxy, cls, opcode, args, &forward);
	if (!forward)
		return NULL;

	struct wl_proxy *ret = real_marshal_array_flags(proxy, opcode, interface,
		version, flags, args);

	handle_post(proxy, cls, opcode, args, ret);

	/* A commit with a buffer maps a layer surface: release its popups. */
	if (strcmp(cls, "wl_surface") == 0 && opcode == WL_SURFACE_COMMIT) {
		struct surf_rec *s = find_surf(proxy);
		if (s && s->is_layer && s->mapped) {
			DBG("layer parent %p mapped, releasing popups", proxy);
			flush_deferred(proxy);
		}
	}
	return ret;
}

struct wl_proxy *wl_proxy_marshal_array_flags(struct wl_proxy *proxy,
		uint32_t opcode, const struct wl_interface *interface, uint32_t version,
		uint32_t flags, union wl_argument *args)
{
	init();
	return do_marshal(proxy, opcode, interface, version, flags, args);
}

/* Unpack the varargs of wl_proxy_marshal_flags by the request signature. */
struct wl_proxy *wl_proxy_marshal_flags(struct wl_proxy *proxy, uint32_t opcode,
		const struct wl_interface *interface, uint32_t version, uint32_t flags,
		...)
{
	init();
	const struct wl_interface *iface = *(const struct wl_interface **)proxy;
	if (!iface || opcode >= (uint32_t)iface->method_count ||
			!iface->methods) {
		fprintf(stderr, "popupfix: no signature for opcode %u on %s\n",
			opcode, iface ? iface->name : "?");
		abort();
	}
	const char *sig = iface->methods[opcode].signature;
	union wl_argument args[MAX_ARGS];
	int n = 0;

	va_list ap;
	va_start(ap, flags);
	for (const char *c = sig ? sig : ""; *c; c++) {
		if ((*c >= '0' && *c <= '9') || *c == '?')
			continue;
		if (n >= MAX_ARGS) {
			fprintf(stderr, "popupfix: too many arguments in %s.%u\n",
				iface->name, opcode);
			abort();
		}
		switch (*c) {
		case 'i':
			args[n].i = va_arg(ap, int32_t);
			break;
		case 'u':
			args[n].u = va_arg(ap, uint32_t);
			break;
		case 'f':
			args[n].f = va_arg(ap, int32_t);
			break;
		case 's':
			args[n].s = va_arg(ap, const char *);
			break;
		case 'o':
		case 'n':
			args[n].o = va_arg(ap, void *);
			break;
		case 'a':
			args[n].a = va_arg(ap, struct wl_array *);
			break;
		case 'h':
			args[n].h = va_arg(ap, int32_t);
			break;
		default:
			fprintf(stderr, "popupfix: unknown signature char '%c'\n", *c);
			abort();
		}
		n++;
	}
	va_end(ap);

	return do_marshal(proxy, opcode, interface, version, flags, args);
}

/* ---- auto-keyboard suppression when hardware keyboard input is active ----
 * Wraps zwp_input_method_v2_listener.activate (slot 0). While
 * $OMA_STATE/kbd-auto-suppressed exists (created by libomagbm-wlr on real
 * wl_keyboard.key input), activate is swallowed so wvkbd --auto stays hidden.
 * Waybar kbd button or 3-finger swipe up deletes the flag file to re-arm. */
typedef void (*im_activate_fn)(void *, struct wl_proxy *);
typedef int (*add_listener_fn)(struct wl_proxy *, void (**)(void), void *);

static add_listener_fn real_add_listener;
static void *im_src;
static void (*im_orig[7])(void);
static void *im_impl[7];

static const char *im_suppress_path(void)
{
	static char buf[512];
	static int inited;
	if (!inited) {
		inited = 1;
		const char *sd = getenv("OMA_STATE");
		if (sd && *sd) {
			snprintf(buf, sizeof buf, "%s/kbd-auto-suppressed", sd);
		} else {
			const char *home = getenv("HOME");
			snprintf(buf, sizeof buf, "%s/.cache/omamango/state/kbd-auto-suppressed",
				home ? home : "/root");
		}
	}
	return buf;
}

static void my_im_activate(void *data, struct wl_proxy *im)
{
	if (access(im_suppress_path(), F_OK) == 0) {
		DBG("swallowing zwp_input_method_v2.activate (hw keyboard active)");
		return;
	}
	if (im_orig[0])
		((im_activate_fn)im_orig[0])(data, im);
}

int wl_proxy_add_listener(struct wl_proxy *proxy, void (**impl)(void), void *data)
{
	init();
	if (!real_add_listener)
		real_add_listener = (add_listener_fn)dlsym(RTLD_NEXT, "wl_proxy_add_listener");
	const char *cls = proxy ? wl_proxy_get_class(proxy) : NULL;
	if (impl && cls && strcmp(cls, "zwp_input_method_v2") == 0) {
		if (!im_src) {
			im_src = (void *)impl;
			memcpy(im_orig, impl, 7 * sizeof(void *));
			memcpy(im_impl, impl, 7 * sizeof(void *));
			im_impl[0] = (void *)my_im_activate;
			DBG("wrapped zwp_input_method_v2 listener for hw-kbd auto-suppress");
		}
		if (im_src == (void *)impl)
			impl = (void (**)(void))im_impl;
	}
	return real_add_listener(proxy, impl, data);
}
