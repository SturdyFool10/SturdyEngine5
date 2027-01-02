/// C ABI for a few engine calls that sit beside the larger subsystems: transform propagation, camera history, live VR settings, and the gaze optics.
///
/// VR here is the control surface (turn it on and off, configure it, read its state) and the frame loop as poses (eye views and tracked hands). Input actions and
/// composition layers are not bound: `Engine::vr()` declares no actions, and the renderer draws no layers yet (see plans/binding-coverage-audit-2026-12.md).

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <Engine/Engine.hpp>
#include <Engine/VrHost.hpp>
#include <Engine/Transform.hpp>
#include <Gaze/Optics.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace E = SFT::Engine;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::resolve_engine;
    using SFT::Ffi::set_error;

    template <class Body>
    [[nodiscard]] SturdyResult with_engine(SturdyEngine engine, Body &&body) noexcept {
        return guarded([&]() -> SturdyResult {
            E::Engine *resolved = nullptr;
            const SturdyResult result = resolve_engine(engine, &resolved);
            if (result != STURDY_OK) {
                return result;
            }
            return body(*resolved);
        });
    }

    [[nodiscard]] SturdyResult invalid(const char *what) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, what); }

    void write_vec3(const glm::vec3 &value, float *out) noexcept {
        out[0] = value.x;
        out[1] = value.y;
        out[2] = value.z;
    }

    /// A pose as a position and an (x, y, z, w) quaternion.
    void write_pose(const SFT::XR::Pose &pose, float *position, float *orientation) noexcept {
        write_vec3(pose.position, position);
        orientation[0] = pose.orientation.x;
        orientation[1] = pose.orientation.y;
        orientation[2] = pose.orientation.z;
        orientation[3] = pose.orientation.w;
    }

    [[nodiscard]] std::vector<std::string> strings(const char *const *values, uint32_t count) {
        std::vector<std::string> out;
        for (uint32_t i = 0; values != nullptr && i < count; ++i) {
            if (values[i] != nullptr) {
                out.emplace_back(values[i]);
            }
        }
        return out;
    }

    [[nodiscard]] SFT::Gaze::ViewOptics to_native(const SturdyGazeViewOptics &o) noexcept {
        return {o.tan_left, o.tan_right, o.tan_up, o.tan_down, o.width_px, o.height_px};
    }
    [[nodiscard]] SturdyGazeViewOptics to_abi(const SFT::Gaze::ViewOptics &o) noexcept {
        return {o.tan_left, o.tan_right, o.tan_up, o.tan_down, o.width_px, o.height_px};
    }
    [[nodiscard]] SFT::Gaze::DisplayGeometry to_native(const SturdyGazeDisplayGeometry &d) noexcept {
        return {d.width_mm, d.height_mm, d.viewing_distance_mm, d.width_px, d.height_px};
    }
    [[nodiscard]] SFT::Gaze::DisplayRect to_native(const SturdyGazeDisplayRect &r) noexcept { return {r.x, r.y, r.width, r.height}; }

    [[nodiscard]] bool finite3(const float *v) noexcept { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }
    [[nodiscard]] bool finite2(const float *v) noexcept { return std::isfinite(v[0]) && std::isfinite(v[1]); }

    [[nodiscard]] int32_t level_to_abi(const std::optional<SFT::XR::PerfLevel> &level) noexcept {
        return level ? static_cast<int32_t>(*level) : -1;
    }
    [[nodiscard]] bool level_from_abi(int32_t value, std::optional<SFT::XR::PerfLevel> &out) noexcept {
        if (value < 0) {
            out.reset();
            return true;
        }
        if (value > static_cast<int32_t>(SFT::XR::PerfLevel::Boost)) {
            return false;
        }
        out = static_cast<SFT::XR::PerfLevel>(value);
        return true;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_engine_propagate_transforms(SturdyEngine engine, SturdyPropagationStats *out_stats) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        const E::PropagationStats stats = e.propagate_transforms();
        if (out_stats != nullptr) {
            *out_stats = {stats.roots, stats.children, stats.orphans, stats.cycles};
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_reset_camera_history(SturdyEngine engine, SturdySurface surface) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        e.reset_camera_history(SFT::Core::RenderSurfaceHandle{static_cast<SFT::WindowManager::WindowId>(surface.id)});
        return STURDY_OK;
    });
}

// -- VR ----------------------------------------------------------------------------------------------------------------------------------------------

