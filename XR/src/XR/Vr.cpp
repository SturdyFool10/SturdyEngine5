#include <XR/Vr.hpp>

#include <Foundation/Foundation.hpp>

#include <Gaze/Global.hpp>

#include <algorithm>
#include <cmath>
#include <format>

namespace SFT::XR {

    namespace {

        [[nodiscard]] bool same_features(const std::vector<Feature> &a, const std::vector<Feature> &b) { return a == b; }

        [[nodiscard]] const char *state_name(VrState state) noexcept {
            switch (state) {
                case VrState::Off: return "off";
                case VrState::WaitingForRuntime: return "waiting for a runtime";
                case VrState::Starting: return "starting";
                case VrState::Running: return "running";
                case VrState::Rebuilding: return "rebuilding";
            }
            return "?";
        }

    } // namespace

    VrRuntime::VrRuntime(VrRuntimeDesc desc) : desc_(std::move(desc)) {}

    VrRuntime::~VrRuntime() { stop("destroyed"); }

    Expected<std::unique_ptr<VrRuntime>> VrRuntime::create(VrRuntimeDesc desc) {
        if (desc.host == nullptr) {
            return fail(ErrorKind::Contract, "VrRuntime::create needs a graphics host");
        }
        return std::unique_ptr<VrRuntime>(new VrRuntime(std::move(desc)));
    }

    Expected<void> VrRuntime::validate(const VrSettings &settings) const {
        if (!(settings.render_scale >= 0.25f && settings.render_scale <= 2.0f)) {
            return fail(ErrorKind::Contract, std::format("render_scale {} is outside 0.25 to 2", settings.render_scale));
        }
        return {};
    }

    bool VrRuntime::instance_policy_differs(const VrSettings &a, const VrSettings &b) const {
        return a.application_name != b.application_name || a.enable_default_extensions != b.enable_default_extensions || a.disabled_extensions != b.disabled_extensions ||
               a.opt_in_extensions != b.opt_in_extensions || !same_features(a.features, b.features);
    }

    // ---- settings ------------------------------------------------------------------------------------------------------------------------------

    Expected<ApplyReport> VrRuntime::set_settings(const VrSettings &next) {
        if (auto ok = validate(next); !ok) {
            return std::unexpected(std::move(ok.error()));
        }
        ApplyReport report;
        const VrSettings prev = settings_;
        settings_ = next;
        const auto note = [&](std::string text) { report.changes.push_back(std::move(text)); };

        if (!next.enabled) {
            if (state_ != VrState::Off) {
                stop("turned off");
                note("VR turned off");
                report.mode = ApplyMode::InPlace;
            }
            return report;
        }

        if (!prev.enabled) {
            note("VR turned on");
            report.mode = ApplyMode::InPlace;
            if (start(now_ns_)) {
                note("session created; waiting for the runtime to be ready");
            } else {
                note(std::format("no VR yet: {} (will keep looking)", status_));
            }
            return report;
        }

        const bool running = state_ == VrState::Starting || state_ == VrState::Running;
        if (running && instance_policy_differs(prev, next)) {
            // OpenXR fixes the enabled extensions (and the application name) per instance: the instance and the session are rebuilt, internally, between frames.
            note("extension policy or application name changed: the OpenXR instance and session are rebuilt");
            rebuild(Level::Instance, now_ns_, nullptr);
            report.mode = ApplyMode::Rebuilt;
            return report;
        }

        // Everything else is applied to what is running.
        if (prev.render_scale != next.render_scale) note(std::format("render scale {} -> {}: swapchains are re-created before the next frame", prev.render_scale, next.render_scale));
        if (prev.submit_depth != next.submit_depth) note(next.submit_depth ? "depth submission on" : "depth submission off");
        if (prev.reference_space != next.reference_space) note("reference space changes before the next frame");
        if (prev.blend_mode != next.blend_mode) note("blend mode changes on the next frame");
        if (prev.cpu_level != next.cpu_level || prev.gpu_level != next.gpu_level) note("performance levels sent to the runtime");
        if (prev.foveation != next.foveation || prev.foveation_level != next.foveation_level || prev.foveation_dynamic != next.foveation_dynamic ||
            prev.foveation_eye_tracked != next.foveation_eye_tracked) {
            note("foveation reconfigured");
        }
        if (prev.eye_gaze != next.eye_gaze) note(next.eye_gaze ? "eye gaze feeds the gaze service" : "eye gaze removed from the gaze service");
        if (prev.track_left_hand != next.track_left_hand || prev.track_right_hand != next.track_right_hand || prev.hand_motion_range != next.hand_motion_range) {
            note("hand tracking reconfigured");
        }
        if (!report.changes.empty()) {
            report.mode = ApplyMode::InPlace;
            if (running) {
                update_foveation();
                register_gaze();
                if (!next.eye_gaze) unregister_gaze();
                update_trackers();
                if (performance_) {
                    if (next.cpu_level) (void)performance_->set_level(PerfDomain::Cpu, *next.cpu_level);
                    if (next.gpu_level) (void)performance_->set_level(PerfDomain::Gpu, *next.gpu_level);
                }
            }
        }
        return report;
    }

