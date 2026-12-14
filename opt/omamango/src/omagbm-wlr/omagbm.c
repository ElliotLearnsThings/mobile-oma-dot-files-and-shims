// libomagbm: LD_PRELOAD shim so stock Hyprland/aquamarine run nested in omalauncher.
// proot can't open /dev/dri, so: GBM buffers come from Vulkan (Turnip on KGSL, linear,
// exported as dma-buf), /dev/dri/renderD128 opens as a placeholder memfd that the libdrm
// calls below recognise, and EGL's GBM/device platforms are redirected to surfaceless.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <vulkan/vulkan.h>
#include <xf86drm.h>
#include <wayland-client.h>
#define WLR_USE_UNSTABLE
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_pointer.h>
#include "oma-buffer-allocator-v1-client.h"

#define RENDER_NODE "/dev/dri/renderD128"
#define DRM_FMT_ARGB8888 0x34325241u
#define DRM_FMT_XRGB8888 0x34325258u
#define DRM_FMT_XBGR8888 0x34324258u
#define DRM_FMT_ABGR8888 0x34324241u
#define MOD_LINEAR 0ull
#define MOD_INVALID 0x00ffffffffffffffull
#define EXPORT __attribute__((visibility("default")))

static int debug_on = -1;
static void dbg(const char *fmt, ...) {
    if (debug_on < 0) debug_on = getenv("OMAGBM_DEBUG") != NULL;
    if (!debug_on) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "omagbm: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

#define REAL(ret, name, ...)                                                        \
    static ret (*real_##name)(__VA_ARGS__);                                         \
    if (!real_##name) real_##name = (ret (*)(__VA_ARGS__))dlsym(RTLD_NEXT, #name)

/* ---------- placeholder render node ---------- */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int node_fd = -1;
static dev_t node_ino_dev;
static ino_t node_ino;

static dev_t fake_rdev(void) { return makedev(226, 128); }
static int raw_fstat(int fd, struct stat *st) {
    static int (*f)(int, struct stat *);
    if (!f) f = (int (*)(int, struct stat *))dlsym(RTLD_NEXT, "fstat");
    return f(fd, st);
}

static int placeholder(int flags) {
    pthread_mutex_lock(&lock);
    if (node_fd < 0) {
        node_fd = memfd_create("omagbm-render", MFD_CLOEXEC);
        struct stat st;
        if (node_fd >= 0 && raw_fstat(node_fd, &st) == 0) {
            node_ino = st.st_ino;
            node_ino_dev = st.st_dev;
        }
    }
    int fd = node_fd < 0 ? -1 : fcntl(node_fd, (flags & O_CLOEXEC) ? F_DUPFD_CLOEXEC : F_DUPFD, 3);
    pthread_mutex_unlock(&lock);
    dbg("open %s -> placeholder fd %d", RENDER_NODE, fd);
    return fd;
}

static int is_fake(int fd) {
    if (fd < 0 || node_fd < 0) return 0;
    struct stat st;
    return raw_fstat(fd, &st) == 0 && st.st_ino == node_ino && st.st_dev == node_ino_dev;
}

static int is_node_path(const char *p) {
    return p && (!strcmp(p, RENDER_NODE) || !strcmp(p, "/dev/dri/card0"));
}

// Hyprland's linux-dmabuf takes its main device from fstat(renderer fd).st_rdev; on the memfd
// placeholder that is 0, so it dropped linux-dmabuf and apps fell back to shm. Make it a char device.
EXPORT int fstat(int fd, struct stat *st) {
    int r = raw_fstat(fd, st);
    if (r == 0 && is_fake(fd)) { st->st_mode = S_IFCHR | 0666; st->st_rdev = fake_rdev(); }
    return r;
}
EXPORT int fstat64(int fd, struct stat64 *st) { return fstat(fd, (struct stat *)st); }

EXPORT int open(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    mode_t mode = va_arg(ap, mode_t);
    va_end(ap);
    if (is_node_path(path)) return placeholder(flags);
    REAL(int, open, const char *, int, ...);
    return real_open(path, flags, mode);
}

EXPORT int open64(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    mode_t mode = va_arg(ap, mode_t);
    va_end(ap);
    if (is_node_path(path)) return placeholder(flags);
    REAL(int, open64, const char *, int, ...);
    return real_open64(path, flags, mode);
}

EXPORT int openat(int dir, const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    mode_t mode = va_arg(ap, mode_t);
    va_end(ap);
    if (is_node_path(path)) return placeholder(flags);
    REAL(int, openat, int, const char *, int, ...);
    return real_openat(dir, path, flags, mode);
}

EXPORT int openat64(int dir, const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    mode_t mode = va_arg(ap, mode_t);
    va_end(ap);
    if (is_node_path(path)) return placeholder(flags);
    REAL(int, openat64, int, const char *, int, ...);
    return real_openat64(dir, path, flags, mode);
}

EXPORT int __open_2(const char *path, int flags) {
    if (is_node_path(path)) return placeholder(flags);
    REAL(int, __open_2, const char *, int);
    return real___open_2(path, flags);
}

EXPORT int __open64_2(const char *path, int flags) {
    if (is_node_path(path)) return placeholder(flags);
    REAL(int, __open64_2, const char *, int);
    return real___open64_2(path, flags);
}

/* ---------- libdrm ---------- */

static drmDevicePtr fake_devices[64];
static int fake_device_count;

static drmDevicePtr make_device(void) {
    drmDevicePtr d = calloc(1, sizeof(*d));
    d->nodes = calloc(DRM_NODE_MAX, sizeof(char *));
    d->nodes[DRM_NODE_RENDER] = strdup(RENDER_NODE);
    d->available_nodes = 1 << DRM_NODE_RENDER;
    d->bustype = DRM_BUS_PLATFORM;
    d->businfo.platform = calloc(1, sizeof(*d->businfo.platform));
    strcpy(d->businfo.platform->fullname, "omagbm-kgsl");
    d->deviceinfo.platform = calloc(1, sizeof(*d->deviceinfo.platform));
    pthread_mutex_lock(&lock);
    if (fake_device_count < 64) fake_devices[fake_device_count++] = d;
    pthread_mutex_unlock(&lock);
    return d;
}

static int take_fake(drmDevicePtr d) {
    int found = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < fake_device_count; i++)
        if (fake_devices[i] == d) {
            fake_devices[i] = fake_devices[--fake_device_count];
            found = 1;
            break;
        }
    pthread_mutex_unlock(&lock);
    return found;
}

EXPORT int drmGetDeviceFromDevId(dev_t id, uint32_t flags, drmDevicePtr *out) {
    if (id == fake_rdev()) {
        dbg("drmGetDeviceFromDevId(226:128) -> fake");
        *out = make_device();
        return 0;
    }
    REAL(int, drmGetDeviceFromDevId, dev_t, uint32_t, drmDevicePtr *);
    return real_drmGetDeviceFromDevId ? real_drmGetDeviceFromDevId(id, flags, out) : -ENODEV;
}

EXPORT int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *out) {
    if (is_fake(fd)) {
        *out = make_device();
        return 0;
    }
    REAL(int, drmGetDevice2, int, uint32_t, drmDevicePtr *);
    return real_drmGetDevice2(fd, flags, out);
}

EXPORT int drmGetDevice(int fd, drmDevicePtr *out) {
    if (is_fake(fd)) {
        *out = make_device();
        return 0;
    }
    REAL(int, drmGetDevice, int, drmDevicePtr *);
    return real_drmGetDevice(fd, out);
}

EXPORT void drmFreeDevice(drmDevicePtr *d) {
    if (d && *d && take_fake(*d)) {
        free((*d)->nodes[DRM_NODE_RENDER]);
        free((*d)->nodes);
        free((*d)->businfo.platform);
        free((*d)->deviceinfo.platform);
        free(*d);
        *d = NULL;
        return;
    }
    REAL(void, drmFreeDevice, drmDevicePtr *);
    real_drmFreeDevice(d);
}

EXPORT int drmDevicesEqual(drmDevicePtr a, drmDevicePtr b) {
    if (a && b && a->bustype == DRM_BUS_PLATFORM && b->bustype == DRM_BUS_PLATFORM && a->nodes && b->nodes &&
        a->nodes[DRM_NODE_RENDER] && b->nodes[DRM_NODE_RENDER])
        return !strcmp(a->nodes[DRM_NODE_RENDER], b->nodes[DRM_NODE_RENDER]);
    REAL(int, drmDevicesEqual, drmDevicePtr, drmDevicePtr);
    return real_drmDevicesEqual(a, b);
}

static char fake_version_marker;

EXPORT drmVersionPtr drmGetVersion(int fd) {
    if (is_fake(fd)) {
        drmVersionPtr v = calloc(1, sizeof(*v));
        v->version_major = 1;
        v->version_minor = 12;
        v->name = strdup("msm");
        v->name_len = 3;
        v->date = strdup("0");
        v->date_len = 1;
        v->desc = &fake_version_marker;
        v->desc_len = 0;
        return v;
    }
    REAL(drmVersionPtr, drmGetVersion, int);
    return real_drmGetVersion(fd);
}

EXPORT void drmFreeVersion(drmVersionPtr v) {
    if (v && v->desc == &fake_version_marker) {
        free(v->name);
        free(v->date);
        free(v);
        return;
    }
    REAL(void, drmFreeVersion, drmVersionPtr);
    real_drmFreeVersion(v);
}

EXPORT int drmGetNodeTypeFromFd(int fd) {
    if (is_fake(fd)) return DRM_NODE_RENDER;
    REAL(int, drmGetNodeTypeFromFd, int);
    return real_drmGetNodeTypeFromFd(fd);
}

EXPORT char *drmGetRenderDeviceNameFromFd(int fd) {
    if (is_fake(fd)) return strdup(RENDER_NODE);
    REAL(char *, drmGetRenderDeviceNameFromFd, int);
    return real_drmGetRenderDeviceNameFromFd(fd);
}

EXPORT char *drmGetPrimaryDeviceNameFromFd(int fd) {
    if (is_fake(fd)) return NULL;
    REAL(char *, drmGetPrimaryDeviceNameFromFd, int);
    return real_drmGetPrimaryDeviceNameFromFd(fd);
}

EXPORT char *drmGetDeviceNameFromFd2(int fd) {
    if (is_fake(fd)) return strdup(RENDER_NODE);
    REAL(char *, drmGetDeviceNameFromFd2, int);
    return real_drmGetDeviceNameFromFd2(fd);
}

EXPORT int drmGetCap(int fd, uint64_t cap, uint64_t *value) {
    if (is_fake(fd)) {
        *value = cap == DRM_CAP_PRIME ? (DRM_PRIME_CAP_IMPORT | DRM_PRIME_CAP_EXPORT) : 0;
        return 0;
    }
    REAL(int, drmGetCap, int, uint64_t, uint64_t *);
    return real_drmGetCap(fd, cap, value);
}

EXPORT int drmIsKMS(int fd) {
    if (is_fake(fd)) return 0;
    REAL(int, drmIsKMS, int);
    return real_drmIsKMS(fd);
}

EXPORT int drmIsMaster(int fd) {
    if (is_fake(fd)) return 0;
    REAL(int, drmIsMaster, int);
    return real_drmIsMaster(fd);
}

static uint32_t next_handle = 1;

EXPORT int drmPrimeFDToHandle(int fd, int prime, uint32_t *handle) {
    if (is_fake(fd)) {
        *handle = __atomic_fetch_add(&next_handle, 1, __ATOMIC_RELAXED);
        return 0;
    }
    REAL(int, drmPrimeFDToHandle, int, int, uint32_t *);
    return real_drmPrimeFDToHandle(fd, prime, handle);
}

EXPORT int drmCloseBufferHandle(int fd, uint32_t handle) {
    if (is_fake(fd)) return 0;
    REAL(int, drmCloseBufferHandle, int, uint32_t);
    return real_drmCloseBufferHandle(fd, handle);
}

EXPORT int drmIoctl(int fd, unsigned long request, void *arg) {
    if (is_fake(fd)) {
        errno = ENOTTY;
        return -1;
    }
    REAL(int, drmIoctl, int, unsigned long, void *);
    return real_drmIoctl(fd, request, arg);
}

#define SYNCOBJ_FAIL(name, ...)                                          \
    EXPORT int name(int fd, __VA_ARGS__) {                               \
        if (is_fake(fd)) {                                               \
            errno = ENOSYS;                                              \
            return -ENOSYS;                                              \
        }                                                                \
        errno = ENOSYS;                                                  \
        return -ENOSYS;                                                  \
    }
SYNCOBJ_FAIL(drmSyncobjCreate, uint32_t flags, uint32_t *handle)
SYNCOBJ_FAIL(drmSyncobjDestroy, uint32_t handle)
SYNCOBJ_FAIL(drmSyncobjFDToHandle, int obj_fd, uint32_t *handle)
SYNCOBJ_FAIL(drmSyncobjImportSyncFile, uint32_t handle, int sync_file_fd)
SYNCOBJ_FAIL(drmSyncobjExportSyncFile, uint32_t handle, int *sync_file_fd)
SYNCOBJ_FAIL(drmSyncobjEventfd, uint32_t handle, uint64_t point, int ev_fd, uint32_t flags)
SYNCOBJ_FAIL(drmSyncobjTimelineSignal, const uint32_t *handles, uint64_t *points, uint32_t count)
SYNCOBJ_FAIL(drmSyncobjTimelineWait, uint32_t *handles, uint64_t *points, unsigned num, int64_t timeout, unsigned flags, uint32_t *first)
SYNCOBJ_FAIL(drmSyncobjTransfer, uint32_t dst, uint64_t dst_point, uint32_t src, uint64_t src_point, uint32_t flags)

/* ---------- EGL: GBM and device platforms become surfaceless ---------- */

static int fake_egl_device_storage;
#define FAKE_EGL_DEVICE ((EGLDeviceEXT)&fake_egl_device_storage)

static PFNEGLGETPLATFORMDISPLAYEXTPROC real_get_platform_display_ext;
static PFNEGLQUERYDEVICESTRINGEXTPROC real_query_device_string;
static PFNEGLQUERYDISPLAYATTRIBEXTPROC real_query_display_attrib;

static EGLDisplay surfaceless_display(void) {
    return real_get_platform_display_ext(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
}

static EGLDisplay EGLAPIENTRY my_get_platform_display_ext(EGLenum platform, void *native, const EGLint *attrs) {
    if (platform == EGL_PLATFORM_GBM_KHR || platform == EGL_PLATFORM_DEVICE_EXT) {
        dbg("eglGetPlatformDisplayEXT(0x%x) -> surfaceless", platform);
        return surfaceless_display();
    }
    return real_get_platform_display_ext(platform, native, attrs);
}

static EGLDisplay EGLAPIENTRY my_get_platform_display(EGLenum platform, void *native, const EGLAttrib *attrs) {
    if (platform == EGL_PLATFORM_GBM_KHR || platform == EGL_PLATFORM_DEVICE_EXT) {
        dbg("eglGetPlatformDisplay(0x%x) -> surfaceless", platform);
        return surfaceless_display();
    }
    REAL(EGLDisplay, eglGetPlatformDisplay, EGLenum, void *, const EGLAttrib *);
    return real_eglGetPlatformDisplay(platform, native, attrs);
}

static EGLBoolean EGLAPIENTRY my_query_devices(EGLint max, EGLDeviceEXT *devices, EGLint *count) {
    if (devices && max > 0) devices[0] = FAKE_EGL_DEVICE;
    *count = 1;
    return EGL_TRUE;
}

static const char *EGLAPIENTRY my_query_device_string(EGLDeviceEXT dev, EGLint name) {
    if (dev == FAKE_EGL_DEVICE) {
        switch (name) {
        case EGL_DRM_DEVICE_FILE_EXT:
        case EGL_DRM_RENDER_NODE_FILE_EXT: return RENDER_NODE;
        case EGL_EXTENSIONS: return "EGL_EXT_device_drm EGL_EXT_device_drm_render_node";
        default: return NULL;
        }
    }
    return real_query_device_string ? real_query_device_string(dev, name) : NULL;
}

static EGLBoolean EGLAPIENTRY my_query_display_attrib(EGLDisplay dpy, EGLint attr, EGLAttrib *value) {
    if (attr == EGL_DEVICE_EXT) {
        *value = (EGLAttrib)FAKE_EGL_DEVICE;
        return EGL_TRUE;
    }
    return real_query_display_attrib ? real_query_display_attrib(dpy, attr, value) : EGL_FALSE;
}


static uint32_t rgba_of(uint32_t f);
static int oma_is_ours(int fd);
/* ---------- EGL dma-buf import: our RGBA buffers are imported as XBGR/ABGR ---------- */
#define EGLX_LINUX_DMA_BUF 0x3270
#define EGLX_FOURCC 0x3271
#define EGLX_PLANE0_FD 0x3272
typedef EGLImageKHR (EGLAPIENTRY *create_image_khr_fn)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *);
typedef EGLImage (EGLAPIENTRY *create_image_fn)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLAttrib *);
static void *real_egl(const char *name) {
    void *p = dlsym(RTLD_NEXT, name);
    if (!p) {
        void *(*gpa)(const char *) = (void *(*)(const char *))dlsym(RTLD_NEXT, "eglGetProcAddress");
        if (gpa) p = gpa(name);
    }
    return p;
}
static create_image_khr_fn real_cik;
static create_image_fn real_ci;

