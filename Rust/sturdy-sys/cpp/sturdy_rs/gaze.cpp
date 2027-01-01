#include "sturdy_rs/gaze.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <Async/Mutex.hpp>
#include <Gaze/Gaze.hpp>

#include "sturdy_rs/gaze_bridge.h"

namespace sturdy_rs::gaze {

    namespace {

        namespace G = SFT::Gaze;

        [[nodiscard]] glm::vec3 vec3(const std::array<float, 3> &v) noexcept { return {v[0], v[1], v[2]}; }
        [[nodiscard]] std::array<float, 3> array3(const glm::vec3 &v) noexcept { return {v.x, v.y, v.z}; }
        [[nodiscard]] glm::mat4 mat4(const std::array<float, 16> &m) noexcept {
            glm::mat4 out;
            std::memcpy(&out, m.data(), sizeof(out));
            return out;
        }

        template <std::size_t N>
        [[nodiscard]] bool finite(const std::array<float, N> &values) noexcept {
            return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
        }

        [[nodiscard]] bool finite(const GazeEyeDesc &eye) noexcept {
            return finite(eye.origin) && finite(eye.direction) && std::isfinite(eye.openness) && std::isfinite(eye.pupil_diameter_mm);
        }

        /// A NaN direction would poison the filter for every later sample, so a sample with any is refused.
        [[nodiscard]] bool finite(const GazeSampleDesc &sample) noexcept {
            return finite(sample.left) && finite(sample.right) && finite(sample.combined) && finite(sample.screen_point) &&
                   std::isfinite(sample.convergence_distance_m) && std::isfinite(sample.confidence);
        }

        [[nodiscard]] G::EyeGaze to_native(const GazeEyeDesc &eye) noexcept {
            G::EyeGaze out;
            out.valid = eye.valid;
            out.origin = vec3(eye.origin);
            out.direction = vec3(eye.direction);
            out.openness = eye.openness;
            out.pupil_diameter_mm = eye.pupil_diameter_mm;
            return out;
        }

        [[nodiscard]] GazeEyeDesc to_bridge(const G::EyeGaze &eye) noexcept {
            return GazeEyeDesc{eye.valid, array3(eye.origin), array3(eye.direction), eye.openness, eye.pupil_diameter_mm};
        }

        [[nodiscard]] G::GazeSample to_native(const GazeSampleDesc &sample) noexcept {
            G::GazeSample out;
            out.source = static_cast<G::SourceKind>(std::min<std::uint32_t>(sample.source, static_cast<std::uint32_t>(G::SourceKind::External)));
            out.space = static_cast<G::Space>(std::min<std::uint32_t>(sample.space, static_cast<std::uint32_t>(G::Space::World)));
            out.timestamp_ns = sample.timestamp_ns;
            out.valid = sample.valid;
            out.confidence = sample.confidence;
            out.left = to_native(sample.left);
            out.right = to_native(sample.right);
            out.combined = to_native(sample.combined);
            out.screen_point = {sample.screen_point[0], sample.screen_point[1]};
            out.has_screen_point = sample.has_screen_point;
            out.display_id = sample.display_id;
            out.convergence_distance_m = sample.convergence_distance_m;
            out.blink = sample.blink;
            return out;
        }

        [[nodiscard]] GazeSampleDesc to_bridge(const G::GazeSample &sample) noexcept {
            GazeSampleDesc out{};
            out.source = static_cast<std::uint32_t>(sample.source);
            out.space = static_cast<std::uint32_t>(sample.space);
            out.display_id = sample.display_id;
            out.timestamp_ns = sample.timestamp_ns;
            out.valid = sample.valid;
            out.confidence = sample.confidence;
            out.left = to_bridge(sample.left);
            out.right = to_bridge(sample.right);
            out.combined = to_bridge(sample.combined);
            out.screen_point = {sample.screen_point.x, sample.screen_point.y};
            out.has_screen_point = sample.has_screen_point;
            out.convergence_distance_m = sample.convergence_distance_m;
            out.blink = sample.blink;
            return out;
        }

        [[nodiscard]] G::Capabilities to_native(const GazeCapabilitiesDesc &c) noexcept {
            G::Capabilities out;
            out.per_eye = c.per_eye;
            out.eye_openness = c.eye_openness;
            out.pupil_diameter = c.pupil_diameter;
            out.origin_3d = c.origin_3d;
            out.screen_point = c.screen_point;
            out.convergence_distance = c.convergence_distance;
            out.user_presence = c.user_presence;
            out.nominal_rate_hz = c.nominal_rate_hz;
            return out;
        }