    // ---- lifecycle -----------------------------------------------------------------------------------------------------------------------------

    void VrRuntime::wait_for(std::string status, i64 now_ns) {
        status_ = std::move(status);
        state_ = VrState::WaitingForRuntime;
        next_retry_ns_ = now_ns + desc_.retry_interval_ns;
    }

    bool VrRuntime::build_instance() {
        get_proc_addr_ = desc_.get_proc_addr;
        if (get_proc_addr_ == nullptr) {
            if (!loader_) {
                auto opened = OpenXrLoader::open();
                if (!opened) {
                    status_ = opened.error().message;
                    return false;
                }
                loader_.emplace(std::move(*opened));
            }
            get_proc_addr_ = loader_->get_proc_addr();
        }

        InstanceDesc instance_desc;
        instance_desc.application_name = settings_.application_name;
        instance_desc.required_extensions = {std::string(desc_.host->extension_name())};
        instance_desc.enable_defaults = settings_.enable_default_extensions;
        instance_desc.disabled_extensions = settings_.disabled_extensions;
        instance_desc.opt_in_extensions = settings_.opt_in_extensions;
        instance_desc.features = settings_.features;
        auto created = Instance::create(get_proc_addr_, instance_desc);
        if (!created) {
            status_ = created.error().message;
            return false;
        }
        instance_ = std::move(*created);
        ++instances_created_;

        auto hmd = instance_.get_head_mounted_system();
        if (!hmd) {
            status_ = hmd.error().kind == ErrorKind::Unsupported ? "no headset is connected to the OpenXR runtime" : hmd.error().message;
            teardown_instance();
            return false;
        }
        system_ = *hmd;
        auto configuration = instance_.get_view_configuration(system_.id);
        if (!configuration) {
            status_ = configuration.error().message;
            teardown_instance();
            return false;
        }
        views_ = *configuration;
        view_type_ = views_.type;
        blend_modes_.clear();
        if (auto modes = instance_.get_blend_modes(system_.id, view_type_)) {
            blend_modes_ = std::move(*modes);
        }
        return true;
    }

    bool VrRuntime::build_session() {
        // The engine's device must be where the runtime wants it before the session is created against it.
        if (auto attached = desc_.host->attach(instance_, system_); !attached) {
            status_ = std::format("the graphics device could not be prepared for the headset: {}", attached.error().message);
            host_attached_ = false;
            return false;
        }
        host_attached_ = true;
        host_generation_ = desc_.host->device_generation();

        auto made = Session::create(instance_, system_, views_, desc_.host->images(), desc_.host->session_binding());
        if (!made) {
            status_ = made.error().message;
            return false;
        }
        session_ = std::move(*made);
        ++sessions_created_;

        // The reference space: local floor where the runtime has it and it was asked for, falling back to plain local rather than failing.
        space_type_ = settings_.reference_space;
        auto space = session_.create_reference_space(space_type_);
        if (!space && space_type_ != ReferenceSpace::Local) {
            Foundation::log_warn("VR reference space unavailable ({}); using a local space", space.error().message);
            space_type_ = ReferenceSpace::Local;
            space = session_.create_reference_space(space_type_);
        }
        if (!space) {
            status_ = space.error().message;
            teardown_session();
            return false;
        }
        space_ = std::move(*space);

        if (auto converter = TimeConverter::create(instance_)) {
            time_.emplace(std::move(*converter));
        }

        // Input: the engine's gaze action, then the application's. Action sets can be attached only once per session, so this happens here, every time.
        InputBuilder builder;
        gaze_actions_ = declare_eye_gaze(builder);
        if (desc_.declare_actions) {
            desc_.declare_actions(builder);
        }
        AttachReport attach_report;
        if (auto input = builder.attach(instance_, session_, &attach_report)) {
            input_ = std::move(*input);
        } else {
            Foundation::log_warn("VR input could not be set up ({}); continuing without actions", input.error().message);
        }
        for (const std::string &skipped : attach_report.skipped_profiles) {
            Foundation::log_info("VR input profile skipped: {}", skipped);
        }

        if (auto masks = VisibilityMasks::create(instance_, session_, views_)) {
            masks_.emplace(std::move(*masks));
        }
        if (auto performance = Performance::create(instance_, session_)) {
            performance_.emplace(std::move(*performance));
            if (settings_.cpu_level) (void)performance_->set_level(PerfDomain::Cpu, *settings_.cpu_level);
            if (settings_.gpu_level) (void)performance_->set_level(PerfDomain::Gpu, *settings_.gpu_level);
        }
        update_foveation();
        update_trackers();
        register_gaze();
        state_ = VrState::Starting;
        status_.clear();
        return true;
    }