SturdyResult STURDY_ABI_CALL sturdy_vr_settings_init(SturdyVrSettings *settings) {
    return guarded([&]() -> SturdyResult {
        if (settings == nullptr) {
            return invalid("settings must not be null");
        }
        const SFT::XR::VrSettings defaults;
        *settings = SturdyVrSettings{};
        settings->struct_size = sizeof(SturdyVrSettings);
        settings->enabled = defaults.enabled ? STURDY_TRUE : STURDY_FALSE;
        settings->enable_default_extensions = defaults.enable_default_extensions ? STURDY_TRUE : STURDY_FALSE;
        settings->render_scale = defaults.render_scale;
        settings->submit_depth = defaults.submit_depth ? STURDY_TRUE : STURDY_FALSE;
        settings->reference_space = static_cast<uint32_t>(defaults.reference_space);
        settings->blend_mode = static_cast<uint32_t>(defaults.blend_mode);
        settings->cpu_level = level_to_abi(defaults.cpu_level);
        settings->gpu_level = level_to_abi(defaults.gpu_level);
        settings->foveation = static_cast<uint32_t>(defaults.foveation);
        settings->foveation_level = static_cast<uint32_t>(defaults.foveation_level);
        settings->foveation_dynamic = defaults.foveation_dynamic ? STURDY_TRUE : STURDY_FALSE;
        settings->foveation_eye_tracked = defaults.foveation_eye_tracked ? STURDY_TRUE : STURDY_FALSE;
        settings->eye_gaze = defaults.eye_gaze ? STURDY_TRUE : STURDY_FALSE;
        settings->track_left_hand = defaults.track_left_hand ? STURDY_TRUE : STURDY_FALSE;
        settings->track_right_hand = defaults.track_right_hand ? STURDY_TRUE : STURDY_FALSE;
        settings->hand_motion_range = static_cast<uint32_t>(defaults.hand_motion_range);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_set_settings(SturdyEngine engine, const SturdyVrSettings *settings, SturdyVrApplyMode *out_mode, char *changes,
                                                    uint64_t changes_capacity, uint64_t *out_changes_length) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (settings == nullptr) {
            return invalid("settings must not be null");
        }
        if (settings->struct_size != sizeof(SturdyVrSettings)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyVrSettings::struct_size does not match this header");
        }
        if (settings->reference_space > static_cast<uint32_t>(SFT::XR::ReferenceSpace::LocalFloor) || settings->foveation > STURDY_VR_FOVEATION_RUNTIME ||
            settings->foveation_level > static_cast<uint32_t>(SFT::XR::FoveationLevel::High) || settings->hand_motion_range > 1 ||
            !std::isfinite(settings->render_scale) || settings->render_scale <= 0.0f) {
            return invalid("a VR setting is out of range");
        }
        if (settings->features == nullptr && settings->feature_count != 0) {
            return invalid("features is NULL but feature_count is not zero");
        }
        for (uint32_t i = 0; settings->features != nullptr && i < settings->feature_count; ++i) {
            if (settings->features[i] > static_cast<uint32_t>(SFT::XR::Feature::FrameSynthesis)) {
                return invalid("an unknown VR feature");
            }
        }
        // Start from what is set now, so a NULL feature list keeps its value.
        SFT::XR::VrSettings native = e.vr().settings();
        if (settings->features != nullptr) {
            native.features.clear();
            for (uint32_t i = 0; i < settings->feature_count; ++i) {
                native.features.push_back(static_cast<SFT::XR::Feature>(settings->features[i]));
            }
        }
        native.enabled = settings->enabled != STURDY_FALSE;
        if (settings->application_name != nullptr) {
            native.application_name = settings->application_name;
        }
        native.enable_default_extensions = settings->enable_default_extensions != STURDY_FALSE;
        native.disabled_extensions = strings(settings->disabled_extensions, settings->disabled_extension_count);
        native.opt_in_extensions = strings(settings->opt_in_extensions, settings->opt_in_extension_count);
        native.render_scale = settings->render_scale;
        native.submit_depth = settings->submit_depth != STURDY_FALSE;
        native.reference_space = static_cast<SFT::XR::ReferenceSpace>(settings->reference_space);
        native.blend_mode = static_cast<XrEnvironmentBlendMode>(settings->blend_mode);
        if (!level_from_abi(settings->cpu_level, native.cpu_level) || !level_from_abi(settings->gpu_level, native.gpu_level)) {
            return invalid("a performance level is out of range");
        }
        native.foveation = static_cast<SFT::XR::VrFoveationMode>(settings->foveation);
        native.foveation_level = static_cast<SFT::XR::FoveationLevel>(settings->foveation_level);
        native.foveation_dynamic = settings->foveation_dynamic != STURDY_FALSE;
        native.foveation_eye_tracked = settings->foveation_eye_tracked != STURDY_FALSE;
        native.eye_gaze = settings->eye_gaze != STURDY_FALSE;
        native.track_left_hand = settings->track_left_hand != STURDY_FALSE;
        native.track_right_hand = settings->track_right_hand != STURDY_FALSE;
        native.hand_motion_range = static_cast<SFT::XR::HandMotionRange>(settings->hand_motion_range);

        const auto report = e.vr().set_settings(native);
        if (!report) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, report.error().message.cpp_string());
        }
        if (out_mode != nullptr) {
            *out_mode = static_cast<SturdyVrApplyMode>(report->mode);
        }
        if (changes != nullptr || out_changes_length != nullptr) {
            std::string joined;
            for (const std::string &change : report->changes) {
                joined += change;
                joined += '\n';
            }
            SFT::usize length = 0;
            const SturdyResult copied = copy_string_out(joined, changes, static_cast<SFT::usize>(changes_capacity), &length);
            if (out_changes_length != nullptr) {
                *out_changes_length = length;
            }
            return copied;
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_get_settings(SturdyEngine engine, SturdyVrSettings *out_settings) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (out_settings == nullptr) {
            return invalid("out_settings must not be null");
        }
        if (out_settings->struct_size != sizeof(SturdyVrSettings)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyVrSettings::struct_size does not match this header");
        }
        const SFT::XR::VrSettings &s = e.vr().settings();
        *out_settings = SturdyVrSettings{};
        out_settings->struct_size = sizeof(SturdyVrSettings);
        out_settings->enabled = s.enabled ? STURDY_TRUE : STURDY_FALSE;
        out_settings->enable_default_extensions = s.enable_default_extensions ? STURDY_TRUE : STURDY_FALSE;
        out_settings->render_scale = s.render_scale;
        out_settings->submit_depth = s.submit_depth ? STURDY_TRUE : STURDY_FALSE;
        out_settings->reference_space = static_cast<uint32_t>(s.reference_space);
        out_settings->blend_mode = static_cast<uint32_t>(s.blend_mode);
        out_settings->cpu_level = level_to_abi(s.cpu_level);
        out_settings->gpu_level = level_to_abi(s.gpu_level);
        out_settings->foveation = static_cast<uint32_t>(s.foveation);
        out_settings->foveation_level = static_cast<uint32_t>(s.foveation_level);
        out_settings->foveation_dynamic = s.foveation_dynamic ? STURDY_TRUE : STURDY_FALSE;
        out_settings->foveation_eye_tracked = s.foveation_eye_tracked ? STURDY_TRUE : STURDY_FALSE;
        out_settings->eye_gaze = s.eye_gaze ? STURDY_TRUE : STURDY_FALSE;
        out_settings->track_left_hand = s.track_left_hand ? STURDY_TRUE : STURDY_FALSE;
        out_settings->track_right_hand = s.track_right_hand ? STURDY_TRUE : STURDY_FALSE;
        out_settings->hand_motion_range = static_cast<uint32_t>(s.hand_motion_range);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_state(SturdyEngine engine, SturdyVrState *out_state) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (out_state == nullptr) {
            return invalid("out_state must not be null");
        }
        *out_state = static_cast<SturdyVrState>(e.vr().state());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_status(SturdyEngine engine, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        SFT::usize length = 0;
        const SturdyResult result = copy_string_out(e.vr().status(), buffer, static_cast<SFT::usize>(capacity), &length);
        if (out_length != nullptr) {
            *out_length = length;
        }
        return result;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_effective_foveation(SturdyEngine engine, uint32_t *out_mode) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (out_mode == nullptr) {
            return invalid("out_mode must not be null");
        }
        *out_mode = static_cast<uint32_t>(e.vr().effective_foveation());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_counts(SturdyEngine engine, uint32_t *out_sessions, uint32_t *out_instances) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (out_sessions != nullptr) {
            *out_sessions = e.vr().sessions_created();
        }
        if (out_instances != nullptr) {
            *out_instances = e.vr().instances_created();
        }
        return STURDY_OK;
    });
}