        [[nodiscard]] GazeCapabilitiesDesc to_bridge(const G::Capabilities &c) noexcept {
            return GazeCapabilitiesDesc{c.per_eye, c.eye_openness, c.pupil_diameter, c.origin_3d, c.screen_point, c.convergence_distance, c.user_presence,
                                        c.nominal_rate_hz};
        }

        [[nodiscard]] G::EyeState eye_state_of(std::uint32_t value) noexcept {
            return static_cast<G::EyeState>(std::min<std::uint32_t>(value, static_cast<std::uint32_t>(G::EyeState::Pursuit)));
        }

        [[nodiscard]] G::FoveationConfig to_native(const FoveationConfigDesc &c) noexcept {
            G::FoveationConfig out;
            for (std::size_t i = 0; i < out.rings.size(); ++i) {
                out.rings[i] = G::FoveationRing{c.ring_radius_deg[i], c.ring_log2_width[i], c.ring_log2_height[i]};
            }
            out.periphery = G::FoveationRing{0.0f, c.periphery_log2_width, c.periphery_log2_height};
            out.max_log2 = c.max_log2;
            out.tracking_error_deg = c.tracking_error_deg;
            out.latency_ms = c.latency_ms;
            out.saccade_scale = c.saccade_scale;
            out.fallback_scale = c.fallback_scale;
            return out;
        }

        [[nodiscard]] RateMapDesc to_bridge(const G::RateMap &map) {
            RateMapDesc out{};
            out.tiles_x = map.tiles_x;
            out.tiles_y = map.tiles_y;
            out.tile_width_px = map.tile_width_px;
            out.tile_height_px = map.tile_height_px;
            for (const std::uint8_t texel : map.texels) {
                out.texels.push_back(texel);
            }
            return out;
        }

        /// A bridge map back to a native one; a map whose texel count does not match its size is refused (an empty map results).
        [[nodiscard]] G::RateMap to_native(const RateMapDesc &map) {
            G::RateMap out;
            if (static_cast<std::uint64_t>(map.tiles_x) * map.tiles_y != map.texels.size()) {
                return out;
            }
            out.tiles_x = map.tiles_x;
            out.tiles_y = map.tiles_y;
            out.tile_width_px = map.tile_width_px;
            out.tile_height_px = map.tile_height_px;
            out.texels.assign(map.texels.begin(), map.texels.end());
            return out;
        }

        [[nodiscard]] G::ViewOptics optics_of(float tan_left, float tan_right, float tan_up, float tan_down, std::uint32_t width_px, std::uint32_t height_px) noexcept {
            return G::ViewOptics{tan_left, tan_right, tan_up, tan_down, width_px, height_px};
        }

        [[nodiscard]] bool valid_optics(const G::ViewOptics &o) noexcept {
            return std::isfinite(o.tan_left) && std::isfinite(o.tan_right) && std::isfinite(o.tan_up) && std::isfinite(o.tan_down) && o.tan_right > o.tan_left &&
                   o.tan_up > o.tan_down && o.width_px != 0 && o.height_px != 0;
        }

        /// The push providers this bridge created, by service id; a provider the engine registered itself is not in here.
        [[nodiscard]] SFT::Async::Mutex<std::unordered_map<std::uint32_t, std::shared_ptr<G::PushProvider>>> &push_providers() {
            static auto *providers = new SFT::Async::Mutex<std::unordered_map<std::uint32_t, std::shared_ptr<G::PushProvider>>>();
            return *providers;
        }

    } // namespace

    GazeStateDesc gaze_get_state() {
        const G::GazeState state = G::global_service().snapshot();
        GazeStateDesc out{};
        out.available = state.available;
        out.sample = to_bridge(state.sample);
        out.active_id = state.active.value;
        out.active_name = rust::String::lossy(state.active_name);
        out.eye_state = static_cast<std::uint32_t>(state.eye_state);
        out.angular_velocity_dps = state.angular_velocity_dps;
        out.fixation_duration_s = state.fixation_duration_s;
        out.sample_time_ns = state.sample_time_ns;
        out.age_ns = state.age_ns;
        out.sequence = state.sequence;
        out.direction_rate = array3(state.direction_rate);
        return out;
    }

    void gaze_submit(const GazeSampleDesc &sample) {
        if (!finite(sample)) {
            return;
        }
        G::external_provider()->submit(to_native(sample));
    }

