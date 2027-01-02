#include "sturdy_rs/vr_session.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>

#include <Engine/Engine.hpp>
#include <Engine/VrHost.hpp>

#include "sturdy_rs/bridge.h"
#include "sturdy_rs/vr_session_bridge.h"

namespace sturdy_rs::vr_session {
    namespace {

        namespace X = SFT::XR;

        [[noreturn]] void fail(const char *message) { throw std::invalid_argument(message); }
        [[noreturn]] void unavailable(const char *message) { throw std::runtime_error(message); }

        /// An XR error, thrown: a caller's mistake (`invalid_argument`) or the runtime's refusal (`runtime_error`).
        [[noreturn]] void raise(const X::Error &error) {
            if (error.kind == X::ErrorKind::Contract) {
                throw std::invalid_argument(error.message.cpp_string());
            }
            throw std::runtime_error(error.message.cpp_string());
        }

        template <class T>
        [[nodiscard]] T unwrap(X::Expected<T> &&value) {
            if (!value) {
                raise(value.error());
            }
            return std::move(*value);
        }

        void unwrap_void(X::Expected<void> &&value) {
            if (!value) {
                raise(value.error());
            }
        }

        [[nodiscard]] std::string str(rust::Str s) { return std::string(s.data(), s.size()); }
        [[nodiscard]] std::string_view view_of(const std::string &s) { return s; }

        [[nodiscard]] bool finite_all(const float *values, std::size_t count) noexcept {
            for (std::size_t i = 0; i < count; ++i) {
                if (!std::isfinite(values[i])) return false;
            }
            return true;
        }

        [[nodiscard]] X::Pose pose_of(const std::array<float, 7> &v) {
            if (!finite_all(v.data(), 7)) {
                fail("a pose must be finite");
            }
            const float length = std::sqrt(v[3] * v[3] + v[4] * v[4] + v[5] * v[5] + v[6] * v[6]);
            if (length < 1e-6f) {
                fail("a pose needs a rotation that is not zero");
            }
            X::Pose pose;
            pose.position = {v[0], v[1], v[2]};
            pose.orientation = glm::quat(v[6] / length, v[3] / length, v[4] / length, v[5] / length);
            return pose;
        }

        [[nodiscard]] std::array<float, 7> pose_out(const X::Pose &p) noexcept {
            return {p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w};
        }

        [[nodiscard]] SpaceLocationDesc location_out(const X::SpaceLocation &l) noexcept {
            return SpaceLocationDesc{pose_out(l.pose), l.position_valid, l.orientation_valid, l.position_tracked, l.orientation_tracked, l.sample_time};
        }

        [[nodiscard]] X::Session &need_session(X::VrRuntime &vr) {
            X::Session *session = vr.session();
            if (session == nullptr) {
                unavailable("there is no VR session");
            }
            return *session;
        }

        [[nodiscard]] const X::Instance &need_instance(X::VrRuntime &vr) {
            const X::Instance *instance = vr.instance();
            if (instance == nullptr) {
                unavailable("there is no OpenXR instance");
            }
            return *instance;
        }

        /// The action as the running session knows it.
        [[nodiscard]] X::ActionId action_of(X::VrRuntime &vr, std::uint32_t index) {
            if (index >= vr.actions().actions.size()) {
                throw std::out_of_range("no such action: it is beyond the declared actions");
            }
            const X::ActionId id = vr.action(index);
            if (!id.valid() || vr.input() == nullptr) {
                unavailable("the action is not attached: VR is not running, or the runtime took no input");
            }
            return id;
        }

        [[nodiscard]] std::runtime_error gone(X::VrRuntime &vr, const char *what) {
            return vr.session() == nullptr ? std::runtime_error("there is no VR session")
                                           : std::runtime_error(std::string(what) + " does not exist (it may belong to an older session)");
        }

        [[nodiscard]] rust::Vec<rust::String> strings(const std::vector<std::string> &values) {
            rust::Vec<rust::String> out;
            for (const std::string &v : values) out.push_back(rust::String::lossy(v));
            return out;
        }

    } // namespace

    std::unique_ptr<DetachedEngine> detached_engine_new() { return std::make_unique<DetachedEngine>(); }
    EngineView &detached_engine_view(DetachedEngine &engine) { return engine.engine; }