// -- gaze optics --------------------------------------------------------------------------------------------------------------------------------------

SturdyResult STURDY_ABI_CALL sturdy_gaze_display_geometry_init(SturdyGazeDisplayGeometry *geometry) {
    return guarded([&]() -> SturdyResult {
        if (geometry == nullptr) {
            return invalid("geometry must not be null");
        }
        const SFT::Gaze::DisplayGeometry defaults;
        *geometry = {defaults.width_mm, defaults.height_mm, defaults.viewing_distance_mm, defaults.width_px, defaults.height_px};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_optics_from_display(const SturdyGazeDisplayGeometry *display, SturdyGazeViewOptics *out_optics) {
    return guarded([&]() -> SturdyResult {
        if (display == nullptr || out_optics == nullptr) {
            return invalid("display and out_optics must not be null");
        }
        *out_optics = to_abi(SFT::Gaze::optics_from_display(to_native(*display)));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_optics_from_fov(float angle_left, float angle_right, float angle_up, float angle_down, uint32_t width_px,
                                                         uint32_t height_px, SturdyGazeViewOptics *out_optics) {
    return guarded([&]() -> SturdyResult {
        if (out_optics == nullptr) {
            return invalid("out_optics must not be null");
        }
        if (!std::isfinite(angle_left) || !std::isfinite(angle_right) || !std::isfinite(angle_up) || !std::isfinite(angle_down)) {
            return invalid("angles must be finite");
        }
        *out_optics = to_abi(SFT::Gaze::optics_from_fov(angle_left, angle_right, angle_up, angle_down, width_px, height_px));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_direction_from_pixel(const SturdyGazeViewOptics *optics, const float *pixel, float *out_direction) {
    return guarded([&]() -> SturdyResult {
        if (optics == nullptr || pixel == nullptr || out_direction == nullptr || !finite2(pixel)) {
            return invalid("optics, a finite pixel and out_direction are required");
        }
        const glm::vec3 direction = SFT::Gaze::direction_from_pixel(to_native(*optics), {pixel[0], pixel[1]});
        out_direction[0] = direction.x;
        out_direction[1] = direction.y;
        out_direction[2] = direction.z;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_pixel_from_direction(const SturdyGazeViewOptics *optics, const float *direction, float *out_pixel,
                                                              SturdyBool *out_visible) {
    return guarded([&]() -> SturdyResult {
        if (optics == nullptr || direction == nullptr || out_pixel == nullptr || !finite3(direction)) {
            return invalid("optics, a finite direction and out_pixel are required");
        }
        const std::optional<glm::vec2> pixel =
            SFT::Gaze::pixel_from_direction(to_native(*optics), {direction[0], direction[1], direction[2]});
        if (out_visible != nullptr) {
            *out_visible = pixel ? STURDY_TRUE : STURDY_FALSE;
        }
        out_pixel[0] = pixel ? pixel->x : 0.0f;
        out_pixel[1] = pixel ? pixel->y : 0.0f;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_angle_between_deg(const float *a, const float *b, float *out_degrees) {
    return guarded([&]() -> SturdyResult {
        if (a == nullptr || b == nullptr || out_degrees == nullptr || !finite3(a) || !finite3(b)) {
            return invalid("two finite directions and out_degrees are required");
        }
        *out_degrees = SFT::Gaze::angle_between_deg({a[0], a[1], a[2]}, {b[0], b[1], b[2]});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_pixels_per_degree(const SturdyGazeViewOptics *optics, float *out_pixels_per_degree) {
    return guarded([&]() -> SturdyResult {
        if (optics == nullptr || out_pixels_per_degree == nullptr) {
            return invalid("optics and out_pixels_per_degree must not be null");
        }
        *out_pixels_per_degree = SFT::Gaze::pixels_per_degree(to_native(*optics));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_window_pixel_from_screen_point(const float *screen_point, const SturdyGazeDisplayGeometry *display,
                                                                        const SturdyGazeDisplayRect *window, float *out_pixel) {
    return guarded([&]() -> SturdyResult {
        if (screen_point == nullptr || display == nullptr || window == nullptr || out_pixel == nullptr || !finite2(screen_point)) {
            return invalid("a finite screen point, display, window and out_pixel are required");
        }
        const glm::vec2 pixel =
            SFT::Gaze::window_pixel_from_screen_point({screen_point[0], screen_point[1]}, to_native(*display), to_native(*window));
        out_pixel[0] = pixel.x;
        out_pixel[1] = pixel.y;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gaze_pixel_in_window(const float *pixel, const SturdyGazeDisplayRect *window, SturdyBool *out_inside) {
    return guarded([&]() -> SturdyResult {
        if (pixel == nullptr || window == nullptr || out_inside == nullptr || !finite2(pixel)) {
            return invalid("a finite pixel, window and out_inside are required");
        }
        *out_inside = SFT::Gaze::pixel_in_window({pixel[0], pixel[1]}, to_native(*window)) ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_begin_frame(SturdyEngine engine, SturdyVrFrame *out_frame, SturdyBool *out_began) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (out_frame == nullptr || out_began == nullptr) {
            return invalid("out_frame and out_began must not be null");
        }
        if (out_frame->struct_size < sizeof(SturdyVrFrame)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "out_frame->struct_size is too small");
        }
        *out_began = STURDY_FALSE;
        auto begun = e.vr().begin_frame();
        if (!begun) {
            return set_error(begun.error().kind == SFT::XR::ErrorKind::Contract ? STURDY_ERROR_INVALID_ARGUMENT : STURDY_ERROR_NOT_AVAILABLE,
                             begun.error().message.cpp_string().c_str());
        }
        if (!begun->has_value()) {
            return STURDY_OK;
        }
        const SFT::XR::VrFrame &frame = **begun;
        std::memset(out_frame, 0, sizeof(*out_frame));
        out_frame->struct_size = static_cast<uint32_t>(sizeof(SturdyVrFrame));
        out_frame->display_time_ns = frame.display_time;
        out_frame->should_render = frame.should_render ? STURDY_TRUE : STURDY_FALSE;
        out_frame->views_usable = frame.views.usable() ? STURDY_TRUE : STURDY_FALSE;
        out_frame->view_count = std::min<uint32_t>(frame.views.views.count, STURDY_VR_MAX_VIEWS);
        out_frame->width = frame.width;
        out_frame->height = frame.height;
        out_frame->array_layers = frame.array_layers;
        for (uint32_t i = 0; i < out_frame->view_count; ++i) {
            const SFT::XR::EyeView &eye = frame.views.views.eyes[i];
            SturdyVrEyeView &out = out_frame->views[i];
            write_pose(eye.pose, out.position, out.orientation);
            out.angle_left = eye.fov.left;
            out.angle_right = eye.fov.right;
            out.angle_up = eye.fov.up;
            out.angle_down = eye.fov.down;
        }
        for (std::size_t h = 0; h < 2; ++h) {
            const SFT::XR::HandState &hand = frame.hands[h];
            SturdyVrHand &out = out_frame->hands[h];
            out.active = hand.active ? STURDY_TRUE : STURDY_FALSE;
            out.source = static_cast<SturdyVrHandSource>(hand.source);
            for (std::size_t j = 0; j < SFT::XR::hand_joint_count; ++j) {
                const SFT::XR::HandJointPose &joint = hand.joints[j];
                SturdyVrHandJoint &dst = out.joints[j];
                write_pose(joint.pose, dst.position, dst.orientation);
                dst.radius = joint.radius;
                write_vec3(joint.linear_velocity, dst.linear_velocity);
                write_vec3(joint.angular_velocity, dst.angular_velocity);
                dst.position_valid = joint.position_valid ? STURDY_TRUE : STURDY_FALSE;
                dst.orientation_valid = joint.orientation_valid ? STURDY_TRUE : STURDY_FALSE;
                dst.position_tracked = joint.position_tracked ? STURDY_TRUE : STURDY_FALSE;
                dst.orientation_tracked = joint.orientation_tracked ? STURDY_TRUE : STURDY_FALSE;
                dst.velocity_valid = joint.velocity_valid ? STURDY_TRUE : STURDY_FALSE;
            }
        }
        *out_began = STURDY_TRUE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_end_frame(SturdyEngine engine, float near_z, float far_z, SturdyBool reverse_z) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (!std::isfinite(near_z) || !std::isfinite(far_z) || !(near_z > 0.0f) || !(far_z > near_z)) {
            return invalid("the depth planes must be finite with 0 < near_z < far_z");
        }
        SFT::XR::VrRuntime::EndInfo info;
        info.near_z = near_z;
        info.far_z = far_z;
        info.reverse_z = reverse_z != STURDY_FALSE;
        auto ended = e.vr().end_frame(info);
        if (!ended) {
            return set_error(ended.error().kind == SFT::XR::ErrorKind::Contract ? STURDY_ERROR_INVALID_ARGUMENT : STURDY_ERROR_NOT_AVAILABLE,
                             ended.error().message.cpp_string().c_str());
        }
        return STURDY_OK;
    });
}

} // extern "C"