static EGLImageKHR EGLAPIENTRY my_create_image_khr(EGLDisplay dpy, EGLContext ctx, EGLenum target, EGLClientBuffer buf, const EGLint *attrs) {
    if (!real_cik) real_cik = (create_image_khr_fn)real_egl("eglCreateImageKHR");
    if (target == EGLX_LINUX_DMA_BUF && attrs) {
        EGLint copy[96]; int n = 0, fd = -1;
        while (n < 94 && attrs[n] != EGL_NONE) { copy[n] = attrs[n]; copy[n + 1] = attrs[n + 1]; if (attrs[n] == EGLX_PLANE0_FD) fd = attrs[n + 1]; n += 2; }
        copy[n] = EGL_NONE;
        if (fd >= 0 && attrs[n] == EGL_NONE && oma_is_ours(fd)) {
            for (int i = 0; i < n; i += 2) if (copy[i] == EGLX_FOURCC) { dbg("egl import fourcc 0x%x -> 0x%x", copy[i + 1], rgba_of(copy[i + 1])); copy[i + 1] = (EGLint)rgba_of((uint32_t)copy[i + 1]); }
            return real_cik(dpy, ctx, target, buf, copy);
        }
    }
    return real_cik(dpy, ctx, target, buf, attrs);
}
static EGLImage EGLAPIENTRY my_create_image(EGLDisplay dpy, EGLContext ctx, EGLenum target, EGLClientBuffer buf, const EGLAttrib *attrs) {
    if (!real_ci) real_ci = (create_image_fn)real_egl("eglCreateImage");
    if (target == EGLX_LINUX_DMA_BUF && attrs) {
        EGLAttrib copy[96]; int n = 0; long fd = -1;
        while (n < 94 && attrs[n] != EGL_NONE) { copy[n] = attrs[n]; copy[n + 1] = attrs[n + 1]; if (attrs[n] == EGLX_PLANE0_FD) fd = (long)attrs[n + 1]; n += 2; }
        copy[n] = EGL_NONE;
        if (fd >= 0 && attrs[n] == EGL_NONE && oma_is_ours((int)fd)) {
            for (int i = 0; i < n; i += 2) if (copy[i] == EGLX_FOURCC) { dbg("egl import fourcc 0x%x -> 0x%x", (unsigned)copy[i + 1], rgba_of((uint32_t)copy[i + 1])); copy[i + 1] = (EGLAttrib)rgba_of((uint32_t)copy[i + 1]); }
            return real_ci(dpy, ctx, target, buf, copy);
        }
    }
    return real_ci(dpy, ctx, target, buf, attrs);
}
EXPORT EGLImageKHR eglCreateImageKHR(EGLDisplay d, EGLContext c, EGLenum t, EGLClientBuffer b, const EGLint *a) { return my_create_image_khr(d, c, t, b, a); }
EXPORT EGLImage eglCreateImage(EGLDisplay d, EGLContext c, EGLenum t, EGLClientBuffer b, const EGLAttrib *a) { return my_create_image(d, c, t, b, a); }