    void vr_set_actions(EngineView &engine, const rust::Vec<ActionSetDesc> &sets, const rust::Vec<ActionDesc> &actions, const rust::Vec<ProfileDesc> &profiles) {
        X::ActionDeclaration declaration;
        for (const ActionSetDesc &s : sets) {
            declaration.sets.push_back({std::string(s.name), s.localized_name.empty() ? std::string(s.name) : std::string(s.localized_name), s.priority});
        }
        for (const ActionDesc &a : actions) {
            if (a.kind > 4) {
                fail("an unknown action type");
            }
            X::ActionDeclarationEntry entry;
            entry.set = a.set;
            entry.desc.name = std::string(a.name);
            entry.desc.localized_name = a.localized_name.empty() ? std::string(a.name) : std::string(a.localized_name);
            entry.desc.type = static_cast<X::ActionType>(a.kind);
            for (const rust::String &path : a.subaction_paths) entry.desc.subaction_paths.emplace_back(std::string(path));
            declaration.actions.push_back(std::move(entry));
        }
        for (const ProfileDesc &p : profiles) {
            X::ProfileDeclaration profile;
            profile.path = std::string(p.path);
            profile.required_extension = std::string(p.required_extension);
            for (const BindingDesc &b : p.bindings) profile.bindings.push_back({b.action, std::string(b.path)});
            for (const DpadDesc &d : p.dpads) {
                if (!std::isfinite(d.force_threshold) || !std::isfinite(d.force_threshold_released) || !std::isfinite(d.center_region) || !std::isfinite(d.wedge_angle)) {
                    fail("a d-pad binding's numbers must be finite");
                }
                profile.dpad_bindings.push_back({std::string(d.binding_path), d.set, d.force_threshold, d.force_threshold_released, d.center_region, d.wedge_angle, d.sticky});
            }
            declaration.profiles.push_back(std::move(profile));
        }
        unwrap_void(engine.vr().set_actions(std::move(declaration)));
    }

    bool vr_action_ready(EngineView &engine, std::uint32_t action) {
        X::VrRuntime &vr = engine.vr();
        return action < vr.actions().actions.size() && vr.action(action).valid() && vr.input() != nullptr;
    }

    rust::String vr_action_report(EngineView &engine) {
        std::string text;
        const X::AttachReport &report = engine.vr().action_report();
        for (const std::string &path : report.accepted_profiles) text += "accepted " + path + "\n";
        for (const std::string &path : report.skipped_profiles) text += "skipped " + path + "\n";
        return rust::String::lossy(text);
    }

    void vr_sync_actions(EngineView &engine, rust::Slice<const std::uint32_t> sets) {
        X::VrRuntime &vr = engine.vr();
        if (vr.input() == nullptr) {
            unavailable("there is no VR input");
        }
        std::vector<X::ActionSetId> ids;
        for (const std::uint32_t set : sets) {
            const X::ActionSetId id = vr.action_set(set);
            if (!id.valid()) {
                throw std::out_of_range("no such action set");
            }
            ids.push_back(id);
        }
        unwrap_void(vr.input()->sync(ids));
    }

    BooleanStateDesc vr_get_boolean(EngineView &engine, std::uint32_t action, rust::Str subaction) {
        X::VrRuntime &vr = engine.vr();
        const X::ActionId id = action_of(vr, action);
        const std::string sub = str(subaction);
        const X::BooleanState state = unwrap(vr.input()->get_boolean(id, view_of(sub)));
        return BooleanStateDesc{state.active, state.value, state.changed};
    }

    FloatStateDesc vr_get_float(EngineView &engine, std::uint32_t action, rust::Str subaction) {
        X::VrRuntime &vr = engine.vr();
        const X::ActionId id = action_of(vr, action);
        const std::string sub = str(subaction);
        const X::FloatState state = unwrap(vr.input()->get_float(id, view_of(sub)));
        return FloatStateDesc{state.value, state.active, state.changed};
    }

