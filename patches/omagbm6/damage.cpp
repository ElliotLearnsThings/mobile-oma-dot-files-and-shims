// libomagbm, damage part: aquamarine's wayland backend sends damage_buffer(0, 0, INT32_MAX,
// INT32_MAX) on every output commit, so omalauncher copied the whole output each frame. Hyprland
// hands each frame's real damage to COutputState::addDamage just before the commit; keep it and
// let the marshal hook in omagbm.c send those rectangles instead (OMAGBM_DAMAGE=0 turns it off).
#include <dlfcn.h>
#include <hyprutils/math/Region.hpp>
#include <mutex>
#include <vector>

namespace {
std::mutex mtx;
std::vector<pixman_box32_t> pending;
bool have = false;
}

using AddDamage = void (*)(void*, const Hyprutils::Math::CRegion&);

extern "C" void omagbm_add_damage(void* self, const Hyprutils::Math::CRegion& region) __asm__(
    "_ZN10Aquamarine12COutputState9addDamageERKN9Hyprutils4Math7CRegionE");

extern "C" __attribute__((visibility("default"))) void omagbm_add_damage(void* self, const Hyprutils::Math::CRegion& region) {
    static AddDamage real = reinterpret_cast<AddDamage>(dlsym(RTLD_NEXT, "_ZN10Aquamarine12COutputState9addDamageERKN9Hyprutils4Math7CRegionE"));
    {
        std::lock_guard<std::mutex> g(mtx);
        for (const auto& b : region.getRects())
            pending.push_back(b);
        have = true;
    }
    if (real)
        real(self, region);
}

// Moves the damage recorded since the last call into out (x, y, w, h quadruples, at most max
// rectangles). Returns the count, or -1 when nothing was recorded (send full damage then).
extern "C" int omagbm_take_damage(int* out, int max) {
    std::lock_guard<std::mutex> g(mtx);
    if (!have)
        return -1;
    int n = 0;
    if ((int)pending.size() > max) {
        pixman_box32_t u = pending[0];
        for (const auto& b : pending) {
            u.x1 = std::min(u.x1, b.x1);
            u.y1 = std::min(u.y1, b.y1);
            u.x2 = std::max(u.x2, b.x2);
            u.y2 = std::max(u.y2, b.y2);
        }
        pending.assign(1, u);
    }
    for (const auto& b : pending) {
        out[n * 4]     = b.x1;
        out[n * 4 + 1] = b.y1;
        out[n * 4 + 2] = b.x2 - b.x1;
        out[n * 4 + 3] = b.y2 - b.y1;
        n++;
    }
    pending.clear();
    have = false;
    return n;
}