EXPORT __eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *name) {
    REAL(__eglMustCastToProperFunctionPointerType, eglGetProcAddress, const char *);
    if (!real_get_platform_display_ext)
        real_get_platform_display_ext = (PFNEGLGETPLATFORMDISPLAYEXTPROC)real_eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (!strcmp(name, "eglGetPlatformDisplayEXT")) return (__eglMustCastToProperFunctionPointerType)my_get_platform_display_ext;
    if (!strcmp(name, "eglGetPlatformDisplay")) return (__eglMustCastToProperFunctionPointerType)my_get_platform_display;
    if (!strcmp(name, "eglCreateImageKHR")) return (__eglMustCastToProperFunctionPointerType)my_create_image_khr;
    if (!strcmp(name, "eglCreateImage")) return (__eglMustCastToProperFunctionPointerType)my_create_image;
    if (!strcmp(name, "eglQueryDevicesEXT")) return (__eglMustCastToProperFunctionPointerType)my_query_devices;
    if (!strcmp(name, "eglQueryDeviceStringEXT")) {
        real_query_device_string = (PFNEGLQUERYDEVICESTRINGEXTPROC)real_eglGetProcAddress(name);
        return (__eglMustCastToProperFunctionPointerType)my_query_device_string;
    }
    if (!strcmp(name, "eglQueryDisplayAttribEXT")) {
        real_query_display_attrib = (PFNEGLQUERYDISPLAYATTRIBEXTPROC)real_eglGetProcAddress(name);
        return (__eglMustCastToProperFunctionPointerType)my_query_display_attrib;
    }
    return real_eglGetProcAddress(name);
}