    bool VrRuntime::start(i64 now_ns) {
        if (!build_instance() || !build_session()) {
            if (status_.empty()) {
                status_ = "VR could not start";
            }
            teardown_instance();
            wait_for(status_, now_ns);
            return false;
        }
        return true;
    }

    void VrRuntime::teardown_session() {
        unregister_gaze();
        if (frame_begun_ && session_.valid()) {
            XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
            end.displayTime = current_.display_time;
            end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
            (void)session_.end_frame_raw(end);
        }
        frame_begun_ = false;
        current_ = {};
        // Reverse order of creation: everything that refers to the session goes before it.
        swapchains_.reset();
        hands_[0].reset();
        hands_[1].reset();
        runtime_foveation_.reset();
        foveation_profile_ = {};
        performance_.reset();
        masks_.reset();
        input_ = Input{};
        gaze_actions_ = {};
        time_.reset();
        space_ = Space{};
        session_ = Session{};
        effective_foveation_ = VrFoveationMode::Off;
    }

    void VrRuntime::teardown_instance() {
        teardown_session();
        if (host_attached_) {
            desc_.host->detach();
            host_attached_ = false;
        }
        instance_ = Instance{};
        blend_modes_.clear();
    }

    void VrRuntime::stop(const char *why) {
        if (state_ == VrState::Off) {
            return;
        }
        Foundation::log_info("VR stopping ({})", why);
        teardown_instance();
        state_ = VrState::Off;
        status_.clear();
    }

    void VrRuntime::rebuild(Level level, i64 now_ns, VrUpdate *update) {
        Foundation::log_info("VR rebuilding the {}", level == Level::Instance ? "OpenXR instance and session" : "session");
        state_ = VrState::Rebuilding;
        bool ok = false;
        if (level == Level::Instance) {
            teardown_instance();
            ok = build_instance() && build_session();
        } else {
            teardown_session();
            ok = build_session();
        }
        if (!ok) {
            if (status_.empty()) {
                status_ = "VR could not be rebuilt";
            }
            teardown_instance();
            wait_for(status_, now_ns);
        }
        if (update != nullptr) {
            update->rebuilt = true;
        }
    }

    // ---- per-frame upkeep ----------------------------------------------------------------------------------------------------------------------

