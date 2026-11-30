#pragma once

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <Renderer/UI/UiColor.hpp>
#include <Renderer/UI/UiEffect.hpp>
#include <Renderer/UI/UiEffectLibrary.hpp>

// The gradient maker. `Gradient` describes any gradient the UI can paint and turns it into a `UiEffect` (`build()`); `evaluate()` is the
// CPU twin of Shaders/ui_effect_gradient.slang, for tests and for baking.
//
//     auto fill = Gradient::linear(std::numbers::pi_v<f32> / 4)
//                     .stop({1.0f, 0.2f, 0.2f, 1.0f}, 0.0f)
//                     .stop({1.0f, 0.9f, 0.2f, 1.0f}, 0.4f)
//                     .stop({0.2f, 0.4f, 1.0f, 1.0f}, 1.0f)
//                     .interpolation({ColorSpace::Oklch, HueInterpolation::Longer})
//                     .transition(1, {.interpolation = ColorInterpolation{ColorSpace::Srgb}, .easing = GradientEasing::Smoothstep})
//                     .build();
//
// Chain and `build()` in one expression, or copy the `Gradient` into a variable (the fluent calls return a reference to the object they
// were called on, which is a temporary until the end of the full expression).
//
// Kinds: the Paint.NET / CSS family (linear, reflected linear, radial, elliptical, conic, diamond, square, spiral), point-based gradients
// (bilinear four-corner, barycentric triangle, freeform point cloud, bicubic mesh) and the shape-aware `shaped` gradient (the distance in
// from the element's own edge). Any number of stops; each stop has its own position and each transition its own color space, hue method,
// easing and midpoint. Spread modes tile the ramp, noise breaks up banding or marbles it, `alpha_only` turns it into a fade.
// Stroke gradients (along / across a path) are a property of the stroke, not an effect group: see `StrokeGradient` in UI/UiStroke.hpp.
namespace SFT::UI::Effects {

    enum class GradientShape : u8 {
        Linear,
        LinearReflected,
        Radial,
        Elliptical,
        Conic,
        Diamond,
        Square,
        SpiralCw,
        SpiralCcw,
        Bilinear,
        Barycentric,
        Freeform,
        Mesh,
        Shaped,
    };

    /// What happens to the position past the ends of 0..1.
    enum class GradientSpread : u8 {
        Pad,     ///< the end colors hold
        Repeat,  ///< sawtooth: the ramp starts over
        Reflect, ///< triangle wave: the ramp runs back
    };

    enum class GradientNoiseKind : u8 { None, Value, Perlin, Simplex };

    struct GradientNoise {
        GradientNoiseKind kind = GradientNoiseKind::None;
        /// Features across the element's shorter side.
        f32 scale = 4.0f;
        /// How far the noise moves things: for `warp_coordinates` a fraction of the element's shorter side, otherwise ramp position.
        f32 amplitude = 0.1f;
        /// Layers of noise, each at twice the frequency and half the weight (1..15).
        u32 octaves = 1;
        u32 seed = 0;
        /// Distort the pixel positions (marble, clouds, wavy edges) instead of shifting the ramp position (breaks up banding).
        bool warp_coordinates = false;
    };

    /// One color of a point-based gradient: a corner, a triangle vertex, a freeform point or a mesh intersection.
    struct GradientNode {
        glm::vec4 color{1.0f};
        ColorSpace space = ColorSpace::Srgb;
        /// 0..1 across the element (ignored for the corners of a bilinear gradient).
        glm::vec2 position{0.5f};
        /// Mesh only: how the grid curves through this node, along its columns and along its rows. Unset: smooth, from the neighbors.
        std::optional<glm::vec2> tangent_u{};
        std::optional<glm::vec2> tangent_v{};

        GradientNode() = default;
        GradientNode(glm::vec4 node_color, glm::vec2 node_position, ColorSpace node_space = ColorSpace::Srgb)
            : color(node_color), space(node_space), position(node_position) {}
    };

    namespace detail {

        inline constexpr u32 kGradientFlagWarp = 1u << 6u;
        inline constexpr u32 kGradientFlagAlphaOnly = 1u << 7u;
        inline constexpr u32 kGradientFlagTwoPoint = 1u << 8u;

        [[nodiscard]] inline u32 pack_interpolation(const ColorInterpolation &method) noexcept {
            return static_cast<u32>(method.space) | (static_cast<u32>(method.hue) << 8u);
        }

        // ---- the CPU twin of Shaders/gradient_common.slang ------------------------------------------------------------

        [[nodiscard]] inline f32 gradient_bezier_sample(f32 s, f32 a, f32 b) noexcept {
            const f32 inv = 1.0f - s;
            return 3.0f * inv * inv * s * a + 3.0f * inv * s * s * b + s * s * s;
        }

        [[nodiscard]] inline f32 gradient_bezier_slope(f32 s, f32 a, f32 b) noexcept {
            const f32 inv = 1.0f - s;
            return 3.0f * inv * inv * a + 6.0f * inv * s * (b - a) + 3.0f * s * s * (1.0f - b);
        }

        [[nodiscard]] inline f32 gradient_cubic_bezier(f32 t, glm::vec4 p) noexcept {
            const f32 x = std::clamp(t, 0.0f, 1.0f);
            f32 s = x;
            for (int i = 0; i < 6; ++i) {
                const f32 err = gradient_bezier_sample(s, p.x, p.z) - x;
                const f32 slope = gradient_bezier_slope(s, p.x, p.z);
                if (std::abs(slope) < 1.0e-5f) {
                    break;
                }
                s = std::clamp(s - err / slope, 0.0f, 1.0f);
            }
            if (std::abs(gradient_bezier_sample(s, p.x, p.z) - x) > 1.0e-4f) {
                f32 lo = 0.0f;
                f32 hi = 1.0f;
                s = x;
                for (int i = 0; i < 24; ++i) {
                    (gradient_bezier_sample(s, p.x, p.z) < x ? lo : hi) = s;
                    s = 0.5f * (lo + hi);
                }
            }
            return gradient_bezier_sample(s, p.y, p.w);
        }

        [[nodiscard]] inline f32 gradient_ease(f32 t, GradientEasing easing, glm::vec4 bezier) noexcept {
            t = std::clamp(t, 0.0f, 1.0f);
            switch (easing) {
                case GradientEasing::Smoothstep: return t * t * (3.0f - 2.0f * t);
                case GradientEasing::Sine: return 0.5f - 0.5f * std::cos(3.14159265359f * t);
                case GradientEasing::Cubic: return t < 0.5f ? 4.0f * t * t * t : 1.0f - 4.0f * (1.0f - t) * (1.0f - t) * (1.0f - t);
                case GradientEasing::CubicBezier: return gradient_cubic_bezier(t, bezier);
                case GradientEasing::Step: return t < 0.5f ? 0.0f : 1.0f;
                case GradientEasing::CubicIn: return t * t * t;
                case GradientEasing::CubicOut: return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
                case GradientEasing::Linear: break;
            }
            return t;
        }

