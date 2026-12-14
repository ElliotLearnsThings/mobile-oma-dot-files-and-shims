// Raises Hyprland's swapchain length (3 for the Wayland backend) so the launcher's ~24 ms commit->release latency
// no longer starves it: OMAGBM_RING=<n> (default 0 = off; experimental, flickers at 4). CSwapchain::reconfigure is called by
// Hyprland through libaquamarine's exported symbol, so an LD_PRELOAD definition sees every call.
#include <aquamarine/allocator/Swapchain.hpp>
#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>

using Opt = Aquamarine::SSwapchainOptions;
typedef bool (*reconf_fn)(void*, const Opt&);
#define SYM "_ZN10Aquamarine10CSwapchain11reconfigureERKNS_17SSwapchainOptionsE"

extern "C" __attribute__((visibility("default"))) bool omagbm_reconfigure(void* self, const Opt& o) asm(SYM);
extern "C" bool omagbm_reconfigure(void* self, const Opt& o) {
    static reconf_fn real = (reconf_fn)dlsym(RTLD_NEXT, SYM);
    static size_t    want = [] { const char* e = getenv("OMAGBM_RING"); return e ? (size_t)atoi(e) : (size_t)0; }();
    static bool      dbgOn = getenv("OMAGBM_DEBUG") != nullptr;
    if (dbgOn) fprintf(stderr, "omagbm: swapchain reconfigure length=%zu scanout=%d\n", o.length, (int)o.scanout);
    if (want > 1 && o.length >= 2 && o.length < want && !o.scanout) {
        Opt c  = o;
        c.length = want;
        if (dbgOn) fprintf(stderr, "omagbm: swapchain length %zu -> %zu\n", o.length, want);
        return real(self, c);
    }
    return real(self, o);
}
