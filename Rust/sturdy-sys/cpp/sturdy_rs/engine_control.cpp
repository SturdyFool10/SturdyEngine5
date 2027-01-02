#include "sturdy_rs/engine_control.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <Engine/Engine.hpp>
#include <Engine/EcsUi.hpp>
#include <Engine/VrHost.hpp>
#include <Gaze/Optics.hpp>

#include "sturdy_rs/bridge.h"
#include "sturdy_rs/engine_control_bridge.h"

namespace sturdy_rs::engine_control {

    namespace {

        namespace E = SFT::Engine;
        namespace R = SFT::RHI;
        namespace G = SFT::Gaze;

        [[nodiscard]] SFT::Core::RenderSurfaceHandle surface_of(std::uint64_t window_id) noexcept {
            return SFT::Core::RenderSurfaceHandle{static_cast<SFT::WindowManager::WindowId>(window_id)};
        }

        [[nodiscard]] std::uint8_t backend_code(R::BackendType backend) noexcept {
            switch (backend) {
                case R::BackendType::Vulkan: return 1;
                case R::BackendType::D3D12: return 2;
                case R::BackendType::Metal: return 3;
                case R::BackendType::WebGpu: return 4;
            }
            return 0;
        }

        [[nodiscard]] G::ViewOptics to_native(const ViewOptics &o) noexcept {
            return {o.tan_left, o.tan_right, o.tan_up, o.tan_down, o.width_px, o.height_px};
        }
        [[nodiscard]] ViewOptics to_bridge(const G::ViewOptics &o) noexcept {
            return ViewOptics{o.tan_left, o.tan_right, o.tan_up, o.tan_down, o.width_px, o.height_px};
        }
        [[nodiscard]] G::DisplayGeometry to_native(const DisplayGeometry &d) noexcept {
            return {d.width_mm, d.height_mm, d.viewing_distance_mm, d.width_px, d.height_px};
        }
        [[nodiscard]] G::DisplayRect to_native(const DisplayRect &r) noexcept { return {r.x, r.y, r.width, r.height}; }

        [[nodiscard]] bool finite(const std::array<float, 2> &v) noexcept { return std::isfinite(v[0]) && std::isfinite(v[1]); }
        [[nodiscard]] bool finite(const std::array<float, 3> &v) noexcept { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

        [[nodiscard]] rust::Vec<rust::String> to_rust(const std::vector<std::string> &values) {
            rust::Vec<rust::String> out;
            for (const std::string &value : values) {
                out.push_back(rust::String::lossy(value));
            }
            return out;
        }
        [[nodiscard]] std::vector<std::string> from_rust(const rust::Vec<rust::String> &values) {
            std::vector<std::string> out;
            for (const rust::String &value : values) {
                out.emplace_back(std::string(value));
            }
            return out;
        }

        [[nodiscard]] std::int32_t level_code(const std::optional<SFT::XR::PerfLevel> &level) noexcept {
            return level ? static_cast<std::int32_t>(*level) : -1;
        }
        [[nodiscard]] std::optional<SFT::XR::PerfLevel> level_from(std::int32_t code) noexcept {
            if (code < 0 || code > static_cast<std::int32_t>(SFT::XR::PerfLevel::Boost)) {
                return std::nullopt;
            }
            return static_cast<SFT::XR::PerfLevel>(code);
        }

    } // namespace

    std::uint64_t engine_add_update_hook(EngineView &engine, rust::Box<UpdateHookHandle> hook) {
        // std::function must be copyable; the Rust box is shared, and freed when the engine drops the hook.
        auto shared = std::make_shared<rust::Box<UpdateHookHandle>>(std::move(hook));
        return engine.add_update_hook([shared](SFT::f64 delta_seconds) { update_hook_call(**shared, delta_seconds); });
    }

    bool engine_remove_update_hook(EngineView &engine, std::uint64_t id) { return engine.remove_update_hook(id); }

