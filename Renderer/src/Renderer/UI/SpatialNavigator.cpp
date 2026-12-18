#include <Renderer/UI/SpatialNavigator.hpp>

#include <cmath>
#include <limits>

namespace SFT::UI {

    namespace {
        glm::vec2 center_of(const InteractionTarget &target) { return target.box.position + target.box.size * 0.5f; }

        glm::vec2 axis_of(NavDirection direction) {
            switch (direction) {
                case NavDirection::Up: return {0.0f, -1.0f};
                case NavDirection::Down: return {0.0f, 1.0f};
                case NavDirection::Left: return {-1.0f, 0.0f};
                case NavDirection::Right: return {1.0f, 0.0f};
            }
            return {0.0f, 1.0f};
        }

        /// The gap between two ranges: 0 when they overlap.
        f32 gap(f32 a_min, f32 a_max, f32 b_min, f32 b_max) { return std::max({0.0f, b_min - a_max, a_min - b_max}); }
    } // namespace

    std::optional<u32> SpatialNavigator::pick(const NavQuery &query) const {
        if (config_.override_move) {
            if (const std::optional<NavChoice> choice = config_.override_move(query)) {
                return choice->key;
            }
        }
        if (query.targets.empty()) {
            return std::nullopt;
        }
        const InteractionTarget *current = nullptr;
        if (query.current) {
            for (const InteractionTarget &target : query.targets) {
                if (target.key == *query.current) {
                    current = &target;
                    break;
                }
            }
        }
        const glm::vec2 origin = current != nullptr ? center_of(*current) : query.from;

        // No cursor on a control yet: land on the nearest one.
        if (current == nullptr) {
            const InteractionTarget *nearest = nullptr;
            f32 best = std::numeric_limits<f32>::max();
            for (const InteractionTarget &target : query.targets) {
                const glm::vec2 offset = center_of(target) - origin;
                const f32 distance = glm::dot(offset, offset);
                if (distance < best) {
                    best = distance;
                    nearest = &target;
                }
            }
            return nearest != nullptr ? std::optional<u32>{nearest->key} : std::nullopt;
        }

        const glm::vec2 axis = axis_of(query.direction);
        const bool horizontal = axis.x != 0.0f;
        const InteractionTarget *best_target = nullptr;
        f32 best_score = std::numeric_limits<f32>::max();
        const InteractionTarget *far_target = nullptr;
        f32 far_along = -std::numeric_limits<f32>::max();
        for (const InteractionTarget &target : query.targets) {
            if (target.key == current->key) continue;
            const glm::vec2 offset = center_of(target) - origin;
            const f32 along = glm::dot(offset, axis);
            const f32 across = std::abs(horizontal ? offset.y : offset.x);
            // How far the two boxes are apart across the direction: controls in a row/column beat ones that merely have a closer center.
            const f32 miss = horizontal ? gap(current->box.position.y, current->box.position.y + current->box.size.y, target.box.position.y,
                                              target.box.position.y + target.box.size.y)
                                        : gap(current->box.position.x, current->box.position.x + current->box.size.x, target.box.position.x,
                                              target.box.position.x + target.box.size.x);
            // For wrapping: the one farthest the opposite way.
            const f32 behind = -along - miss * config_.cross_axis_weight;
            if (behind > far_along) {
                far_along = behind;
                far_target = &target;
            }
            if (along <= 0.5f) continue;
            const f32 score = along + (across * 0.25f + miss) * config_.cross_axis_weight;
            if (score < best_score) {
                best_score = score;
                best_target = &target;
            }
        }
        if (best_target != nullptr) return best_target->key;
        if (config_.wrap && far_target != nullptr) return far_target->key;
        return std::nullopt;
    }

} // namespace SFT::UI