EXPORT EGLDisplay eglGetPlatformDisplay(EGLenum platform, void *native, const EGLAttrib *attrs) {
    eglGetProcAddress("eglGetPlatformDisplayEXT");
    return my_get_platform_display(platform, native, attrs);
}

/* ---------- GBM over Vulkan ---------- */

struct gbm_device {
    int fd;
};

struct gbm_bo {
    struct gbm_device *dev;
    uint32_t width, height, format, stride, offset;
    uint64_t size;
    int fd;
    VkImage image;
    VkDeviceMemory memory;
    void *map;
    struct oma_allocation_v1 *oma; /* set when the launcher allocated this buffer (RGBA AHardwareBuffer) */
    dev_t ino_dev;
    ino_t ino;
};


/* ---------- launcher allocator (oma_buffer_allocator_v1) ----------
 * Buffers come from the launcher as Android AHardwareBuffers: RGBA byte order, linear. Hyprland asks for XRGB/ARGB
 * (BGRA order), so such a buffer is rewritten to XBGR/ABGR on BOTH sides: eglCreateImage (the GPU then writes
 * R,G,B,A bytes) and zwp_linux_buffer_params create (the launcher reads R,G,B,A). Rewriting only one swaps red/blue. */
#define FMT_XRGB 0x34325258u
#define FMT_ARGB 0x34325241u
#define FMT_XBGR 0x34324258u
#define FMT_ABGR 0x34324241u
static uint32_t rgba_of(uint32_t f) { return f == FMT_XRGB ? FMT_XBGR : f == FMT_ARGB ? FMT_ABGR : f; }

static struct wl_display *oma_dpy;
static void touch_own_connect(int on); /* touch.c: keeps the shim's own connection out of the touch layer */
static struct oma_buffer_allocator_v1 *oma_alloc;
static int oma_state = -1;
static struct { dev_t d; ino_t i; } oma_inodes[256];
static int oma_nino;

static void oma_reg_global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
    (void)d; (void)v;
    if (!strcmp(i, "oma_buffer_allocator_v1")) oma_alloc = wl_registry_bind(r, n, &oma_buffer_allocator_v1_interface, 1);
}
static void oma_reg_rm(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener oma_rl = {oma_reg_global, oma_reg_rm};

/* Hyprland exports WAYLAND_DISPLAY=<its own socket> once it is up; reading it later would connect Hyprland to itself.
 * The launcher's socket is captured when the shim loads (hypr-session sets it to an absolute path), or OMAGBM_OMA_SOCKET. */
static char oma_sock[256];
__attribute__((constructor)) static void oma_capture_socket(void) {
    const char *e = getenv("OMAGBM_OMA_SOCKET");
    if (!e || !*e) e = getenv("WAYLAND_DISPLAY");
    if (e && e[0] == '/') snprintf(oma_sock, sizeof oma_sock, "%s", e);
}

static int oma_init(void) {
    pthread_mutex_lock(&lock);
    if (oma_state >= 0) goto out;
    oma_state = 0;
    const char *off = getenv("OMAGBM_OMA");
    if (off && !strcmp(off, "0")) goto out;
    const char *wd = oma_sock[0] ? oma_sock : "/run/user/0/wayland-0";
    touch_own_connect(1);
    oma_dpy = wl_display_connect(wd);
    touch_own_connect(0);
    if (!oma_dpy) { dbg("oma: cannot connect to %s", wd ? wd : "(null)"); goto out; }
    struct wl_registry *reg = wl_display_get_registry(oma_dpy);
    wl_registry_add_listener(reg, &oma_rl, NULL);
    wl_display_roundtrip(oma_dpy);
    oma_state = oma_alloc ? 1 : 0;
    dbg("oma: launcher allocator %s", oma_alloc ? "available" : "NOT offered");
out:
    pthread_mutex_unlock(&lock);
    return oma_state;
}

struct oma_res { int fd; uint32_t off, stride; int ready; };
static void oma_a_plane(void *d, struct oma_allocation_v1 *a, int32_t fd, uint32_t off, uint32_t stride, uint32_t hi, uint32_t lo) {
    struct oma_res *r = d; (void)a; (void)hi; (void)lo;
    r->fd = fd; r->off = off; r->stride = stride;
}
static void oma_a_ready(void *d, struct oma_allocation_v1 *a) { (void)a; ((struct oma_res *)d)->ready = 1; }
static void oma_a_failed(void *d, struct oma_allocation_v1 *a, const char *why) { (void)a; dbg("oma: allocation failed: %s", why); ((struct oma_res *)d)->ready = -1; }
static const struct oma_allocation_v1_listener oma_al = {oma_a_plane, oma_a_ready, oma_a_failed};

static int oma_is_ours(int fd) {
    struct stat st;
    if (fd < 0 || raw_fstat(fd, &st) != 0) return 0;
    int hit = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < oma_nino; i++) if (oma_inodes[i].d == st.st_dev && oma_inodes[i].i == st.st_ino) { hit = 1; break; }
    pthread_mutex_unlock(&lock);
    return hit;
}
static void oma_forget(dev_t d, ino_t i) {
    pthread_mutex_lock(&lock);
    for (int k = 0; k < oma_nino; k++) if (oma_inodes[k].d == d && oma_inodes[k].i == i) { oma_inodes[k] = oma_inodes[--oma_nino]; break; }
    pthread_mutex_unlock(&lock);
}

/* Tries the launcher; fills the bo (fd, stride, offset, size) or returns 0 to fall back to Vulkan. */
static int oma_try_alloc(struct gbm_bo *bo, uint32_t w, uint32_t h, uint32_t format) {
    if (oma_init() <= 0 || w > 8192 || h > 8192) return 0;
    struct oma_res res = {.fd = -1};
    pthread_mutex_lock(&lock);
    struct oma_allocation_v1 *a = oma_buffer_allocator_v1_allocate(oma_alloc, w, h, rgba_of(format), 1);
    oma_allocation_v1_add_listener(a, &oma_al, &res);
    wl_display_flush(oma_dpy);
    while (res.ready == 0) if (wl_display_dispatch(oma_dpy) < 0) { res.ready = -1; break; }
    pthread_mutex_unlock(&lock);
    if (res.ready < 0 || res.fd < 0) { oma_allocation_v1_destroy(a); if (res.fd >= 0) close(res.fd); return 0; }
    struct stat st;
    if (raw_fstat(res.fd, &st) != 0) { oma_allocation_v1_destroy(a); close(res.fd); return 0; }
    off_t sz = lseek(res.fd, 0, SEEK_END);
    bo->fd = res.fd; bo->stride = res.stride; bo->offset = res.off; bo->size = sz > 0 ? (uint64_t)sz : (uint64_t)res.stride * h;
    bo->oma = a; bo->ino_dev = st.st_dev; bo->ino = st.st_ino;
    pthread_mutex_lock(&lock);
    if (oma_nino < 256) { oma_inodes[oma_nino].d = st.st_dev; oma_inodes[oma_nino].i = st.st_ino; oma_nino++; }
    pthread_mutex_unlock(&lock);
    dbg("oma: launcher buffer %ux%u fmt 0x%x -> 0x%x fd %d stride %u size %llu", w, h, format, rgba_of(format), bo->fd, bo->stride, (unsigned long long)bo->size);
    return 1;
}

static VkInstance vk_instance;
static VkPhysicalDevice vk_phys;
static VkDevice vk_device;
static PFN_vkGetMemoryFdKHR vk_get_memory_fd;
static int vk_ready = -1;

