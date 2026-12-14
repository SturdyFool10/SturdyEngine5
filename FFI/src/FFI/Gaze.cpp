/// C ABI for gaze and foveation (`Gaze::global_service`, `Gaze::build_rate_map`): read the gaze of whichever tracker is live, feed a host's own tracker into the
/// same service, convert a gaze into a view's space, and build the shading-rate map foveated rendering needs. Thin: the logic lives in the Gaze package.

#include <Foundation/Foundation.hpp>

#include <cmath>
#include <cstring>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <Gaze/Gaze.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace G = SFT::Gaze;

    using SFT::Ffi::guarded;
    using SFT::Ffi::set_error;

    [[nodiscard]] SturdyResult invalid(const char *what) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, what); }

    [[nodiscard]] glm::vec3 to_vec3(const float *values) noexcept { return glm::vec3(values[0], values[1], values[2]); }

    void write_vec3(float *out, glm::vec3 value) noexcept {
        out[0] = value.x;
        out[1] = value.y;
        out[2] = value.z;
    }

    [[nodiscard]] glm::mat4 to_mat4(const float *values) noexcept {
        glm::mat4 matrix;
        std::memcpy(&matrix[0][0], values, sizeof(float) * 16);
        return matrix;
    }

    [[nodiscard]] bool finite3(const float *values) noexcept { return std::isfinite(values[0]) && std::isfinite(values[1]) && std::isfinite(values[2]); }

    [[nodiscard]] G::EyeGaze to_native(const SturdyGazeEye &eye) noexcept {
        G::EyeGaze native;
        native.valid = eye.valid != STURDY_FALSE;
        native.origin = to_vec3(eye.origin);
        native.direction = to_vec3(eye.direction);
        native.openness = eye.openness;
        native.pupil_diameter_mm = eye.pupil_diameter_mm;
        return native;
    }

    void to_foreign(const G::EyeGaze &native, SturdyGazeEye *eye) noexcept {
        std::memset(eye, 0, sizeof(*eye));
        write_vec3(eye->origin, native.origin);
        write_vec3(eye->direction, native.direction);
        eye->openness = native.openness;
        eye->pupil_diameter_mm = native.pupil_diameter_mm;
        eye->valid = native.valid ? STURDY_TRUE : STURDY_FALSE;
    }

    /// Whether every float a sample carries is finite: a NaN direction would poison the filter for every later sample.
    [[nodiscard]] bool finite_sample(const SturdyGazeSample &sample) noexcept {
        const SturdyGazeEye *eyes[] = {&sample.left, &sample.right, &sample.combined};
        for (const SturdyGazeEye *eye : eyes) {
            if (!finite3(eye->origin) || !finite3(eye->direction) || !std::isfinite(eye->openness) || !std::isfinite(eye->pupil_diameter_mm)) {
                return false;
            }
        }
        return std::isfinite(sample.screen_point[0]) && std::isfinite(sample.screen_point[1]) && std::isfinite(sample.convergence_distance_m) &&
               std::isfinite(sample.confidence);
    }

    [[nodiscard]] G::GazeSample to_native(const SturdyGazeSample &sample) noexcept {
        G::GazeSample native;
        native.source = static_cast<G::SourceKind>(sample.source);
        native.space = static_cast<G::Space>(sample.space);
        native.timestamp_ns = sample.timestamp_ns;
        native.valid = sample.valid != STURDY_FALSE;
        native.confidence = sample.confidence;
        native.left = to_native(sample.left);
        native.right = to_native(sample.right);
        native.combined = to_native(sample.combined);
        native.screen_point = glm::vec2(sample.screen_point[0], sample.screen_point[1]);
        native.has_screen_point = sample.has_screen_point != STURDY_FALSE;
        native.display_id = sample.display_id;
        native.convergence_distance_m = sample.convergence_distance_m;
        native.blink = sample.blink != STURDY_FALSE;
        return native;
    }

    void to_foreign(const G::GazeSample &native, SturdyGazeSample *sample) noexcept {
        std::memset(sample, 0, sizeof(*sample));
        sample->struct_size = static_cast<uint32_t>(sizeof(SturdyGazeSample));
        sample->source = static_cast<SturdyGazeSource>(native.source);
        sample->space = static_cast<SturdyGazeSpace>(native.space);
        sample->display_id = native.display_id;
        sample->timestamp_ns = native.timestamp_ns;
        to_foreign(native.left, &sample->left);
        to_foreign(native.right, &sample->right);
        to_foreign(native.combined, &sample->combined);
        sample->screen_point[0] = native.screen_point.x;
        sample->screen_point[1] = native.screen_point.y;
        sample->convergence_distance_m = native.convergence_distance_m;
        sample->confidence = native.confidence;
        sample->valid = native.valid ? STURDY_TRUE : STURDY_FALSE;
        sample->has_screen_point = native.has_screen_point ? STURDY_TRUE : STURDY_FALSE;
        sample->blink = native.blink ? STURDY_TRUE : STURDY_FALSE;
    }

    [[nodiscard]] G::ViewOptics to_native(const SturdyViewOptics &optics) noexcept {
        G::ViewOptics native;
        native.tan_left = optics.tan_left;
        native.tan_right = optics.tan_right;
        native.tan_up = optics.tan_up;
        native.tan_down = optics.tan_down;
        native.width_px = optics.width_px;
        native.height_px = optics.height_px;
        return native;
    }

    void to_foreign(const G::ViewOptics &native, SturdyViewOptics *optics) noexcept {
        optics->struct_size = static_cast<uint32_t>(sizeof(SturdyViewOptics));
        optics->tan_left = native.tan_left;
        optics->tan_right = native.tan_right;
        optics->tan_up = native.tan_up;
        optics->tan_down = native.tan_down;
        optics->width_px = native.width_px;
        optics->height_px = native.height_px;
    }

    [[nodiscard]] SturdyFoveationRing to_foreign(const G::FoveationRing &ring) noexcept {
        SturdyFoveationRing out{};
        out.radius_deg = ring.radius_deg;
        out.log2_width = ring.log2_width;
        out.log2_height = ring.log2_height;
        return out;
    }

    [[nodiscard]] G::FoveationRing to_native(const SturdyFoveationRing &ring) noexcept { return G::FoveationRing{ring.radius_deg, ring.log2_width, ring.log2_height}; }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_gaze_sample_init(SturdyGazeSample *sample) {
    return guarded([&]() -> SturdyResult {
        if (sample == nullptr) return invalid("sample must not be null");
        G::GazeSample neutral;
        neutral.source = G::SourceKind::External;
        to_foreign(neutral, sample);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_get_state(SturdyGazeState *out_state) {
    return guarded([&]() -> SturdyResult {
        if (out_state == nullptr) return invalid("out_state must not be null");
        if (out_state->struct_size < sizeof(SturdyGazeState)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "out_state->struct_size is too small");
        const G::GazeState state = G::global_service().snapshot();
        std::memset(out_state, 0, sizeof(*out_state));
        out_state->struct_size = static_cast<uint32_t>(sizeof(SturdyGazeState));
        out_state->eye_state = static_cast<SturdyEyeState>(state.eye_state);
        to_foreign(state.sample, &out_state->sample);
        out_state->sample_time_ns = state.sample_time_ns;
        out_state->age_ns = state.age_ns;
        out_state->sequence = state.sequence;
        out_state->angular_velocity_dps = state.angular_velocity_dps;
        out_state->fixation_duration_s = state.fixation_duration_s;
        write_vec3(out_state->direction_rate, state.direction_rate);
        out_state->available = state.available ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_submit(const SturdyGazeSample *sample) {
    return guarded([&]() -> SturdyResult {
        if (sample == nullptr) return invalid("sample must not be null");
        if (sample->struct_size < sizeof(SturdyGazeSample)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "sample->struct_size is too small");
        if (!finite_sample(*sample)) return invalid("a gaze sample must not contain NaN or infinity");
        if (static_cast<uint32_t>(sample->space) > static_cast<uint32_t>(STURDY_GAZE_SPACE_WORLD)) return invalid("unknown gaze space");
        G::external_provider()->submit(to_native(*sample));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_enable_tobii(const char *library_path, uint32_t display_id, int32_t field_of_use, SturdyBool *out_enabled) {
    return guarded([&]() -> SturdyResult {
        if (field_of_use != 1 && field_of_use != 2) return invalid("field_of_use must be 1 (interactive) or 2 (analytical)");
        G::TobiiConfig config;
        if (library_path != nullptr) config.library_path = library_path;
        config.display_id = display_id;
        config.field_of_use = field_of_use;
        std::string why;
        const G::ProviderId id = G::enable_tobii_display_tracker(G::global_service(), config, &why);
        if (!id.valid()) {
            SFT::Foundation::log_info("Tobii eye tracker not enabled: {}", why);
        }
        if (out_enabled != nullptr) *out_enabled = id.valid() ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_to_world(const SturdyGazeSample *sample, const float *space_to_world, float *out_origin, float *out_direction,
                                                  SturdyBool *out_ok) {
    return guarded([&]() -> SturdyResult {
        if (sample == nullptr || space_to_world == nullptr || out_origin == nullptr || out_direction == nullptr || out_ok == nullptr) {
            return invalid("sample, space_to_world and every output must not be null");
        }
        if (sample->struct_size < sizeof(SturdyGazeSample)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "sample->struct_size is too small");
        if (!finite_sample(*sample)) return invalid("a gaze sample must not contain NaN or infinity");
        const G::WorldRay world = G::to_world(to_native(*sample), to_mat4(space_to_world));
        *out_ok = world.ok ? STURDY_TRUE : STURDY_FALSE;
        write_vec3(out_origin, world.ray.origin);
        write_vec3(out_direction, world.ray.direction);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_direction_in_view(const SturdyGazeSample *sample, const float *space_to_view, float fallback_distance_m,
                                                           float *out_direction) {
    return guarded([&]() -> SturdyResult {
        if (sample == nullptr || space_to_view == nullptr || out_direction == nullptr) return invalid("sample, space_to_view and out_direction must not be null");
        if (sample->struct_size < sizeof(SturdyGazeSample)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "sample->struct_size is too small");
        if (!finite_sample(*sample) || !std::isfinite(fallback_distance_m)) return invalid("a gaze sample must not contain NaN or infinity");
        write_vec3(out_direction, G::gaze_direction_in_view(to_native(*sample), to_mat4(space_to_view), fallback_distance_m));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_view_optics_from_display(float width_mm, float height_mm, float viewing_distance_mm, uint32_t width_px, uint32_t height_px,
                                                             SturdyViewOptics *out_optics) {
    return guarded([&]() -> SturdyResult {
        if (out_optics == nullptr) return invalid("out_optics must not be null");
        if (!(width_mm > 0.0f) || !(height_mm > 0.0f) || !(viewing_distance_mm > 0.0f) || width_px == 0 || height_px == 0) {
            return invalid("display size, distance and resolution must be positive");
        }
        G::DisplayGeometry display;
        display.width_mm = width_mm;
        display.height_mm = height_mm;
        display.viewing_distance_mm = viewing_distance_mm;
        display.width_px = width_px;
        display.height_px = height_px;
        to_foreign(G::optics_from_display(display), out_optics);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_view_optics_from_fov(float angle_left, float angle_right, float angle_up, float angle_down, uint32_t width_px, uint32_t height_px,
                                                         SturdyViewOptics *out_optics) {
    return guarded([&]() -> SturdyResult {
        if (out_optics == nullptr) return invalid("out_optics must not be null");
        if (!(angle_right > angle_left) || !(angle_up > angle_down) || width_px == 0 || height_px == 0) return invalid("the field of view and size must be positive");
        to_foreign(G::optics_from_fov(angle_left, angle_right, angle_up, angle_down, width_px, height_px), out_optics);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_foveation_config_init(SturdyFoveationConfig *config) {
    return guarded([&]() -> SturdyResult {
        if (config == nullptr) return invalid("config must not be null");
        const G::FoveationConfig native;
        std::memset(config, 0, sizeof(*config));
        config->struct_size = static_cast<uint32_t>(sizeof(SturdyFoveationConfig));
        for (std::size_t i = 0; i < native.rings.size(); ++i) {
            config->rings[i] = to_foreign(native.rings[i]);
        }
        config->periphery = to_foreign(native.periphery);
        config->max_log2 = native.max_log2;
        config->tracking_error_deg = native.tracking_error_deg;
        config->latency_ms = native.latency_ms;
        config->saccade_scale = native.saccade_scale;
        config->fallback_scale = native.fallback_scale;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_foveation_build_rate_map(const SturdyViewOptics *optics, uint32_t tile_width_px, uint32_t tile_height_px,
                                                             const float *gaze_direction, SturdyEyeState eye_state, float angular_velocity_dps,
                                                             const SturdyFoveationConfig *config, uint8_t *out_texels, uint64_t texel_capacity,
                                                             uint32_t *out_tiles_x, uint32_t *out_tiles_y, float *out_relative_cost) {
    return guarded([&]() -> SturdyResult {
        if (optics == nullptr || config == nullptr) return invalid("optics and config must not be null");
        if (optics->struct_size < sizeof(SturdyViewOptics) || config->struct_size < sizeof(SturdyFoveationConfig)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a struct_size is too small");
        }
        if (optics->width_px == 0 || optics->height_px == 0 || tile_width_px == 0 || tile_height_px == 0) return invalid("sizes must be positive");
        if (!(optics->tan_right > optics->tan_left) || !(optics->tan_up > optics->tan_down)) return invalid("the optics' edges are inverted");
        if (static_cast<uint32_t>(eye_state) > static_cast<uint32_t>(STURDY_EYE_STATE_PURSUIT)) return invalid("unknown eye state");
        if (gaze_direction != nullptr && !finite3(gaze_direction)) return invalid("gaze_direction must be finite");
        if (!std::isfinite(angular_velocity_dps)) return invalid("angular_velocity_dps must be finite");

        G::FoveationConfig native;
        for (std::size_t i = 0; i < native.rings.size(); ++i) {
            native.rings[i] = to_native(config->rings[i]);
        }
        native.periphery = to_native(config->periphery);
        native.max_log2 = config->max_log2;
        native.tracking_error_deg = config->tracking_error_deg;
        native.latency_ms = config->latency_ms;
        native.saccade_scale = config->saccade_scale;
        native.fallback_scale = config->fallback_scale;

        G::FoveationInput input;
        input.gaze_valid = gaze_direction != nullptr;
        if (gaze_direction != nullptr) {
            input.gaze_direction = to_vec3(gaze_direction);
        }
        input.eye_state = static_cast<G::EyeState>(eye_state);
        input.angular_velocity_dps = angular_velocity_dps;

        const G::RateMap map = G::build_rate_map(to_native(*optics), tile_width_px, tile_height_px, input, native);
        if (out_tiles_x != nullptr) *out_tiles_x = map.tiles_x;
        if (out_tiles_y != nullptr) *out_tiles_y = map.tiles_y;
        if (out_relative_cost != nullptr) *out_relative_cost = G::relative_shading_cost(map);
        if (out_texels == nullptr) return STURDY_OK;
        if (texel_capacity < map.texels.size()) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_texels is too small for the rate map");
        std::memcpy(out_texels, map.texels.data(), map.texels.size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_foveation_plan_views(const SturdyFoveationTarget *targets, uint32_t target_count, const SturdyGazeSample *sample,
                                                         SturdyEyeState eye_state, float angular_velocity_dps, const SturdyFoveationConfig *config,
                                                         uint32_t tile_width_px, uint32_t tile_height_px, SturdyBool layered_rate_images, float fallback_distance_m,
                                                         uint8_t *out_texels, uint64_t texel_capacity, uint32_t *out_map_count, uint64_t *out_total_texels) {
    return guarded([&]() -> SturdyResult {
        if (targets == nullptr || sample == nullptr || config == nullptr) return invalid("targets, sample and config must not be null");
        if (target_count == 0 || target_count > 4) return invalid("target_count must be 1 to 4");
        if (sample->struct_size < sizeof(SturdyGazeSample) || config->struct_size < sizeof(SturdyFoveationConfig)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a struct_size is too small");
        }
        if (tile_width_px == 0 || tile_height_px == 0) return invalid("tile sizes must be positive");
        if (!finite_sample(*sample) || !std::isfinite(angular_velocity_dps) || !std::isfinite(fallback_distance_m)) return invalid("sample and numbers must be finite");
        if (static_cast<uint32_t>(eye_state) > static_cast<uint32_t>(STURDY_EYE_STATE_PURSUIT)) return invalid("unknown eye state");

        std::vector<G::ViewFoveationTarget> native_targets;
        for (uint32_t i = 0; i < target_count; ++i) {
            const SturdyFoveationTarget &target = targets[i];
            if (target.struct_size < sizeof(SturdyFoveationTarget) || target.optics.struct_size < sizeof(SturdyViewOptics)) {
                return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a target's struct_size is too small");
            }
            if (target.optics.width_px == 0 || target.optics.height_px == 0 || !(target.optics.tan_right > target.optics.tan_left) ||
                !(target.optics.tan_up > target.optics.tan_down)) {
                return invalid("a target's optics are empty or inverted");
            }
            for (const float value : target.space_to_view) {
                if (!std::isfinite(value)) return invalid("space_to_view must be finite");
            }
            native_targets.push_back(G::ViewFoveationTarget{to_native(target.optics), to_mat4(target.space_to_view)});
        }

        G::FoveationConfig native_config;
        for (std::size_t i = 0; i < native_config.rings.size(); ++i) {
            native_config.rings[i] = to_native(config->rings[i]);
        }
        native_config.periphery = to_native(config->periphery);
        native_config.max_log2 = config->max_log2;
        native_config.tracking_error_deg = config->tracking_error_deg;
        native_config.latency_ms = config->latency_ms;
        native_config.saccade_scale = config->saccade_scale;
        native_config.fallback_scale = config->fallback_scale;

        G::RatePlanOptions options;
        options.tile_width_px = tile_width_px;
        options.tile_height_px = tile_height_px;
        options.layered_rate_images = layered_rate_images != STURDY_FALSE;
        options.fallback_distance_m = fallback_distance_m;

        const G::RatePlan plan = G::plan_view_rate_maps(native_targets, to_native(*sample), static_cast<G::EyeState>(eye_state), angular_velocity_dps, native_config, options);
        std::uint64_t total = 0;
        for (const G::RateMap &map : plan.maps) {
            total += map.texels.size();
        }
        if (out_map_count != nullptr) *out_map_count = static_cast<uint32_t>(plan.maps.size());
        if (out_total_texels != nullptr) *out_total_texels = total;
        if (out_texels == nullptr) return STURDY_OK;
        if (texel_capacity < total) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_texels is too small for the rate maps");
        std::uint64_t offset = 0;
        for (const G::RateMap &map : plan.maps) {
            std::memcpy(out_texels + offset, map.texels.data(), map.texels.size());
            offset += map.texels.size();
        }
        return STURDY_OK;
    });
}

} // extern "C"