    bool gaze_enable_tobii(rust::Str library_path, std::uint32_t display_id, std::int32_t field_of_use, rust::String &why) {
        if (field_of_use != 1 && field_of_use != 2) {
            why = rust::String("field_of_use must be 1 (interactive) or 2 (analytical)");
            return false;
        }
        G::TobiiConfig config;
        config.library_path = std::string(library_path.data(), library_path.size());
        config.display_id = display_id;
        config.field_of_use = field_of_use;
        std::string reason;
        const G::ProviderId id = G::enable_tobii_display_tracker(G::global_service(), config, &reason);
        if (!id.valid()) {
            why = rust::String::lossy(reason);
        }
        return id.valid();
    }

    rust::Vec<GazeProviderInfoDesc> gaze_providers() {
        rust::Vec<GazeProviderInfoDesc> out;
        for (const G::Service::ProviderInfo &info : G::global_service().providers()) {
            GazeProviderInfoDesc row{};
            row.id = info.id.value;
            row.name = rust::String::lossy(info.name);
            row.kind = static_cast<std::uint32_t>(info.kind);
            row.capabilities = to_bridge(info.capabilities);
            row.status = static_cast<std::uint32_t>(info.status);
            row.priority = info.priority;
            row.active = info.active;
            row.age_ns = info.age_ns;
            out.push_back(std::move(row));
        }
        return out;
    }

    GazeServiceConfigDesc gaze_service_config() {
        const G::ServiceConfig &config = G::global_service().config();
        GazeServiceConfigDesc out{};
        out.stale_after_ns = config.stale_after_ns;
        out.smooth = config.smooth;
        out.min_cutoff_hz = config.filter.min_cutoff_hz;
        out.beta = config.filter.beta;
        out.derivative_cutoff_hz = config.filter.derivative_cutoff_hz;
        out.saccade_enter_dps = config.classifier.saccade_enter_dps;
        out.saccade_exit_dps = config.classifier.saccade_exit_dps;
        out.fixation_enter_dps = config.classifier.fixation_enter_dps;
        out.fixation_exit_dps = config.classifier.fixation_exit_dps;
        return out;
    }

    std::int64_t gaze_now_ns() { return G::Service::now_ns(); }

    std::uint32_t gaze_add_push_provider(rust::Str name, std::uint32_t kind, std::int32_t priority, const GazeCapabilitiesDesc &capabilities) {
        const auto source = static_cast<G::SourceKind>(std::min<std::uint32_t>(kind, static_cast<std::uint32_t>(G::SourceKind::External)));
        auto provider = std::make_shared<G::PushProvider>(std::string(name.data(), name.size()), source, to_native(capabilities));
        const G::ProviderId id = G::global_service().add_provider(provider, priority);
        if (!id.valid()) {
            return 0;
        }
        (*push_providers().lock())[id.value] = std::move(provider);
        return id.value;
    }

    bool gaze_push_submit(std::uint32_t provider, const GazeSampleDesc &sample) {
        if (!finite(sample)) {
            return false;
        }
        std::shared_ptr<G::PushProvider> target;
        {
            auto providers = push_providers().lock();
            const auto found = providers->find(provider);
            if (found == providers->end()) {
                return false;
            }
            target = found->second;
        }
        target->submit(to_native(sample));
        return true;
    }

    void gaze_remove_provider(std::uint32_t provider) {
        (*push_providers().lock()).erase(provider);
        G::global_service().remove_provider(G::ProviderId{provider});
    }

    GazeWorldRay gaze_to_world(const GazeSampleDesc &sample, std::array<float, 16> space_to_world) {
        GazeWorldRay out{};
        out.direction = {0.0f, 0.0f, -1.0f};
        if (!finite(sample) || !finite(space_to_world)) {
            return out;
        }
        const G::WorldRay ray = G::to_world(to_native(sample), mat4(space_to_world));
        out.ok = ray.ok;
        out.origin = array3(ray.ray.origin);
        out.direction = array3(ray.ray.direction);
        return out;
    }

    std::array<float, 3> gaze_direction_in_view(const GazeSampleDesc &sample, std::array<float, 16> space_to_view, float fallback_distance_m) {
        if (!finite(sample) || !finite(space_to_view) || !std::isfinite(fallback_distance_m)) {
            return {0.0f, 0.0f, -1.0f};
        }
        return array3(G::gaze_direction_in_view(to_native(sample), mat4(space_to_view), fallback_distance_m));
    }