        [[nodiscard]] inline f32 gradient_midpoint(f32 t, f32 midpoint) noexcept {
            const f32 m = std::clamp(midpoint, 1.0e-3f, 1.0f - 1.0e-3f);
            if (std::abs(m - 0.5f) < 1.0e-4f) {
                return t;
            }
            return std::pow(std::clamp(t, 0.0f, 1.0f), std::log(0.5f) / std::log(m));
        }

        [[nodiscard]] inline f32 gradient_spread(f32 t, GradientSpread spread) noexcept {
            if (spread == GradientSpread::Repeat) {
                return t - std::floor(t);
            }
            if (spread == GradientSpread::Reflect) {
                const f32 wrapped = t - 2.0f * std::floor(t * 0.5f);
                return 1.0f - std::abs(wrapped - 1.0f);
            }
            return t;
        }

        [[nodiscard]] inline u32 gradient_hash(u32 x) noexcept {
            x ^= x >> 16u;
            x *= 0x7feb352du;
            x ^= x >> 15u;
            x *= 0x846ca68bu;
            x ^= x >> 16u;
            return x;
        }

        [[nodiscard]] inline f32 gradient_unit_hash(i32 cx, i32 cy, u32 seed) noexcept {
            const u32 h = gradient_hash(static_cast<u32>(cx) * 0x9e3779b1u ^ gradient_hash(static_cast<u32>(cy) * 0x85ebca6bu ^ seed));
            return static_cast<f32>(h & 0xFFFFFFu) / 16777215.0f;
        }

        [[nodiscard]] inline f32 gradient_fade(f32 t) noexcept { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

        [[nodiscard]] inline glm::vec2 gradient_vector(i32 cx, i32 cy, u32 seed) noexcept {
            const f32 angle = gradient_unit_hash(cx, cy, seed) * 6.28318530718f;
            return {std::cos(angle), std::sin(angle)};
        }

        [[nodiscard]] inline f32 gradient_value_noise(glm::vec2 p, u32 seed) noexcept {
            const i32 cx = static_cast<i32>(std::floor(p.x));
            const i32 cy = static_cast<i32>(std::floor(p.y));
            const f32 fx = p.x - static_cast<f32>(cx);
            const f32 fy = p.y - static_cast<f32>(cy);
            const f32 wx = gradient_fade(fx);
            const f32 wy = gradient_fade(fy);
            const f32 a = gradient_unit_hash(cx, cy, seed);
            const f32 b = gradient_unit_hash(cx + 1, cy, seed);
            const f32 c = gradient_unit_hash(cx, cy + 1, seed);
            const f32 d = gradient_unit_hash(cx + 1, cy + 1, seed);
            const f32 top = a + (b - a) * wx;
            const f32 bottom = c + (d - c) * wx;
            return (top + (bottom - top) * wy) * 2.0f - 1.0f;
        }

        [[nodiscard]] inline f32 gradient_perlin_noise(glm::vec2 p, u32 seed) noexcept {
            const i32 cx = static_cast<i32>(std::floor(p.x));
            const i32 cy = static_cast<i32>(std::floor(p.y));
            const f32 fx = p.x - static_cast<f32>(cx);
            const f32 fy = p.y - static_cast<f32>(cy);
            const f32 wx = gradient_fade(fx);
            const f32 wy = gradient_fade(fy);
            const f32 a = glm::dot(gradient_vector(cx, cy, seed), glm::vec2{fx, fy});
            const f32 b = glm::dot(gradient_vector(cx + 1, cy, seed), glm::vec2{fx - 1.0f, fy});
            const f32 c = glm::dot(gradient_vector(cx, cy + 1, seed), glm::vec2{fx, fy - 1.0f});
            const f32 d = glm::dot(gradient_vector(cx + 1, cy + 1, seed), glm::vec2{fx - 1.0f, fy - 1.0f});
            const f32 top = a + (b - a) * wx;
            const f32 bottom = c + (d - c) * wx;
            return (top + (bottom - top) * wy) * 1.41421356237f;
        }

        [[nodiscard]] inline f32 gradient_simplex_noise(glm::vec2 p, u32 seed) noexcept {
            constexpr f32 F2 = 0.36602540378f;
            constexpr f32 G2 = 0.21132486540f;
            const f32 s = (p.x + p.y) * F2;
            const i32 cx = static_cast<i32>(std::floor(p.x + s));
            const i32 cy = static_cast<i32>(std::floor(p.y + s));
            const f32 t = static_cast<f32>(cx + cy) * G2;
            const glm::vec2 p0 = p - (glm::vec2{static_cast<f32>(cx), static_cast<f32>(cy)} - t);
            const i32 sx = p0.x > p0.y ? 1 : 0;
            const i32 sy = p0.x > p0.y ? 0 : 1;
            const glm::vec2 p1 = p0 - glm::vec2{static_cast<f32>(sx), static_cast<f32>(sy)} + G2;
            const glm::vec2 p2 = p0 - 1.0f + 2.0f * G2;
            f32 sum = 0.0f;
            f32 r0 = 0.5f - glm::dot(p0, p0);
            if (r0 > 0.0f) {
                r0 *= r0;
                sum += r0 * r0 * glm::dot(gradient_vector(cx, cy, seed), p0);
            }
            f32 r1 = 0.5f - glm::dot(p1, p1);
            if (r1 > 0.0f) {
                r1 *= r1;
                sum += r1 * r1 * glm::dot(gradient_vector(cx + sx, cy + sy, seed), p1);
            }
            f32 r2 = 0.5f - glm::dot(p2, p2);
            if (r2 > 0.0f) {
                r2 *= r2;
                sum += r2 * r2 * glm::dot(gradient_vector(cx + 1, cy + 1, seed), p2);
            }
            return sum * 70.0f;
        }

        [[nodiscard]] inline f32 gradient_noise(glm::vec2 p, GradientNoiseKind kind, u32 octaves, u32 seed) noexcept {
            f32 sum = 0.0f;
            f32 weight = 1.0f;
            f32 total = 0.0f;
            for (u32 i = 0; i < std::max(octaves, 1u); ++i) {
                const u32 layer_seed = seed + i * 101u;
                const f32 value = kind == GradientNoiseKind::Value    ? gradient_value_noise(p, layer_seed)
                                  : kind == GradientNoiseKind::Perlin ? gradient_perlin_noise(p, layer_seed)
                                                                      : gradient_simplex_noise(p, layer_seed);
                sum += weight * value;
                total += weight;
                p = p * 2.0f + glm::vec2{17.3f, 9.1f};
                weight *= 0.5f;
            }
            return sum / total;
        }

        [[nodiscard]] inline glm::vec2 gradient_rotate(glm::vec2 v, f32 angle) noexcept {
            const f32 s = std::sin(angle);
            const f32 c = std::cos(angle);
            return {c * v.x - s * v.y, s * v.x + c * v.y};
        }

    } // namespace detail

    /// A gradient. See the file comment.
    class Gradient {
      public:
        // ---- the kinds ---------------------------------------------------------------------------------------------