    Expected<VrUpdate> VrRuntime::update(i64 now_ns) {
        now_ns_ = now_ns;
        VrUpdate out;
        if (!settings_.enabled) {
            return out;
        }
        if (state_ == VrState::Off) {
            // Enabled but never started (for instance settings applied before the first update): start now.
            (void)start(now_ns);
            return out;
        }
        if (state_ == VrState::WaitingForRuntime) {
            if (now_ns >= next_retry_ns_ && start(now_ns)) {
                Foundation::log_info("VR found a runtime and headset");
            }
            return out;
        }

        // The graphics device was replaced under the session (a switch, a loss recovery): the session bound to the old one is dead.
        if (!frame_begun_ && desc_.host->device_generation() != host_generation_) {
            rebuild(Level::Session, now_ns, &out);
            return out;
        }
        if (pending_rebuild_ && !frame_begun_) {
            pending_rebuild_ = false;
            rebuild(pending_level_, now_ns, &out);
            return out;
        }

        auto polled = session_.update();
        if (!polled) {
            Foundation::log_warn("VR session update failed ({}); rebuilding", polled.error().message);
            pending_rebuild_ = true;
            pending_level_ = Level::Session;
            return out;
        }
        const SessionUpdate &event = *polled;
        if (event.started) {
            state_ = VrState::Running;
            out.started = true;
        }
        if (event.stopped) {
            state_ = VrState::Starting;
            out.stopped = true;
        }
        out.focus_changed = event.focus_changed;
        out.user_present_changed = event.user_present_changed;
        out.user_present = event.user_present;
        out.visibility_mask_changed_views = event.visibility_mask_changed_views;
        out.performance_changes = event.performance_changes;
        if (masks_ && event.visibility_mask_changed_views != 0) {
            masks_->invalidate_views(event.visibility_mask_changed_views);
        }
        if (event.exit_requested) {
            // The user left VR from the runtime's own menu: VR goes off (the application sees it in `settings()`); turning it on again is just another setting.
            settings_.enabled = false;
            stop("the user exited from the runtime");
            out.stopped = true;
            return out;
        }
        if (event.lost) {
            // A lost session or instance: rebuild the instance (the runtime may have restarted) and everything above it.
            pending_rebuild_ = true;
            pending_level_ = Level::Instance;
            return out;
        }

        // Settings that change the objects of the running session apply between frames.
        if (!frame_begun_ && space_.valid() && space_type_ != settings_.reference_space) {
            auto space = session_.create_reference_space(settings_.reference_space);
            if (space) {
                space_ = std::move(*space);
                space_type_ = settings_.reference_space;
                swapchains_.reset();
                if (gaze_provider_) {
                    unregister_gaze();
                    register_gaze();
                }
            } else {
                settings_.reference_space = space_type_; // keep what works rather than loop on a refusal
            }
        }
        return out;
    }

    void VrRuntime::register_gaze() {
        if (desc_.gaze == nullptr || !settings_.eye_gaze || gaze_id_.valid() || !input_.valid() || !gaze_actions_.declared() || !space_.valid()) {
            return;
        }
        gaze_provider_ = std::make_shared<OpenXrGazeProvider>(input_, gaze_actions_, space_, system_.eye_gaze_interaction);
        if (time_) {
            gaze_provider_->set_time_converter(&*time_);
        }
        gaze_id_ = desc_.gaze->add_provider(gaze_provider_, Gaze::headset_priority);
    }

    void VrRuntime::unregister_gaze() {
        if (desc_.gaze != nullptr && gaze_id_.valid()) {
            desc_.gaze->remove_provider(gaze_id_);
        }
        gaze_id_ = {};
        gaze_provider_.reset();
    }

    void VrRuntime::update_trackers() {
        for (int i = 0; i < 2; ++i) {
            const Hand hand = i == 0 ? Hand::Left : Hand::Right;
            const bool wanted = (i == 0 ? settings_.track_left_hand : settings_.track_right_hand) && session_.valid();
            if (!wanted) {
                hands_[i].reset();
                continue;
            }
            if (hands_[i] && hands_[i]->desc().motion_range == settings_.hand_motion_range) {
                continue;
            }
            hands_[i].reset();
            HandTrackerDesc desc;
            desc.hand = hand;
            desc.motion_range = settings_.hand_motion_range;
            if (auto tracker = HandTracker::create(instance_, session_, system_, desc)) {
                hands_[i].emplace(std::move(*tracker));
            }
        }
    }

    void VrRuntime::update_foveation() {
        if (!session_.valid()) {
            return;
        }
        VrFoveationMode wanted = settings_.foveation;
        if (wanted == VrFoveationMode::Runtime) {
            // (Re)create the runtime-side object so an old profile is destroyed, then a profile for the current settings.
            runtime_foveation_.reset();
            foveation_profile_ = {};
            if (auto foveation = RuntimeFoveation::create(instance_, session_, system_)) {
                FoveationProfileDesc profile;
                profile.level = settings_.foveation_level;
                profile.dynamic = settings_.foveation_dynamic;
                profile.eye_tracked = settings_.foveation_eye_tracked;
                if (auto id = foveation->create_profile(profile)) {
                    foveation_profile_ = *id;
                    runtime_foveation_.emplace(std::move(*foveation));
                    if (swapchains_ && swapchains_->foveated && !frame_begun_) {
                        (void)runtime_foveation_->apply(swapchains_->color, foveation_profile_);
                    }
                }
            }
            if (!runtime_foveation_) {
                wanted = VrFoveationMode::Engine; // the runtime cannot do it: the engine's own shading takes over
            }
        } else {
            runtime_foveation_.reset();
            foveation_profile_ = {};
        }
        effective_foveation_ = wanted;
        // The swapchain's density-map support is fixed at creation: re-create it (lazily, before the next frame) when the mode crosses that line.
        if (swapchains_ && swapchains_->foveated != (effective_foveation_ == VrFoveationMode::Runtime) && !frame_begun_) {
            swapchains_.reset();
        }
    }

