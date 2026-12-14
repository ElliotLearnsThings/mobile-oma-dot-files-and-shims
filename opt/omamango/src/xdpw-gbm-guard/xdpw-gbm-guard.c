#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stddef.h>

/*
 * Guard xdg-desktop-portal-wlr 0.8.4 against NULL gbm_device dereference when
 * /dev/dri/renderD128 is inaccessible under Android proot: returning -1 makes
 * xdpw skip unsupported dmabuf formats and fall back cleanly to wl_shm capture.
 */

struct gbm_device;
struct gbm_bo;

int gbm_device_get_format_modifier_plane_count(struct gbm_device *gbm,
                                               uint32_t format,
                                               uint64_t modifier) {
    if (!gbm)
        return -1;
    int (*real_fn)(struct gbm_device *, uint32_t, uint64_t) =
        dlsym(RTLD_NEXT, "gbm_device_get_format_modifier_plane_count");
    return real_fn ? real_fn(gbm, format, modifier) : -1;
}

struct gbm_bo *gbm_bo_create(struct gbm_device *gbm, uint32_t width,
                             uint32_t height, uint32_t format, uint32_t flags) {
    if (!gbm)
        return NULL;
    struct gbm_bo *(*real_fn)(struct gbm_device *, uint32_t, uint32_t, uint32_t, uint32_t) =
        dlsym(RTLD_NEXT, "gbm_bo_create");
    return real_fn ? real_fn(gbm, width, height, format, flags) : NULL;
}

struct gbm_bo *gbm_bo_create_with_modifiers2(struct gbm_device *gbm,
                                             uint32_t width, uint32_t height,
                                             uint32_t format,
                                             const uint64_t *modifiers,
                                             const unsigned int count,
                                             uint32_t flags) {
    if (!gbm)
        return NULL;
    struct gbm_bo *(*real_fn)(struct gbm_device *, uint32_t, uint32_t, uint32_t,
                              const uint64_t *, const unsigned int, uint32_t) =
        dlsym(RTLD_NEXT, "gbm_bo_create_with_modifiers2");
    return real_fn ? real_fn(gbm, width, height, format, modifiers, count, flags) : NULL;
}