    std::uint64_t engine_add_device_observer(EngineView &engine, rust::Box<DeviceObserverHandle> observer) {
        auto shared = std::make_shared<rust::Box<DeviceObserverHandle>>(std::move(observer));
        return engine.add_device_observer([shared](const E::DeviceChangeEvent &event) {
            DeviceNotice notice{};
            notice.kind = static_cast<std::uint8_t>(event.kind);
            notice.generation = event.generation;
            notice.backend = backend_code(event.backend);
            notice.adapter_name = rust::String::lossy(event.adapter_name.cpp_string());
            notice.message = rust::String::lossy(event.message.cpp_string());
            device_observer_call(**shared, notice);
        });
    }

    void engine_remove_device_observer(EngineView &engine, std::uint64_t token) { engine.remove_device_observer(static_cast<SFT::usize>(token)); }

    PresentTiming engine_present_timing(const EngineView &engine, std::uint64_t window_id) {
        const SFT::Core::PresentTimingFeedback feedback = engine.present_timing_feedback(surface_of(window_id));
        PresentTiming out{};
        out.available = feedback.available;
        out.has_refresh_duration = feedback.refresh_duration_seconds.has_value();
        out.refresh_duration_seconds = feedback.refresh_duration_seconds.value_or(0.0);
        out.has_variable_refresh = feedback.variable_refresh_active.has_value();
        out.variable_refresh_active = feedback.variable_refresh_active.value_or(false);
        out.sample_count = feedback.sample_count;
        out.mean_display_interval = feedback.mean_display_interval;
        out.display_interval_jitter = feedback.display_interval_jitter;
        out.max_display_interval = feedback.max_display_interval;
        out.missed_refreshes = feedback.missed_refreshes;
        out.presents_reported = feedback.presents_reported;
        out.last_present_id = feedback.last_present_id;
        out.last_display_time_ns = feedback.last_display_time_ns;
        out.frame_to_display_estimate = feedback.frame_to_display_estimate;
        return out;
    }

    RuntimeSettingsOutcome engine_apply_runtime_settings(EngineView &engine, std::uint64_t window_id, const RuntimeSettings &settings) {
        RuntimeSettingsOutcome out{};
        try {
            E::EngineConfig native;
            switch (settings.graphics_backend) {
                case 1: native.graphics_backend = R::BackendType::Vulkan; break;
                case 2: native.graphics_backend = R::BackendType::D3D12; break;
                case 3: native.graphics_backend = R::BackendType::Metal; break;
                case 4: native.graphics_backend = R::BackendType::WebGpu; break;
                default:
                    // Whatever the engine runs on now.
                    native.graphics_backend = engine.rhi_device() != nullptr ? engine.rhi_device()->backend_type() : R::BackendType::Vulkan;
                    break;
            }
            native.graphics_physical_device_id = std::string(settings.physical_device_id);
            native.features.raytracing = settings.enable_raytracing;
            native.features.enable_native_access_extension = settings.enable_native_access;
            native.enable_shader_disk_cache = settings.enable_shader_disk_cache;
            const std::string app_name = settings.app_name.empty() ? std::string{"Sturdy Engine 5"} : std::string(settings.app_name);
            native.app_name = app_name.c_str();
            if (!settings.shaders_directory.empty()) {
                native.shaders_directory = std::string(settings.shaders_directory);
            }
            const auto applied = engine.apply_runtime_settings(surface_of(window_id), native);
            if (!applied) {
                out.error = rust::String::lossy(std::string{applied.error().message});
                return out;
            }
            out.mode = static_cast<std::uint8_t>(applied->mode);
            out.message = rust::String::lossy(applied->message.cpp_string());
        } catch (const std::exception &e) {
            out.error = rust::String::lossy(e.what());
        }
        return out;
    }

    void engine_reset_camera_history(EngineView &engine, std::uint64_t window_id) { engine.reset_camera_history(surface_of(window_id)); }

