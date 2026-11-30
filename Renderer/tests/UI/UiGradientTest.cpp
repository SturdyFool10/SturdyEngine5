// The gradient maker (UI/UiGradient.hpp): every shape's ramp position at known points, any number of stops, per-stop positions and
// per-transition color space / easing / midpoint, spread modes, point-based gradients (bilinear, barycentric, freeform, mesh), noise,
// the packed parameter / data layout and the builder's own validation. CPU only: `Gradient::evaluate` is the reference the shader follows.

#include <Renderer/UI/UiGradient.hpp>
#include <Renderer/UI/UiStroke.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <numbers>

using namespace SFT;
using UI::ColorInterpolation;
using UI::ColorSpace;
using UI::HueInterpolation;
using UI::Effects::Gradient;
using UI::Effects::GradientEasing;
using UI::Effects::GradientNode;
using UI::Effects::GradientNoise;
using UI::Effects::GradientNoiseKind;
using UI::Effects::GradientSpread;
using UI::Effects::GradientStop;
using UI::Effects::GradientTransition;

namespace {

    int failures = 0;

    void check(bool ok, const char *what, float a = 0.0f, float b = 0.0f, float c = 0.0f) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s (%.5f %.5f %.5f)\n", what, a, b, c);
            ++failures;
        }
    }

    bool near4(glm::vec4 v, glm::vec4 expected, float tolerance) {
        return std::abs(v.x - expected.x) <= tolerance && std::abs(v.y - expected.y) <= tolerance && std::abs(v.z - expected.z) <= tolerance &&
               std::abs(v.w - expected.w) <= tolerance;
    }

    constexpr glm::vec4 kRed{1.0f, 0.0f, 0.0f, 1.0f};
    constexpr glm::vec4 kGreen{0.0f, 1.0f, 0.0f, 1.0f};
    constexpr glm::vec4 kBlue{0.0f, 0.0f, 1.0f, 1.0f};
    constexpr glm::vec4 kYellow{1.0f, 1.0f, 0.0f, 1.0f};
    constexpr glm::vec4 kBlack{0.0f, 0.0f, 0.0f, 1.0f};
    constexpr glm::vec4 kWhite{1.0f, 1.0f, 1.0f, 1.0f};
    constexpr glm::vec2 kBox{100.0f, 100.0f};

    glm::vec4 lin(glm::vec4 srgb) { return UI::Effects::detail::linear_rgba(srgb, ColorSpace::Srgb); }

    glm::vec4 mix_lin(glm::vec4 a, glm::vec4 b, float t, ColorInterpolation how = {}) {
        return UI::mix(lin(a), lin(b), t, how, ColorSpace::SrgbLinear, ColorSpace::SrgbLinear);
    }

    void any_number_of_stops() {
        const std::array<glm::vec4, 5> colors{kRed, kYellow, kGreen, kBlue, kWhite};
        Gradient g = Gradient::linear(0.0f);
        g.evenly(colors);
        for (usize i = 0; i < colors.size(); ++i) {
            const float x = static_cast<float>(i) * 25.0f;
            const glm::vec4 got = g.evaluate({x, 50.0f}, kBox);
            check(near4(got, lin(colors[i]), 2.0e-3f), "five stops: each stop's own color at its position", got.x, got.y, got.z);
        }
        const glm::vec4 quarter = g.evaluate({12.5f, 50.0f}, kBox);
        check(near4(quarter, mix_lin(kRed, kYellow, 0.5f), 2.0e-3f), "five stops: halfway through the first stretch", quarter.x, quarter.y, quarter.z);

        Gradient many = Gradient::linear(0.0f);
        for (int i = 0; i < 200; ++i) {
            many.stop((i % 2) == 0 ? kBlack : kWhite, static_cast<float>(i) / 199.0f);
        }
        const glm::vec4 odd = many.evaluate({100.0f * 3.0f / 199.0f, 50.0f}, kBox);
        check(near4(odd, lin(kWhite), 5.0e-3f), "two hundred stops: the fourth stop is white", odd.x, odd.y, odd.z);
        check(!many.problem().has_value(), "two hundred stops are a valid gradient");
    }

    void stop_positions() {
        // Where a stop sits moves where its color is reached.
        Gradient g = Gradient::linear(0.0f);
        g.stop(kRed, 0.0f).stop(kBlue, 1.0f);
        check(near4(g.evaluate({50.0f, 50.0f}, kBox), mix_lin(kRed, kBlue, 0.5f), 2.0e-3f), "plain midpoint");
        g.move_stop(1, 0.5f);
        check(near4(g.evaluate({50.0f, 50.0f}, kBox), lin(kBlue), 2.0e-3f), "moving the last stop to 0.5 makes the middle blue");
        check(near4(g.evaluate({90.0f, 50.0f}, kBox), lin(kBlue), 2.0e-3f), "past the last stop the end color holds");

        // Stops given out of order are sorted.
        Gradient unordered = Gradient::linear(0.0f);
        unordered.stop(kBlue, 1.0f).stop(kRed, 0.0f);
        check(near4(unordered.evaluate({0.0f, 50.0f}, kBox), lin(kRed), 2.0e-3f), "out-of-order stops are sorted");

        // A hard stop: two stops at one position switch exactly there.
        Gradient hard = Gradient::linear(0.0f);
        hard.stop(kRed, 0.0f).stop(kRed, 0.5f).stop(kBlue, 0.5f).stop(kBlue, 1.0f);
        check(near4(hard.evaluate({49.0f, 50.0f}, kBox), lin(kRed), 2.0e-3f), "hard stop: left of it is red");
        check(near4(hard.evaluate({51.0f, 50.0f}, kBox), lin(kBlue), 2.0e-3f), "hard stop: right of it is blue");

        // Inserting a stop does not change how the gradient looks.
        Gradient inserted = Gradient::linear(0.0f);
        inserted.stop(kRed, 0.0f).stop(kBlue, 1.0f);
        const glm::vec4 before = inserted.evaluate({30.0f, 50.0f}, kBox);
        const glm::vec4 before2 = inserted.evaluate({80.0f, 50.0f}, kBox);
        inserted.insert_stop(0.4f);
        check(inserted.stop_list().size() == 3, "insert_stop adds a stop");
        check(near4(inserted.evaluate({30.0f, 50.0f}, kBox), before, 3.0e-3f), "insert_stop keeps the look (before the new stop)", before.x, before.y, before.z);
        check(near4(inserted.evaluate({80.0f, 50.0f}, kBox), before2, 3.0e-3f), "insert_stop keeps the look (after the new stop)", before2.x, before2.y, before2.z);
        inserted.remove_stop(1);
        check(inserted.stop_list().size() == 2, "remove_stop removes one");
    }

    void per_transition_control() {
        // Three stops; each of the two transitions in its own space.
        Gradient g = Gradient::linear(0.0f);
        g.stop(kRed, 0.0f).stop(kGreen, 0.5f).stop(kBlue, 1.0f);
        g.transition(0, GradientTransition{.interpolation = ColorInterpolation{ColorSpace::Srgb}});
        g.transition(1, GradientTransition{.interpolation = ColorInterpolation{ColorSpace::Oklch, HueInterpolation::Longer}});
        const glm::vec4 first = g.evaluate({25.0f, 50.0f}, kBox);
        check(near4(first, mix_lin(kRed, kGreen, 0.5f, ColorInterpolation{ColorSpace::Srgb}), 2.0e-3f),
              "first transition mixes in sRGB", first.x, first.y, first.z);
        const glm::vec4 second = g.evaluate({75.0f, 50.0f}, kBox);
        check(near4(second, mix_lin(kGreen, kBlue, 0.5f, ColorInterpolation{ColorSpace::Oklch, HueInterpolation::Longer}), 2.0e-3f),
              "second transition mixes in oklch the long way", second.x, second.y, second.z);
        const glm::vec4 oklab_default = mix_lin(kRed, kGreen, 0.5f);
        check(!near4(first, oklab_default, 5.0e-3f), "the per-transition space really differs from the default", first.x, first.y, first.z);

        // The old per-stop `toward_next` still works, and `transition.interpolation` wins over it.
        Gradient legacy = Gradient::linear(0.0f);
        legacy.stop(GradientStop{kRed, 0.0f, ColorSpace::Srgb, ColorInterpolation{ColorSpace::Srgb}}).stop(kBlue, 1.0f);
        check(near4(legacy.evaluate({50.0f, 50.0f}, kBox), mix_lin(kRed, kBlue, 0.5f, ColorInterpolation{ColorSpace::Srgb}), 2.0e-3f),
              "toward_next still sets a transition's space");

        // Easing shapes the progress of one transition: smoothstep at a quarter is 0.15625.
        Gradient eased = Gradient::linear(0.0f);
        eased.interpolation(ColorInterpolation{ColorSpace::Srgb}).stop(kBlack, 0.0f).stop(kWhite, 1.0f).easing(GradientEasing::Smoothstep);
        const glm::vec4 quarter = eased.evaluate({25.0f, 50.0f}, kBox);
        check(near4(quarter, mix_lin(kBlack, kWhite, 0.15625f, ColorInterpolation{ColorSpace::Srgb}), 2.0e-3f), "smoothstep easing at a quarter",
              quarter.x, quarter.y, quarter.z);
        eased.easing(GradientEasing::Step);
        check(near4(eased.evaluate({40.0f, 50.0f}, kBox), lin(kBlack), 2.0e-3f), "step easing holds the first color before the middle");
        check(near4(eased.evaluate({60.0f, 50.0f}, kBox), lin(kWhite), 2.0e-3f), "step easing holds the second color after the middle");
        eased.easing(GradientEasing::CubicBezier);
        const float bezier_end = UI::Effects::detail::gradient_ease(1.0f, GradientEasing::CubicBezier, {0.25f, 0.1f, 0.25f, 1.0f});
        const float bezier_start = UI::Effects::detail::gradient_ease(0.0f, GradientEasing::CubicBezier, {0.25f, 0.1f, 0.25f, 1.0f});
        check(std::abs(bezier_end - 1.0f) < 1.0e-3f && std::abs(bezier_start) < 1.0e-3f, "cubic-bezier easing pins its ends", bezier_start, bezier_end);
        const float linear_bezier = UI::Effects::detail::gradient_ease(0.3f, GradientEasing::CubicBezier, {1.0f / 3.0f, 1.0f / 3.0f, 2.0f / 3.0f, 2.0f / 3.0f});
        check(std::abs(linear_bezier - 0.3f) < 2.0e-3f, "a straight cubic-bezier is the identity", linear_bezier);
        for (const GradientEasing e : {GradientEasing::Smoothstep, GradientEasing::Sine, GradientEasing::Cubic, GradientEasing::CubicIn,
                                       GradientEasing::CubicOut}) {
            check(std::abs(UI::Effects::detail::gradient_ease(0.0f, e, {})) < 1.0e-5f && std::abs(UI::Effects::detail::gradient_ease(1.0f, e, {}) - 1.0f) < 1.0e-5f,
                  "easing pins its ends");
        }

        // A midpoint hint: the halfway color sits at a quarter of the stretch.
        Gradient hinted = Gradient::linear(0.0f);
        hinted.interpolation(ColorInterpolation{ColorSpace::Srgb}).stop(kBlack, 0.0f).stop(kWhite, 1.0f).midpoint(0, 0.25f);
        const glm::vec4 at_hint = hinted.evaluate({25.0f, 50.0f}, kBox);
        check(near4(at_hint, mix_lin(kBlack, kWhite, 0.5f, ColorInterpolation{ColorSpace::Srgb}), 3.0e-3f), "the midpoint hint puts the halfway color there",
              at_hint.x, at_hint.y, at_hint.z);
    }

    void spread_modes() {
        Gradient base = Gradient::linear_between({0.0f, 0.5f}, {0.5f, 0.5f});
        base.interpolation(ColorInterpolation{ColorSpace::Srgb}).stop(kBlack, 0.0f).stop(kWhite, 1.0f);
        const glm::vec4 pad = base.evaluate({75.0f, 50.0f}, kBox);
        check(near4(pad, lin(kWhite), 2.0e-3f), "pad holds the end color", pad.x, pad.y, pad.z);

        Gradient repeat = base;
        repeat.spread(GradientSpread::Repeat);
        const glm::vec4 r = repeat.evaluate({62.5f, 50.0f}, kBox); // t = 1.25 -> 0.25
        check(near4(r, mix_lin(kBlack, kWhite, 0.25f, ColorInterpolation{ColorSpace::Srgb}), 2.0e-3f), "repeat starts over", r.x, r.y, r.z);

        Gradient reflect = base;
        reflect.spread(GradientSpread::Reflect);
        const glm::vec4 f = reflect.evaluate({62.5f, 50.0f}, kBox); // t = 1.25 -> 0.75
        check(near4(f, mix_lin(kBlack, kWhite, 0.75f, ColorInterpolation{ColorSpace::Srgb}), 2.0e-3f), "reflect runs back", f.x, f.y, f.z);
        const glm::vec4 f2 = reflect.evaluate({112.5f, 50.0f}, kBox); // t = 2.25 -> 0.25
        check(near4(f2, mix_lin(kBlack, kWhite, 0.25f, ColorInterpolation{ColorSpace::Srgb}), 2.0e-3f), "reflect runs forward again", f2.x, f2.y, f2.z);
    }

    // A black-to-white ramp in sRGB: the lightness at a point reads the ramp position directly.
    Gradient ramp(Gradient g) {
        g.interpolation(ColorInterpolation{ColorSpace::Srgb}).stop(kBlack, 0.0f).stop(kWhite, 1.0f);
        return g;
    }

    float position_of(const Gradient &g, glm::vec2 pixel, glm::vec2 size = kBox) {
        // Linear-light value v of a black-to-white sRGB-space mix is the mix weight itself (the stops are 0 and 1 and the mix is in sRGB
        // *before* the conversion back), so convert the result to sRGB.
        const glm::vec4 c = g.evaluate(pixel, size);
        return UI::convert(glm::vec3{c.x, c.y, c.z}, ColorSpace::SrgbLinear, ColorSpace::Srgb).x;
    }

    void geometric_shapes() {
        check(std::abs(position_of(ramp(Gradient::linear(0.0f)), {25.0f, 10.0f}) - 0.25f) < 3.0e-3f, "linear: a quarter across");
        check(std::abs(position_of(ramp(Gradient::linear(std::numbers::pi_v<float> / 2.0f)), {10.0f, 75.0f}) - 0.75f) < 3.0e-3f,
              "linear at pi/2 runs top to bottom");
        check(std::abs(position_of(ramp(Gradient::linear_between({0.2f, 0.5f}, {0.6f, 0.5f})), {40.0f, 50.0f}) - 0.5f) < 3.0e-3f,
              "two-point linear: the middle of the segment");

        check(position_of(ramp(Gradient::linear_reflected(0.0f)), {50.0f, 50.0f}) < 3.0e-3f, "reflected: the center line is the first stop");
        check(std::abs(position_of(ramp(Gradient::linear_reflected(0.0f)), {10.0f, 50.0f}) - position_of(ramp(Gradient::linear_reflected(0.0f)), {90.0f, 50.0f})) < 3.0e-3f,
              "reflected: both sides match");
        check(std::abs(position_of(ramp(Gradient::linear_reflected(0.0f)), {0.0f, 50.0f}) - 1.0f) < 3.0e-3f, "reflected: the edge is the last stop");

        check(position_of(ramp(Gradient::radial({0.5f, 0.5f}, 0.5f)), {50.0f, 50.0f}) < 3.0e-3f, "radial: center is the first stop");
        check(std::abs(position_of(ramp(Gradient::radial({0.5f, 0.5f}, 0.5f)), {50.0f, 25.0f}) - 0.5f) < 3.0e-3f, "radial: half the radius");
        check(std::abs(position_of(ramp(Gradient::radial({0.5f, 0.5f}, 0.5f)), {100.0f, 50.0f}) - 1.0f) < 3.0e-3f, "radial: the radius is the last stop");

        const glm::vec2 wide{200.0f, 100.0f};
        const Gradient ellipse = ramp(Gradient::elliptical({0.5f, 0.5f}, {0.5f, 0.5f}));
        check(std::abs(position_of(ellipse, {200.0f, 50.0f}, wide) - 1.0f) < 3.0e-3f, "elliptical: the x radius follows the width");
        check(std::abs(position_of(ellipse, {100.0f, 100.0f}, wide) - 1.0f) < 3.0e-3f, "elliptical: the y radius follows the height");
        const Gradient turned = ramp(Gradient::elliptical({0.5f, 0.5f}, {0.5f, 0.25f}, std::numbers::pi_v<float> / 2.0f));
        check(position_of(turned, {50.0f, 50.0f}) < 3.0e-3f, "elliptical rotated: center");

        const Gradient diamond = ramp(Gradient::diamond({0.5f, 0.5f}, {0.5f, 0.5f}));
        check(std::abs(position_of(diamond, {75.0f, 50.0f}) - 0.5f) < 3.0e-3f, "diamond: on an axis it is the L2 distance");
        check(std::abs(position_of(diamond, {75.0f, 75.0f}) - 1.0f) < 3.0e-3f, "diamond: the diagonal reaches the last stop sooner than a circle");
        const Gradient square = ramp(Gradient::square({0.5f, 0.5f}, {0.5f, 0.5f}));
        check(std::abs(position_of(square, {75.0f, 75.0f}) - 0.5f) < 3.0e-3f, "square: a corner is as far as an edge");
        check(std::abs(position_of(square, {100.0f, 20.0f}) - 1.0f) < 3.0e-3f, "square: the box edge is the last stop");

        const Gradient conic = ramp(Gradient::conic({0.5f, 0.5f}, 0.0f));
        check(std::abs(position_of(conic, {50.0f, 75.0f}) - 0.25f) < 3.0e-3f, "conic: straight down is a quarter turn clockwise");
        check(std::abs(position_of(conic, {25.0f, 50.0f}) - 0.5f) < 3.0e-3f, "conic: to the left is half a turn");

        const Gradient ccw = ramp(Gradient::spiral({0.5f, 0.5f}, 0.5f, false));
        check(std::abs(position_of(ccw, {75.0f, 50.0f}) - 0.5f) < 3.0e-3f, "spiral: on the start ray the radial distance is the position");
        const float turn_quarter = position_of(ccw, {50.0f, 75.0f});
        check(std::abs(turn_quarter - 0.75f) < 3.0e-3f, "spiral ccw: a quarter turn adds a quarter", turn_quarter);
        const Gradient cw = ramp(Gradient::spiral({0.5f, 0.5f}, 0.5f, true));
        const float cw_quarter = position_of(cw, {50.0f, 75.0f});
        check(std::abs(cw_quarter - 0.25f) < 3.0e-3f, "spiral cw: a quarter turn subtracts a quarter", cw_quarter);

        const Gradient shaped = ramp(Gradient::shaped(20.0f));
        check(position_of(shaped, {0.0f, 0.0f}, kBox) < 3.0e-3f, "shaped: at the edge the distance is 0 (given as 0)");
    }

    void shaped_distance() {
        const Gradient g = ramp(Gradient::shaped(20.0f));
        const glm::vec4 edge = g.evaluate({5.0f, 5.0f}, kBox, 0.0f);
        const glm::vec4 half = g.evaluate({5.0f, 5.0f}, kBox, 10.0f);
        const glm::vec4 far = g.evaluate({5.0f, 5.0f}, kBox, 40.0f);
        check(near4(edge, lin(kBlack), 2.0e-3f), "shaped: at the edge the first stop");
        check(std::abs(UI::convert(glm::vec3{half}, ColorSpace::SrgbLinear, ColorSpace::Srgb).x - 0.5f) < 3.0e-3f, "shaped: halfway in is half way");
        check(near4(far, lin(kWhite), 2.0e-3f), "shaped: past the reach the last stop holds");
        // The default reach is the inscribed radius: half the shorter side.
        const Gradient automatic = ramp(Gradient::shaped());
        const glm::vec4 inscribed = automatic.evaluate({0.0f, 0.0f}, {80.0f, 60.0f}, 30.0f);
        check(near4(inscribed, lin(kWhite), 2.0e-3f), "shaped: the automatic reach is half the shorter side", inscribed.x, inscribed.y, inscribed.z);

        // 1 seed pass + one flood pass per power of two below the size limit + one repair pass + the gradient itself.
        const auto effect = Gradient::shaped(0.0f, 1024).stop(kBlack, 0.0f).stop(kWhite, 1.0f).build();
        check(effect->passes.size() == 1 + 10 + 1 + 1, "shaped: seed, ten floods (512..1), repair, gradient", static_cast<float>(effect->passes.size()));
        check(effect->passes.back().inputs.size() == 2 && effect->passes.back().inputs[1].kind == UI::UiEffectInputKind::PassOutput,
              "shaped: the gradient pass reads the distance field");
    }

    void point_gradients() {
        const Gradient bilinear = Gradient::bilinear(GradientNode{kRed, {0, 0}}, GradientNode{kGreen, {1, 0}}, GradientNode{kBlue, {0, 1}},
                                                     GradientNode{kWhite, {1, 1}});
        check(near4(bilinear.evaluate({0.0f, 0.0f}, kBox), lin(kRed), 2.0e-3f), "bilinear: top left");
        check(near4(bilinear.evaluate({100.0f, 0.0f}, kBox), lin(kGreen), 2.0e-3f), "bilinear: top right");
        check(near4(bilinear.evaluate({0.0f, 100.0f}, kBox), lin(kBlue), 2.0e-3f), "bilinear: bottom left");
        check(near4(bilinear.evaluate({100.0f, 100.0f}, kBox), lin(kWhite), 2.0e-3f), "bilinear: bottom right");
        const glm::vec4 top_mid = bilinear.evaluate({50.0f, 0.0f}, kBox);
        check(near4(top_mid, mix_lin(kRed, kGreen, 0.5f), 2.0e-3f), "bilinear: the middle of the top edge", top_mid.x, top_mid.y, top_mid.z);

        const Gradient triangle = Gradient::barycentric(GradientNode{kRed, {0.1f, 0.1f}}, GradientNode{kGreen, {0.9f, 0.1f}},
                                                        GradientNode{kBlue, {0.5f, 0.9f}});
        check(near4(triangle.evaluate({10.0f, 10.0f}, kBox), lin(kRed), 2.0e-3f), "barycentric: first vertex");
        check(near4(triangle.evaluate({90.0f, 10.0f}, kBox), lin(kGreen), 2.0e-3f), "barycentric: second vertex");
        check(near4(triangle.evaluate({50.0f, 90.0f}, kBox), lin(kBlue), 2.0e-3f), "barycentric: third vertex");
        const glm::vec4 outside = triangle.evaluate({0.0f, 0.0f}, kBox);
        check(near4(outside, lin(kRed), 2.0e-3f), "barycentric: outside the triangle the nearest vertex's color", outside.x, outside.y, outside.z);

        const std::array<GradientNode, 3> cloud{GradientNode{kRed, {0.2f, 0.2f}}, GradientNode{kGreen, {0.8f, 0.3f}}, GradientNode{kBlue, {0.5f, 0.9f}}};
        const Gradient freeform = Gradient::freeform(cloud);
        check(near4(freeform.evaluate({20.0f, 20.0f}, kBox), lin(kRed), 1.0e-2f), "freeform: at a point its color");
        check(near4(freeform.evaluate({50.0f, 90.0f}, kBox), lin(kBlue), 1.0e-2f), "freeform: at another point its color");
        const glm::vec4 between = freeform.evaluate({50.0f, 25.0f}, kBox);
        check(between.x > 0.0f && between.y > 0.0f, "freeform: between two points both show", between.x, between.y, between.z);

        const std::array<glm::vec4, 6> colors{kRed, kGreen, kBlue, kYellow, kWhite, kBlack};
        const Gradient mesh = Gradient::mesh_grid(2, 3, colors);
        check(!mesh.problem().has_value(), "a regular mesh is valid");
        check(near4(mesh.evaluate({0.0f, 0.0f}, kBox), lin(kRed), 5.0e-3f), "mesh: first node");
        check(near4(mesh.evaluate({50.0f, 0.0f}, kBox), lin(kGreen), 5.0e-3f), "mesh: second node");
        check(near4(mesh.evaluate({100.0f, 100.0f}, kBox), lin(kBlack), 5.0e-3f), "mesh: last node");
        check(near4(mesh.evaluate({0.0f, 100.0f}, kBox), lin(kYellow), 5.0e-3f), "mesh: first node of the second row");
        const glm::vec4 quarter = mesh.evaluate({25.0f, 0.0f}, kBox);
        check(near4(quarter, mix_lin(kRed, kGreen, 0.5f), 8.0e-3f), "mesh: between two nodes along the first row", quarter.x, quarter.y, quarter.z);

        // A bent mesh still puts each node's color at the node.
        std::array<GradientNode, 4> bent{GradientNode{kRed, {0.0f, 0.0f}}, GradientNode{kGreen, {1.0f, 0.1f}}, GradientNode{kBlue, {0.1f, 1.0f}},
                                         GradientNode{kWhite, {0.9f, 0.9f}}};
        const Gradient warped = Gradient::mesh(2, 2, bent);
        check(near4(warped.evaluate({100.0f, 10.0f}, kBox), lin(kGreen), 1.5e-2f), "warped mesh: node position carries its color");
        check(near4(warped.evaluate({90.0f, 90.0f}, kBox), lin(kWhite), 1.5e-2f), "warped mesh: the last node carries its color");
    }

    void noise_and_alpha() {
        Gradient plain = ramp(Gradient::linear(0.0f));
        Gradient noisy = plain;
        noisy.noise(GradientNoise{.kind = GradientNoiseKind::Perlin, .scale = 5.0f, .amplitude = 0.2f, .octaves = 3, .seed = 7});
        float biggest = 0.0f;
        for (int i = 0; i < 40; ++i) {
            const glm::vec2 p{2.5f * static_cast<float>(i), 37.0f + static_cast<float>(i % 7)};
            biggest = std::max(biggest, std::abs(position_of(noisy, p) - position_of(plain, p)));
        }
        check(biggest > 0.01f, "noise moves the ramp position", biggest);
        check(biggest < 0.45f, "noise stays within its amplitude", biggest);
        const glm::vec4 again = noisy.evaluate({33.0f, 41.0f}, kBox);
        check(near4(again, noisy.evaluate({33.0f, 41.0f}, kBox), 0.0f), "noise is deterministic");

        for (const GradientNoiseKind kind : {GradientNoiseKind::Value, GradientNoiseKind::Perlin, GradientNoiseKind::Simplex}) {
            float lo = 10.0f;
            float hi = -10.0f;
            for (int i = 0; i < 200; ++i) {
                const float n = UI::Effects::detail::gradient_noise({0.37f * static_cast<float>(i), 0.91f * static_cast<float>(i % 13)}, kind, 2, 3);
                lo = std::min(lo, n);
                hi = std::max(hi, n);
            }
            check(lo >= -1.3f && hi <= 1.3f && hi - lo > 0.2f, "noise has a sane range and actually varies", lo, hi);
        }

        Gradient warp = ramp(Gradient::linear(0.0f));
        warp.noise(GradientNoise{.kind = GradientNoiseKind::Simplex, .scale = 3.0f, .amplitude = 0.15f, .octaves = 2, .seed = 1, .warp_coordinates = true});
        check(std::abs(position_of(warp, {50.0f, 50.0f}) - 0.5f) < 0.3f, "coordinate warping stays near the plain position");

        // Transparency ramp: only alpha changes.
        Gradient fade = Gradient::linear(0.0f);
        fade.alpha_only().stop(glm::vec4{1.0f, 1.0f, 1.0f, 1.0f}, 0.0f).stop(glm::vec4{1.0f, 1.0f, 1.0f, 0.0f}, 1.0f);
        const glm::vec4 half = fade.evaluate({50.0f, 50.0f}, kBox);
        check(std::abs(half.w - 0.5f) < 3.0e-3f, "alpha-only ramp: half transparent in the middle", half.w);
        const u32 flags = [&] {
            u32 f;
            const auto bytes = fade.pack_parameters();
            std::memcpy(&f, bytes.data() + 4, 4);
            return f;
        }();
        check((flags & UI::Effects::detail::kGradientFlagAlphaOnly) != 0, "alpha-only sets its flag", static_cast<float>(flags));
    }

    void stroke_gradients() {
        UI::StrokeGradient gradient;
        gradient.mode = UI::StrokeGradient::Mode::Along;
        gradient.interpolation = ColorInterpolation{ColorSpace::Srgb};
        gradient.stops = {UI::StrokeGradientStop{kBlue, 1.0f}, UI::StrokeGradientStop{kRed, 0.0f}, UI::StrokeGradientStop{kGreen, 0.5f}};
        check(near4(UI::sample_stroke_gradient(gradient, 0.0f), lin(kRed), 2.0e-3f), "stroke gradient: the unsorted first stop is red at 0");
        check(near4(UI::sample_stroke_gradient(gradient, 0.5f), lin(kGreen), 2.0e-3f), "stroke gradient: the middle stop");
        check(near4(UI::sample_stroke_gradient(gradient, 1.5f), lin(kBlue), 2.0e-3f), "stroke gradient: the end holds");
        check(near4(UI::sample_stroke_gradient(gradient, 0.25f), mix_lin(kRed, kGreen, 0.5f, ColorInterpolation{ColorSpace::Srgb}), 2.0e-3f),
              "stroke gradient: halfway through the first stretch");
        check(UI::sample_stroke_gradient(UI::StrokeGradient{}, 0.5f) == glm::vec4{0.0f}, "stroke gradient: no stops is transparent");
        check(UI::StrokeStyle{}.gradient.mode == UI::StrokeGradient::Mode::None, "a stroke has no gradient by default");
        check(sizeof(UI::UiStrokeInstance) == 112, "the stroke instance matches the shader's struct", static_cast<float>(sizeof(UI::UiStrokeInstance)));
    }

    void packing_and_validation() {
        Gradient g = Gradient::radial({0.5f, 0.5f}, 0.7f);
        g.stop(kRed, 0.0f).stop(kGreen, 0.3f).stop(kBlue, 1.0f).spread(GradientSpread::Reflect);
        const auto parameters = g.pack_parameters();
        check(parameters.size() == 80, "parameters are exactly 80 bytes", static_cast<float>(parameters.size()));
        u32 header[4];
        std::memcpy(header, parameters.data(), 16);
        check((header[0] & 0xFFu) == static_cast<u32>(UI::Effects::GradientShape::Radial), "the header carries the kind");
        check(((header[0] >> 8u) & 0xFFu) == static_cast<u32>(GradientSpread::Reflect), "the header carries the spread");
        check(header[2] == 3, "the header carries the stop count", static_cast<float>(header[2]));
        check(g.pack_storage().size() == 3 * 48, "three stops take 3 x 3 registers", static_cast<float>(g.pack_storage().size()));
        check(g.pack_storage().size() % 16 == 0, "the data is whole registers");

        const auto effect = g.build();
        check(effect->passes.size() == 1, "an ordinary gradient is one pass");
        check(effect->passes[0].storage.size() == 144 && effect->passes[0].parameters.size() == 80, "the pass carries the packed data");
        check(effect->passes[0].inputs.size() == 2, "the pass always reads two inputs");
        check(!UI::validate_effect(*effect).has_value(), "the built effect passes the effect validation");
        check(!UI::validate_effect(*Gradient::shaped(0.0f, 16384).stop(kBlack, 0.0f).stop(kWhite, 1.0f).build()).has_value(),
              "the largest shaped gradient still fits the pass limit");

        // The packed transition: space, hue and easing of stop 0.
        Gradient t = Gradient::linear(0.0f);
        t.stop(kRed, 0.0f).stop(kBlue, 1.0f);
        t.transition(0, GradientTransition{.interpolation = ColorInterpolation{ColorSpace::Oklch, HueInterpolation::Longer}, .easing = GradientEasing::Sine});
        const auto storage = t.pack_storage();
        float word;
        std::memcpy(&word, storage.data() + 16 + 4, 4);
        const u32 packed = std::bit_cast<u32>(word);
        check((packed & 0xFFu) == static_cast<u32>(ColorSpace::Oklch), "transition space is packed");
        check(((packed >> 8u) & 0xFFu) == static_cast<u32>(HueInterpolation::Longer), "transition hue method is packed");
        check(((packed >> 16u) & 0xFFu) == static_cast<u32>(GradientEasing::Sine), "transition easing is packed");

        check(Gradient::linear(0.0f).problem().has_value(), "no stops is a problem");
        check(!Gradient::linear(0.0f).stop(kRed, 0.0f).problem().has_value(), "one stop is fine");
        check(Gradient::mesh(2, 2, std::array<GradientNode, 3>{}).problem().has_value(), "a mesh with the wrong node count is a problem");
        check(Gradient::barycentric(GradientNode{}, GradientNode{}, GradientNode{}).problem() == std::nullopt, "a barycentric gradient with 3 vertices is fine");
        check(Gradient::freeform(std::span<const GradientNode>{}).problem().has_value(), "an empty freeform gradient is a problem");
        Gradient bad = Gradient::linear(0.0f);
        bad.stop(kRed, std::nanf("")).stop(kBlue, 1.0f);
        check(bad.problem().has_value(), "a NaN position is a problem");
        Gradient bad_mid = Gradient::linear(0.0f);
        bad_mid.stop(kRed, 0.0f).stop(kBlue, 1.0f).midpoint(0, 1.5f);
        check(bad_mid.problem().has_value(), "a midpoint outside 0..1 is a problem");

        // An empty gradient still builds (transparent), and the old three-function API keeps working with any number of stops.
        check(Gradient::linear(0.0f).build()->passes.size() == 1, "an empty gradient still builds");
        const std::array<GradientStop, 5> stops{GradientStop{kRed, 0.0f}, GradientStop{kYellow, 0.25f}, GradientStop{kGreen, 0.5f},
                                                GradientStop{kBlue, 0.75f}, GradientStop{kWhite, 1.0f}};
        check(UI::Effects::linear_gradient(0.0f, stops)->passes[0].storage.size() == 5 * 48, "linear_gradient takes any number of stops");
        check(UI::Effects::radial_gradient({0.5f, 0.5f}, 0.5f, stops)->passes[0].storage.size() == 5 * 48, "radial_gradient takes any number of stops");
        check(UI::Effects::conic_gradient({0.5f, 0.5f}, 0.0f, stops)->passes[0].storage.size() == 5 * 48, "conic_gradient takes any number of stops");

        // The rainbow runs the hue circle and is valid.
        Gradient rainbow = Gradient::linear(0.0f);
        rainbow.rainbow();
        check(rainbow.stop_list().size() == 7 && !rainbow.problem().has_value(), "rainbow is seven stops around the hue circle");
        const glm::vec4 start = rainbow.evaluate({0.0f, 50.0f}, kBox);
        const glm::vec4 end = rainbow.evaluate({100.0f, 50.0f}, kBox);
        check(near4(start, end, 1.0e-2f), "the rainbow's two ends are the same hue", start.x, start.y, start.z);
    }

} // namespace

int main() {
    any_number_of_stops();
    stop_positions();
    per_transition_control();
    spread_modes();
    geometric_shapes();
    shaped_distance();
    point_gradients();
    noise_and_alpha();
    stroke_gradients();
    packing_and_validation();
    if (failures != 0) {
        std::fprintf(stderr, "UiGradientTest: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("UiGradientTest: ok\n");
    return 0;
}