static int vk_init(void) {
    pthread_mutex_lock(&lock);
    if (vk_ready >= 0) goto out;
    vk_ready = 0;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "omagbm", .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    if (vkCreateInstance(&ici, NULL, &vk_instance) != VK_SUCCESS) {
        fprintf(stderr, "omagbm: vkCreateInstance failed (VK_ICD_FILENAMES?)\n");
        goto out;
    }
    uint32_t n = 1;
    VkResult r = vkEnumeratePhysicalDevices(vk_instance, &n, &vk_phys);
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || n == 0) {
        fprintf(stderr, "omagbm: no Vulkan device\n");
        goto out;
    }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo q = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio};
    const char *exts[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q,
                              .enabledExtensionCount = 2, .ppEnabledExtensionNames = exts};
    if (vkCreateDevice(vk_phys, &dci, NULL, &vk_device) != VK_SUCCESS) {
        fprintf(stderr, "omagbm: vkCreateDevice with dma-buf export failed\n");
        goto out;
    }
    vk_get_memory_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(vk_device, "vkGetMemoryFdKHR");
    vk_ready = vk_get_memory_fd != NULL;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(vk_phys, &props);
    dbg("Vulkan ready: %s", props.deviceName);
out:
    pthread_mutex_unlock(&lock);
    return vk_ready;
}

static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(vk_phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if (bits & (1u << i)) return i;
    return 0;
}

EXPORT struct gbm_device *gbm_create_device(int fd) {
    if (vk_init() <= 0) return NULL;
    struct gbm_device *d = calloc(1, sizeof(*d));
    d->fd = fd;
    dbg("gbm_create_device(%d)", fd);
    return d;
}

EXPORT void gbm_device_destroy(struct gbm_device *d) { free(d); }
EXPORT int gbm_device_get_fd(struct gbm_device *d) { return d->fd; }
EXPORT const char *gbm_device_get_backend_name(struct gbm_device *d) {
    (void)d;
    return "omagbm";
}

EXPORT int gbm_device_is_format_supported(struct gbm_device *d, uint32_t format, uint32_t usage) {
    (void)d;
    (void)usage;
    return format == DRM_FMT_ARGB8888 || format == DRM_FMT_XRGB8888 || format == DRM_FMT_XBGR8888 || format == DRM_FMT_ABGR8888;
}

EXPORT struct gbm_bo *gbm_bo_create(struct gbm_device *dev, uint32_t w, uint32_t h, uint32_t format, uint32_t flags) {
    (void)flags;
    if (format != DRM_FMT_ARGB8888 && format != DRM_FMT_XRGB8888 && format != DRM_FMT_XBGR8888 && format != DRM_FMT_ABGR8888) {
        dbg("gbm_bo_create: format 0x%x refused", format);
        errno = EINVAL;
        return NULL;
    }
    if (w == 0 || h == 0) {
        errno = EINVAL;
        return NULL;
    }
    {
        struct gbm_bo *ob = calloc(1, sizeof(*ob));
        ob->dev = dev; ob->width = w; ob->height = h; ob->format = format; ob->fd = -1;
        if (oma_try_alloc(ob, w, h, format)) return ob;
        free(ob);
    }
    if (vk_init() <= 0) {
        errno = EINVAL;
        return NULL;
    }
    VkExternalMemoryImageCreateInfo ext = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkFormat vk_fmt = (format == DRM_FMT_XBGR8888 || format == DRM_FMT_ABGR8888) ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .pNext = &ext,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = vk_fmt,
                            .extent = {w, h, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_LINEAR,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    struct gbm_bo *bo = calloc(1, sizeof(*bo));
    bo->dev = dev;
    bo->width = w;
    bo->height = h;
    bo->format = format;
    bo->fd = -1;
    if (vkCreateImage(vk_device, &ii, NULL, &bo->image) != VK_SUCCESS) goto fail;
    VkImageSubresource sub = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT};
    VkSubresourceLayout layout;
    vkGetImageSubresourceLayout(vk_device, bo->image, &sub, &layout);
    bo->stride = (uint32_t)layout.rowPitch;
    bo->offset = (uint32_t)layout.offset;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(vk_device, bo->image, &req);
    bo->size = req.size;
    VkMemoryDedicatedAllocateInfo ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = bo->image};
    VkExportMemoryAllocateInfo exp = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &ded,
                                      .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &exp, .allocationSize = req.size,
                               .memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)};
    if (vkAllocateMemory(vk_device, &ai, NULL, &bo->memory) != VK_SUCCESS) goto fail;
    if (vkBindImageMemory(vk_device, bo->image, bo->memory, 0) != VK_SUCCESS) goto fail;
    VkMemoryGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = bo->memory,
                               .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    if (vk_get_memory_fd(vk_device, &gi, &bo->fd) != VK_SUCCESS) goto fail;
    dbg("gbm_bo_create %ux%u fmt 0x%x -> fd %d stride %u offset %u size %llu", w, h, format, bo->fd, bo->stride, bo->offset,
        (unsigned long long)bo->size);
    return bo;
fail:
    fprintf(stderr, "omagbm: allocating a %ux%u linear dma-buf failed\n", w, h);
    if (bo->memory) vkFreeMemory(vk_device, bo->memory, NULL);
    if (bo->image) vkDestroyImage(vk_device, bo->image, NULL);
    free(bo);
    errno = ENOMEM;
    return NULL;
}

static int linear_allowed(const uint64_t *mods, unsigned count) {
    if (!mods || count == 0) return 1;
    for (unsigned i = 0; i < count; i++)
        if (mods[i] == MOD_LINEAR || mods[i] == MOD_INVALID) return 1;
    return 0;
}

EXPORT struct gbm_bo *gbm_bo_create_with_modifiers2(struct gbm_device *dev, uint32_t w, uint32_t h, uint32_t format,
                                                    const uint64_t *mods, const unsigned count, uint32_t flags) {
    if (!linear_allowed(mods, count)) {
        dbg("gbm_bo_create_with_modifiers: no LINEAR among %u modifiers", count);
        errno = EINVAL;
        return NULL;
    }
    return gbm_bo_create(dev, w, h, format, flags);
}

EXPORT struct gbm_bo *gbm_bo_create_with_modifiers(struct gbm_device *dev, uint32_t w, uint32_t h, uint32_t format,
                                                   const uint64_t *mods, const unsigned count) {
    return gbm_bo_create_with_modifiers2(dev, w, h, format, mods, count, 0);
}

EXPORT void gbm_bo_destroy(struct gbm_bo *bo) {
    if (!bo) return;
    if (bo->map) munmap(bo->map, bo->size);
    if (bo->fd >= 0) close(bo->fd);
    if (bo->oma) {
        oma_forget(bo->ino_dev, bo->ino);
        pthread_mutex_lock(&lock);
        oma_allocation_v1_destroy(bo->oma);
        wl_display_flush(oma_dpy);
        pthread_mutex_unlock(&lock);
        free(bo);
        return;
    }
    vkDestroyImage(vk_device, bo->image, NULL);
    vkFreeMemory(vk_device, bo->memory, NULL);
    free(bo);
}