    PropagationStats engine_propagate_transforms(EngineView &engine) {
        const E::PropagationStats stats = engine.propagate_transforms();
        return PropagationStats{stats.roots, stats.children, stats.orphans, stats.cycles};
    }

    VrInfo vr_info(EngineView &engine) {
        SFT::XR::VrRuntime &vr = engine.vr();
        VrInfo out{};
        out.state = static_cast<std::uint8_t>(vr.state());
        out.status = rust::String::lossy(vr.status());
        out.effective_foveation = static_cast<std::uint8_t>(vr.effective_foveation());
        out.sessions_created = vr.sessions_created();
        out.instances_created = vr.instances_created();
        return out;
    }

    VrSettingsDesc vr_settings(EngineView &engine) {
        const SFT::XR::VrSettings &s = engine.vr().settings();
        VrSettingsDesc out{};
        out.enabled = s.enabled;
        out.application_name = rust::String::lossy(s.application_name);
        out.enable_default_extensions = s.enable_default_extensions;
        out.disabled_extensions = to_rust(s.disabled_extensions);
        out.opt_in_extensions = to_rust(s.opt_in_extensions);
        for (const SFT::XR::Feature feature : s.features) {
            out.features.push_back(static_cast<std::uint32_t>(feature));
        }
        out.render_scale = s.render_scale;
        out.submit_depth = s.submit_depth;
        out.reference_space = static_cast<std::uint32_t>(s.reference_space);
        out.blend_mode = static_cast<std::uint32_t>(s.blend_mode);
        out.cpu_level = level_code(s.cpu_level);
        out.gpu_level = level_code(s.gpu_level);
        out.foveation = static_cast<std::uint32_t>(s.foveation);
        out.foveation_level = static_cast<std::uint32_t>(s.foveation_level);
        out.foveation_dynamic = s.foveation_dynamic;
        out.foveation_eye_tracked = s.foveation_eye_tracked;
        out.eye_gaze = s.eye_gaze;
        out.track_left_hand = s.track_left_hand;
        out.track_right_hand = s.track_right_hand;
        out.hand_motion_range = static_cast<std::uint32_t>(s.hand_motion_range);
        return out;
    }

    VrApplyOutcome vr_set_settings(EngineView &engine, const VrSettingsDesc &settings) {
        VrApplyOutcome out{};
        if (settings.reference_space > static_cast<std::uint32_t>(SFT::XR::ReferenceSpace::LocalFloor) || settings.foveation > 2 ||
            settings.foveation_level > static_cast<std::uint32_t>(SFT::XR::FoveationLevel::High) || settings.hand_motion_range > 1 ||
            !std::isfinite(settings.render_scale) || settings.render_scale <= 0.0f) {
            out.error = rust::String("a VR setting is out of range");
            return out;
        }
        if ((settings.cpu_level >= 0 && !level_from(settings.cpu_level)) || (settings.gpu_level >= 0 && !level_from(settings.gpu_level))) {
            out.error = rust::String("a performance level is out of range");
            return out;
        }
        try {
            // Start from what is set now, so the fields this bridge does not carry (the feature list) keep their values.
            SFT::XR::VrSettings native = engine.vr().settings();
            native.enabled = settings.enabled;
            if (!settings.application_name.empty()) {
                native.application_name = std::string(settings.application_name);
            }
            native.enable_default_extensions = settings.enable_default_extensions;
            native.disabled_extensions = from_rust(settings.disabled_extensions);
            native.opt_in_extensions = from_rust(settings.opt_in_extensions);
            native.features.clear();
            for (const std::uint32_t feature : settings.features) {
                if (feature > static_cast<std::uint32_t>(SFT::XR::Feature::FrameSynthesis)) {
                    out.error = rust::String("an unknown VR feature");
                    return out;
                }
                native.features.push_back(static_cast<SFT::XR::Feature>(feature));
            }
            native.render_scale = settings.render_scale;
            native.submit_depth = settings.submit_depth;
            native.reference_space = static_cast<SFT::XR::ReferenceSpace>(settings.reference_space);
            native.blend_mode = static_cast<XrEnvironmentBlendMode>(settings.blend_mode);
            native.cpu_level = level_from(settings.cpu_level);
            native.gpu_level = level_from(settings.gpu_level);
            native.foveation = static_cast<SFT::XR::VrFoveationMode>(settings.foveation);
            native.foveation_level = static_cast<SFT::XR::FoveationLevel>(settings.foveation_level);
            native.foveation_dynamic = settings.foveation_dynamic;
            native.foveation_eye_tracked = settings.foveation_eye_tracked;
            native.eye_gaze = settings.eye_gaze;
            native.track_left_hand = settings.track_left_hand;
            native.track_right_hand = settings.track_right_hand;
            native.hand_motion_range = static_cast<SFT::XR::HandMotionRange>(settings.hand_motion_range);
            const auto report = engine.vr().set_settings(native);
            if (!report) {
                out.error = rust::String::lossy(report.error().message.cpp_string());
                return out;
            }
            out.mode = static_cast<std::uint8_t>(report->mode);
            out.changes = to_rust(report->changes);
        } catch (const std::exception &e) {
            out.error = rust::String::lossy(e.what());
        }
        return out;
    }

