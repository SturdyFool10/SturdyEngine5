/// UI::Effects::bloom builds the engine's bloom out of effect passes: a pyramid down, a reconstruction back up, and a composite over the element's own content.
/// This checks the shape of the pass graph (no GPU): the number of passes, that every pass only reads earlier ones, the sizes, the parameters, and that the
/// effect is one `validate_effect` accepts for any level count.

#include <Renderer/UI/UiEffectLibrary.hpp>

#include <cstring>
#include <iostream>

namespace {
    int failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++failures;
        }
    }

    glm::vec4 parameter_a(const SFT::UI::UiEffectPass &pass) {
        glm::vec4 a{};
        if (pass.parameters.size() >= sizeof(a)) {
            std::memcpy(&a, pass.parameters.data(), sizeof(a));
        }
        return a;
    }
} // namespace

int main() {
    using namespace SFT::UI;

    for (SFT::u32 levels = 1; levels <= Effects::kBloomMaxLevels; ++levels) {
        const auto effect = Effects::bloom(0.9f, 0.6f, levels);
        check(effect != nullptr, "an effect is made");
        if (!effect) {
            continue;
        }
        // Down: `levels` passes; up: `levels - 1`; then the composite.
        check(effect->passes.size() == 2u * levels, "two passes for each level, less one for the top, plus the composite");
        check(!validate_effect(*effect).has_value(), "the effect passes validation");
        check(effect->passes.size() <= kUiEffectMaxPasses, "within the pass limit");
        // The first pass reads the element, is half its size, and the last is the element's size.
        check(effect->passes.front().fragment_entry_point.cpp_string() == "prefilterMain", "the first pass is the prefilter");
        check(effect->passes.front().inputs.size() == 2 && effect->passes.front().inputs[0].kind == UiEffectInputKind::GroupContent, "it reads the content");
        check(effect->passes.front().output.scale == 0.5f, "level 0 is half size");
        check(effect->passes.back().fragment_entry_point.cpp_string() == "compositeMain" && effect->passes.back().output.scale == 1.0f, "the last pass is the composite at full size");
        check(effect->passes.back().inputs.size() == 2 && effect->passes.back().inputs[0].kind == UiEffectInputKind::GroupContent, "it reads the content and the bloom");
        // Levels halve all the way down, and the reconstruction comes back up through the same sizes.
        SFT::f32 smallest = 1.0f;
        for (const UiEffectPass &pass : effect->passes) {
            smallest = std::min(smallest, pass.output.scale);
        }
        check(smallest == std::ldexp(1.0f, -static_cast<int>(levels)), "the smallest level is 2^-levels");
        // The effect has room for its own halo.
        check(effect->outset.left == std::ldexp(1.0f, static_cast<int>(levels) + 2) && effect->bleed, "the outset is the reach of the halo, and it bleeds past the clip of what holds the element");
    }

    // Levels are clamped, and the parameters are what was asked for: no threshold unless one is given.
    check(Effects::bloom(1.0f, 0.5f, 0)->passes.size() == 2, "zero levels is one");
    check(Effects::bloom(1.0f, 0.5f, 99)->passes.size() == 2u * Effects::kBloomMaxLevels, "too many levels is the most");
    const glm::vec4 none = parameter_a(Effects::bloom()->passes.front());
    check(none.x == 0.0f && none.z == 0.7f && none.w == 0.8f, "the defaults: no threshold, scatter 0.7, intensity 0.8");
    const glm::vec4 given = parameter_a(Effects::bloom(2.0f, 3.0f, 4, 1.5f, 0.25f)->passes.front());
    check(given.x == 1.5f && given.y == 0.25f && given.z == 1.0f && given.w == 2.0f, "a threshold and knee are carried, and scatter is clamped to 1");
    // The halo alone is added as light, and the element is written only in the plain variant.
    const auto halo = Effects::bloom(1.0f, 0.5f, 3, 0.0f, 0.5f, true);
    check(halo->composite == UiEffectBlend::Additive && halo->bleed, "a halo alone is added as light and bleeds");
    const glm::vec4 halo_flag = [&] { glm::vec4 b{}; std::memcpy(&b, halo->passes.back().parameters.data() + sizeof(glm::vec4), sizeof(glm::vec4)); return b; }();
    check(halo_flag.x == 1.0f, "the composite is told to leave the element out");
    check(Effects::bloom()->composite == UiEffectBlend::Normal, "the plain bloom is laid over normally");
    return failures == 0 ? 0 : 1;
}