    Vector2StateDesc vr_get_vector2(EngineView &engine, std::uint32_t action, rust::Str subaction) {
        X::VrRuntime &vr = engine.vr();
        const X::ActionId id = action_of(vr, action);
        const std::string sub = str(subaction);
        const X::Vector2State state = unwrap(vr.input()->get_vector2(id, view_of(sub)));
        return Vector2StateDesc{{state.value.x, state.value.y}, state.active, state.changed};
    }

    bool vr_pose_active(EngineView &engine, std::uint32_t action, rust::Str subaction) {
        X::VrRuntime &vr = engine.vr();
        const X::ActionId id = action_of(vr, action);
        const std::string sub = str(subaction);
        return unwrap(vr.input()->pose_active(id, view_of(sub)));
    }

    void vr_vibrate(EngineView &engine, std::uint32_t action, rust::Str subaction, std::int64_t duration_ns, float frequency_hz, float amplitude) {
        if (duration_ns < 0 || !std::isfinite(frequency_hz) || frequency_hz < 0.0f || !std::isfinite(amplitude) || amplitude < 0.0f || amplitude > 1.0f) {
            fail("need a non-negative duration and frequency and an amplitude of 0 to 1");
        }
        X::VrRuntime &vr = engine.vr();
        const X::ActionId id = action_of(vr, action);
        const std::string sub = str(subaction);
        unwrap_void(vr.input()->vibrate(id, view_of(sub), duration_ns, frequency_hz, amplitude));
    }

    void vr_stop_vibration(EngineView &engine, std::uint32_t action, rust::Str subaction) {
        X::VrRuntime &vr = engine.vr();
        const X::ActionId id = action_of(vr, action);
        const std::string sub = str(subaction);
        unwrap_void(vr.input()->stop_vibration(id, view_of(sub)));
    }

    rust::String vr_current_profile(EngineView &engine, rust::Str user_path) {
        X::VrRuntime &vr = engine.vr();
        if (vr.input() == nullptr) {
            unavailable("there is no VR input");
        }
        return rust::String::lossy(unwrap(vr.input()->current_profile(str(user_path))));
    }

    void vr_vibrate_parametric(EngineView &engine, std::uint32_t action, rust::Str subaction, const ParametricDesc &effect) {
        if (effect.amplitude_times.size() != effect.amplitude_values.size() || effect.frequency_times.size() != effect.frequency_values.size() ||
            effect.transient_times.size() != effect.transient_amplitudes.size() || effect.transient_times.size() != effect.transient_frequencies.size()) {
            fail("each envelope's times and values must be the same length");
        }
        if (effect.stream_frame > 3 || !std::isfinite(effect.min_frequency_hz) || !std::isfinite(effect.max_frequency_hz)) {
            fail("need a stream frame of 0 to 3 and finite frequencies");
        }
        X::ParametricHaptic out;
        for (std::size_t i = 0; i < effect.amplitude_times.size(); ++i) {
            if (!std::isfinite(effect.amplitude_values[i])) fail("amplitude points must be finite");
            out.amplitude.push_back({effect.amplitude_times[i], effect.amplitude_values[i]});
        }
        for (std::size_t i = 0; i < effect.frequency_times.size(); ++i) {
            if (!std::isfinite(effect.frequency_values[i])) fail("frequency points must be finite");
            out.frequency.push_back({effect.frequency_times[i], effect.frequency_values[i]});
        }
        for (std::size_t i = 0; i < effect.transient_times.size(); ++i) {
            if (!std::isfinite(effect.transient_amplitudes[i]) || !std::isfinite(effect.transient_frequencies[i])) fail("transients must be finite");
            out.transients.push_back({effect.transient_times[i], effect.transient_amplitudes[i], effect.transient_frequencies[i]});
        }
        out.min_frequency_hz = effect.min_frequency_hz;
        out.max_frequency_hz = effect.max_frequency_hz;
        out.stream_frame = static_cast<X::HapticStreamFrame>(effect.stream_frame);
        X::VrRuntime &vr = engine.vr();
        const X::ActionId id = action_of(vr, action);
        const std::string sub = str(subaction);
        unwrap_void(vr.input()->vibrate_parametric(id, view_of(sub), out));
    }

