// Rust <-> SturdyEngine 5 shim for SFT::Engine::DebugDraw. See src/debug_draw.rs.
#pragma once

#include <array>
#include <cstdint>

#include <rust/cxx.h>

#include "sturdy_rs/shim.hpp"

namespace sturdy_rs::debug_draw {

    // See diagnostics.hpp: cxx qualifies `EngineView` with this bridge's namespace.
    using EngineView = ::sturdy_rs::EngineView;

    struct DebugDrawSettings;

    DebugDrawSettings debug_draw_settings(const EngineView &engine);
    void debug_draw_set_settings(EngineView &engine, const DebugDrawSettings &settings);
    bool debug_draw_enabled(const EngineView &engine);
    void debug_draw_set_enabled(EngineView &engine, bool enabled);
    void debug_draw_set_width(EngineView &engine, float width_pixels);
    void debug_draw_clear(EngineView &engine);
    std::uint64_t debug_draw_line_count(const EngineView &engine);

    bool debug_draw_line(EngineView &engine, std::array<float, 3> a, std::array<float, 3> b, std::array<float, 4> color, float seconds);
    bool debug_draw_polyline(EngineView &engine, rust::Slice<const float> points, std::array<float, 4> color, bool closed, float seconds);
    bool debug_draw_cross(EngineView &engine, std::array<float, 3> point, float size, std::array<float, 4> color, float seconds);
    bool debug_draw_box(EngineView &engine, std::array<float, 3> min, std::array<float, 3> max, std::array<float, 4> color, float seconds);
    bool debug_draw_oriented_box(EngineView &engine, std::array<float, 16> transform, std::array<float, 3> half_extents, std::array<float, 4> color,
                                 float seconds);
    bool debug_draw_sphere(EngineView &engine, std::array<float, 3> center, float radius, std::array<float, 4> color, float seconds);
    bool debug_draw_circle(EngineView &engine, std::array<float, 3> center, std::array<float, 3> normal, float radius, std::array<float, 4> color,
                           float seconds);
    bool debug_draw_capsule(EngineView &engine, std::array<float, 3> a, std::array<float, 3> b, float radius, std::array<float, 4> color, float seconds);
    bool debug_draw_cone(EngineView &engine, std::array<float, 3> apex, std::array<float, 3> direction, float length, float half_angle_radians,
                         std::array<float, 4> color, float seconds);
    bool debug_draw_arrow(EngineView &engine, std::array<float, 3> from, std::array<float, 3> to, std::array<float, 4> color, float head_size,
                          float seconds);
    bool debug_draw_axes(EngineView &engine, std::array<float, 16> transform, float size, float seconds);
    bool debug_draw_frustum(EngineView &engine, std::array<float, 16> inverse_view_projection, std::array<float, 4> color, float seconds);
    bool debug_draw_grid(EngineView &engine, std::array<float, 3> center, std::array<float, 3> axis_u, std::array<float, 3> axis_v,
                         std::uint32_t half_cells, float cell_size, std::array<float, 4> color, float seconds);

} // namespace sturdy_rs::debug_draw