        /// Straight across the element at `angle_radians` (0 = left to right, growing clockwise, so pi/2 runs top to bottom); the ends
        /// are where the element's box meets the gradient line (CSS `linear-gradient`).
        [[nodiscard]] static Gradient linear(f32 angle_radians) {
            Gradient g{GradientShape::Linear, "linear gradient"};
            g.angle_ = angle_radians;
            return g;
        }
        /// From `start` to `end` (0..1 across the element). Positions before `start` / after `end` follow the spread mode.
        [[nodiscard]] static Gradient linear_between(glm::vec2 start, glm::vec2 end) {
            Gradient g{GradientShape::Linear, "linear gradient"};
            g.two_point_ = true;
            g.point_a_ = start;
            g.point_b_ = end;
            return g;
        }
        /// The gradient starts on the element's center line and mirrors outward to both sides (cylinders, pipes, horizon glows).
        [[nodiscard]] static Gradient linear_reflected(f32 angle_radians) {
            Gradient g{GradientShape::LinearReflected, "reflected linear gradient"};
            g.angle_ = angle_radians;
            return g;
        }
        /// Mirrored around the line through `start`: the color at `start` is the first stop, the color `end` away from it on either side
        /// is the last.
        [[nodiscard]] static Gradient linear_reflected_between(glm::vec2 start, glm::vec2 end) {
            Gradient g{GradientShape::LinearReflected, "reflected linear gradient"};
            g.two_point_ = true;
            g.point_a_ = start;
            g.point_b_ = end;
            return g;
        }
        /// Circles around `center` (0..1 across the element); the last stop is at `radius`, a fraction of the element's longer side.
        [[nodiscard]] static Gradient radial(glm::vec2 center, f32 radius) {
            Gradient g{GradientShape::Radial, "radial gradient"};
            g.center_ = center;
            g.radius_ = radius;
            return g;
        }
        /// An ellipse around `center` with radii as fractions of the element's width and height, turned by `rotation_radians`.
        [[nodiscard]] static Gradient elliptical(glm::vec2 center, glm::vec2 radii, f32 rotation_radians = 0.0f) {
            Gradient g{GradientShape::Elliptical, "elliptical gradient"};
            g.center_ = center;
            g.radii_ = radii;
            g.rotation_ = rotation_radians;
            return g;
        }
        /// A sweep once around `center`, starting at `start_radians` (0 = to the right, growing clockwise).
        [[nodiscard]] static Gradient conic(glm::vec2 center, f32 start_radians = 0.0f) {
            Gradient g{GradientShape::Conic, "conic gradient"};
            g.center_ = center;
            g.angle_ = start_radians;
            return g;
        }
        /// Rotated squares around `center` (Manhattan distance); radii as for `elliptical`.
        [[nodiscard]] static Gradient diamond(glm::vec2 center, glm::vec2 radii = {0.5f, 0.5f}, f32 rotation_radians = 0.0f) {
            Gradient g{GradientShape::Diamond, "diamond gradient"};
            g.center_ = center;
            g.radii_ = radii;
            g.rotation_ = rotation_radians;
            return g;
        }
        /// Nested rectangles around `center` (Chebyshev distance); radii as for `elliptical`.
        [[nodiscard]] static Gradient square(glm::vec2 center, glm::vec2 radii = {0.5f, 0.5f}, f32 rotation_radians = 0.0f) {
            Gradient g{GradientShape::Square, "square gradient"};
            g.center_ = center;
            g.radii_ = radii;
            g.rotation_ = rotation_radians;
            return g;
        }
        /// A spiral: the ramp advances by one full run per `radius_per_turn` outward and by one per turn around `center`. Repeats by default,
        /// which is what makes the arms.
        [[nodiscard]] static Gradient spiral(glm::vec2 center, f32 radius_per_turn, bool clockwise = true, f32 start_radians = 0.0f) {
            Gradient g{clockwise ? GradientShape::SpiralCw : GradientShape::SpiralCcw, "spiral gradient"};
            g.center_ = center;
            g.radius_ = radius_per_turn;
            g.rotation_ = start_radians;
            g.spread_ = GradientSpread::Repeat;
            return g;
        }
        /// Four corner colors blended across the element (top left, top right, bottom left, bottom right).
        [[nodiscard]] static Gradient bilinear(const GradientNode &top_left, const GradientNode &top_right, const GradientNode &bottom_left,
                                               const GradientNode &bottom_right) {
            Gradient g{GradientShape::Bilinear, "bilinear gradient"};
            g.nodes_ = {top_left, top_right, bottom_left, bottom_right};
            return g;
        }
        /// Three colors across the triangle of their positions; outside the triangle the nearest edge's blend continues.
        [[nodiscard]] static Gradient barycentric(const GradientNode &a, const GradientNode &b, const GradientNode &c) {
            Gradient g{GradientShape::Barycentric, "barycentric gradient"};
            g.nodes_ = {a, b, c};
            return g;
        }
        /// Color points anywhere on the element, blended by inverse distance to the `power` (2 is smooth, higher is more local).
        [[nodiscard]] static Gradient freeform(std::span<const GradientNode> nodes, f32 power = 2.0f) {
            Gradient g{GradientShape::Freeform, "freeform gradient"};
            g.nodes_.assign(nodes.begin(), nodes.end());
            g.power_ = power;
            return g;
        }
        /// A `rows` x `columns` grid of colored intersections (row-major) joined by smooth bicubic patches. Move the nodes' positions to
        /// bend the grid; set tangents to shape the curves.
        [[nodiscard]] static Gradient mesh(u32 rows, u32 columns, std::span<const GradientNode> nodes) {
            Gradient g{GradientShape::Mesh, "mesh gradient"};
            g.mesh_rows_ = rows;
            g.mesh_columns_ = columns;
            g.nodes_.assign(nodes.begin(), nodes.end());
            return g;
        }
        /// A regular mesh of `rows` x `columns` colors (row-major), the nodes spread evenly over the element.
        [[nodiscard]] static Gradient mesh_grid(u32 rows, u32 columns, std::span<const glm::vec4> colors, ColorSpace space = ColorSpace::Srgb) {
            std::vector<GradientNode> nodes;
            for (u32 r = 0; r < rows; ++r) {
                for (u32 c = 0; c < columns; ++c) {
                    const usize index = static_cast<usize>(r) * columns + c;
                    const glm::vec2 at{columns > 1 ? static_cast<f32>(c) / static_cast<f32>(columns - 1) : 0.5f,
                                       rows > 1 ? static_cast<f32>(r) / static_cast<f32>(rows - 1) : 0.5f};
                    nodes.emplace_back(index < colors.size() ? colors[index] : glm::vec4{0.0f}, at, space);
                }
            }
            return mesh(rows, columns, nodes);
        }
        /// The distance inward from the element's own edge (whatever shape it has: rounded, bevelled, cut out): 0 at the edge, 1 at
        /// `reach_px` in. 0 = the inscribed radius (half the shorter side). Makes bevels, pillows and inner glows. `max_size_px` bounds the
        /// element's size so the distance field takes only as many passes as it needs.
        [[nodiscard]] static Gradient shaped(f32 reach_px = 0.0f, u32 max_size_px = 1024) {
            Gradient g{GradientShape::Shaped, "shaped gradient"};
            g.reach_px_ = reach_px;
            // One pass per power of two below the size, plus the seed, a repair pass and the gradient itself, within `kUiEffectMaxPasses`.
            g.max_size_px_ = std::clamp(max_size_px, 2u, 8192u);
            return g;
        }