EXPORT int gbm_bo_get_fd_for_plane(struct gbm_bo *bo, int plane) {
    return plane == 0 ? fcntl(bo->fd, F_DUPFD_CLOEXEC, 3) : -1;
}
EXPORT int gbm_bo_get_fd(struct gbm_bo *bo) { return gbm_bo_get_fd_for_plane(bo, 0); }
EXPORT uint64_t gbm_bo_get_modifier(struct gbm_bo *bo) {
    (void)bo;
    return MOD_LINEAR;
}
EXPORT uint32_t gbm_bo_get_offset(struct gbm_bo *bo, int plane) { return plane == 0 ? bo->offset : 0; }
EXPORT int gbm_bo_get_plane_count(struct gbm_bo *bo) {
    (void)bo;
    return 1;
}
EXPORT uint32_t gbm_bo_get_stride_for_plane(struct gbm_bo *bo, int plane) { return plane == 0 ? bo->stride : 0; }
EXPORT uint32_t gbm_bo_get_stride(struct gbm_bo *bo) { return bo->stride; }
EXPORT uint32_t gbm_bo_get_width(struct gbm_bo *bo) { return bo->width; }
EXPORT uint32_t gbm_bo_get_height(struct gbm_bo *bo) { return bo->height; }
EXPORT uint32_t gbm_bo_get_format(struct gbm_bo *bo) { return bo->format; }
EXPORT uint32_t gbm_bo_get_bpp(struct gbm_bo *bo) {
    (void)bo;
    return 32;
}
EXPORT struct gbm_device *gbm_bo_get_device(struct gbm_bo *bo) { return bo->dev; }

EXPORT void *gbm_bo_map(struct gbm_bo *bo, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t flags, uint32_t *stride,
                        void **map_data) {
    (void)w;
    (void)h;
    (void)flags;
    if (!bo->map) {
        void *p = mmap(NULL, bo->size, PROT_READ | PROT_WRITE, MAP_SHARED, bo->fd, 0);
        if (p == MAP_FAILED) return NULL;
        bo->map = p;
    }
    *stride = bo->stride;
    *map_data = bo->map;
    return (char *)bo->map + bo->offset + (size_t)y * bo->stride + (size_t)x * 4;
}

EXPORT void gbm_bo_unmap(struct gbm_bo *bo, void *map_data) {
    (void)bo;
    (void)map_data;
}

/* ---------- output scale ----------
 * omalauncher configures toplevels in logical size and honours wl_surface.set_buffer_scale;
 * aquamarine's wayland backend binds no wl_output and never sets a buffer scale, so Hyprland
 * rendered at logical size and the launcher scaled it up. With OMAGBM_SCALE=S (default 1),
 * toplevel configure sizes and pointer coordinates are multiplied by S on the way in and every
 * surface commits with buffer scale S, so Hyprland's output is the window in physical pixels. */

#include <wayland-util.h>
struct wl_proxy;

static int out_scale(void) {
    static int v;
    if (!v) {
        const char *e = getenv("OMAGBM_SCALE");
        v = e && atoi(e) > 0 ? atoi(e) : 1;
    }
    return v;
}

/* the toplevel's configured size in physical px (set by scaled_configure; 0 until the first configure) */
static int out_w, out_h;

static const char *proxy_class(struct wl_proxy *p) {
    static const char *(*fn)(struct wl_proxy *);
    if (!fn) fn = (const char *(*)(struct wl_proxy *))dlsym(RTLD_DEFAULT, "wl_proxy_get_class");
    return fn ? fn(p) : "";
}

static uint32_t proxy_version(struct wl_proxy *p) {
    static uint32_t (*fn)(struct wl_proxy *);
    if (!fn) fn = (uint32_t (*)(struct wl_proxy *))dlsym(RTLD_DEFAULT, "wl_proxy_get_version");
    return fn ? fn(p) : 0;
}

#include "touch.c" /* wl_touch wrapper, 3-finger gestures, OMA_TOUCH_FIFO injection */

typedef void (*toplevel_configure_fn)(void *, struct wl_proxy *, int32_t, int32_t, void *);
typedef void (*pointer_enter_fn)(void *, struct wl_proxy *, uint32_t, struct wl_proxy *, wl_fixed_t, wl_fixed_t);
typedef void (*pointer_motion_fn)(void *, struct wl_proxy *, uint32_t, wl_fixed_t, wl_fixed_t);

static void *const *orig_toplevel, *const *orig_pointer;
static void *toplevel_impl[8], *pointer_impl[16];

static void *nudge_thread(void *arg) {
    struct wl_proxy *t = arg;
    usleep(1500000);
    REAL(struct wl_proxy *, wl_proxy_marshal_array_flags, struct wl_proxy *, uint32_t, const struct wl_interface *, uint32_t, uint32_t, union wl_argument *);
    union wl_argument a[1] = {{.o = NULL}};
    dbg("nudge: set_fullscreen again");
    real_wl_proxy_marshal_array_flags(t, 11, NULL, proxy_version(t), 0, a);
    if (touch_display) wl_display_flush(touch_display);
    return NULL;
}

static void scaled_configure(void *data, struct wl_proxy *t, int32_t w, int32_t h, void *states) {
    int s = out_scale();
    dbg("toplevel configure %dx%d -> %dx%d", w, h, w * s, h * s);
    if (w > 0 && h > 0) { /* publish the launcher window's physical size for mango-fit */
        out_w = w * s; out_h = h * s; /* read by the bottom-edge swipe in touch.c */
        const char *f = getenv("OMAGBM_SIZE_FILE");
        if (f) { char tmp[512]; snprintf(tmp, sizeof tmp, "%s.tmp", f); FILE *o = fopen(tmp, "w");
                 if (o) { fprintf(o, "%d %d\n", w * s, h * s); fclose(o); rename(tmp, f); } }
    }
    static int nudged;
    if (!nudged && w > 0 && h > 0 && !getenv("OMAGBM_NUDGE_OFF")) { /* wlroots' wayland backend ignores the first configure for resizing; a second one
                                                                      * (same size) makes the output follow the window: ask for fullscreen again */
        nudged = 1;
        pthread_t th; pthread_create(&th, NULL, nudge_thread, t); pthread_detach(th);
    }
    ((toplevel_configure_fn)orig_toplevel[0])(data, t, w * s, h * s, states);
}

static void scaled_enter(void *data, struct wl_proxy *p, uint32_t serial, struct wl_proxy *surf, wl_fixed_t x, wl_fixed_t y) {
    ((pointer_enter_fn)orig_pointer[0])(data, p, serial, surf, x * out_scale(), y * out_scale());
}

static void scaled_motion(void *data, struct wl_proxy *p, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    ((pointer_motion_fn)orig_pointer[2])(data, p, time, x * out_scale(), y * out_scale());
}

/* ---------- dmabuf format swap (launcher allocator) ----------
 * Our buffers are RGBA byte order, so the app's XRGB/ARGB go to the remote as XBGR/ABGR (rgba_of). The remote
 * advertises only XBGR/ABGR, so an app asking for XRGB (wlroots' wayland backend) fails its output test. Showing the
 * app the swapped names (XBGR<->XRGB, ABGR<->ARGB) in the remote's format set makes it pick names that rgba_of maps
 * back to the remote's real formats. Applies to zwp_linux_dmabuf_v1 (format/modifier) and the v4 feedback table.
 * Only when the launcher allocator is in use. OMAGBM_FMTSWAP=0 disables. */
#define FB_SLOTS 7       /* zwp_linux_dmabuf_feedback_v1 events: done, format_table, main_device, tranche_done,
                            tranche_target_device, tranche_formats, tranche_flags (in protocol order) */
#define DMABUF_SLOTS 2   /* zwp_linux_dmabuf_v1 events: format, modifier */

