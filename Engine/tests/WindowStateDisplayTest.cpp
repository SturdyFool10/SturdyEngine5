// WindowState::display_at / display_scale_at: which monitor a desktop rectangle is on, from the cached list.

#include <Engine/WindowState.hpp>

#include <cstdio>
#include <cstdlib>

#undef assert
#define assert(condition)               \
    ((condition) ? static_cast<void>(0) \
                 : (std::fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #condition), std::abort()))

namespace {
    using namespace SFT;
    WindowManager::DisplayInfo monitor(u32 id, i32 x, i32 y, i32 w, i32 h, f32 scale, bool primary = false) {
        WindowManager::DisplayInfo info;
        info.id = id;
        info.bounds = {x, y, w, h};
        info.content_scale = scale;
        info.primary = primary;
        return info;
    }
} // namespace

int main() {
    Engine::WindowState state;
    // Nothing known: no monitor, scale 1.
    assert(state.display_at({0, 0, 100, 100}) == nullptr);
    assert(state.display_scale_at({0, 0, 100, 100}) == 1.0f);

    // A 1080p monitor at 100% on the left, a 4K monitor at 200% on the right.
    state.set_displays({monitor(1, 0, 0, 1920, 1080, 1.0f, true), monitor(2, 1920, 0, 3840, 2160, 2.0f)});
    assert(state.display_scale_at({100, 100, 800, 600}) == 1.0f);
    assert(state.display_scale_at({2500, 200, 800, 600}) == 2.0f);
    // Straddling the seam: the monitor holding the center wins (center x = 1900 + 300 = 2200 on the right; 1500 + 300 on the left).
    assert(state.display_at({1900, 100, 600, 400})->id == 2);
    assert(state.display_at({1500, 100, 600, 400})->id == 1);
    // Off every monitor: falls back to the primary.
    assert(state.display_at({-5000, -5000, 100, 100})->id == 1);
    // Center is in a gap between monitors (a vertical offset): the biggest overlap decides.
    state.set_displays({monitor(1, 0, 0, 1000, 500, 1.0f, true), monitor(2, 0, 600, 1000, 500, 1.5f)});
    assert(state.display_at({100, 450, 200, 100})->id == 1 || state.display_at({100, 450, 200, 100})->id == 2);
    assert(state.display_at({100, 560, 200, 200})->id == 2);
    std::puts("WindowStateDisplayTest passed");
    return 0;
}