    FoveationConfigDesc foveation_default_config() {
        const G::FoveationConfig native;
        FoveationConfigDesc out{};
        for (std::size_t i = 0; i < native.rings.size(); ++i) {
            out.ring_radius_deg[i] = native.rings[i].radius_deg;
            out.ring_log2_width[i] = native.rings[i].log2_width;
            out.ring_log2_height[i] = native.rings[i].log2_height;
        }
        out.periphery_log2_width = native.periphery.log2_width;
        out.periphery_log2_height = native.periphery.log2_height;
        out.max_log2 = native.max_log2;
        out.tracking_error_deg = native.tracking_error_deg;
        out.latency_ms = native.latency_ms;
        out.saccade_scale = native.saccade_scale;
        out.fallback_scale = native.fallback_scale;
        return out;
    }

    RateMapDesc foveation_build_rate_map(float tan_left, float tan_right, float tan_up, float tan_down, std::uint32_t width_px, std::uint32_t height_px,
                                         std::uint32_t tile_width_px, std::uint32_t tile_height_px, rust::Slice<const float> gaze_direction,
                                         std::uint32_t eye_state, float angular_velocity_dps, const FoveationConfigDesc &config) {
        const G::ViewOptics optics = optics_of(tan_left, tan_right, tan_up, tan_down, width_px, height_px);
        if (!valid_optics(optics) || tile_width_px == 0 || tile_height_px == 0 || !std::isfinite(angular_velocity_dps)) {
            return RateMapDesc{};
        }
        G::FoveationInput input;
        if (gaze_direction.size() >= 3 && std::isfinite(gaze_direction[0]) && std::isfinite(gaze_direction[1]) && std::isfinite(gaze_direction[2])) {
            input.gaze_valid = true;
            input.gaze_direction = {gaze_direction[0], gaze_direction[1], gaze_direction[2]};
        }
        input.eye_state = eye_state_of(eye_state);
        input.angular_velocity_dps = angular_velocity_dps;
        return to_bridge(G::build_rate_map(optics, tile_width_px, tile_height_px, input, to_native(config)));
    }

    RatePlanDesc foveation_plan_views(rust::Slice<const FoveationTargetDesc> targets, const GazeSampleDesc &sample, std::uint32_t eye_state,
                                      float angular_velocity_dps, const FoveationConfigDesc &config, std::uint32_t tile_width_px,
                                      std::uint32_t tile_height_px, bool layered_rate_images, float fallback_distance_m) {
        RatePlanDesc out{};
        if (targets.empty() || tile_width_px == 0 || tile_height_px == 0 || !finite(sample) || !std::isfinite(angular_velocity_dps) ||
            !std::isfinite(fallback_distance_m)) {
            return out;
        }
        std::vector<G::ViewFoveationTarget> native_targets;
        for (const FoveationTargetDesc &target : targets) {
            const G::ViewOptics optics = optics_of(target.tan_left, target.tan_right, target.tan_up, target.tan_down, target.width_px, target.height_px);
            if (!valid_optics(optics) || !finite(target.space_to_view)) {
                return out;
            }
            native_targets.push_back(G::ViewFoveationTarget{optics, mat4(target.space_to_view)});
        }
        G::RatePlanOptions options;
        options.tile_width_px = tile_width_px;
        options.tile_height_px = tile_height_px;
        options.layered_rate_images = layered_rate_images;
        options.fallback_distance_m = fallback_distance_m;
        const G::RatePlan plan =
            G::plan_view_rate_maps(native_targets, to_native(sample), eye_state_of(eye_state), angular_velocity_dps, to_native(config), options);
        out.merged = plan.merged;
        for (const G::RateMap &map : plan.maps) {
            out.maps.push_back(to_bridge(map));
        }
        for (const glm::vec3 &direction : plan.gaze_directions) {
            out.gaze_directions.push_back(direction.x);
            out.gaze_directions.push_back(direction.y);
            out.gaze_directions.push_back(direction.z);
        }
        return out;
    }

    RateMapDesc foveation_merge_finest(rust::Slice<const RateMapDesc> maps) {
        std::vector<G::RateMap> native;
        for (const RateMapDesc &map : maps) {
            native.push_back(to_native(map));
        }
        return to_bridge(G::merge_finest(native));
    }

    float foveation_relative_cost(const RateMapDesc &map) { return G::relative_shading_cost(to_native(map)); }

} // namespace sturdy_rs::gaze