    VrFrameDesc vr_begin_frame(EngineView &engine) {
        VrFrameDesc out{};
        try {
            auto begun = engine.vr().begin_frame();
            if (!begun) {
                out.error = rust::String::lossy(begun.error().message.cpp_string());
                return out;
            }
            if (!begun->has_value()) {
                return out;
            }
            const SFT::XR::VrFrame &frame = **begun;
            out.began = true;
            out.display_time_ns = frame.display_time;
            out.should_render = frame.should_render;
            out.views_usable = frame.views.usable();
            out.width = frame.width;
            out.height = frame.height;
            out.array_layers = frame.array_layers;
            const std::uint32_t view_count = std::min<std::uint32_t>(frame.views.views.count, SFT::XR::max_views);
            for (std::uint32_t i = 0; i < view_count; ++i) {
                const SFT::XR::EyeView &eye = frame.views.views.eyes[i];
                VrEyeViewDesc view{};
                view.position = {eye.pose.position.x, eye.pose.position.y, eye.pose.position.z};
                view.orientation = {eye.pose.orientation.x, eye.pose.orientation.y, eye.pose.orientation.z, eye.pose.orientation.w};
                view.angle_left = eye.fov.left;
                view.angle_right = eye.fov.right;
                view.angle_up = eye.fov.up;
                view.angle_down = eye.fov.down;
                out.views.push_back(view);
            }
            for (const SFT::XR::HandState &hand : frame.hands) {
                VrHandDesc desc{};
                desc.active = hand.active;
                desc.source = static_cast<std::uint32_t>(hand.source);
                for (const SFT::XR::HandJointPose &joint : hand.joints) {
                    VrHandJointDesc j{};
                    j.position = {joint.pose.position.x, joint.pose.position.y, joint.pose.position.z};
                    j.orientation = {joint.pose.orientation.x, joint.pose.orientation.y, joint.pose.orientation.z, joint.pose.orientation.w};
                    j.radius = joint.radius;
                    j.linear_velocity = {joint.linear_velocity.x, joint.linear_velocity.y, joint.linear_velocity.z};
                    j.angular_velocity = {joint.angular_velocity.x, joint.angular_velocity.y, joint.angular_velocity.z};
                    j.position_valid = joint.position_valid;
                    j.orientation_valid = joint.orientation_valid;
                    j.position_tracked = joint.position_tracked;
                    j.orientation_tracked = joint.orientation_tracked;
                    j.velocity_valid = joint.velocity_valid;
                    desc.joints.push_back(j);
                }
                out.hands.push_back(std::move(desc));
            }
        } catch (const std::exception &e) {
            out.began = false;
            out.error = rust::String::lossy(e.what());
        }
        return out;
    }