        // ---- stops ---------------------------------------------------------------------------------------------------

        Gradient &stop(const GradientStop &new_stop) {
            stops_.push_back(new_stop);
            return *this;
        }
        Gradient &stop(glm::vec4 color, f32 position, ColorSpace space = ColorSpace::Srgb) {
            stops_.emplace_back(color, position, space);
            return *this;
        }
        Gradient &stops(std::span<const GradientStop> new_stops) {
            stops_.insert(stops_.end(), new_stops.begin(), new_stops.end());
            return *this;
        }
        /// Adds `colors` evenly spaced from position 0 to 1.
        Gradient &evenly(std::span<const glm::vec4> colors, ColorSpace space = ColorSpace::Srgb) {
            for (usize i = 0; i < colors.size(); ++i) {
                stops_.emplace_back(colors[i], colors.size() > 1 ? static_cast<f32>(i) / static_cast<f32>(colors.size() - 1) : 0.0f, space);
            }
            return *this;
        }
        /// A full hue circle in OKLCH (red through the spectrum and back), 7 stops, interpolated with increasing hue.
        Gradient &rainbow(f32 lightness = 0.75f, f32 chroma = 0.15f) {
            stops_.clear();
            for (int i = 0; i <= 6; ++i) {
                stops_.emplace_back(glm::vec4{lightness, chroma, static_cast<f32>(i) * 60.0f + 25.0f, 1.0f}, static_cast<f32>(i) / 6.0f,
                                    ColorSpace::Oklch);
            }
            interpolation_ = ColorInterpolation{ColorSpace::Oklch, HueInterpolation::Increasing};
            return *this;
        }
        /// Moves stop `index` (in the order the stops were added) to `position`.
        Gradient &move_stop(usize index, f32 position) {
            if (index < stops_.size()) {
                stops_[index].position = position;
            }
            return *this;
        }
        /// Adds a stop at `position` whose color is what the gradient has there now, so the look does not change; it can then be moved
        /// or recolored. The new stop copies the transition of the stretch it splits.
        Gradient &insert_stop(f32 position) {
            if (stops_.empty()) {
                stops_.emplace_back(glm::vec4{1.0f}, position);
                return *this;
            }
            const glm::vec4 here = ramp_at(position);
            const std::vector<GradientStop> ordered = ordered_stops();
            usize after = 0;
            while (after < ordered.size() && ordered[after].position <= position) {
                ++after;
            }
            GradientStop inserted{here, position, ColorSpace::SrgbLinear};
            if (after > 0) {
                inserted.transition = ordered[after - 1].transition;
                inserted.toward_next = ordered[after - 1].toward_next;
            }
            stops_ = ordered;
            stops_.insert(stops_.begin() + static_cast<std::ptrdiff_t>(after), inserted);
            return *this;
        }
        Gradient &remove_stop(usize index) {
            if (index < stops_.size()) {
                stops_.erase(stops_.begin() + static_cast<std::ptrdiff_t>(index));
            }
            return *this;
        }
        /// Sets how the gradient travels from stop `index` to the next one: color space, hue method, easing, midpoint.
        Gradient &transition(usize index, const GradientTransition &how) {
            if (index < stops_.size()) {
                stops_[index].transition = how;
            }
            return *this;
        }
        /// The same transition for every stretch.
        Gradient &all_transitions(const GradientTransition &how) {
            for (GradientStop &s : stops_) {
                s.transition = how;
            }
            return *this;
        }
        /// Easing for every stretch (keeps each one's own space and midpoint).
        Gradient &easing(GradientEasing how) {
            for (GradientStop &s : stops_) {
                s.transition.easing = how;
            }
            return *this;
        }
        /// Where the halfway color of the stretch after stop `index` sits (0..1; 0.5 is the plain middle).
        Gradient &midpoint(usize index, f32 bias) {
            if (index < stops_.size()) {
                stops_[index].transition.midpoint = bias;
            }
            return *this;
        }

        // ---- the rest of the look ------------------------------------------------------------------------------------------

        /// The space (and hue method) colors are mixed in unless a transition says otherwise. Oklab by default; Oklch with
        /// `HueInterpolation::Longer` etc. gives spectral arcs.
        Gradient &interpolation(const ColorInterpolation &method) {
            interpolation_ = method;
            return *this;
        }
        Gradient &spread(GradientSpread mode) {
            spread_ = mode;
            return *this;
        }
        Gradient &noise(const GradientNoise &settings) {
            noise_ = settings;
            return *this;
        }
        /// Adds +-`amount`/2 steps of 8-bit noise per pixel, which hides banding in slow gradients (1.0 is the usual amount).
        Gradient &dither(f32 amount = 1.0f) {
            dither_ = amount;
            return *this;
        }
        /// Keep the element's own colors and multiply only its alpha by the gradient's alpha (feathering, fades, reflections).
        Gradient &alpha_only(bool on = true) {
            alpha_only_ = on;
            return *this;
        }
        Gradient &name(std::string_view label) {
            name_ = std::string{label};
            return *this;
        }
        /// Freeform: the weight is 1 / (distance^power + epsilon).
        Gradient &epsilon(f32 value) {
            epsilon_ = value;
            return *this;
        }

        // ---- reading back ----------------------------------------------------------------------------------------------------

        [[nodiscard]] GradientShape shape() const noexcept { return shape_; }
        [[nodiscard]] const std::vector<GradientStop> &stop_list() const noexcept { return stops_; }
        [[nodiscard]] const std::vector<GradientNode> &node_list() const noexcept { return nodes_; }

        /// What is wrong with this gradient, if anything; `build()` still produces an effect (clamped, or transparent for no stops).
        [[nodiscard]] std::optional<std::string> problem() const {
            const bool ramp = uses_ramp();
            if (ramp && stops_.empty()) {
                return std::string{"the gradient has no stops"};
            }
            for (const GradientStop &s : stops_) {
                if (!std::isfinite(s.position) || !std::isfinite(s.color.x) || !std::isfinite(s.color.y) || !std::isfinite(s.color.z) ||
                    !std::isfinite(s.color.w)) {
                    return std::string{"a stop has a non-finite position or color"};
                }
                if (!std::isfinite(s.transition.midpoint) || s.transition.midpoint <= 0.0f || s.transition.midpoint >= 1.0f) {
                    return std::string{"a transition midpoint must be between 0 and 1, exclusive"};
                }
            }
            switch (shape_) {
                case GradientShape::Bilinear:
                    if (nodes_.size() != 4) return std::string{"a bilinear gradient needs exactly 4 corner colors"};
                    break;
                case GradientShape::Barycentric:
                    if (nodes_.size() != 3) return std::string{"a barycentric gradient needs exactly 3 vertices"};
                    break;
                case GradientShape::Freeform:
                    if (nodes_.empty()) return std::string{"a freeform gradient needs at least one point"};
                    if (!(power_ > 0.0f)) return std::string{"a freeform gradient's power must be positive"};
                    break;
                case GradientShape::Mesh:
                    if (mesh_rows_ < 2 || mesh_columns_ < 2) return std::string{"a mesh gradient needs at least 2 rows and 2 columns"};
                    if (mesh_rows_ > 64 || mesh_columns_ > 64) return std::string{"a mesh gradient is limited to 64 rows and 64 columns"};
                    if (nodes_.size() != static_cast<usize>(mesh_rows_) * mesh_columns_) {
                        return std::format("a {} x {} mesh gradient needs {} nodes, got {}", mesh_rows_, mesh_columns_,
                                           static_cast<usize>(mesh_rows_) * mesh_columns_, nodes_.size());
                    }
                    break;
                default: break;
            }
            if (noise_.octaves > 15) {
                return std::string{"noise octaves are limited to 15"};
            }
            if (packed_storage_bytes() > kUiEffectMaxStorageBytes) {
                return std::format("the gradient needs {} bytes of data; the limit is {}", packed_storage_bytes(), kUiEffectMaxStorageBytes);
            }
            return std::nullopt;
        }