    ParametricPropsDesc vr_parametric_properties(EngineView &engine, std::uint32_t action, rust::Str subaction) {
        X::VrRuntime &vr = engine.vr();
        const X::ActionId id = action_of(vr, action);
        const std::string sub = str(subaction);
        const X::ParametricHapticProperties p = unwrap(vr.input()->parametric_properties(id, view_of(sub)));
        return ParametricPropsDesc{p.ideal_frame_submission_rate_ns, p.minimum_first_frame_duration_ns, p.min_frequency_hz, p.max_frequency_hz};
    }

    SystemInfoDesc vr_system_info(EngineView &engine) {
        X::VrRuntime &vr = engine.vr();
        const X::Instance &instance = need_instance(vr);
        const X::SystemInfo &s = vr.system();
        SystemInfoDesc out{};
        out.name = rust::String::lossy(s.name);
        out.runtime_name = rust::String::lossy(instance.runtime_name());
        out.runtime_version = instance.runtime_version();
        out.enabled_extensions = strings(instance.enabled_extensions());
        out.vendor_id = s.vendor_id;
        out.max_swapchain_width = s.max_swapchain_width;
        out.max_swapchain_height = s.max_swapchain_height;
        out.max_layers = s.max_layers;
        out.session_state = vr.session() != nullptr ? static_cast<std::uint32_t>(vr.session()->state()) : 0;
        out.orientation_tracking = s.orientation_tracking;
        out.position_tracking = s.position_tracking;
        out.eye_gaze_interaction = s.eye_gaze_interaction;
        out.user_presence = s.user_presence;
        out.foveation_eye_tracked = s.foveation_eye_tracked;
        out.hand_tracking = s.hand_tracking;
        out.haptic_parametric = s.haptic_parametric;
        return out;
    }

    rust::Vec<ViewConfigViewDesc> vr_view_config_views(EngineView &engine) {
        X::VrRuntime &vr = engine.vr();
        (void)need_instance(vr);
        rust::Vec<ViewConfigViewDesc> out;
        for (const X::ViewConfigurationView &v : vr.view_configuration().views) {
            out.push_back(ViewConfigViewDesc{v.recommended_width, v.recommended_height, v.recommended_samples, v.max_width, v.max_height, v.max_samples});
        }
        return out;
    }

    rust::Vec<std::uint32_t> vr_blend_modes(EngineView &engine) {
        X::VrRuntime &vr = engine.vr();
        const X::Instance &instance = need_instance(vr);
        rust::Vec<std::uint32_t> out;
        for (const XrEnvironmentBlendMode mode : unwrap(instance.get_blend_modes(vr.system().id, vr.view_configuration().type))) {
            out.push_back(static_cast<std::uint32_t>(mode));
        }
        return out;
    }

    VrUpdateDesc vr_last_update(EngineView &engine) {
        const X::VrUpdate &u = engine.vr().last_update();
        VrUpdateDesc out{};
        out.started = u.started;
        out.stopped = u.stopped;
        out.rebuilt = u.rebuilt;
        out.focus_changed = u.focus_changed;
        out.user_present_changed = u.user_present_changed;
        out.user_present = u.user_present;
        out.visibility_mask_changed_views = u.visibility_mask_changed_views;
        for (const auto &c : u.performance_changes) out.performance_changes.push_back(PerfChangeDesc{c.domain, c.from, c.to});
        return out;
    }

    std::uint32_t vr_session_generation(EngineView &engine) { return engine.vr().session_generation(); }

    void vr_request_exit(EngineView &engine) { unwrap_void(need_session(engine.vr()).request_exit()); }

    std::uint32_t vr_space_create_reference(EngineView &engine, std::uint32_t space_type, std::array<float, 7> offset) {
        if (space_type > static_cast<std::uint32_t>(X::ReferenceSpace::LocalFloor)) {
            fail("a reference space type is 0 to 3");
        }
        const X::Pose pose = pose_of(offset);
        X::VrRuntime &vr = engine.vr();
        (void)need_session(vr);
        return unwrap(vr.create_reference_space(static_cast<X::ReferenceSpace>(space_type), pose));
    }