    // ---- frames --------------------------------------------------------------------------------------------------------------------------------

    bool VrRuntime::ensure_swapchains() {
        const ViewConfigurationView &view = views_.views.front();
        const f32 scale = std::clamp(settings_.render_scale, 0.25f, 2.0f);
        const u32 width = std::clamp<u32>(static_cast<u32>(std::lround(static_cast<f32>(view.recommended_width) * scale)), 16u, std::max(view.max_width, 16u));
        const u32 height = std::clamp<u32>(static_cast<u32>(std::lround(static_cast<f32>(view.recommended_height) * scale)), 16u, std::max(view.max_height, 16u));
        const bool foveated = effective_foveation_ == VrFoveationMode::Runtime && runtime_foveation_.has_value();
        const bool want_depth = settings_.submit_depth && session_.features().layer_depth && !desc_.host->preferred_depth_formats().empty();

        if (swapchains_ && swapchains_->width == width && swapchains_->height == height && swapchains_->foveated == foveated && swapchains_->depth_requested == want_depth) {
            return true;
        }
        swapchains_.reset();

        Swapchains created;
        auto color_format = session_.pick_swapchain_format(desc_.host->preferred_color_formats());
        if (!color_format) {
            Foundation::log_warn("VR: no colour swapchain format: {}", color_format.error().message);
            return false;
        }
        SwapchainDesc color_desc;
        color_desc.format = *color_format;
        color_desc.width = width;
        color_desc.height = height;
        color_desc.array_size = static_cast<u32>(views_.views.size());
        color_desc.sample_count = desc_.sample_count;
        color_desc.foveation_density_map = foveated;
        auto color = session_.create_swapchain(color_desc);
        if (!color) {
            Foundation::log_warn("VR: colour swapchain: {}", color.error().message);
            return false;
        }
        created.color = std::move(*color);
        created.color_format = *color_format;
        created.width = width;
        created.height = height;
        created.foveated = foveated;

        if (want_depth) {
            if (auto formats = session_.swapchain_formats()) {
                for (const i64 preferred : desc_.host->preferred_depth_formats()) {
                    if (std::ranges::find(*formats, preferred) == formats->end()) {
                        continue;
                    }
                    SwapchainDesc depth_desc = color_desc;
                    depth_desc.format = preferred;
                    depth_desc.color = false;
                    depth_desc.sampled = false;
                    depth_desc.foveation_density_map = false;
                    if (auto depth = session_.create_swapchain(depth_desc)) {
                        created.depth = std::move(*depth);
                        created.depth_format = preferred;
                        created.has_depth = true;
                    }
                    break;
                }
            }
        }
        created.depth_requested = want_depth;
        if (foveated && runtime_foveation_ && foveation_profile_.valid()) {
            (void)runtime_foveation_->apply(created.color, foveation_profile_);
        }
        swapchains_.emplace(std::move(created));
        return true;
    }

