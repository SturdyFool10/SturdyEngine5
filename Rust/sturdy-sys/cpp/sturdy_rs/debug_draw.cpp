#include "sturdy_rs/debug_draw.hpp"

#include <cmath>
#include <cstring>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <Engine/Engine.hpp>

#include "sturdy_rs/bridge.h"
#include "sturdy_rs/debug_draw_bridge.h"

namespace sturdy_rs::debug_draw {

    namespace {

        [[nodiscard]] glm::vec3 vec3(const std::array<float, 3> &v) noexcept { return {v[0], v[1], v[2]}; }
        [[nodiscard]] glm::vec4 vec4(const std::array<float, 4> &v) noexcept { return {v[0], v[1], v[2], v[3]}; }
        [[nodiscard]] glm::mat4 mat4(const std::array<float, 16> &m) noexcept {
            glm::mat4 out;
            std::memcpy(&out, m.data(), sizeof(out));
            return out;
        }

        // A NaN or infinity in a vertex poisons the line pipeline's bounds (the C ABI refuses it the same way).
        template <std::size_t N>
        [[nodiscard]] bool finite(const std::array<float, N> &values) noexcept {
            for (const float value : values) {
                if (!std::isfinite(value)) {
                    return false;
                }
            }
            return true;
        }
        [[nodiscard]] bool lifetime_ok(float seconds) noexcept { return std::isfinite(seconds) && seconds >= 0.0f; }
        [[nodiscard]] bool scalar_ok(float value) noexcept { return std::isfinite(value); }

    } // namespace

    DebugDrawSettings debug_draw_settings(const EngineView &engine) {
        const SFT::Renderer::DebugDrawSettings settings = engine.debug_draw().settings();
        return DebugDrawSettings{settings.depth_test, settings.occluded_alpha, settings.max_lines};
    }

    void debug_draw_set_settings(EngineView &engine, const DebugDrawSettings &settings) {
        SFT::Renderer::DebugDrawSettings out;
        out.depth_test = settings.depth_test;
        out.occluded_alpha = settings.occluded_alpha;
        out.max_lines = settings.max_lines;
        engine.debug_draw().set_settings(out);
    }

    bool debug_draw_enabled(const EngineView &engine) { return engine.debug_draw().enabled(); }
    void debug_draw_set_enabled(EngineView &engine, bool enabled) { engine.debug_draw().set_enabled(enabled); }
    void debug_draw_set_width(EngineView &engine, float width_pixels) {
        if (scalar_ok(width_pixels)) {
            engine.debug_draw().set_width(width_pixels);
        }
    }
    void debug_draw_clear(EngineView &engine) { engine.debug_draw().clear(); }
    std::uint64_t debug_draw_line_count(const EngineView &engine) { return engine.debug_draw().line_count(); }

    bool debug_draw_line(EngineView &engine, std::array<float, 3> a, std::array<float, 3> b, std::array<float, 4> color, float seconds) {
        if (!finite(a) || !finite(b) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().line(vec3(a), vec3(b), vec4(color), seconds);
        return true;
    }

    bool debug_draw_polyline(EngineView &engine, rust::Slice<const float> points, std::array<float, 4> color, bool closed, float seconds) {
        if (points.size() % 3 != 0 || !lifetime_ok(seconds)) {
            return false;
        }
        std::vector<glm::vec3> vertices;
        vertices.reserve(points.size() / 3);
        for (std::size_t i = 0; i < points.size(); i += 3) {
            const std::array<float, 3> point{points[i], points[i + 1], points[i + 2]};
            if (!finite(point)) {
                return false;
            }
            vertices.push_back(vec3(point));
        }
        engine.debug_draw().polyline(vertices, vec4(color), closed, seconds);
        return true;
    }

    bool debug_draw_cross(EngineView &engine, std::array<float, 3> point, float size, std::array<float, 4> color, float seconds) {
        if (!finite(point) || !scalar_ok(size) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().cross(vec3(point), size, vec4(color), seconds);
        return true;
    }

    bool debug_draw_box(EngineView &engine, std::array<float, 3> min, std::array<float, 3> max, std::array<float, 4> color, float seconds) {
        if (!finite(min) || !finite(max) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().box(vec3(min), vec3(max), vec4(color), seconds);
        return true;
    }

    bool debug_draw_oriented_box(EngineView &engine, std::array<float, 16> transform, std::array<float, 3> half_extents, std::array<float, 4> color,
                                 float seconds) {
        if (!finite(transform) || !finite(half_extents) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().oriented_box(mat4(transform), vec3(half_extents), vec4(color), seconds);
        return true;
    }

    bool debug_draw_sphere(EngineView &engine, std::array<float, 3> center, float radius, std::array<float, 4> color, float seconds) {
        if (!finite(center) || !scalar_ok(radius) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().sphere(vec3(center), radius, vec4(color), seconds);
        return true;
    }

    bool debug_draw_circle(EngineView &engine, std::array<float, 3> center, std::array<float, 3> normal, float radius, std::array<float, 4> color,
                           float seconds) {
        if (!finite(center) || !finite(normal) || !scalar_ok(radius) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().circle(vec3(center), vec3(normal), radius, vec4(color), seconds);
        return true;
    }

    bool debug_draw_capsule(EngineView &engine, std::array<float, 3> a, std::array<float, 3> b, float radius, std::array<float, 4> color, float seconds) {
        if (!finite(a) || !finite(b) || !scalar_ok(radius) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().capsule(vec3(a), vec3(b), radius, vec4(color), seconds);
        return true;
    }

    bool debug_draw_cone(EngineView &engine, std::array<float, 3> apex, std::array<float, 3> direction, float length, float half_angle_radians,
                         std::array<float, 4> color, float seconds) {
        if (!finite(apex) || !finite(direction) || !scalar_ok(length) || !scalar_ok(half_angle_radians) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().cone(vec3(apex), vec3(direction), length, half_angle_radians, vec4(color), seconds);
        return true;
    }

    bool debug_draw_arrow(EngineView &engine, std::array<float, 3> from, std::array<float, 3> to, std::array<float, 4> color, float head_size,
                          float seconds) {
        if (!finite(from) || !finite(to) || !scalar_ok(head_size) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().arrow(vec3(from), vec3(to), vec4(color), head_size, seconds);
        return true;
    }

    bool debug_draw_axes(EngineView &engine, std::array<float, 16> transform, float size, float seconds) {
        if (!finite(transform) || !scalar_ok(size) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().axes(mat4(transform), size, seconds);
        return true;
    }

    bool debug_draw_frustum(EngineView &engine, std::array<float, 16> inverse_view_projection, std::array<float, 4> color, float seconds) {
        if (!finite(inverse_view_projection) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().frustum(mat4(inverse_view_projection), vec4(color), seconds);
        return true;
    }

    bool debug_draw_grid(EngineView &engine, std::array<float, 3> center, std::array<float, 3> axis_u, std::array<float, 3> axis_v,
                         std::uint32_t half_cells, float cell_size, std::array<float, 4> color, float seconds) {
        if (!finite(center) || !finite(axis_u) || !finite(axis_v) || !scalar_ok(cell_size) || !lifetime_ok(seconds)) {
            return false;
        }
        engine.debug_draw().grid(vec3(center), vec3(axis_u), vec3(axis_v), half_cells, cell_size, vec4(color), seconds);
        return true;
    }

} // namespace sturdy_rs::debug_draw
