#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <fcntl.h>
#include <gbm.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/sysmacros.h>
#include <xf86drm.h>

int main(void) {
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    printf("node fd %d, node type %d\n", fd, drmGetNodeTypeFromFd(fd));
    drmDevicePtr d;
    printf("drmGetDeviceFromDevId: %d\n", drmGetDeviceFromDevId(makedev(226, 128), 0, &d));
    printf("  render node %s\n", d->nodes[DRM_NODE_RENDER]);
    drmFreeDevice(&d);
    struct gbm_device *g = gbm_create_device(fd);
    if (!g) { puts("FAIL gbm_create_device"); return 1; }
    uint64_t lin = 0;
    struct gbm_bo *bo = gbm_bo_create_with_modifiers2(g, 640, 480, GBM_FORMAT_ARGB8888, &lin, 1, GBM_BO_USE_RENDERING);
    if (!bo) { puts("FAIL bo"); return 1; }
    int bfd = gbm_bo_get_fd_for_plane(bo, 0);
    uint32_t stride = gbm_bo_get_stride_for_plane(bo, 0), off = gbm_bo_get_offset(bo, 0);
    printf("bo fd %d stride %u offset %u modifier %llx\n", bfd, stride, off, (unsigned long long)gbm_bo_get_modifier(bo));
    uint32_t s; void *md;
    uint32_t *px = gbm_bo_map(bo, 0, 0, 640, 480, GBM_BO_TRANSFER_WRITE, &s, &md);
    for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++) ((uint32_t *)((char *)px + y * s))[x] = 0xff000000u | (x << 8) | y;

    PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = gpd(EGL_PLATFORM_GBM_KHR, g, NULL);
    EGLint maj, min;
    if (!eglInitialize(dpy, &maj, &min)) { puts("FAIL eglInitialize"); return 1; }
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx);
    printf("GL: %s\n", glGetString(GL_RENDERER));
    EGLAttrib ia[] = {EGL_WIDTH, 640, EGL_HEIGHT, 480, EGL_LINUX_DRM_FOURCC_EXT, GBM_FORMAT_ARGB8888,
                      EGL_DMA_BUF_PLANE0_FD_EXT, bfd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, off, EGL_DMA_BUF_PLANE0_PITCH_EXT, stride,
                      EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, 0, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0, EGL_NONE};
    EGLImage img = eglCreateImage(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, ia);
    if (img == EGL_NO_IMAGE) { printf("FAIL import 0x%x\n", eglGetError()); return 1; }
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC tgt = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    GLuint tex, fb; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex); tgt(GL_TEXTURE_2D, img);
    glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    printf("fbo status %x\n", glCheckFramebufferStatus(GL_FRAMEBUFFER));
    unsigned char rgba[4];
    glReadPixels(100, 50, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    printf("GPU read of CPU write at (100,50): r=%d g=%d b=%d (want r=0 g=100 b=50)\n", rgba[0], rgba[1], rgba[2]);
    glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glFinish();
    printf("CPU read of GPU clear: %08x (want ffff0000)\n", px[0]);
    return 0;
}