    Expected<std::optional<VrFrame>> VrRuntime::begin_frame() {
        if (state_ != VrState::Running || !session_.running()) {
            return std::optional<VrFrame>{};
        }
        if (frame_begun_) {
            return fail(ErrorKind::Contract, "VrRuntime::begin_frame called again before end_frame");
        }
        auto waited = session_.wait_frame();
        if (!waited) {
            pending_rebuild_ = true;
            pending_level_ = Level::Session;
            return std::unexpected(std::move(waited.error()));
        }
        if (auto begun = session_.begin_frame(); !begun) {
            pending_rebuild_ = true;
            pending_level_ = Level::Session;
            return std::unexpected(std::move(begun.error()));
        }
        frame_begun_ = true;

        VrFrame frame;
        frame.display_time = waited->predicted_display_time;
        frame.should_render = waited->should_render && !session_.frame_discarded();
        if (input_.valid()) {
            (void)input_.sync();
        }
        if (gaze_provider_) {
            gaze_provider_->set_frame_time(frame.display_time);
        }

        if (frame.should_render) {
            auto located = session_.locate_views(space_, frame.display_time);
            if (!located || !located->usable()) {
                frame.should_render = false; // tracking lost this frame: do not render from stale poses
            } else {
                frame.views = *located;
            }
        }
        if (frame.should_render && !ensure_swapchains()) {
            frame.should_render = false;
        }
        if (frame.should_render) {
            auto color_index = swapchains_->color.acquire();
            if (color_index && swapchains_->color.wait()) {
                swapchains_->held_index = *color_index;
                swapchains_->image_held = true;
                frame.color_image = swapchains_->color.images()[*color_index];
                if (*color_index < swapchains_->color.density_maps().size()) {
                    frame.density_map = swapchains_->color.density_maps()[*color_index];
                }
            } else {
                frame.should_render = false;
            }
            if (frame.should_render && swapchains_->has_depth) {
                auto depth_index = swapchains_->depth.acquire();
                if (depth_index && swapchains_->depth.wait()) {
                    frame.depth_image = swapchains_->depth.images()[*depth_index];
                }
            }
        }
        if (frame.should_render) {
            frame.width = swapchains_->width;
            frame.height = swapchains_->height;
            frame.array_layers = static_cast<u32>(views_.views.size());
            frame.color_format = swapchains_->color_format;
            frame.depth_format = swapchains_->depth_format;
            for (int i = 0; i < 2; ++i) {
                if (hands_[i]) {
                    if (auto hand = hands_[i]->locate(space_, frame.display_time)) {
                        frame.hands[i] = *hand;
                    }
                }
            }
            if (effective_foveation_ == VrFoveationMode::Runtime && runtime_foveation_ && runtime_foveation_->support().eye_tracked) {
                if (auto centres = runtime_foveation_->eye_tracked_state()) {
                    frame.eye_tracked_foveation = *centres;
                }
            }
        }
        current_.display_time = frame.display_time;
        current_.should_render = frame.should_render;
        current_.depth_image = frame.depth_image;
        current_.views = frame.views;
        return std::optional<VrFrame>{std::move(frame)};
    }

    Expected<void> VrRuntime::end_frame(const EndInfo &info, std::span<const Layer> extra_layers) {
        if (!frame_begun_) {
            return fail(ErrorKind::Contract, "VrRuntime::end_frame called without begin_frame");
        }
        frame_begun_ = false;
        const bool rendered = current_.should_render && swapchains_ && swapchains_->image_held;
        if (swapchains_ && swapchains_->image_held) {
            (void)swapchains_->color.release();
            if (swapchains_->has_depth && current_.depth_image != 0) {
                (void)swapchains_->depth.release();
            }
            swapchains_->image_held = false;
        }

        // The headset's own preference wins when it does not offer what was asked for.
        XrEnvironmentBlendMode blend = settings_.blend_mode;
        if (!blend_modes_.empty() && std::ranges::find(blend_modes_, blend) == blend_modes_.end()) {
            blend = blend_modes_.front();
        }
        const i64 display_time = current_.display_time;

        Expected<void> submitted;
        if (rendered) {
            // One projection layer, refilled in place each frame (its view vector keeps its capacity).
            projection_.space = &space_;
            projection_.flags = {};
            projection_.color_scale_bias.reset();
            projection_.views.clear();
            for (u32 i = 0; i < current_.views.views.count; ++i) {
                LayerView &view = projection_.views.emplace_back();
                view.image = SubImage{&swapchains_->color, i, 0, 0, swapchains_->width, swapchains_->height};
                view.eye = current_.views.views.eyes[i];
                if (swapchains_->has_depth && current_.depth_image != 0) {
                    DepthInfo depth;
                    depth.image = SubImage{&swapchains_->depth, i, 0, 0, swapchains_->width, swapchains_->height};
                    depth.near_z = info.reverse_z ? info.far_z : info.near_z;
                    depth.far_z = info.reverse_z ? info.near_z : info.far_z;
                    view.depth = depth;
                }
            }
            submitted = submit_projection_frame(session_, display_time, blend, projection_, extra_layers);
        } else {
            submitted = submit_frame(session_, display_time, blend, extra_layers);
        }
        current_ = {};
        if (!submitted && submitted.error().kind == ErrorKind::Runtime) {
            pending_rebuild_ = true;
            pending_level_ = Level::Session;
        }
        return submitted;
    }

} // namespace SFT::XR
