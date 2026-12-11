/// C ABI for UI placed in the 3D world (`Engine::WorldUi`): give an entity a `WorldUiPanel` (an entity that also has a `UiTree` drawing into an off-screen
/// target and a world transform), and route pointer rays to the panels.

#include <Foundation/Foundation.hpp>

#include <cmath>
#include <cstring>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <Ecs/World.hpp>
#include <Engine/Engine.hpp>
#include <Engine/WorldUi.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace E = SFT::Engine;

    using SFT::Ffi::guarded;
    using SFT::Ffi::resolve_engine;
    using SFT::Ffi::set_error;

    [[nodiscard]] SturdyResult invalid(const char *what) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, what); }

    template <class Body>
    [[nodiscard]] SturdyResult with_engine(SturdyEngine engine, Body &&body) noexcept {
        return guarded([&]() -> SturdyResult {
            E::Engine *resolved = nullptr;
            if (const SturdyResult result = resolve_engine(engine, &resolved); result != STURDY_OK) return result;
            return body(*resolved);
        });
    }

    [[nodiscard]] bool finite(float value) noexcept { return std::isfinite(value); }

    [[nodiscard]] SturdyResult entity_error(const SFT::Ecs::WorldErasedError &error) {
        return set_error(error.code == SFT::Ecs::WorldErasedErrorCode::DeadEntity ? STURDY_ERROR_ENTITY_NOT_ALIVE : STURDY_ERROR_INVALID_ARGUMENT, error.message.cpp_string_view());
    }

    [[nodiscard]] E::WorldUiPanel to_native(const SturdyWorldUiPanel &panel) {
        E::WorldUiPanel native{};
        native.size = glm::vec2{panel.width, panel.height};
        native.opacity = panel.opacity;
        native.brightness = panel.brightness;
        native.curvature = panel.curvature;
        native.double_sided = panel.double_sided != STURDY_FALSE;
        native.visible = panel.visible != STURDY_FALSE;
        native.interactive = panel.interactive != STURDY_FALSE;
        return native;
    }

    void to_foreign(const E::WorldUiPanel &native, SturdyWorldUiPanel *panel) noexcept {
        panel->struct_size = static_cast<uint32_t>(sizeof(SturdyWorldUiPanel));
        panel->width = native.size.x;
        panel->height = native.size.y;
        panel->opacity = native.opacity;
        panel->brightness = native.brightness;
        panel->curvature = native.curvature;
        panel->double_sided = native.double_sided ? STURDY_TRUE : STURDY_FALSE;
        panel->visible = native.visible ? STURDY_TRUE : STURDY_FALSE;
        panel->interactive = native.interactive ? STURDY_TRUE : STURDY_FALSE;
    }

    void hit_out(const std::optional<E::WorldUiHit> &hit, SturdyWorldUiHit *out_hit, SturdyBool *out_found) noexcept {
        if (out_found != nullptr) *out_found = hit ? STURDY_TRUE : STURDY_FALSE;
        if (out_hit != nullptr) {
            *out_hit = SturdyWorldUiHit{};
            if (hit) {
                out_hit->entity.index = hit->entity.index;
                out_hit->entity.generation = hit->entity.generation;
                out_hit->pixel_x = hit->pixel.x;
                out_hit->pixel_y = hit->pixel.y;
                out_hit->distance = hit->distance;
            }
        }
    }

    [[nodiscard]] bool finite3(const float *v) noexcept { return v != nullptr && finite(v[0]) && finite(v[1]) && finite(v[2]); }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_world_ui_panel_init(SturdyWorldUiPanel *panel) {
    return guarded([&]() -> SturdyResult {
        if (panel == nullptr) return invalid("panel must not be null");
        to_foreign(E::WorldUiPanel{}, panel); // the engine's defaults
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_world_ui_set_panel(SturdyEngine engine, SturdyEntity entity, const SturdyWorldUiPanel *panel) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (panel == nullptr) return invalid("panel must not be null");
        if (panel->struct_size < sizeof(SturdyWorldUiPanel)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "panel->struct_size is too small");
        if (!finite(panel->width) || !finite(panel->height) || !finite(panel->opacity) || !finite(panel->brightness) || !finite(panel->curvature) || panel->width <= 0.0f ||
            panel->height <= 0.0f) {
            return invalid("panel size must be positive and every value finite");
        }
        const E::WorldUiPanel native = to_native(*panel);
        SFT::Ecs::World &world = e.ecs_world();
        const SFT::Ecs::ComponentId id = world.registry().component<E::WorldUiPanel>();
        const SFT::Ecs::Entity target{.index = entity.index, .generation = entity.generation};
        // A setter: replaces the panel when the entity already has one.
        if (world.has_component_erased(target, id)) {
            auto written = world.write_component_erased(target, id, &native, sizeof(native));
            return written ? STURDY_OK : entity_error(written.error());
        }
        auto added = world.add_component_erased(target, id, &native);
        return added ? STURDY_OK : entity_error(added.error());
    });
}