        // ---- the effect ------------------------------------------------------------------------------------------------------

        /// The effect that paints this gradient over the element it is applied to.
        [[nodiscard]] std::shared_ptr<UiEffect> build() const {
            auto effect = std::make_shared<UiEffect>();
            effect->name = UString{name_.c_str()};
            if (shape_ == GradientShape::Shaped) {
                // Distance field by jump flooding: seed the edge, flood with halving steps, then the gradient reads the field.
                effect->passes.push_back(flood_pass(true, 0, 0.0f));
                u32 step = 1;
                while (step * 2 < max_size_px_) {
                    step *= 2;
                }
                for (; step >= 1; step /= 2) {
                    effect->passes.push_back(flood_pass(false, static_cast<u32>(effect->passes.size()) - 1, static_cast<f32>(step)));
                }
                // "JFA+1": one more pass at step 1 repairs the few pixels plain jump flooding assigns to a slightly wrong edge point.
                effect->passes.push_back(flood_pass(false, static_cast<u32>(effect->passes.size()) - 1, 1.0f));
            }
            UiEffectPass pass;
            pass.label = UString{name_.c_str()};
            pass.shader_path = UString{"Shaders/ui_effect_gradient.slang"};
            pass.module_name = UString{"ui_effect_gradient"};
            pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
            if (shape_ == GradientShape::Shaped) {
                pass.inputs.push_back(UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = static_cast<u32>(effect->passes.size()) - 1});
            } else {
                // A pass reads the same number of inputs whatever the kind, so the shader's second texture is always bound.
                pass.inputs.push_back(UiEffectInput{.kind = UiEffectInputKind::GroupContent});
            }
            pass.parameters = pack_parameters();
            pass.storage = pack_storage();
            effect->passes.push_back(std::move(pass));
            return effect;
        }

        /// The 80 bytes of push-constant parameters (see Shaders/ui_effect_gradient.slang).
        [[nodiscard]] std::vector<std::byte> pack_parameters() const {
            std::vector<std::byte> out;
            u32 flags = static_cast<u32>(noise_.kind) & 3u;
            flags |= (std::min(noise_.octaves, 15u) & 15u) << 2u;
            if (noise_.warp_coordinates) flags |= detail::kGradientFlagWarp;
            if (alpha_only_) flags |= detail::kGradientFlagAlphaOnly;
            if (two_point_) flags |= detail::kGradientFlagTwoPoint;
            flags |= (static_cast<u32>(interpolation_.space) & 0xFFu) << 16u;
            flags |= (static_cast<u32>(interpolation_.hue) & 0xFFu) << 24u;
            const struct {
                u32 kind_and_spread, flags, stop_count, node_count;
            } header{static_cast<u32>(shape_) | (static_cast<u32>(spread_) << 8u), flags,
                     uses_ramp() ? static_cast<u32>(stops_.size()) : 0u, static_cast<u32>(nodes_.size())};
            detail::append_bytes(out, header);
            glm::vec4 a{center_.x, center_.y, radius_, 0.0f};
            glm::vec4 b{point_a_.x, point_a_.y, point_b_.x, point_b_.y};
            glm::vec4 c{rotation_, 0.0f, 0.0f, 0.0f};
            switch (shape_) {
                case GradientShape::Linear:
                case GradientShape::LinearReflected: a = glm::vec4{0.0f, 0.0f, angle_, 0.0f}; break;
                case GradientShape::Elliptical:
                case GradientShape::Diamond:
                case GradientShape::Square: a = glm::vec4{center_.x, center_.y, radii_.x, radii_.y}; break;
                case GradientShape::Conic: a = glm::vec4{center_.x, center_.y, angle_, 0.0f}; break;
                case GradientShape::Freeform: a = glm::vec4{power_, epsilon_, 0.0f, 0.0f}; break;
                case GradientShape::Mesh: a = glm::vec4{static_cast<f32>(mesh_rows_), static_cast<f32>(mesh_columns_), 0.0f, 0.0f}; break;
                case GradientShape::Shaped: a = glm::vec4{reach_px_, 0.0f, 0.0f, 0.0f}; break;
                default: break;
            }
            detail::append_bytes(out, a);
            detail::append_bytes(out, b);
            detail::append_bytes(out, glm::vec4{noise_.scale, noise_.amplitude, static_cast<f32>(noise_.seed), dither_});
            detail::append_bytes(out, c);
            return out;
        }

        /// The `effectData` buffer: the stops, then the point nodes.
        [[nodiscard]] std::vector<std::byte> pack_storage() const {
            std::vector<std::byte> out;
            if (uses_ramp()) {
                const std::vector<GradientStop> ordered = ordered_stops();
                for (usize i = 0; i < ordered.size(); ++i) {
                    const GradientStop &s = ordered[i];
                    const ColorInterpolation how = transition_interpolation(s);
                    const u32 packed = detail::pack_interpolation(how) | (static_cast<u32>(s.transition.easing) << 16u);
                    detail::append_bytes(out, detail::linear_rgba(s.color, s.space));
                    detail::append_bytes(out, glm::vec4{s.position, std::bit_cast<f32>(packed), s.transition.midpoint, 0.0f});
                    detail::append_bytes(out, s.transition.bezier);
                }
            }
            if (!uses_ramp()) {
                const std::vector<glm::vec4> tangents = shape_ == GradientShape::Mesh ? mesh_tangents() : std::vector<glm::vec4>{};
                for (usize i = 0; i < nodes_.size(); ++i) {
                    const GradientNode &n = nodes_[i];
                    detail::append_bytes(out, detail::linear_rgba(n.color, n.space));
                    detail::append_bytes(out, glm::vec4{n.position.x, n.position.y, 0.0f, 0.0f});
                    if (shape_ == GradientShape::Mesh) {
                        detail::append_bytes(out, glm::vec4{tangents[i].x, tangents[i].y, 0.0f, 0.0f});
                        detail::append_bytes(out, glm::vec4{tangents[i].z, tangents[i].w, 0.0f, 0.0f});
                    }
                }
            }
            return out;
        }

        // ---- the CPU twin of the shader -----------------------------------------------------------------------------------------