    std::uint32_t vr_space_create_action(EngineView &engine, std::uint32_t action, rust::Str subaction, std::array<float, 7> offset) {
        const X::Pose pose = pose_of(offset);
        X::VrRuntime &vr = engine.vr();
        const X::ActionId id = action_of(vr, action);
        const std::string sub = str(subaction);
        return unwrap(vr.create_action_space(id, view_of(sub), pose));
    }

    void vr_space_destroy(EngineView &engine, std::uint32_t id) {
        X::VrRuntime &vr = engine.vr();
        if (id == 0 || vr.find_space(id) == nullptr) {
            throw gone(vr, "the space");
        }
        vr.destroy_space(id);
    }

    SpaceLocationDesc vr_space_locate(EngineView &engine, std::uint32_t space, std::uint32_t base, std::int64_t time_ns, bool eye_gaze_sample_time) {
        X::VrRuntime &vr = engine.vr();
        const X::Space *target = vr.find_space(space);
        const X::Space *relative_to = vr.find_space(base);
        if (target == nullptr) throw gone(vr, "the space");
        if (relative_to == nullptr) throw gone(vr, "the base space");
        return location_out(unwrap(target->locate(*relative_to, time_ns, eye_gaze_sample_time)));
    }

    rust::Vec<SpaceLocationDesc> vr_spaces_locate(EngineView &engine, rust::Slice<const std::uint32_t> spaces, std::uint32_t base, std::int64_t time_ns) {
        if (spaces.empty() || spaces.size() > 1024) {
            fail("need 1 to 1024 spaces");
        }
        X::VrRuntime &vr = engine.vr();
        X::Session &session = need_session(vr);
        const X::Space *relative_to = vr.find_space(base);
        if (relative_to == nullptr) throw gone(vr, "the base space");
        std::vector<const X::Space *> list;
        for (const std::uint32_t id : spaces) {
            const X::Space *space = vr.find_space(id);
            if (space == nullptr) throw gone(vr, "a space");
            list.push_back(space);
        }
        rust::Vec<SpaceLocationDesc> out;
        for (const X::SpaceLocation &l : unwrap(session.locate_spaces(*relative_to, time_ns, list))) out.push_back(location_out(l));
        return out;
    }

    LocatedViewsDesc vr_locate_views(EngineView &engine, std::uint32_t space, std::int64_t time_ns) {
        X::VrRuntime &vr = engine.vr();
        X::Session &session = need_session(vr);
        const X::Space *target = vr.find_space(space);
        if (target == nullptr) throw gone(vr, "the space");
        const X::LocatedViews located = unwrap(session.locate_views(*target, time_ns));
        LocatedViewsDesc out{};
        out.usable = located.usable();
        for (std::uint32_t i = 0; i < std::min<std::uint32_t>(located.views.count, X::max_views); ++i) {
            const X::EyeView &eye = located.views.eyes[i];
            out.views.push_back(EyeViewDesc{pose_out(eye.pose), eye.fov.left, eye.fov.right, eye.fov.up, eye.fov.down});
        }
        return out;
    }

    rust::Vec<std::int64_t> vr_swapchain_formats(EngineView &engine) {
        rust::Vec<std::int64_t> out;
        for (const std::int64_t f : unwrap(need_session(engine.vr()).swapchain_formats())) out.push_back(f);
        return out;
    }

    std::uint32_t vr_swapchain_create(EngineView &engine, const SwapchainDescBr &desc) {
        if (desc.width == 0 || desc.height == 0 || desc.width > 65536 || desc.height > 65536 || desc.array_size == 0 || desc.array_size > 256 || desc.sample_count == 0 ||
            desc.mip_count == 0 || (desc.face_count != 1 && desc.face_count != 6)) {
            fail("need a size of 1 to 65536, 1 to 256 array layers, samples, mips, and 1 or 6 faces");
        }
        X::VrRuntime &vr = engine.vr();
        (void)need_session(vr);
        X::SwapchainDesc native;
        native.format = desc.format;
        native.width = desc.width;
        native.height = desc.height;
        native.array_size = desc.array_size;
        native.sample_count = desc.sample_count;
        native.mip_count = desc.mip_count;
        native.face_count = desc.face_count;
        native.color = desc.color;
        native.sampled = desc.sampled;
        native.foveation_density_map = desc.foveation_density_map;
        return unwrap(vr.create_swapchain(native));
    }

