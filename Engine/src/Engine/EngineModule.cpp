#include <Engine/EngineModule.hpp>
#include <Foundation/Trace.hpp>
#include <Gaze/Global.hpp>
#include <Engine/VrHost.hpp>

namespace SFT::Engine {

    /// Returns the current or globally available config value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const EngineConfig &Engine::config() const noexcept { return config_; }

    /// Returns the current or globally available capabilities value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const Core::RendererCapabilities &Engine::capabilities() const noexcept { return capabilities_; }

    /// Renders the requested content using the current rendering state.
    ///
    /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
    /// @note This function does not throw exceptions.
    [[nodiscard]] SFT::Renderer::Renderer *Engine::renderer() noexcept { return &renderer_; }

    /// Renders the requested content using the current rendering state.
    ///
    /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const SFT::Renderer::Renderer *Engine::renderer() const noexcept { return &renderer_; }

    /// Returns the current or globally available ECS world value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] Ecs::World &Engine::ecs_world() noexcept { return ecs_world_; }

    /// Returns the current or globally available ECS world value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const Ecs::World &Engine::ecs_world() const noexcept { return ecs_world_; }

    /// Performs the queue window event operation for `Engine` using the supplied arguments.
    ///
    /// @param window Window used or affected by the operation.
    /// @param event Event used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    void Engine::queue_window_event(WindowManager::WindowId window,
                                    const WindowManager::WindowEvent &event) {
        platform_event_inbox_.push(window, event);
    }

    void Engine::inject_key_event(WindowManager::WindowId window, WindowManager::KeyboardKey key, bool pressed, u32 modifiers, bool repeat) {
        WindowManager::WindowEvent event;
        event.kind = pressed ? WindowManager::WindowEventKind::KeyPressed : WindowManager::WindowEventKind::KeyReleased;
        event.keyboard.key_code = key;
        event.keyboard.modifiers = modifiers;
        event.keyboard.repeat = repeat;
        event.source.synthetic = true;
        queue_window_event(window, event);
    }

    void Engine::inject_text_event(WindowManager::WindowId window, std::string_view utf8) {
        WindowManager::WindowEvent event;
        event.kind = WindowManager::WindowEventKind::TextInput;
        // Leave room for the terminator; longer input is split so no character is silently dropped.
        constexpr usize capacity = sizeof(event.text.utf8) - 1;
        while (!utf8.empty()) {
            usize take = std::min(utf8.size(), capacity);
            // Never cut a multi-byte sequence in half.
            while (take < utf8.size() && take > 0 && (static_cast<unsigned char>(utf8[take]) & 0xC0U) == 0x80U) {
                --take;
            }
            if (take == 0) {
                break;
            }
            event.text = {};
            std::copy_n(utf8.data(), take, event.text.utf8);
            event.source.synthetic = true;
            queue_window_event(window, event);
            utf8.remove_prefix(take);
        }
    }

    void Engine::inject_mouse_move(WindowManager::WindowId window, f32 x, f32 y, f32 delta_x, f32 delta_y, u32 buttons) {
        WindowManager::WindowEvent event;
        event.kind = WindowManager::WindowEventKind::MouseMoved;
        event.mouse_move = {.x = x, .y = y, .delta_x = delta_x, .delta_y = delta_y, .buttons = buttons};
        event.source.synthetic = true;
        queue_window_event(window, event);
    }

    void Engine::inject_mouse_button(WindowManager::WindowId window, WindowManager::MouseButton button, bool pressed, f32 x, f32 y, u8 clicks) {
        WindowManager::WindowEvent event;
        event.kind = pressed ? WindowManager::WindowEventKind::MouseButtonPressed : WindowManager::WindowEventKind::MouseButtonReleased;
        event.mouse_button = {.button = static_cast<u8>(button), .clicks = clicks, .x = x, .y = y, .button_code = button};
        event.source.synthetic = true;
        queue_window_event(window, event);
    }

    void Engine::inject_mouse_wheel(WindowManager::WindowId window, f32 x, f32 y, f32 mouse_x, f32 mouse_y) {
        WindowManager::WindowEvent event;
        event.kind = WindowManager::WindowEventKind::MouseWheel;
        event.mouse_wheel = {.x = x, .y = y, .mouse_x = mouse_x, .mouse_y = mouse_y};
        event.source.synthetic = true;
        queue_window_event(window, event);
    }

    /// Updates the `Engine` state from the supplied values.
    ///
    /// @param delta_seconds `delta_seconds` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    void Engine::update(f64 delta_seconds) {
        SFT_TRACE_SCOPE("Engine::update");
        // The one moment nothing is running: module loads and unloads, system removals and the like queued since the last update
        // happen here. Taken out of the queue first so an action may queue another without deadlocking (it runs next update).
        std::vector<std::function<void()>> actions;
        std::swap(actions, *deferred_actions_.lock());
        for (std::function<void()> &action : actions) {
            action();
        }

        // Gaze first: hooks and systems this update read the freshest eye position, from whichever tracker is live (headset, display, bridged).
        // VR first, so the headset's gaze (registered while a session runs) is polled by the gaze update that follows.
        if (vr_) vr_->update(SFT::Gaze::Service::now_ns());
        SFT::Gaze::global_service().update(SFT::Gaze::Service::now_ns());

        frame_time_.advance(delta_seconds, time_scale_.value());
        fixed_time_.advance(frame_time_.delta_seconds());
        // Hooks run with the world quiet. A snapshot, so a hook may add or remove hooks; one removed by an earlier hook is skipped.
        std::vector<UpdateHook> hooks = *update_hooks_.lock();
        for (const UpdateHook &hook : hooks) {
            bool still_registered = false;
            for (const UpdateHook &live : *update_hooks_.lock()) {
                if (live.id == hook.id) {
                    still_registered = true;
                    break;
                }
            }
            if (still_registered) hook.fn(frame_time_.delta_seconds());
        }
        // Debug shapes drawn last update are gone (or have outlived their lifetime) before this update draws its own.
        debug_draw_.advance(frame_time_.unscaled_delta_seconds());
        // Systems this update read world matrices that reflect every Transform set before it.
        (void)Engine::propagate_transforms();
        update_schedule_.run(ecs_world_);
        // UI trees are laid out once every update system has run, so their builders see this update's state and may read the world.
        // Unscaled time: a paused or slowed game keeps a responsive UI.
        ui_trees_.build(*this, delta_seconds);
        // Panels of those UI trees placed in the world: the render graph's nodes follow the entities.
        world_ui_.sync(*this);
        // Features that joined the frame since the graph was built (the world UI's, an application's) become nodes too.
        if (frame_graph_ && frame_graph_->installed()) frame_graph_->sync_features();
    }

    SFT::Renderer::Graph::EngineFrameGraph &Engine::frame_graph() {
        if (!frame_graph_) frame_graph_ = std::make_unique<SFT::Renderer::Graph::EngineFrameGraph>(*renderer());
        return *frame_graph_;
    }

    Ecs::Entity Engine::spawn_ui_tree(UiTreeDesc desc) { return ecs_world_.spawn(UiTree{std::move(desc)}); }

    usize Engine::render_ui_tree_targets() { return ui_trees_.render_targets(*this); }

    void Engine::defer_to_update_boundary(std::function<void()> action) { deferred_actions_.lock()->push_back(std::move(action)); }

    Engine::UpdateHookId Engine::add_update_hook(std::function<void(f64)> hook) {
        auto hooks = update_hooks_.lock();
        const UpdateHookId id = next_update_hook_id_++;
        hooks->push_back({id, std::move(hook)});
        return id;
    }

    bool Engine::remove_update_hook(UpdateHookId id) {
        auto hooks = update_hooks_.lock();
        return std::erase_if(*hooks, [id](const UpdateHook &hook) { return hook.id == id; }) > 0;
    }

    PropagationStats Engine::propagate_transforms() { return SFT::Engine::propagate_transforms(ecs_world_); }

    DebugDraw &Engine::debug_draw() noexcept { return debug_draw_; }

    const DebugDraw &Engine::debug_draw() const noexcept { return debug_draw_; }

    Text3d &Engine::text_3d() noexcept { return text_3d_; }

    const Text3d &Engine::text_3d() const noexcept { return text_3d_; }

    /// Returns the current or globally available frame time value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const FrameTime &Engine::frame_time() const noexcept { return frame_time_; }

    /// Returns the current or globally available time scale value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] TimeScale &Engine::time_scale() noexcept { return time_scale_; }

    /// Returns the current or globally available time scale value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const TimeScale &Engine::time_scale() const noexcept { return time_scale_; }

    /// Updates schedule from the supplied values.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] Ecs::Schedule &Engine::update_schedule() noexcept { return update_schedule_; }

    /// Renders extraction schedule using the current rendering state.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] Ecs::Schedule &Engine::render_extraction_schedule() noexcept { return render_extraction_schedule_; }

    /// Renders frame requests using the current rendering state.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] RenderFrameRequests &Engine::render_frame_requests() noexcept { return render_frame_requests_; }

    /// Returns the current or globally available light frame requests value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] LightFrameRequests &Engine::light_frame_requests() noexcept { return light_frame_requests_; }

    /// Returns the current or globally available assets value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] AssetManager &Engine::assets() noexcept { return assets_; }

    /// Returns the current or globally available assets value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const AssetManager &Engine::assets() const noexcept { return assets_; }

    /// Returns the current or globally available window state value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] WindowState &Engine::window_state() noexcept { return window_state_; }

    /// Returns the current or globally available window state value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const WindowState &Engine::window_state() const noexcept { return window_state_; }

    /// Returns the current or globally available input state value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] InputState &Engine::input_state() noexcept { return input_state_; }

    /// Returns the current or globally available input state value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const InputState &Engine::input_state() const noexcept { return input_state_; }

    /// Returns the current or globally available window requests value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] WindowRequests &Engine::window_requests() noexcept { return window_requests_; }


    /// Returns the current or globally available UI image cache value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] UiImageCache &Engine::ui_image_cache() noexcept { return ui_image_cache_; }
    /// Returns the current or globally available UI svg cache value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] UiSvgCache &Engine::ui_svg_cache() noexcept { return ui_svg_cache_; }

    /// Returns the current or globally available primary window value.
    ///
    /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
    /// @note This function does not throw exceptions.
    [[nodiscard]] WindowManager::Window *Engine::primary_window() noexcept { return primary_window_; }

    /// Returns the OS-level handle of a managed window by id.
    ///
    /// @param window Window whose handle is wanted.
    ///
    /// @return Returns the handle, or `std::nullopt` when the window is unknown or the platform gave none.
    /// @note This function does not throw exceptions.
    [[nodiscard]] std::optional<WindowManager::NativeWindowHandle> Engine::native_window_handle(WindowManager::WindowId window) const noexcept {
        const WindowSnapshot *snapshot = window_state_.find(window);
        return snapshot != nullptr ? snapshot->native_handle : std::nullopt;
    }

    WindowManager::WindowEffectSupport Engine::window_effect_support(WindowManager::WindowId window,
                                                                     WindowManager::WindowEffectKind kind) const noexcept {
        const std::optional<WindowManager::NativeWindowHandle> handle = native_window_handle(window);
        if (!handle) {
            WindowManager::WindowEffectSupport support;
            support.add("none", WindowManager::EffectAvailability::Unknown, "the window is unknown or has no native handle");
            return support;
        }
        return WindowManager::query_native_window_effect_support(*handle, kind);
    }

    /// Sets the primary window for this `Engine`.
    ///
    /// @param window Window used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Engine::set_primary_window(WindowManager::Window &window) noexcept { primary_window_ = &window; }

    /// Returns the current or globally available shaders value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    [[nodiscard]] const vector<Core::Slang::UnCompiledShader> &Engine::shaders() const noexcept { return shaders_; }

    void Engine::reset_camera_history(Core::RenderSurfaceHandle surface) {
        camera_history_.lock()->erase(static_cast<usize>(surface.window_id));
        jitter_history_.lock()->erase(static_cast<usize>(surface.window_id));
    }

} // namespace SFT::Engine