        /// The color (linear sRGB, straight alpha) at `local_pixel`, in pixels from the element's top-left corner, for an element of
        /// `size` pixels. `shaped_distance` is the distance in pixels to the element's edge, for `Shaped` (the GPU reads it from the
        /// distance field). Dither is not applied. With `alpha_only` only `.a` matters.
        [[nodiscard]] glm::vec4 evaluate(glm::vec2 local_pixel, glm::vec2 size, f32 shaped_distance = 0.0f) const {
            size = glm::max(size, glm::vec2{1.0f});
            glm::vec2 local = local_pixel;
            const f32 short_side = std::min(size.x, size.y);
            f32 noise_value = 0.0f;
            if (noise_.kind != GradientNoiseKind::None) {
                const glm::vec2 point = local / std::max(short_side, 1.0f) * noise_.scale;
                if (noise_.warp_coordinates) {
                    const glm::vec2 offset{detail::gradient_noise(point, noise_.kind, noise_.octaves, noise_.seed),
                                           detail::gradient_noise(point + glm::vec2{31.7f, 11.3f}, noise_.kind, noise_.octaves, noise_.seed)};
                    local += offset * noise_.amplitude * short_side;
                } else {
                    noise_value = detail::gradient_noise(point, noise_.kind, noise_.octaves, noise_.seed) * noise_.amplitude;
                }
            }
            const glm::vec2 unit = local / size;
            switch (shape_) {
                case GradientShape::Bilinear: return evaluate_bilinear(unit);
                case GradientShape::Barycentric: return evaluate_barycentric(unit);
                case GradientShape::Freeform: return evaluate_freeform(unit, size);
                case GradientShape::Mesh: return evaluate_mesh(unit);
                default: break;
            }
            return ramp_at(detail::gradient_spread(position_at(local, unit, size, shaped_distance, short_side) + noise_value, spread_));
        }

        /// The ramp position (before spread) a ramp-based kind has at a point.
        [[nodiscard]] f32 position_at(glm::vec2 local, glm::vec2 unit, glm::vec2 size, f32 shaped_distance, f32 short_side) const {
            constexpr f32 kTau = 6.28318530718f;
            if (shape_ == GradientShape::Linear || shape_ == GradientShape::LinearReflected) {
                if (two_point_) {
                    const glm::vec2 start = point_a_ * size;
                    const glm::vec2 along = point_b_ * size - start;
                    const f32 s = glm::dot(local - start, along) / std::max(glm::dot(along, along), 1.0e-6f);
                    return shape_ == GradientShape::LinearReflected ? std::abs(s) : s;
                }
                const glm::vec2 direction{std::cos(angle_), std::sin(angle_)};
                const f32 length_along = std::max(std::abs(glm::dot(size, direction)), 1.0e-3f);
                const f32 s = glm::dot(local - size * 0.5f, direction) / length_along + 0.5f;
                return shape_ == GradientShape::LinearReflected ? 2.0f * std::abs(s - 0.5f) : s;
            }
            if (shape_ == GradientShape::Shaped) {
                const f32 reach = reach_px_ > 0.0f ? reach_px_ : std::max(short_side * 0.5f, 1.0f);
                return shaped_distance / reach;
            }
            const glm::vec2 offset = (unit - center_) * size;
            switch (shape_) {
                case GradientShape::Radial: return glm::length(offset) / std::max(radius_ * std::max(size.x, size.y), 1.0e-3f);
                case GradientShape::Elliptical:
                case GradientShape::Diamond:
                case GradientShape::Square: {
                    const glm::vec2 o = detail::gradient_rotate(offset, -rotation_) / glm::max(radii_ * size, glm::vec2{1.0e-3f});
                    if (shape_ == GradientShape::Elliptical) return glm::length(o);
                    if (shape_ == GradientShape::Diamond) return std::abs(o.x) + std::abs(o.y);
                    return std::max(std::abs(o.x), std::abs(o.y));
                }
                case GradientShape::Conic: {
                    const f32 turn = (std::atan2(offset.y, offset.x) - angle_) / kTau;
                    return turn - std::floor(turn);
                }
                case GradientShape::SpiralCw:
                case GradientShape::SpiralCcw: {
                    const f32 turn = (std::atan2(offset.y, offset.x) - rotation_) / kTau;
                    const f32 phase = turn - std::floor(turn);
                    const f32 radial = glm::length(offset) / std::max(radius_ * std::max(size.x, size.y), 1.0e-3f);
                    return shape_ == GradientShape::SpiralCw ? radial - phase : radial + phase;
                }
                default: break;
            }
            return 0.0f;
        }

        /// The ramp's color (linear sRGB, straight alpha) at position `t`, the way the shader's `evaluateRamp` does it.
        [[nodiscard]] glm::vec4 ramp_at(f32 t) const {
            const std::vector<GradientStop> ordered = ordered_stops();
            if (ordered.empty()) {
                return glm::vec4{0.0f};
            }
            const auto color_of = [](const GradientStop &s) { return detail::linear_rgba(s.color, s.space); };
            if (ordered.size() == 1 || t <= ordered.front().position) {
                return color_of(ordered.front());
            }
            if (t >= ordered.back().position) {
                return color_of(ordered.back());
            }
            usize lo = 0;
            usize hi = ordered.size() - 1;
            while (hi - lo > 1) {
                const usize mid = (lo + hi) / 2;
                (ordered[mid].position <= t ? lo : hi) = mid;
            }
            const GradientStop &from = ordered[lo];
            const GradientStop &to = ordered[lo + 1];
            const f32 span = std::max(to.position - from.position, 1.0e-5f);
            f32 local = std::clamp((t - from.position) / span, 0.0f, 1.0f);
            local = detail::gradient_ease(detail::gradient_midpoint(local, from.transition.midpoint), from.transition.easing,
                                          from.transition.bezier);
            return UI::mix(color_of(from), color_of(to), local, transition_interpolation(from), ColorSpace::SrgbLinear, ColorSpace::SrgbLinear);
        }

      private:
        Gradient(GradientShape shape, const char *label) : shape_(shape), name_(label) {}

        [[nodiscard]] bool uses_ramp() const noexcept {
            return shape_ != GradientShape::Bilinear && shape_ != GradientShape::Barycentric && shape_ != GradientShape::Freeform &&
                   shape_ != GradientShape::Mesh;
        }

        [[nodiscard]] ColorInterpolation transition_interpolation(const GradientStop &s) const noexcept {
            if (s.transition.interpolation) return *s.transition.interpolation;
            if (s.toward_next) return *s.toward_next;
            return interpolation_;
        }

        [[nodiscard]] std::vector<GradientStop> ordered_stops() const {
            std::vector<GradientStop> ordered = stops_;
            std::stable_sort(ordered.begin(), ordered.end(),
                             [](const GradientStop &x, const GradientStop &y) { return x.position < y.position; });
            return ordered;
        }

        [[nodiscard]] usize packed_storage_bytes() const noexcept {
            if (uses_ramp()) return stops_.size() * 48;
            return nodes_.size() * (shape_ == GradientShape::Mesh ? 64 : 32);
        }