static uint32_t fmt_swap(uint32_t f) {
    return f == FMT_XBGR ? FMT_XRGB : f == FMT_XRGB ? FMT_XBGR : f == FMT_ABGR ? FMT_ARGB : f == FMT_ARGB ? FMT_ABGR : f;
}

static int fmtswap_on(void) {
    static int env_off = -1;
    if (env_off < 0) {
        const char *e = getenv("OMAGBM_FMTSWAP");
        env_off = e && !strcmp(e, "0");
    }
    return !env_off && oma_init() > 0;
}

typedef void (*fb_format_table_fn)(void *, struct wl_proxy *, int32_t, uint32_t);
typedef void (*dmabuf_format_fn)(void *, struct wl_proxy *, uint32_t);
typedef void (*dmabuf_modifier_fn)(void *, struct wl_proxy *, uint32_t, uint32_t, uint32_t);

static void *const *orig_fb, *const *orig_dmabuf;
static void *fb_impl[FB_SLOTS], *dmabuf_impl[DMABUF_SLOTS];

/* format table: array of {u32 format, u32 pad, u64 modifier}; copy it into a new memfd with the fourccs swapped */
static void swapped_format_table(void *data, struct wl_proxy *fb, int32_t fd, uint32_t size) {
    void *src = MAP_FAILED, *dst = MAP_FAILED;
    int out = -1;
    if (fd >= 0 && size >= 16 && size % 16 == 0) {
        src = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
        out = memfd_create("omagbm-fmts", MFD_CLOEXEC);
        if (src != MAP_FAILED && out >= 0 && ftruncate(out, size) == 0)
            dst = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, out, 0);
    }
    if (dst != MAP_FAILED) {
        memcpy(dst, src, size);
        int n = 0;
        for (uint32_t off = 0; off < size; off += 16) {
            uint32_t *f = (uint32_t *)((char *)dst + off);
            uint32_t before = *f;
            dbg("fmtswap: entry fmt 0x%x mod 0x%llx", before, (unsigned long long)*(uint64_t *)((char *)dst + off + 8));
            *f = fmt_swap(before);
            if (*f != before) n++;
        }
        munmap(dst, size);
        munmap(src, size);
        close(fd); /* the event handed us the fd; the copy goes on to the app */
        dbg("fmtswap: format table %u entries, %d swapped", size / 16, n);
        ((fb_format_table_fn)orig_fb[1])(data, fb, out, size);
        return;
    }
    if (src != MAP_FAILED) munmap(src, size);
    if (out >= 0) close(out);
    dbg("fmtswap: format table passed through unchanged");
    ((fb_format_table_fn)orig_fb[1])(data, fb, fd, size);
}

static void swapped_dmabuf_format(void *data, struct wl_proxy *d, uint32_t f) {
    ((dmabuf_format_fn)orig_dmabuf[0])(data, d, fmt_swap(f));
}

static void swapped_dmabuf_modifier(void *data, struct wl_proxy *d, uint32_t f, uint32_t hi, uint32_t lo) {
    ((dmabuf_modifier_fn)orig_dmabuf[1])(data, d, fmt_swap(f), hi, lo);
}

static void (**fmt_wrap_listener(struct wl_proxy *proxy, void (**impl)(void)))(void) {
    const char *cls = proxy_class(proxy);
    int fb = !strcmp(cls, "zwp_linux_dmabuf_feedback_v1");
    if (!fb && strcmp(cls, "zwp_linux_dmabuf_v1")) return impl;
    if (!fmtswap_on()) return impl;
    pthread_mutex_lock(&lock);
    if (fb) {
        if (!orig_fb) {
            orig_fb = (void *const *)impl;
            memcpy(fb_impl, impl, sizeof fb_impl);
            fb_impl[1] = (void *)swapped_format_table;
            dbg("fmtswap: dmabuf feedback listener wrapped");
        }
        int same = orig_fb == (void *const *)impl;
        pthread_mutex_unlock(&lock);
        return same ? (void (**)(void))fb_impl : impl;
    }
    if (!orig_dmabuf) {
        orig_dmabuf = (void *const *)impl;
        memcpy(dmabuf_impl, impl, sizeof dmabuf_impl);
        dmabuf_impl[0] = (void *)swapped_dmabuf_format;
        dmabuf_impl[1] = (void *)swapped_dmabuf_modifier;
        dbg("fmtswap: zwp_linux_dmabuf_v1 listener wrapped");
    }
    int same = orig_dmabuf == (void *const *)impl;
    pthread_mutex_unlock(&lock);
    return same ? (void (**)(void))dmabuf_impl : impl;
}

/* ---------- zwp_linux_buffer_params create -> create_immed (launcher) ----------
 * The launcher answers zwp_linux_buffer_params_v1.create with failed(), but create_immed works. For a params object
 * that carries one of our buffers, create (opcode 2) is sent as create_immed (opcode 3) and the app's created() handler
 * is then called here with the new wl_buffer, using the listener the app registered on that params object.
 * OMAGBM_CREATE_IMMED=0 disables this. */
#define PARAMS_SLOTS 32
extern const struct wl_interface wl_buffer_interface;
typedef void (*params_created_fn)(void *, struct wl_proxy *, struct wl_proxy *);
typedef void (*params_failed_fn)(void *, struct wl_proxy *);
static struct { struct wl_proxy *p; void (**impl)(void); void *data; } params_lst[PARAMS_SLOTS];

static void params_listener_store(struct wl_proxy *p, void (**impl)(void), void *data) {
    pthread_mutex_lock(&lock);
    int slot = -1;
    for (int i = 0; i < PARAMS_SLOTS; i++) {
        if (params_lst[i].p == p) { slot = i; break; }
        if (!params_lst[i].p && slot < 0) slot = i;
    }
    if (slot >= 0) {
        params_lst[slot].p = p;
        params_lst[slot].impl = impl;
        params_lst[slot].data = data;
    } else {
        dbg("params listener table full, not tracking %p", (void *)p);
    }
    pthread_mutex_unlock(&lock);
}

static int params_listener_get(struct wl_proxy *p, void (***impl)(void), void **data) {
    int hit = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < PARAMS_SLOTS; i++)
        if (params_lst[i].p == p) {
            *impl = params_lst[i].impl;
            *data = params_lst[i].data;
            hit = 1;
            break;
        }
    pthread_mutex_unlock(&lock);
    return hit;
}

static void params_listener_forget(struct wl_proxy *p) {
    pthread_mutex_lock(&lock);
    for (int i = 0; i < PARAMS_SLOTS; i++)
        if (params_lst[i].p == p) { params_lst[i].p = NULL; params_lst[i].impl = NULL; params_lst[i].data = NULL; }
    pthread_mutex_unlock(&lock);
}

static int create_immed_on(void) {
    static int off = -1;
    if (off < 0) {
        const char *e = getenv("OMAGBM_CREATE_IMMED");
        off = e && !strcmp(e, "0");
    }
    return !off;
}