    rust::String vr_end_frame(EngineView &engine, float near_z, float far_z, bool reverse_z) {
        if (!std::isfinite(near_z) || !std::isfinite(far_z) || !(near_z > 0.0f) || !(far_z > near_z)) {
            return rust::String("the depth planes must be finite with 0 < near_z < far_z");
        }
        try {
            SFT::XR::VrRuntime::EndInfo info;
            info.near_z = near_z;
            info.far_z = far_z;
            info.reverse_z = reverse_z;
            const auto ended = engine.vr().end_frame(info);
            if (!ended) {
                return rust::String::lossy(ended.error().message.cpp_string());
            }
        } catch (const std::exception &e) {
            return rust::String::lossy(e.what());
        }
        return rust::String();
    }

    ViewOptics gaze_optics_from_display(const DisplayGeometry &display) { return to_bridge(G::optics_from_display(to_native(display))); }

    ViewOptics gaze_optics_from_fov(float angle_left, float angle_right, float angle_up, float angle_down, std::uint32_t width_px, std::uint32_t height_px) {
        return to_bridge(G::optics_from_fov(angle_left, angle_right, angle_up, angle_down, width_px, height_px));
    }

    std::array<float, 3> gaze_direction_from_pixel(const ViewOptics &optics, std::array<float, 2> pixel) {
        if (!finite(pixel)) {
            return {0.0f, 0.0f, -1.0f};
        }
        const glm::vec3 direction = G::direction_from_pixel(to_native(optics), {pixel[0], pixel[1]});
        return {direction.x, direction.y, direction.z};
    }

    PixelResult gaze_pixel_from_direction(const ViewOptics &optics, std::array<float, 3> direction) {
        PixelResult out{};
        if (!finite(direction)) {
            return out;
        }
        const std::optional<glm::vec2> pixel = G::pixel_from_direction(to_native(optics), {direction[0], direction[1], direction[2]});
        if (pixel) {
            out.visible = true;
            out.pixel = {pixel->x, pixel->y};
        }
        return out;
    }

    float gaze_angle_between_deg(std::array<float, 3> a, std::array<float, 3> b) {
        if (!finite(a) || !finite(b)) {
            return 0.0f;
        }
        return G::angle_between_deg({a[0], a[1], a[2]}, {b[0], b[1], b[2]});
    }

    float gaze_pixels_per_degree(const ViewOptics &optics) { return G::pixels_per_degree(to_native(optics)); }

    std::array<float, 2> gaze_window_pixel_from_screen_point(std::array<float, 2> screen_point, const DisplayGeometry &display, const DisplayRect &window) {
        if (!finite(screen_point)) {
            return {0.0f, 0.0f};
        }
        const glm::vec2 pixel = G::window_pixel_from_screen_point({screen_point[0], screen_point[1]}, to_native(display), to_native(window));
        return {pixel.x, pixel.y};
    }

    bool gaze_pixel_in_window(std::array<float, 2> pixel, const DisplayRect &window) {
        return finite(pixel) && G::pixel_in_window({pixel[0], pixel[1]}, to_native(window));
    }

    TextureResult ui_image_cache_resolve(EngineView &engine, rust::Str path, bool srgb) {
        TextureResult out{};
        try {
            const auto result = engine.ui_image_cache().resolve(engine.assets(), std::filesystem::path{std::string(path.data(), path.size())},
                                                                srgb ? E::TextureColorSpace::Srgb : E::TextureColorSpace::Linear);
            if (!result) {
                out.error_message = rust::String::lossy(result.error().message.cpp_string());
                return out;
            }
            out.ok = true;
            out.value = result->value;
        } catch (const std::exception &e) {
            out.error_message = rust::String::lossy(e.what());
        }
        return out;
    }

    void ui_image_cache_clear(EngineView &engine) { engine.ui_image_cache().clear(); }

} // namespace sturdy_rs::engine_control