    namespace {
        [[nodiscard]] X::Swapchain &swapchain_of(X::VrRuntime &vr, std::uint32_t id) {
            X::Swapchain *swapchain = vr.find_swapchain(id);
            if (swapchain == nullptr) {
                throw gone(vr, "the swapchain");
            }
            return *swapchain;
        }
    } // namespace

    void vr_swapchain_destroy(EngineView &engine, std::uint32_t id) {
        X::VrRuntime &vr = engine.vr();
        (void)swapchain_of(vr, id);
        vr.destroy_swapchain(id);
    }

    rust::Vec<std::uint64_t> vr_swapchain_images(EngineView &engine, std::uint32_t id) {
        rust::Vec<std::uint64_t> out;
        for (const std::uint64_t image : swapchain_of(engine.vr(), id).images()) out.push_back(image);
        return out;
    }

    std::uint32_t vr_swapchain_acquire(EngineView &engine, std::uint32_t id) { return unwrap(swapchain_of(engine.vr(), id).acquire()); }
    void vr_swapchain_wait(EngineView &engine, std::uint32_t id, std::int64_t timeout_ns) { unwrap_void(swapchain_of(engine.vr(), id).wait(timeout_ns)); }
    void vr_swapchain_release(EngineView &engine, std::uint32_t id) { unwrap_void(swapchain_of(engine.vr(), id).release()); }

    void vr_end_frame_layers(EngineView &engine, float near_z, float far_z, bool reverse_z, rust::Slice<const LayerDesc> layers) {
        if (!std::isfinite(near_z) || !std::isfinite(far_z) || !(near_z > 0.0f) || !(far_z > near_z)) {
            fail("the depth planes must be finite with 0 < near_z < far_z");
        }
        if (layers.size() > 64) {
            fail("at most 64 layers");
        }
        std::vector<X::UserLayer> list;
        for (const LayerDesc &l : layers) {
            if (l.kind > static_cast<std::uint32_t>(X::UserLayer::Kind::Cube) || l.eyes > 2) {
                fail("an unknown layer kind or eye visibility");
            }
            if (!finite_all(l.size.data(), 2) || !finite_all(l.bias.data(), 2) || !std::isfinite(l.radius) || !std::isfinite(l.central_angle) || !std::isfinite(l.aspect_ratio) ||
                !std::isfinite(l.upper_vertical_angle) || !std::isfinite(l.lower_vertical_angle) || !finite_all(l.color_scale.data(), 4) || !finite_all(l.color_bias.data(), 4)) {
                fail("a layer's numbers must be finite");
            }
            X::UserLayer out;
            out.kind = static_cast<X::UserLayer::Kind>(l.kind);
            out.space = l.space;
            out.eyes = static_cast<X::EyeVisibility>(l.eyes);
            out.swapchain = l.swapchain;
            out.array_index = l.array_index;
            out.x = l.x;
            out.y = l.y;
            out.width = l.width;
            out.height = l.height;
            out.pose = pose_of(l.pose);
            out.size = {l.size[0], l.size[1]};
            out.bias = {l.bias[0], l.bias[1]};
            out.radius = l.radius;
            out.central_angle = l.central_angle;
            out.aspect_ratio = l.aspect_ratio;
            out.upper_vertical_angle = l.upper_vertical_angle;
            out.lower_vertical_angle = l.lower_vertical_angle;
            out.flags = {l.correct_chromatic_aberration, l.blend_texture_source_alpha, l.unpremultiplied_alpha, l.inverted_alpha};
            if (l.use_color_scale_bias) {
                out.color_scale_bias = X::ColorScaleBias{{l.color_scale[0], l.color_scale[1], l.color_scale[2], l.color_scale[3]},
                                                         {l.color_bias[0], l.color_bias[1], l.color_bias[2], l.color_bias[3]}};
            }
            list.push_back(std::move(out));
        }
        X::VrRuntime::EndInfo info;
        info.near_z = near_z;
        info.far_z = far_z;
        info.reverse_z = reverse_z;
        unwrap_void(engine.vr().end_frame_with_layers(info, list));
    }