        [[nodiscard]] static UiEffectPass flood_pass(bool seed, u32 previous, f32 step) {
            UiEffectPass pass;
            pass.label = UString{seed ? "gradient edge seed" : "gradient distance flood"};
            pass.shader_path = UString{"Shaders/ui_effect_gradient_jfa.slang"};
            pass.module_name = UString{"ui_effect_gradient_jfa"};
            pass.inputs = {seed ? UiEffectInput{.kind = UiEffectInputKind::GroupContent}
                                : UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = previous}};
            pass.output.format = RHI::Format::RGBA32Float;
            detail::append_bytes(pass.parameters, glm::vec4{seed ? 0.0f : 1.0f, step, 0.0f, 0.0f});
            return pass;
        }

        /// Per mesh node: (tangent_u.xy, tangent_v.xy), the explicit ones or smooth ones from the neighboring nodes.
        [[nodiscard]] std::vector<glm::vec4> mesh_tangents() const {
            std::vector<glm::vec4> out(nodes_.size(), glm::vec4{0.0f});
            const auto at = [&](u32 r, u32 c) { return nodes_[static_cast<usize>(r) * mesh_columns_ + c].position; };
            for (u32 r = 0; r < mesh_rows_; ++r) {
                for (u32 c = 0; c < mesh_columns_; ++c) {
                    const GradientNode &n = nodes_[static_cast<usize>(r) * mesh_columns_ + c];
                    const u32 c0 = c > 0 ? c - 1 : c;
                    const u32 c1 = c + 1 < mesh_columns_ ? c + 1 : c;
                    const u32 r0 = r > 0 ? r - 1 : r;
                    const u32 r1 = r + 1 < mesh_rows_ ? r + 1 : r;
                    // Catmull-Rom: the tangent runs parallel to the chord between the neighbors; at an edge it is the one-sided difference
                    // (the node's neighbor spacing, i.e. what a straight grid has).
                    const f32 cu = static_cast<f32>(c1 - c0);
                    const f32 cv = static_cast<f32>(r1 - r0);
                    const glm::vec2 tu = cu > 0.0f ? (at(r, c1) - at(r, c0)) / cu : glm::vec2{0.0f};
                    const glm::vec2 tv = cv > 0.0f ? (at(r1, c) - at(r0, c)) / cv : glm::vec2{0.0f};
                    const glm::vec2 use_u = n.tangent_u.value_or(tu);
                    const glm::vec2 use_v = n.tangent_v.value_or(tv);
                    out[static_cast<usize>(r) * mesh_columns_ + c] = glm::vec4{use_u, use_v};
                }
            }
            return out;
        }

        [[nodiscard]] glm::vec4 node_linear(const GradientNode &n) const { return detail::linear_rgba(n.color, n.space); }

        [[nodiscard]] glm::vec4 mix_nodes(glm::vec4 a, glm::vec4 b, f32 t) const {
            return UI::mix(a, b, t, interpolation_, ColorSpace::SrgbLinear, ColorSpace::SrgbLinear);
        }

        [[nodiscard]] glm::vec4 evaluate_bilinear(glm::vec2 unit) const {
            if (nodes_.size() < 4) return glm::vec4{0.0f};
            const glm::vec2 uv = glm::clamp(unit, glm::vec2{0.0f}, glm::vec2{1.0f});
            const glm::vec4 top = mix_nodes(node_linear(nodes_[0]), node_linear(nodes_[1]), uv.x);
            const glm::vec4 bottom = mix_nodes(node_linear(nodes_[2]), node_linear(nodes_[3]), uv.x);
            return mix_nodes(top, bottom, uv.y);
        }

        [[nodiscard]] glm::vec4 evaluate_barycentric(glm::vec2 unit) const {
            if (nodes_.size() < 3) return glm::vec4{0.0f};
            const glm::vec2 p0 = nodes_[0].position;
            const glm::vec2 v0 = nodes_[1].position - p0;
            const glm::vec2 v1 = nodes_[2].position - p0;
            const glm::vec2 v2 = unit - p0;
            const f32 denom = v0.x * v1.y - v1.x * v0.y;
            glm::vec3 w{1.0f, 0.0f, 0.0f};
            if (std::abs(denom) > 1.0e-9f) {
                const f32 l1 = (v2.x * v1.y - v1.x * v2.y) / denom;
                const f32 l2 = (v0.x * v2.y - v2.x * v0.y) / denom;
                w = glm::vec3{1.0f - l1 - l2, l1, l2};
            }
            w = glm::max(w, glm::vec3{0.0f});
            const f32 sum = w.x + w.y + w.z;
            w = sum > 1.0e-9f ? w / sum : glm::vec3{1.0f, 0.0f, 0.0f};
            const glm::vec4 c01 = mix_nodes(node_linear(nodes_[0]), node_linear(nodes_[1]), (w.x + w.y) > 1.0e-9f ? w.y / (w.x + w.y) : 0.0f);
            return mix_nodes(c01, node_linear(nodes_[2]), w.z);
        }

        [[nodiscard]] glm::vec4 evaluate_freeform(glm::vec2 unit, glm::vec2 size) const {
            if (nodes_.empty()) return glm::vec4{0.0f};
            const f32 scale = std::max(std::max(size.x, size.y), 1.0f);
            glm::vec4 color = node_linear(nodes_[0]);
            f32 total = 0.0f;
            for (usize i = 0; i < nodes_.size(); ++i) {
                const f32 distance = glm::length((unit - nodes_[i].position) * size) / scale;
                const f32 weight = 1.0f / (std::pow(std::max(distance, 1.0e-6f), power_) + epsilon_);
                total += weight;
                if (i > 0) {
                    color = mix_nodes(color, node_linear(nodes_[i]), weight / total);
                }
            }
            return color;
        }

        struct PatchCorners {
            glm::vec2 p[4];
            glm::vec2 tu[4];
            glm::vec2 tv[4];
        };

        static void patch_surface(const PatchCorners &corners, glm::vec2 uv, glm::vec2 &position, glm::vec2 &d_u, glm::vec2 &d_v) {
            const auto basis = [](f32 s) {
                const f32 s2 = s * s;
                const f32 s3 = s2 * s;
                return glm::vec4{2.0f * s3 - 3.0f * s2 + 1.0f, s3 - 2.0f * s2 + s, -2.0f * s3 + 3.0f * s2, s3 - s2};
            };
            const auto derivative = [](f32 s) {
                const f32 s2 = s * s;
                return glm::vec4{6.0f * s2 - 6.0f * s, 3.0f * s2 - 4.0f * s + 1.0f, -6.0f * s2 + 6.0f * s, 3.0f * s2 - 2.0f * s};
            };
            const glm::vec4 hu = basis(uv.x);
            const glm::vec4 hv = basis(uv.y);
            const glm::vec4 du = derivative(uv.x);
            const glm::vec4 dv = derivative(uv.y);
            position = d_u = d_v = glm::vec2{0.0f};
            for (u32 j = 0; j < 2; ++j) {
                for (u32 i = 0; i < 2; ++i) {
                    const u32 k = 2 * j + i;
                    const f32 up = i == 0 ? hu.x : hu.z;
                    const f32 ut = i == 0 ? hu.y : hu.w;
                    const f32 vp = j == 0 ? hv.x : hv.z;
                    const f32 vt = j == 0 ? hv.y : hv.w;
                    const f32 dup = i == 0 ? du.x : du.z;
                    const f32 dut = i == 0 ? du.y : du.w;
                    const f32 dvp = j == 0 ? dv.x : dv.z;
                    const f32 dvt = j == 0 ? dv.y : dv.w;
                    position += up * vp * corners.p[k] + ut * vp * corners.tu[k] + up * vt * corners.tv[k];
                    d_u += dup * vp * corners.p[k] + dut * vp * corners.tu[k] + dup * vt * corners.tv[k];
                    d_v += up * dvp * corners.p[k] + ut * dvp * corners.tu[k] + up * dvt * corners.tv[k];
                }
            }
        }

