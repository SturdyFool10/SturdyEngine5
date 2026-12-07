// ColorTransition / ToggleState skip the blend once a transition has finished. They must report exactly what they reported when every
// frame blended again: checked against the original update logic over random sequences of retargets, frame times and style changes.

#include <Renderer/UI/Button.hpp>
#include <Renderer/UI/Toggle.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

namespace {
    using namespace SFT;
    using namespace SFT::UI;

    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    bool same(const Color &a, const Color &b) { return a == b; }

    // The update as it was before the settled shortcut.
    struct ReferenceTransition {
        Color current{}, start{}, target{};
        f32 elapsed = 0.0f;
        bool initialized = false;
        void update(const Color &t, f32 dt, f32 seconds, ColorBlendSpace space, EasingFn easing) {
            if (!initialized) {
                current = start = target = t;
                elapsed = seconds;
                initialized = true;
                return;
            }
            if (!(t == target)) {
                start = current;
                target = t;
                elapsed = 0.0f;
            }
            elapsed += dt;
            const f32 progress = Detail::eased_progress(elapsed, seconds, easing);
            current = blend_color(start, target, static_cast<f64>(progress), space);
        }
    };

    struct ReferenceToggle {
        Color color{}, start_color{}, target_color{};
        f32 progress = 0.0f, start_progress = 0.0f, target_progress = 0.0f, elapsed = 0.0f;
        bool initialized = false;
        void update(bool checked, bool hovered, bool enabled, const ToggleStyle &style, f32 dt) {
            const Color &target = !enabled ? style.disabled : checked ? style.checked : hovered ? style.hovered : style.idle;
            const f32 tp = checked ? 1.0f : 0.0f;
            if (!initialized) {
                color = start_color = target_color = target;
                progress = start_progress = target_progress = tp;
                elapsed = style.transition_seconds;
                initialized = true;
                return;
            }
            if (!(target == target_color) || tp != target_progress) {
                start_color = color;
                start_progress = progress;
                target_color = target;
                target_progress = tp;
                elapsed = 0.0f;
            }
            elapsed += dt;
            const f32 p = Detail::eased_progress(elapsed, style.transition_seconds, style.easing);
            color = blend_color(start_color, target_color, static_cast<f64>(p), style.color_space);
            progress = std::lerp(start_progress, target_progress, p);
        }
    };
} // namespace

int main() {
    std::mt19937 rng{99};
    const auto pick = [&](u32 n) { return static_cast<u32>(rng() % n); };
    const Color palette[] = {Color{0.2, 0.21, 0.26, 1.0}, Color{0.35, 0.55, 0.85, 1.0}, Color{0.9, 0.2, 0.1, 1.0}, Color{0.2, 0.2, 0.2, 0.5}};
    const ColorBlendSpace spaces[] = {ColorBlendSpace::Oklab, ColorBlendSpace::Srgb};
    const EasingFn easings[] = {nullptr, Easing::cubic_in_out};
    const f32 durations[] = {0.0f, 0.1f, 0.25f, 0.5f};

    for (int run = 0; run < 300; ++run) {
        ColorTransition fast;
        ReferenceTransition reference;
        ToggleState fast_toggle;
        ReferenceToggle reference_toggle;
        ToggleStyle style{};
        bool checked = false, hovered = false, enabled = true;
        Color target = palette[0];
        ColorBlendSpace space = spaces[pick(2)];
        EasingFn easing = easings[pick(2)];
        f32 seconds = durations[pick(4)];
        for (int frame = 0; frame < 240; ++frame) {
            // Mostly idle (the case being optimised), with occasional retargets and style changes.
            if (pick(40) == 0) target = palette[pick(4)];
            if (pick(60) == 0) { checked = !checked; }
            if (pick(50) == 0) hovered = !hovered;
            if (pick(200) == 0) enabled = !enabled;
            if (pick(150) == 0) space = spaces[pick(2)];
            if (pick(150) == 0) easing = easings[pick(2)];
            if (pick(150) == 0) seconds = durations[pick(4)];
            const f32 dt = pick(10) == 0 ? 0.0f : (pick(4) == 0 ? 0.05f : 1.0f / 60.0f);
            fast.update(target, dt, seconds, space, easing);
            reference.update(target, dt, seconds, space, easing);
            check(same(fast.current(), reference.current), "ColorTransition matches the always-blend update");

            style.color_space = space;
            style.easing = easing;
            style.transition_seconds = seconds;
            fast_toggle.update(checked, hovered, enabled, style, dt);
            reference_toggle.update(checked, hovered, enabled, style, dt);
            check(same(fast_toggle.current_color(), reference_toggle.color), "ToggleState color matches the always-blend update");
            check(fast_toggle.progress() == reference_toggle.progress, "ToggleState progress matches the always-blend update");
            if (failures > 20) {
                break;
            }
        }
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("ColorTransitionTest passed");
    return 0;
}
