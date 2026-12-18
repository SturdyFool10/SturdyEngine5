#pragma once

#include <Foundation/Foundation.hpp>

#include <functional>
#include <glm/vec2.hpp>
#include <optional>
#include <span>

#include <Renderer/UI/Context.hpp>

namespace SFT::UI {

    enum class NavDirection : u8 { Up, Down, Left, Right };

    /// What a move is decided from: where the controls are on screen (`targets`, from `Context::interaction_targets`), where the cursor is
    /// (`current`, a target key, when it is on one; `from` always), and which way the player pushed.
    struct NavQuery {
        std::span<const InteractionTarget> targets;
        std::optional<u32> current;
        glm::vec2 from{0.0f};
        NavDirection direction = NavDirection::Down;
    };

    /// An application's answer to a move: go to this control, or stay where it is. Returning nothing from the override leaves the decision to
    /// the default (nearest control in that direction).
    struct NavChoice {
        /// The target to land on; empty = stay on the current one (the move is handled, nothing moves).
        std::optional<u32> key;
    };

    struct SpatialNavigatorConfig {
        /// How much a sideways offset costs against distance along the direction: higher keeps moves in a straight line.
        f32 cross_axis_weight = 2.0f;
        /// A move past the last control goes to the farthest one on the opposite side instead of staying.
        bool wrap = false;
        /// An application's rule, asked before the default; see `NavChoice`.
        std::function<std::optional<NavChoice>(const NavQuery &)> override_move;
    };

    /// Moves between controls by where they are, not by the order they were built in: the nearest control in the direction pushed wins, with
    /// controls straight ahead preferred over ones off to the side. No state; the caller keeps the current key.
    class SpatialNavigator {
      public:
        SpatialNavigator() = default;
        explicit SpatialNavigator(SpatialNavigatorConfig config) : config_(std::move(config)) {}

        [[nodiscard]] SpatialNavigatorConfig &config() noexcept { return config_; }
        [[nodiscard]] const SpatialNavigatorConfig &config() const noexcept { return config_; }

        /// The key to move to, or empty to stay. With no `current`, picks the control nearest `from`.
        [[nodiscard]] std::optional<u32> pick(const NavQuery &query) const;

      private:
        SpatialNavigatorConfig config_;
    };

} // namespace SFT::UI