        [[nodiscard]] glm::vec4 evaluate_mesh(glm::vec2 unit) const {
            if (mesh_rows_ < 2 || mesh_columns_ < 2 || nodes_.size() != static_cast<usize>(mesh_rows_) * mesh_columns_) return glm::vec4{0.0f};
            const std::vector<glm::vec4> tangents = mesh_tangents();
            const i32 rows = static_cast<i32>(mesh_rows_);
            const i32 cols = static_cast<i32>(mesh_columns_);
            const i32 guess_row = std::clamp(static_cast<i32>(std::floor(unit.y * static_cast<f32>(rows - 1))), 0, rows - 2);
            const i32 guess_col = std::clamp(static_cast<i32>(std::floor(unit.x * static_cast<f32>(cols - 1))), 0, cols - 2);
            i32 best_row = guess_row;
            i32 best_col = guess_col;
            glm::vec2 best_uv{0.5f};
            f32 best_error = 1.0e30f;
            for (i32 dr = -1; dr <= 1; ++dr) {
                for (i32 dc = -1; dc <= 1; ++dc) {
                    const i32 row = guess_row + dr;
                    const i32 col = guess_col + dc;
                    if (row < 0 || col < 0 || row > rows - 2 || col > cols - 2) continue;
                    PatchCorners corners;
                    for (u32 j = 0; j < 2; ++j) {
                        for (u32 i = 0; i < 2; ++i) {
                            const usize node = static_cast<usize>(row + static_cast<i32>(j)) * mesh_columns_ + static_cast<usize>(col + static_cast<i32>(i));
                            corners.p[2 * j + i] = nodes_[node].position;
                            corners.tu[2 * j + i] = glm::vec2{tangents[node].x, tangents[node].y};
                            corners.tv[2 * j + i] = glm::vec2{tangents[node].z, tangents[node].w};
                        }
                    }
                    glm::vec2 uv{0.5f};
                    glm::vec2 position;
                    glm::vec2 d_u;
                    glm::vec2 d_v;
                    for (int iteration = 0; iteration < 8; ++iteration) {
                        patch_surface(corners, uv, position, d_u, d_v);
                        const glm::vec2 error = position - unit;
                        const f32 det = d_u.x * d_v.y - d_v.x * d_u.y;
                        if (std::abs(det) < 1.0e-12f) break;
                        const glm::vec2 step{(error.x * d_v.y - d_v.x * error.y) / det, (d_u.x * error.y - error.x * d_u.y) / det};
                        uv = glm::clamp(uv - step, glm::vec2{-0.5f}, glm::vec2{1.5f});
                    }
                    patch_surface(corners, uv, position, d_u, d_v);
                    const f32 outside = std::max(std::max(-uv.x, uv.x - 1.0f), std::max(-uv.y, uv.y - 1.0f));
                    const f32 score = glm::length(position - unit) + std::max(outside, 0.0f);
                    if (score < best_error) {
                        best_error = score;
                        best_row = row;
                        best_col = col;
                        best_uv = uv;
                    }
                }
            }
            const glm::vec2 uv = glm::clamp(best_uv, glm::vec2{0.0f}, glm::vec2{1.0f});
            const usize i00 = static_cast<usize>(best_row) * mesh_columns_ + static_cast<usize>(best_col);
            const glm::vec4 top = mix_nodes(node_linear(nodes_[i00]), node_linear(nodes_[i00 + 1]), uv.x);
            const glm::vec4 bottom = mix_nodes(node_linear(nodes_[i00 + mesh_columns_]), node_linear(nodes_[i00 + mesh_columns_ + 1]), uv.x);
            return mix_nodes(top, bottom, uv.y);
        }

        GradientShape shape_ = GradientShape::Linear;
        std::string name_;
        std::vector<GradientStop> stops_;
        std::vector<GradientNode> nodes_;
        ColorInterpolation interpolation_{};
        GradientSpread spread_ = GradientSpread::Pad;
        GradientNoise noise_{};
        f32 dither_ = 0.0f;
        bool alpha_only_ = false;
        // geometry
        f32 angle_ = 0.0f;
        glm::vec2 center_{0.5f};
        f32 radius_ = 0.5f;
        glm::vec2 radii_{0.5f};
        f32 rotation_ = 0.0f;
        bool two_point_ = false;
        glm::vec2 point_a_{0.0f, 0.5f};
        glm::vec2 point_b_{1.0f, 0.5f};
        f32 power_ = 2.0f;
        f32 epsilon_ = 1.0e-4f;
        u32 mesh_rows_ = 0;
        u32 mesh_columns_ = 0;
        f32 reach_px_ = 0.0f;
        u32 max_size_px_ = 1024;
    };

    /// A linear gradient across the element (CSS `linear-gradient`). `angle_radians` 0 runs left to right and grows clockwise, so
    /// pi/2 runs top to bottom. Any number of stops. `interpolation` is the color space (and hue method) the colors are mixed in;
    /// Oklab unless you say otherwise. (A thin wrapper over `Gradient`, which has everything else.)
    [[nodiscard]] inline std::shared_ptr<UiEffect> linear_gradient(f32 angle_radians, std::span<const GradientStop> stops,
                                                                   const ColorInterpolation &interpolation = {}) {
        return Gradient::linear(angle_radians).stops(stops).interpolation(interpolation).build();
    }

    /// A radial gradient (CSS `radial-gradient`) centered at `center` (0..1 across the element) reaching its last stop at `radius`, a
    /// fraction of the element's longer side.
    [[nodiscard]] inline std::shared_ptr<UiEffect> radial_gradient(glm::vec2 center, f32 radius, std::span<const GradientStop> stops,
                                                                   const ColorInterpolation &interpolation = {}) {
        return Gradient::radial(center, radius).stops(stops).interpolation(interpolation).build();
    }

    /// A conic gradient (CSS `conic-gradient`): the colors sweep once around `center`, starting at `start_radians` (0 = to the right,
    /// growing clockwise).
    [[nodiscard]] inline std::shared_ptr<UiEffect> conic_gradient(glm::vec2 center, f32 start_radians, std::span<const GradientStop> stops,
                                                                  const ColorInterpolation &interpolation = {}) {
        return Gradient::conic(center, start_radians).stops(stops).interpolation(interpolation).build();
    }

} // namespace SFT::UI::Effects