EXPORT int wl_proxy_add_listener(struct wl_proxy *proxy, void (**impl)(void), void *data) {
    REAL(int, wl_proxy_add_listener, struct wl_proxy *, void (**)(void), void *);
    if (impl && !strcmp(proxy_class(proxy), "zwp_linux_buffer_params_v1")) params_listener_store(proxy, impl, data);
    if (impl && !strcmp(proxy_class(proxy), "wl_touch")) impl = touch_wrap_listener(proxy, impl, data);
    if (impl && !strcmp(proxy_class(proxy), "wl_pointer")) touch_note_pointer(proxy, impl, data); /* before the scaling wrap */
    if (impl) impl = fmt_wrap_listener(proxy, impl);
    if (out_scale() > 1 && impl) {
        const char *cls = proxy_class(proxy);
        if (!strcmp(cls, "xdg_toplevel")) {
            pthread_mutex_lock(&lock);
            if (!orig_toplevel) {
                orig_toplevel = (void *const *)impl;
                memcpy(toplevel_impl, impl, sizeof toplevel_impl);
                toplevel_impl[0] = (void *)scaled_configure;
            }
            int same = orig_toplevel == (void *const *)impl;
            pthread_mutex_unlock(&lock);
            if (same) impl = (void (**)(void))toplevel_impl;
        } else if (!strcmp(cls, "wl_pointer")) {
            pthread_mutex_lock(&lock);
            if (!orig_pointer) {
                orig_pointer = (void *const *)impl;
                memcpy(pointer_impl, impl, sizeof pointer_impl);
                pointer_impl[0] = (void *)scaled_enter;
                pointer_impl[2] = (void *)scaled_motion;
            }
            int same = orig_pointer == (void *const *)impl;
            pthread_mutex_unlock(&lock);
            if (same) impl = (void (**)(void))pointer_impl;
        }
    }
    return real_wl_proxy_add_listener(proxy, impl, data);
}

EXPORT struct wl_proxy *wl_proxy_marshal_array_flags(struct wl_proxy *proxy, uint32_t opcode, const struct wl_interface *iface,
                                                     uint32_t version, uint32_t flags, union wl_argument *args) {
    REAL(struct wl_proxy *, wl_proxy_marshal_array_flags, struct wl_proxy *, uint32_t, const struct wl_interface *, uint32_t,
         uint32_t, union wl_argument *);
    const char *cls = proxy_class(proxy);
    touch_note_request(proxy, cls, opcode, args);
    if (!strcmp(cls, "zwp_linux_buffer_params_v1")) {
        static struct wl_proxy *ours_params[16];
        if (opcode == 1) { /* add(fd, plane, offset, stride, mod_hi, mod_lo) */
            if (oma_is_ours(args[0].h)) {
                pthread_mutex_lock(&lock);
                for (int i = 0; i < 16; i++) if (!ours_params[i]) { ours_params[i] = proxy; break; }
                pthread_mutex_unlock(&lock);
            }
        } else if (opcode == 0) { /* destroy: drop the app's listener for this params object */
            params_listener_forget(proxy);
        } else if (opcode == 2 || opcode == 3) { /* create(w,h,format,flags) / create_immed(id,w,h,format,flags) */
            int mine = 0;
            pthread_mutex_lock(&lock);
            for (int i = 0; i < 16; i++) if (ours_params[i] == proxy) { ours_params[i] = NULL; mine = 1; }
            pthread_mutex_unlock(&lock);
            void (**lis_impl)(void) = NULL;
            void *lis_data = NULL;
            if (mine && opcode == 2 && create_immed_on() && params_listener_get(proxy, &lis_impl, &lis_data) && lis_impl &&
                lis_impl[0]) {
                /* create_immed(new_id NULL, w, h, rgba format, flags): returns the new wl_buffer; then the app's created() */
                union wl_argument a5[5] = {{.o = NULL}, args[0], args[1], {.u = rgba_of(args[2].u)}, args[3]};
                dbg("params create -> create_immed %dx%d fmt 0x%x -> 0x%x", args[0].i, args[1].i, args[2].u, rgba_of(args[2].u));
                struct wl_proxy *buf = real_wl_proxy_marshal_array_flags(proxy, 3, &wl_buffer_interface, version, 0, a5);
                if (buf) {
                    ((params_created_fn)lis_impl[0])(lis_data, proxy, buf);
                } else {
                    dbg("params create_immed returned no buffer, calling failed()");
                    if (lis_impl[1]) ((params_failed_fn)lis_impl[1])(lis_data, proxy);
                }
                return NULL;
            }
            if (mine) {
                union wl_argument a[5];
                int n = opcode == 2 ? 4 : 5, fi = opcode == 2 ? 2 : 3;
                memcpy(a, args, n * sizeof a[0]);
                dbg("wl_buffer format 0x%x -> 0x%x", a[fi].u, rgba_of(a[fi].u));
                a[fi].u = rgba_of(a[fi].u);
                return real_wl_proxy_marshal_array_flags(proxy, opcode, iface, version, flags, a);
            }
        }
    } else if (!strcmp(cls, "xdg_toplevel") && (opcode == 2 || opcode == 3)) { /* set_title / set_app_id */
        /* Hyprland's own window should fill the screen: ask for fullscreen once per toplevel (xdg_toplevel.set_fullscreen(NULL)).
         * A compositor that honors it hides its bars; one that doesn't just ignores it. OMAGBM_FULLSCREEN=0 disables. */
        static struct wl_proxy *fs_done;
        const char *e = getenv("OMAGBM_FULLSCREEN");
        struct wl_proxy *r = real_wl_proxy_marshal_array_flags(proxy, opcode, iface, version, flags, args);
        if (opcode == 3 && !getenv("OMAGBM_KEEP_ENV")) { /* compositor's own window is named: children must not inherit the shim or the app id or the debug log */
            unsetenv("LD_PRELOAD"); unsetenv("OMA_APP_ID"); unsetenv("WAYLAND_DEBUG");
        }
        if ((!e || strcmp(e, "0")) && fs_done != proxy && proxy_version(proxy) >= 1) {
            union wl_argument a[1] = {{.o = NULL}};
            fs_done = proxy;
            dbg("xdg_toplevel: requesting fullscreen");
            real_wl_proxy_marshal_array_flags(proxy, 11, NULL, proxy_version(proxy), 0, a);
        }
        return r;
    } else if (!strcmp(cls, "wl_surface")) {
        if (out_scale() > 1 && opcode == 6 && proxy_version(proxy) >= 3) {
            union wl_argument a[1] = {{.i = out_scale()}};
            real_wl_proxy_marshal_array_flags(proxy, 8, NULL, proxy_version(proxy), 0, a);
        }
    }
    return real_wl_proxy_marshal_array_flags(proxy, opcode, iface, version, flags, args);
}

/* debug: trace wlroots dmabuf format-set lookups (OMAGBM_DEBUG) */
EXPORT bool wlr_drm_format_set_has(const void *set, uint32_t format, uint64_t modifier) {
    REAL(bool, wlr_drm_format_set_has, const void *, uint32_t, uint64_t);
    bool r = real_wlr_drm_format_set_has(set, format, modifier);
    dbg("wlr_drm_format_set_has(set=%p fmt=0x%x mod=0x%llx) -> %d", set, format, (unsigned long long)modifier, r);
    return r;
}

/* The launcher has no wp_tearing_control, so wlroots' wayland output can't "disable" adaptive sync and fails the
 * whole output test when mango commits adaptive_sync=false. Drop the disable request (enabling still passes through). */
EXPORT void wlr_output_state_set_adaptive_sync_enabled(struct wlr_output_state *state, bool enabled) {
    REAL(void, wlr_output_state_set_adaptive_sync_enabled, struct wlr_output_state *, bool);
    if (!enabled) { dbg("dropping adaptive_sync=false"); return; }
    real_wlr_output_state_set_adaptive_sync_enabled(state, enabled);
}