    MaskDesc vr_visibility_mask(EngineView &engine, std::uint32_t view, std::uint32_t mask_type) {
        if (mask_type > static_cast<std::uint32_t>(X::VisibilityMaskType::LineLoop)) {
            fail("unknown mask type");
        }
        X::VisibilityMasks *masks = engine.vr().visibility_masks();
        if (masks == nullptr) {
            unavailable("the runtime has no visibility masks");
        }
        if (view >= masks->view_count()) {
            throw std::out_of_range("view index out of range");
        }
        const X::VisibilityMask *mask = unwrap(masks->get(view, static_cast<X::VisibilityMaskType>(mask_type)));
        MaskDesc out{};
        if (mask == nullptr || mask->empty()) {
            unavailable("the runtime has no such mask for this view");
        }
        for (const glm::vec2 &v : mask->vertices) {
            out.vertices.push_back(v.x);
            out.vertices.push_back(v.y);
        }
        for (const std::uint32_t i : mask->indices) out.indices.push_back(i);
        return out;
    }

    rust::Vec<std::uint64_t> vr_render_model_ids(EngineView &engine) {
        X::VrRuntime &vr = engine.vr();
        (void)need_session(vr);
        rust::Vec<std::uint64_t> out;
        for (const X::RenderModelId id : unwrap(vr.render_model_ids())) out.push_back(id);
        return out;
    }

    std::uint32_t vr_render_model_create(EngineView &engine, std::uint64_t runtime_id, const rust::Vec<rust::String> &gltf_extensions) {
        X::VrRuntime &vr = engine.vr();
        (void)need_session(vr);
        std::vector<std::string> extensions;
        for (const rust::String &e : gltf_extensions) extensions.emplace_back(std::string(e));
        return unwrap(vr.create_render_model(runtime_id, extensions));
    }

    namespace {
        [[nodiscard]] const X::RenderModel &model_of(X::VrRuntime &vr, std::uint32_t id) {
            const X::RenderModel *model = vr.find_render_model(id);
            if (model == nullptr) {
                throw gone(vr, "the render model");
            }
            return *model;
        }
    } // namespace

    void vr_render_model_destroy(EngineView &engine, std::uint32_t model) {
        X::VrRuntime &vr = engine.vr();
        (void)model_of(vr, model);
        vr.destroy_render_model(model);
    }

    RenderModelInfoDesc vr_render_model_info(EngineView &engine, std::uint32_t model) {
        const X::RenderModel &found = model_of(engine.vr(), model);
        RenderModelInfoDesc out{};
        out.animatable_nodes = found.animatable_node_count();
        std::memcpy(out.cache_id.data(), found.cache_id().data.data(), 16);
        return out;
    }

    RenderModelAssetDesc vr_render_model_asset(EngineView &engine, std::array<std::uint8_t, 16> cache_id) {
        X::VrRuntime &vr = engine.vr();
        (void)need_session(vr);
        X::RenderModelCacheId id;
        std::memcpy(id.data.data(), cache_id.data(), 16);
        const X::RenderModelAsset asset = unwrap(vr.load_render_model_asset(id));
        RenderModelAssetDesc out{};
        for (const std::uint8_t b : asset.gltf) out.gltf.push_back(b);
        out.node_names = strings(asset.animatable_node_names);
        return out;
    }

    rust::Vec<NodeStateDesc> vr_render_model_node_states(EngineView &engine, std::uint32_t model, std::int64_t time_ns) {
        rust::Vec<NodeStateDesc> out;
        for (const X::RenderModelNodeState &s : unwrap(model_of(engine.vr(), model).node_states(time_ns))) out.push_back(NodeStateDesc{pose_out(s.pose), s.visible});
        return out;
    }

    rust::Vec<rust::String> vr_render_model_user_paths(EngineView &engine, std::uint32_t model) { return strings(unwrap(model_of(engine.vr(), model).user_paths())); }

    std::uint32_t vr_render_model_space(EngineView &engine, std::uint32_t model) {
        X::VrRuntime &vr = engine.vr();
        (void)model_of(vr, model);
        return unwrap(vr.create_render_model_space(model));
    }

} // namespace sturdy_rs::vr_session
