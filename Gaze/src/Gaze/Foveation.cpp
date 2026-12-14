#include <Gaze/Foveation.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace SFT::Gaze {

    void build_rate_map_into(RateMap &map, const ViewOptics &optics, u32 tile_width_px, u32 tile_height_px, const FoveationInput &input, const FoveationConfig &config) {
        map.tile_width_px = std::max(tile_width_px, 1u);
        map.tile_height_px = std::max(tile_height_px, 1u);
        map.tiles_x = (optics.width_px + map.tile_width_px - 1) / map.tile_width_px;
        map.tiles_y = (optics.height_px + map.tile_height_px - 1) / map.tile_height_px;
        map.texels.assign(static_cast<usize>(map.tiles_x) * map.tiles_y, RateMap::pack(0, 0));
        if (config.max_log2 == 0) {
            return;
        }

        // The profile's centre: the gaze when it is trustworthy, else the middle of the view.
        const bool tracked = input.gaze_valid && input.eye_state != EyeState::Lost && input.eye_state != EyeState::Blink;
        glm::vec3 centre = input.gaze_direction;
        f32 scale = 1.0f;
        if (!tracked) {
            centre = direction_from_pixel(optics, glm::vec2(0.5f * static_cast<f32>(optics.width_px), 0.5f * static_cast<f32>(optics.height_px)));
            scale = config.fallback_scale;
        } else if (input.eye_state == EyeState::Saccade) {
            scale = config.saccade_scale;
        }
        const f32 centre_length = glm::length(centre);
        centre = centre_length > 1e-6f ? centre / centre_length : glm::vec3(0.0f, 0.0f, -1.0f);
        // The eye may have moved on by the time the frame is shown: widen by the distance it covers in the latency, and by the tracker's own error.
        const f32 margin_deg = (tracked ? config.tracking_error_deg + input.angular_velocity_dps * config.latency_ms * 1e-3f : 0.0f);

        // A tile is in a ring when its angle from the gaze is within the ring's radius, i.e. when the cosine of that angle is at least the cosine of the radius
        // (cosine falls as the angle grows). Comparing cosines needs no arccosine per tile, which is what made this the costliest per-frame loop of the gaze code.
        constexpr usize max_rings = std::tuple_size_v<decltype(config.rings)>;
        std::array<f32, max_rings> ring_cos{};
        std::array<u8, max_rings> ring_rate{};
        for (usize i = 0; i < max_rings; ++i) {
            const f32 radius = std::clamp(config.rings[i].radius_deg * scale + margin_deg, 0.0f, 180.0f);
            ring_cos[i] = std::cos(glm::radians(radius));
            ring_rate[i] = RateMap::pack(std::min(config.rings[i].log2_width, config.max_log2), std::min(config.rings[i].log2_height, config.max_log2));
        }
        const u8 periphery_rate = RateMap::pack(std::min(config.periphery.log2_width, config.max_log2), std::min(config.periphery.log2_height, config.max_log2));

        // Pixel to tangent coordinates: tan_x is constant down a column, tan_y along a row.
        const f32 inverse_width = 1.0f / static_cast<f32>(optics.width_px);
        const f32 inverse_height = 1.0f / static_cast<f32>(optics.height_px);
        const f32 tan_x_span = optics.tan_right - optics.tan_left;
        const f32 tan_y_span = optics.tan_down - optics.tan_up;
        u8 *texel = map.texels.data();
        for (u32 ty = 0; ty < map.tiles_y; ++ty) {
            const f32 py = std::min((static_cast<f32>(ty) + 0.5f) * static_cast<f32>(map.tile_height_px), static_cast<f32>(optics.height_px));
            const f32 tan_y = optics.tan_up + tan_y_span * (py * inverse_height);
            for (u32 tx = 0; tx < map.tiles_x; ++tx) {
                const f32 px = std::min((static_cast<f32>(tx) + 0.5f) * static_cast<f32>(map.tile_width_px), static_cast<f32>(optics.width_px));
                const f32 tan_x = optics.tan_left + tan_x_span * (px * inverse_width);
                // dot(normalize(tan_x, tan_y, -1), centre)
                const f32 cosine = (tan_x * centre.x + tan_y * centre.y - centre.z) / std::sqrt(tan_x * tan_x + tan_y * tan_y + 1.0f);
                u8 rate = periphery_rate;
                for (usize i = 0; i < max_rings; ++i) {
                    if (cosine >= ring_cos[i]) {
                        rate = ring_rate[i];
                        break;
                    }
                }
                *texel++ = rate;
            }
        }
    }

    RateMap build_rate_map(const ViewOptics &optics, u32 tile_width_px, u32 tile_height_px, const FoveationInput &input, const FoveationConfig &config) {
        RateMap map;
        build_rate_map_into(map, optics, tile_width_px, tile_height_px, input, config);
        return map;
    }

    f32 relative_shading_cost(const RateMap &map) noexcept {
        if (map.texels.empty()) {
            return 1.0f;
        }
        f64 total = 0.0;
        for (const u8 texel : map.texels) {
            total += 1.0 / static_cast<f64>((1u << RateMap::log2_width_of(texel)) * (1u << RateMap::log2_height_of(texel)));
        }
        return static_cast<f32>(total / static_cast<f64>(map.texels.size()));
    }

    glm::vec3 gaze_direction_in_view(const GazeSample &sample, const glm::mat4 &space_to_view, f32 fallback_distance_m) noexcept {
        if (!sample.valid || !sample.combined.valid) {
            return glm::vec3(0.0f, 0.0f, -1.0f);
        }
        const f32 distance = sample.convergence_distance_m > 0.0f ? sample.convergence_distance_m : fallback_distance_m;
        if (!(distance > 0.0f)) {
            // No usable depth: the fixation is treated as infinitely far, so the direction rotates into the view unchanged by where the view's origin is.
            const glm::vec3 rotated = glm::vec3(space_to_view * glm::vec4(sample.combined.direction, 0.0f));
            const f32 rotated_length = glm::length(rotated);
            return rotated_length > 1e-6f ? rotated / rotated_length : glm::vec3(0.0f, 0.0f, -1.0f);
        }
        const glm::vec3 point = sample.combined.origin + sample.combined.direction * distance;
        const glm::vec3 in_view = glm::vec3(space_to_view * glm::vec4(point, 1.0f));
        const f32 length = glm::length(in_view);
        return length > 1e-6f ? in_view / length : glm::vec3(0.0f, 0.0f, -1.0f);
    }

    RateMap merge_finest(std::span<const RateMap> maps) {
        if (maps.empty()) {
            return {};
        }
        for (const RateMap &map : maps) {
            if (map.tiles_x != maps[0].tiles_x || map.tiles_y != maps[0].tiles_y || map.texels.size() != maps[0].texels.size()) {
                return {};
            }
        }
        RateMap merged = maps[0];
        const auto area = [](u8 texel) { return (1u << RateMap::log2_width_of(texel)) * (1u << RateMap::log2_height_of(texel)); };
        for (usize i = 0; i < merged.texels.size(); ++i) {
            for (const RateMap &map : maps) {
                if (area(map.texels[i]) < area(merged.texels[i])) {
                    merged.texels[i] = map.texels[i];
                }
            }
        }
        return merged;
    }

    RatePlan plan_view_rate_maps(std::span<const ViewFoveationTarget> targets, const GazeSample &sample, EyeState eye_state, f32 angular_velocity_dps,
                                 const FoveationConfig &config, const RatePlanOptions &options) {
        RatePlan plan;
        const bool tracked = sample.valid && sample.combined.valid && sample.space != Space::Screen;
        for (const ViewFoveationTarget &target : targets) {
            FoveationInput input;
            input.gaze_valid = tracked;
            input.eye_state = eye_state;
            input.angular_velocity_dps = angular_velocity_dps;
            if (tracked) {
                input.gaze_direction = gaze_direction_in_view(sample, target.space_to_view, options.fallback_distance_m);
                plan.gaze_directions.push_back(input.gaze_direction);
            }
            plan.maps.push_back(build_rate_map(target.optics, options.tile_width_px, options.tile_height_px, input, config));
        }
        if (!options.layered_rate_images && plan.maps.size() > 1) {
            RateMap merged = merge_finest(plan.maps);
            if (!merged.texels.empty()) {
                plan.maps.assign(1, std::move(merged));
                plan.merged = true;
            }
        }
        return plan;
    }

} // namespace SFT::Gaze