SturdyResult STURDY_ABI_CALL sturdy_world_ui_get_panel(SturdyEngine engine, SturdyEntity entity, SturdyWorldUiPanel *out_panel) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (out_panel == nullptr) return invalid("out_panel must not be null");
        SFT::Ecs::World &world = e.ecs_world();
        const SFT::Ecs::ComponentId id = world.registry().component<E::WorldUiPanel>();
        const SFT::Ecs::Entity target{.index = entity.index, .generation = entity.generation};
        if (!world.has_component_erased(target, id)) return set_error(STURDY_ERROR_COMPONENT_MISSING, "the entity has no world UI panel");
        E::WorldUiPanel native{};
        auto read = world.read_component_erased(target, id, &native, sizeof(native));
        if (!read) return entity_error(read.error());
        to_foreign(native, out_panel);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_world_ui_remove_panel(SturdyEngine engine, SturdyEntity entity) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        SFT::Ecs::World &world = e.ecs_world();
        const SFT::Ecs::ComponentId id = world.registry().component<E::WorldUiPanel>();
        const SFT::Ecs::Entity target{.index = entity.index, .generation = entity.generation};
        if (!world.has_component_erased(target, id)) return set_error(STURDY_ERROR_COMPONENT_MISSING, "the entity has no world UI panel");
        auto removed = world.remove_component_erased(target, id);
        return removed ? STURDY_OK : entity_error(removed.error());
    });
}

SturdyResult STURDY_ABI_CALL sturdy_world_ui_panel_count(SturdyEngine engine, uint32_t *out_count) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (out_count == nullptr) return invalid("out_count must not be null");
        *out_count = static_cast<uint32_t>(e.world_ui().panel_count());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_world_ui_pick(SturdyEngine engine, const float *origin, const float *direction, SturdyWorldUiHit *out_hit, SturdyBool *out_found) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (!finite3(origin) || !finite3(direction)) return invalid("origin and direction must be three finite floats each");
        hit_out(e.world_ui().pick(glm::vec3{origin[0], origin[1], origin[2]}, glm::vec3{direction[0], direction[1], direction[2]}), out_hit, out_found);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_world_ui_point(SturdyEngine engine, const float *origin, const float *direction, SturdyBool down, SturdyWorldUiHit *out_hit,
                                                   SturdyBool *out_found) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (!finite3(origin) || !finite3(direction)) return invalid("origin and direction must be three finite floats each");
        hit_out(e.world_ui().point(glm::vec3{origin[0], origin[1], origin[2]}, glm::vec3{direction[0], direction[1], direction[2]}, down != STURDY_FALSE), out_hit, out_found);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_world_ui_point_from_screen(SturdyEngine engine, const float *view_projection, const float *camera_position, float screen_x,
                                                               float screen_y, float frame_width, float frame_height, SturdyBool down, SturdyBool reversed_z,
                                                               SturdyWorldUiHit *out_hit, SturdyBool *out_found) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (view_projection == nullptr || !finite3(camera_position)) return invalid("view_projection (16 floats) and camera_position (3 floats) must not be null");
        for (int i = 0; i < 16; ++i) {
            if (!finite(view_projection[i])) return invalid("view_projection values must be finite");
        }
        if (!finite(screen_x) || !finite(screen_y) || !finite(frame_width) || !finite(frame_height) || frame_width <= 0.0f || frame_height <= 0.0f) {
            return invalid("the screen position must be finite and the frame size positive");
        }
        glm::mat4 matrix{1.0f};
        std::memcpy(&matrix, view_projection, sizeof(float) * 16); // column-major, like every matrix in this header
        hit_out(e.world_ui().point_from_screen(matrix, glm::vec3{camera_position[0], camera_position[1], camera_position[2]}, glm::vec2{screen_x, screen_y},
                                               glm::vec2{frame_width, frame_height}, down != STURDY_FALSE, reversed_z != STURDY_FALSE),
                out_hit, out_found);
        return STURDY_OK;
    });
}

} // extern "C"
