#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <algorithm>
#include <expected>
#include <format>
#include <future>
#include <mutex>
#include <memory>
#include <unordered_map>

#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#pragma endregion

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <Core/Core.hpp>
#include <Core/StreamingIo.hpp>
#include <Engine/EngineComponentLayouts.hpp>
#include <Engine/EngineModule.hpp>
#include <WindowManager/WindowManager.hpp>
#include <RHI/RHI.hpp>
#include <Renderer/Renderer.hpp>
#include <Renderer/Text/FontManager.hpp>

using std::format;
using std::optional;
using std::shared_ptr;
using std::span;
using std::string_view;
using std::vector;

using std::unexpected;

namespace RendererApi = SFT::Renderer;

namespace SFT::Engine {

    namespace {

        /// Performs the lower scene integrator operation for `Engine` using the supplied arguments.
        ///
        /// @param integrator `integrator` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RendererApi::SpectralRenderMode lower_scene_integrator(SceneIntegrator integrator) noexcept {
            switch (integrator) {
                case SceneIntegrator::RasterDeferred:
                    return RendererApi::SpectralRenderMode::RasterDeferred;
                case SceneIntegrator::ShadowOnly:
                    return RendererApi::SpectralRenderMode::ShadowOnly;
                case SceneIntegrator::ReflectionOnly:
                    return RendererApi::SpectralRenderMode::ReflectionOnly;
                case SceneIntegrator::AmbientOcclusionOnly:
                    return RendererApi::SpectralRenderMode::AmbientOcclusionOnly;
                case SceneIntegrator::ShadowAndTransmission:
                    return RendererApi::SpectralRenderMode::ShadowAndTransmission;
                case SceneIntegrator::FullPathTracing:
                    return RendererApi::SpectralRenderMode::FullPathTracing;
            }
            return RendererApi::SpectralRenderMode::RasterDeferred;
        }

        [[nodiscard]] RHI::Format to_rhi_format(RenderTargetFormat format) noexcept {
            switch (format) {
                case RenderTargetFormat::Auto: return RHI::Format::Undefined; // the renderer's "Auto"
                case RenderTargetFormat::Bgra8Srgb: return RHI::Format::BGRA8UnormSrgb;
                case RenderTargetFormat::Rgba8Srgb: return RHI::Format::RGBA8UnormSrgb;
                case RenderTargetFormat::Rgba16Float: return RHI::Format::RGBA16Float;
                case RenderTargetFormat::Rgb10A2: return RHI::Format::RGB10A2Unorm;
                case RenderTargetFormat::Bgra8: return RHI::Format::BGRA8Unorm;
                case RenderTargetFormat::Rgba8: return RHI::Format::RGBA8Unorm;
                case RenderTargetFormat::Rgba32Float: return RHI::Format::RGBA32Float;
            }
            return RHI::Format::Undefined;
        }

        [[nodiscard]] RenderTargetFormat from_rhi_format(RHI::Format format) noexcept {
            switch (format) {
                case RHI::Format::Undefined: return RenderTargetFormat::Auto;
                case RHI::Format::RGBA8UnormSrgb: return RenderTargetFormat::Rgba8Srgb;
                case RHI::Format::RGBA16Float: return RenderTargetFormat::Rgba16Float;
                case RHI::Format::RGB10A2Unorm: return RenderTargetFormat::Rgb10A2;
                case RHI::Format::BGRA8Unorm: return RenderTargetFormat::Bgra8;
                case RHI::Format::RGBA8Unorm: return RenderTargetFormat::Rgba8;
                case RHI::Format::RGBA32Float: return RenderTargetFormat::Rgba32Float;
                default: return RenderTargetFormat::Bgra8Srgb;
            }
        }

        [[nodiscard]] RendererApi::OffscreenTargetFeature to_renderer_feature(RenderTargetFeature feature) noexcept {
            switch (feature) {
                case RenderTargetFeature::Auto: return RendererApi::OffscreenTargetFeature::Auto;
                case RenderTargetFeature::Off: return RendererApi::OffscreenTargetFeature::Off;
                case RenderTargetFeature::IfSupported: return RendererApi::OffscreenTargetFeature::IfSupported;
                case RenderTargetFeature::Required: return RendererApi::OffscreenTargetFeature::Required;
            }
            return RendererApi::OffscreenTargetFeature::Auto;
        }

        [[nodiscard]] RenderTargetFeature from_renderer_feature(RendererApi::OffscreenTargetFeature feature) noexcept {
            switch (feature) {
                case RendererApi::OffscreenTargetFeature::Auto: return RenderTargetFeature::Auto;
                case RendererApi::OffscreenTargetFeature::Off: return RenderTargetFeature::Off;
                case RendererApi::OffscreenTargetFeature::IfSupported: return RenderTargetFeature::IfSupported;
                case RendererApi::OffscreenTargetFeature::Required: return RenderTargetFeature::Required;
            }
            return RenderTargetFeature::Auto;
        }

        [[nodiscard]] RendererApi::OffscreenRenderTargetUse to_renderer_use(RenderTargetUse use) noexcept {
            switch (use) {
                case RenderTargetUse::Screen: return RendererApi::OffscreenRenderTargetUse::Screen;
                case RenderTargetUse::World: return RendererApi::OffscreenRenderTargetUse::World;
                case RenderTargetUse::Compute: return RendererApi::OffscreenRenderTargetUse::Compute;
            }
            return RendererApi::OffscreenRenderTargetUse::Screen;
        }

        [[nodiscard]] RenderTargetUse from_renderer_use(RendererApi::OffscreenRenderTargetUse use) noexcept {
            switch (use) {
                case RendererApi::OffscreenRenderTargetUse::Screen: return RenderTargetUse::Screen;
                case RendererApi::OffscreenRenderTargetUse::World: return RenderTargetUse::World;
                case RendererApi::OffscreenRenderTargetUse::Compute: return RenderTargetUse::Compute;
            }
            return RenderTargetUse::Screen;
        }

        [[nodiscard]] RHI::AddressMode to_rhi_address(RenderTargetAddressMode mode) noexcept {
            switch (mode) {
                case RenderTargetAddressMode::ClampToEdge: return RHI::AddressMode::ClampToEdge;
                case RenderTargetAddressMode::Repeat: return RHI::AddressMode::Repeat;
                case RenderTargetAddressMode::MirroredRepeat: return RHI::AddressMode::MirroredRepeat;
            }
            return RHI::AddressMode::ClampToEdge;
        }

        [[nodiscard]] RenderTargetAddressMode from_rhi_address(RHI::AddressMode mode) noexcept {
            switch (mode) {
                case RHI::AddressMode::Repeat: return RenderTargetAddressMode::Repeat;
                case RHI::AddressMode::MirroredRepeat: return RenderTargetAddressMode::MirroredRepeat;
                default: return RenderTargetAddressMode::ClampToEdge;
            }
        }

        [[nodiscard]] RendererApi::OffscreenRenderTargetDescription to_renderer_description(const OffscreenRenderTargetDescription &description) {
            return RendererApi::OffscreenRenderTargetDescription{
                .extent = Core::Extent2D{description.width, description.height},
                .format = to_rhi_format(description.format),
                .sampling = RendererApi::OffscreenRenderTargetSampling{
                    .filter = description.sampling.filter == RenderTargetFilter::Nearest ? RHI::Filter::Nearest : RHI::Filter::Linear,
                    .address = to_rhi_address(description.sampling.address),
                    .max_anisotropy = description.sampling.max_anisotropy,
                },
                .label = description.label,
                .mip_levels = description.mip_levels == render_target_auto_mips ? RendererApi::offscreen_target_auto_mips : description.mip_levels,
                .storage = to_renderer_feature(description.storage),
                .msaa_samples = description.msaa_samples,
                .use = to_renderer_use(description.use),
                .strict = description.strict,
            };
        }

        [[nodiscard]] OffscreenRenderTargetDescription from_renderer_description(const RendererApi::OffscreenRenderTargetDescription &description) {
            return OffscreenRenderTargetDescription{
                .width = description.extent.x,
                .height = description.extent.y,
                .label = description.label,
                .format = from_rhi_format(description.format),
                .sampling = RenderTargetSampling{
                    .filter = description.sampling.filter == RHI::Filter::Nearest ? RenderTargetFilter::Nearest : RenderTargetFilter::Linear,
                    .address = from_rhi_address(description.sampling.address),
                    .max_anisotropy = description.sampling.max_anisotropy,
                },
                .mip_levels = description.mip_levels == RendererApi::offscreen_target_auto_mips ? render_target_auto_mips : description.mip_levels,
                .storage = from_renderer_feature(description.storage),
                .msaa_samples = description.msaa_samples,
                .use = from_renderer_use(description.use),
                .strict = description.strict,
            };
        }

        [[nodiscard]] RenderTargetConfig from_renderer_config(const RendererApi::ResolvedOffscreenRenderTargetConfig &config) {
            return RenderTargetConfig{
                .width = config.extent.x,
                .height = config.extent.y,
                .format = from_rhi_format(config.format),
                .mip_levels = config.mip_levels,
                .filter = config.filter == RHI::Filter::Nearest ? RenderTargetFilter::Nearest : RenderTargetFilter::Linear,
                .address = from_rhi_address(config.address),
                .max_anisotropy = config.max_anisotropy,
                .storage = config.storage,
                .msaa_samples = config.msaa_samples,
                .adjustments = config.adjustments,
            };
        }


    } // namespace


    namespace {

        /// ECS -> renderer extraction is engine behavior, not something each game-logic layer has to remember to re-register (forgetting
        /// rendered no models or lights, silently).
        void register_render_extraction(Ecs::Schedule &schedule) {
            schedule.add_system(
                [](Ecs::Entity entity, const WorldTransform &transform, const ModelRenderer &model_renderer,
                   Ecs::WriteResource<RenderFrameRequests> render) noexcept { render->submit(entity, transform, model_renderer); });
            schedule.add_system(
                [](Ecs::Entity entity, const WorldTransform &transform, const LightGizmoRenderer &gizmo_renderer,
                   Ecs::WriteResource<RenderFrameRequests> render) noexcept { render->submit_gizmo(entity, transform, gizmo_renderer); });
            schedule.add_system(
                [](Ecs::Entity entity, const WorldTransform &transform, const DirectionalLightRenderer &light,
                   Ecs::WriteResource<LightFrameRequests> lights) noexcept { lights->submit(entity, transform, light); });
            schedule.add_system(
                [](Ecs::Entity entity, const WorldTransform &transform, const SpotLightRenderer &light,
                   Ecs::WriteResource<LightFrameRequests> lights) noexcept { lights->submit(entity, transform, light); });
            schedule.add_system(
                [](Ecs::Entity entity, const WorldTransform &transform, const PointLightRenderer &light,
                   Ecs::WriteResource<LightFrameRequests> lights) noexcept { lights->submit(entity, transform, light); });
        }

        /// Audio: pick the listener, keep emitters anchored to their entities (or the listener), then push the listener, collect finished
        /// voices and run acoustics. Registration order is the order they run in.
        void register_audio_systems(Ecs::Schedule &schedule) {
            schedule.add_system([](Ecs::WriteResource<AudioWorld> audio) noexcept { audio->begin_frame(); });
            schedule.add_system([](Ecs::Entity, const AudioListener &listener, const WorldTransform &transform,
                                   Ecs::WriteResource<AudioWorld> audio) noexcept {
                if (listener.enabled) audio->offer_listener(listener.priority, transform.value);
            });
            schedule.add_system([](Ecs::Entity entity, AudioSource &source, const WorldTransform &transform, Ecs::WriteResource<AudioWorld> audio,
                                   Ecs::ReadResource<FrameTime> time) noexcept {
                update_audio_source(*audio, entity, source, transform.value, static_cast<f32>(time->delta_seconds()));
            });
            schedule.add_system([](Ecs::WriteResource<AudioWorld> audio, Ecs::ReadResource<FrameTime> time,
                                   Ecs::EventWriter<AudioSourceEvent> events) noexcept {
                audio->end_frame(static_cast<f32>(time->delta_seconds()));
                for (AudioSourceEvent &event : audio->take_events()) events.send(std::move(event));
            });
        }

        void register_skeleton_animator(Ecs::Schedule &schedule, AssetManager &assets) {
            schedule.add_system([&assets](Ecs::Entity, SkeletonAnimator &animator, Ecs::ReadResource<FrameTime> time) noexcept {
                tick_skeleton_animator(assets, animator, static_cast<f32>(time->delta_seconds()));
            });
        }

        /// Animation-graph players (with their root motion and events) and hierarchy joints driven by a rig.
        void register_graph_animation(Ecs::Schedule &schedule, AssetManager &assets) {
            schedule.add_system([&assets](Ecs::Entity entity, AnimationGraphPlayer &player, WorldTransform &transform, Ecs::ReadResource<FrameTime> time,
                                          Ecs::EventWriter<AnimationEvent> events) noexcept {
                const Animation::RootMotionDelta root = tick_graph_player(assets, player, static_cast<f32>(time->delta_seconds()));
                if (player.apply_root_motion) {
                    transform.value = transform.value * glm::translate(glm::mat4{1.0f}, root.translation) * glm::mat4_cast(root.rotation);
                }
                for (const Animation::FiredEvent &fired : player.events) {
                    events.send(AnimationEvent{.entity = entity, .name = fired.name.cpp_string(), .clip_time = fired.clip_time});
                }
            });
            schedule.add_system([](Ecs::Entity, HierarchyJoint &joint, WorldTransform &transform, Ecs::ReadResource<FrameTime> time) noexcept {
                if (!joint.rig) return;
                joint.rig->evaluate(time->tick_index(), static_cast<f32>(time->delta_seconds()));
                std::lock_guard lock{joint.rig->mutex};
                if (joint.joint < joint.rig->model.size()) transform.value = joint.rig->base * joint.rig->model[joint.joint];
            });
        }

        /// Every typed ECS event stream the platform events are fanned out to.
        struct PlatformEventSinks {
            Ecs::EventWriter<WindowEvent> &window;
            Ecs::EventWriter<KeyboardEvent> &keyboard;
            Ecs::EventWriter<TextInputEvent> &text;
            Ecs::EventWriter<TextEditingEvent> &text_editing;
            Ecs::EventWriter<MouseMoveEvent> &mouse_move;
            Ecs::EventWriter<MouseButtonEvent> &mouse_button;
            Ecs::EventWriter<MouseWheelEvent> &mouse_wheel;
            Ecs::EventWriter<TouchEvent> &touch;
            Ecs::EventWriter<PenEvent> &pen;
            Ecs::EventWriter<WindowStateEvent> &window_state;
        };

        /// Turns the platform's queued window events into the typed ECS event streams. It remembers which mouse buttons each window has seen
        /// go down: a press whose release can never arrive (focus lost, minimized, hidden, closed) is ended here, before any consumer reads
        /// the events, so InputState, UI trees and listeners all see one consistent release.
        class PlatformEventFanout {
          public:
            void route(const WindowEvent &queued, PlatformEventSinks &sinks) {
                sinks.window.send(queued);
                const WindowManager::WindowEvent &event = queued.event;
                track_held_buttons(queued, sinks);
                switch (event.kind) {
                    case WindowManager::WindowEventKind::KeyPressed:
                    case WindowManager::WindowEventKind::KeyReleased:
                        sinks.keyboard.send(KeyboardEvent{
                            .window = queued.window,
                            .key = event.keyboard.key,
                            .scancode = event.keyboard.scancode,
                            .modifiers = event.keyboard.modifiers,
                            .key_code = event.keyboard.key_code,
                            .action = event.kind == WindowManager::WindowEventKind::KeyPressed ? ButtonAction::Pressed : ButtonAction::Released,
                            .repeat = event.keyboard.repeat,
                            .timestamp_ns = event.timestamp_ns,
                            .source = event.source,
                        });
                        break;
                    case WindowManager::WindowEventKind::TextInput:
                        sinks.text.send(TextInputEvent{.window = queued.window, .text = event.text, .timestamp_ns = event.timestamp_ns, .source = event.source});
                        break;
                    case WindowManager::WindowEventKind::TextEditing:
                        sinks.text_editing.send(TextEditingEvent{.window = queued.window, .text = event.editing, .timestamp_ns = event.timestamp_ns});
                        break;
                    case WindowManager::WindowEventKind::MouseMoved:
                        sinks.mouse_move.send(MouseMoveEvent{.window = queued.window, .mouse = event.mouse_move, .timestamp_ns = event.timestamp_ns, .source = event.source});
                        break;
                    case WindowManager::WindowEventKind::MouseButtonPressed:
                    case WindowManager::WindowEventKind::MouseButtonReleased:
                        sinks.mouse_button.send(MouseButtonEvent{
                            .window = queued.window,
                            .timestamp_ns = event.timestamp_ns,
                            .mouse = event.mouse_button,
                            .source = event.source,
                            .action = event.kind == WindowManager::WindowEventKind::MouseButtonPressed ? ButtonAction::Pressed : ButtonAction::Released,
                        });
                        break;
                    case WindowManager::WindowEventKind::MouseWheel:
                        sinks.mouse_wheel.send(MouseWheelEvent{.window = queued.window, .wheel = event.mouse_wheel, .timestamp_ns = event.timestamp_ns, .source = event.source});
                        break;
                    case WindowManager::WindowEventKind::TouchDown:
                    case WindowManager::WindowEventKind::TouchUp:
                    case WindowManager::WindowEventKind::TouchMotion:
                    case WindowManager::WindowEventKind::TouchCanceled:
                        sinks.touch.send(TouchEvent{.window = queued.window, .kind = event.kind, .touch = event.touch, .timestamp_ns = event.timestamp_ns});
                        break;
                    case WindowManager::WindowEventKind::PenProximityIn:
                    case WindowManager::WindowEventKind::PenProximityOut:
                    case WindowManager::WindowEventKind::PenDown:
                    case WindowManager::WindowEventKind::PenUp:
                    case WindowManager::WindowEventKind::PenMotion:
                    case WindowManager::WindowEventKind::PenButtonDown:
                    case WindowManager::WindowEventKind::PenButtonUp:
                    case WindowManager::WindowEventKind::PenAxis:
                        sinks.pen.send(PenEvent{.window = queued.window, .kind = event.kind, .pen = event.pen, .timestamp_ns = event.timestamp_ns});
                        break;
                    default:
                        sinks.window_state.send(WindowStateEvent{
                            .window = queued.window,
                            .kind = event.kind,
                            .position = event.position,
                            .resize = event.resize,
                            .timestamp_ns = event.timestamp_ns,
                        });
                        break;
                }
            }

          private:
            static u32 button_bit(WindowManager::MouseButton button) noexcept {
                const u32 index = static_cast<u32>(button);
                return index < 32 ? (1U << index) : 0U;
            }

            /// Whether the event ends everything the window was holding (focus gone, or the window itself going away).
            static bool ends_window_holds(WindowManager::WindowEventKind kind) noexcept {
                return kind == WindowManager::WindowEventKind::FocusLost || kind == WindowManager::WindowEventKind::Minimized ||
                       kind == WindowManager::WindowEventKind::Hidden || kind == WindowManager::WindowEventKind::CloseRequested;
            }

            void track_held_buttons(const WindowEvent &queued, PlatformEventSinks &sinks) {
                const WindowManager::WindowEvent &event = queued.event;
                if (event.kind == WindowManager::WindowEventKind::MouseButtonPressed) {
                    held_buttons_[queued.window] |= button_bit(event.mouse_button.button_code);
                } else if (event.kind == WindowManager::WindowEventKind::MouseButtonReleased) {
                    held_buttons_[queued.window] &= ~button_bit(event.mouse_button.button_code);
                } else if (ends_window_holds(event.kind)) {
                    release_held_buttons(queued, sinks);
                }
            }

            /// Sends a cancelled, synthetic release for every button the window still has down.
            void release_held_buttons(const WindowEvent &queued, PlatformEventSinks &sinks) {
                const WindowManager::WindowEvent &event = queued.event;
                const auto held = held_buttons_.find(queued.window);
                if (held == held_buttons_.end() || held->second == 0) return;
                for (u32 index = 1; index < 32; ++index) {
                    if ((held->second & (1U << index)) == 0) continue;
                    WindowManager::WindowMouseButtonEvent release{};
                    release.button_code = static_cast<WindowManager::MouseButton>(index);
                    release.x = event.mouse_button.x;
                    release.y = event.mouse_button.y;
                    sinks.mouse_button.send(MouseButtonEvent{.window = queued.window,
                                                             .timestamp_ns = event.timestamp_ns,
                                                             .mouse = release,
                                                             .action = ButtonAction::Released,
                                                             .synthetic = true,
                                                             .cancelled = true});
                }
                held->second = 0;
            }

            std::unordered_map<WindowManager::WindowId, u32> held_buttons_;
        };

        /// Feeds one tick's events into the InputState resource, in the order its consumers rely on (touch before gestures, pad polling
        /// before keys, keys before the mouse).
        void apply_events_to_input_state(InputState &input, Ecs::EventReader<KeyboardEvent> &keyboard, Ecs::EventReader<TextInputEvent> &text,
                                         Ecs::EventReader<TextEditingEvent> &text_editing, Ecs::EventReader<MouseMoveEvent> &mouse_move,
                                         Ecs::EventReader<MouseButtonEvent> &mouse_button, Ecs::EventReader<MouseWheelEvent> &mouse_wheel,
                                         Ecs::EventReader<TouchEvent> &touch, Ecs::EventReader<PenEvent> &pen,
                                         Ecs::EventReader<WindowStateEvent> &window_state) {
            input.begin_tick();
            for (const WindowStateEvent &event : window_state.read()) {
                // Keys held when the window loses focus never report their release; do not leave them down.
                if (event.kind == WindowManager::WindowEventKind::FocusLost) input.release_held_keys();
            }
            for (const TouchEvent &event : touch.read()) input.apply(event);
            input.update_gestures();
            for (const PenEvent &event : pen.read()) input.apply(event);
            input.poll_gamepads();
            for (const KeyboardEvent &event : keyboard.read()) input.apply(event);
            for (const TextInputEvent &event : text.read()) input.apply(event);
            for (const TextEditingEvent &event : text_editing.read()) input.apply(event);
            for (const MouseMoveEvent &event : mouse_move.read()) input.apply(event);
            for (const MouseButtonEvent &event : mouse_button.read()) input.apply(event);
            for (const MouseWheelEvent &event : mouse_wheel.read()) input.apply(event);
        }

        void register_platform_event_fanout(Ecs::Schedule &schedule) {
            auto fanout = std::make_shared<PlatformEventFanout>();
            schedule.add_system([fanout](Ecs::WriteResource<PlatformEventInbox> inbox, Ecs::EventWriter<WindowEvent> window_events,
                                         Ecs::EventWriter<KeyboardEvent> keyboard_events, Ecs::EventWriter<TextInputEvent> text_events,
                                         Ecs::EventWriter<TextEditingEvent> text_editing_events, Ecs::EventWriter<MouseMoveEvent> mouse_move_events,
                                         Ecs::EventWriter<MouseButtonEvent> mouse_button_events, Ecs::EventWriter<MouseWheelEvent> mouse_wheel_events,
                                         Ecs::EventWriter<TouchEvent> touch_events, Ecs::EventWriter<PenEvent> pen_events,
                                         Ecs::EventWriter<WindowStateEvent> window_state_events) noexcept {
                PlatformEventSinks sinks{window_events, keyboard_events, text_events, text_editing_events, mouse_move_events,
                                         mouse_button_events, mouse_wheel_events, touch_events, pen_events, window_state_events};
                const vector<WindowEvent> pending = inbox->drain();
                for (const WindowEvent &queued : pending) fanout->route(queued, sinks);
            });
        }

        void register_input_state_system(Ecs::Schedule &schedule) {
            schedule.add_system([](Ecs::WriteResource<InputState> input, Ecs::EventReader<KeyboardEvent> keyboard, Ecs::EventReader<TextInputEvent> text,
                                   Ecs::EventReader<TextEditingEvent> text_editing, Ecs::EventReader<MouseMoveEvent> mouse_move,
                                   Ecs::EventReader<MouseButtonEvent> mouse_button, Ecs::EventReader<MouseWheelEvent> mouse_wheel,
                                   Ecs::EventReader<TouchEvent> touch, Ecs::EventReader<PenEvent> pen,
                                   Ecs::EventReader<WindowStateEvent> window_state) noexcept {
                apply_events_to_input_state(*input, keyboard, text, text_editing, mouse_move, mouse_button, mouse_wheel, touch, pen, window_state);
            });
        }

    } // namespace

    /// Constructs a `Engine` in its default state.
    ///
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    Engine::Engine() {
        Core::install_file_accelerator();
        // Scanning the machine's installed fonts takes a moment; start it now, off this thread, so the first text drawn does not wait for it.
        Text::FontManager::global().prewarm();
        describe_engine_component_layouts(ecs_component_registry_);
        ecs_world_.bind_resource(platform_event_inbox_);
        events_.bind(ecs_world_);
        ecs_world_.bind_resource(window_state_);
        ecs_world_.bind_resource(input_state_);
        ecs_world_.bind_resource(window_requests_);
        ecs_world_.bind_resource(frame_time_);
        ecs_world_.bind_resource(fixed_time_);
        ecs_world_.bind_resource(audio_world_);
        ecs_world_.bind_resource(audio_events_);
        ecs_world_.bind_resource(time_scale_);
        ecs_world_.bind_resource(ui_image_cache_);
        ecs_world_.bind_resource(ui_svg_cache_);
        ecs_world_.bind_resource(render_frame_requests_);
        ecs_world_.bind_resource(light_frame_requests_);

        register_render_extraction(render_extraction_schedule_);
        // Registration order is the order the systems run in: skeletons, then audio, then graph players and joints.
        register_skeleton_animator(update_schedule_, assets_);
        register_audio_systems(update_schedule_);
        register_graph_animation(update_schedule_, assets_);
        events_.window.reserve(256);
        events_.mouse_move.reserve(256);
        register_platform_event_fanout(update_schedule_);
        register_input_state_system(update_schedule_);

        // UI trees: window input is routed to them by a system (registered here, after the systems that write the window events it
        // reads); a device switch drops their GPU renderers while the old device is still alive (layout contexts survive, renderers
        // come back at the next build).
        ui_trees_.install(*this, update_schedule_);
        // After the input systems and the window-event fan-out above, so it sees the same tick's events.
        input_events_.attach(*this);
        (void)add_device_observer([this](const DeviceChangeEvent &event) {
            if (event.kind == DeviceChangeKind::Switching) {
                if (RHI::RhiDevice *device = rhi_device()) ui_trees_.release_gpu(*device);
            }
        });
    }

    /// Destroys the `Engine` and releases resources owned by it.
    ///
    /// @note Destruction does not return a failure status; resource-release failures are handled by the operations performed during teardown.
    Engine::~Engine() {
        // VR first: it holds the graphics host (which refers back to this engine) and the headset's gaze provider.
        vr_.reset();


        if (initialized_) {
            wait_idle();
            // The device is alive and idle: free the debug-line pipelines now (their destructor never touches it).
            debug_draw_renderer_.release();
            text_3d_renderer_.release();
            if (frame_graph_) frame_graph_->shutdown();
            world_ui_.shutdown();
            ui_trees_.shutdown(rhi_device());
        }
    }

#if !defined(STURDY_PLATFORM_WEB)
    namespace {
        /// The listing `Engine::begin_early_gpu_discovery` started, until an `Engine` takes it.
        std::mutex g_early_inventory_mutex;
        std::future<RHI::GpuInventory> g_early_inventory;

        /// The early listing, if one was started and nobody has taken it.
        std::future<RHI::GpuInventory> take_early_inventory() {
            const std::lock_guard<std::mutex> lock{g_early_inventory_mutex};
            return std::move(g_early_inventory);
        }
    } // namespace
#endif

    void Engine::begin_early_gpu_discovery([[maybe_unused]] std::string app_name) {
#if !defined(STURDY_PLATFORM_WEB)
        const std::lock_guard<std::mutex> lock{g_early_inventory_mutex};
        if (g_early_inventory.valid()) {
            return;
        }
        g_early_inventory = std::async(std::launch::async, [app_name = std::move(app_name)] {
            return Core::enumerate_gpu_inventory(
                RHI::InstanceDesc{.application_name = app_name, .engine_name = "SturdyEngine5", .headless = true});
        });
#endif
    }

    void Engine::prefetch_gpu_inventory([[maybe_unused]] const EngineConfig &config) {
#if !defined(STURDY_PLATFORM_WEB)
        if (gpu_inventory_prefetch_.valid() || initialized_) {
            return;
        }
        if (std::future<RHI::GpuInventory> early = take_early_inventory(); early.valid()) {
            gpu_inventory_prefetch_ = std::move(early);
            return;
        }
        // The task owns its copy of the name: the description only views it, and the caller's string may be gone by the time the task runs.
        gpu_inventory_prefetch_ = std::async(std::launch::async, [app_name = std::string{config.app_name}] {
            return Core::enumerate_gpu_inventory(
                RHI::InstanceDesc{.application_name = app_name, .engine_name = "SturdyEngine5", .headless = true});
        });
#endif
    }

    /// Initializes the `Engine` for use.
    ///
    /// @param window Window used or affected by the operation.
    /// @param config Configuration values controlling the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`, `GraphicsBackendErrorCode::InitializationFailed`.
    Core::RendererExpected<Core::RenderSurfaceHandle> Engine::initialize(WindowManager::Window &window,
                                                                         const EngineConfig &config) {
        SFT_TRACE_SCOPE("Engine::initialize");
        if (initialized_) {
            return unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                         "Engine renderer is already initialized."});
        }

        const Foundation::Stopwatch stopwatch;

#if !defined(STURDY_PLATFORM_WEB)
        if (!gpu_inventory_prefetch_.valid()) {
            gpu_inventory_prefetch_ = take_early_inventory();
        }
        if (gpu_inventory_prefetch_.valid()) {
            gpu_inventory_ = gpu_inventory_prefetch_.get();
        } else {
            gpu_inventory_ = Core::enumerate_gpu_inventory(
                RHI::InstanceDesc{.application_name = config.app_name, .engine_name = "SturdyEngine5", .headless = true});
        }
        for (const RHI::BackendDiscoveryFailure &failure : gpu_inventory_.failures) {
            Foundation::log_warn("GPU discovery through {} failed: {}", RHI::backend_type_name(failure.backend), failure.message);
        }
        for (const RHI::PhysicalGpu &gpu : gpu_inventory_.gpus) {
            std::string api_names;
            for (const RHI::GpuApiSupport &api : gpu.api_support) {
                if (!api_names.empty()) {
                    api_names += ", ";
                }
                api_names += RHI::backend_type_name(api.adapter.backend);
            }
            Foundation::log_info("Found GPU: {} (available APIs: {})", gpu.name, api_names);
        }
#endif


        {
            Core::Slang::ShaderDiscoveryReport report{};
            shaders_ = Core::Slang::discover_shaders(
                config.shaders_directory,
                shader_compiler_,
                Core::Slang::ShaderCompileOptions{},
                config.enable_shader_disk_cache,
                config.shader_selection,
                &report);
            shader_directory_found_ = report.directory_found;
        }

        RHI::BackendType start_backend = config.graphics_backend;
        string start_physical_device_id = config.graphics_physical_device_id;
#if !defined(STURDY_PLATFORM_WEB)
        if (config.device_request.has_value()) {
            const DeviceResolution resolved = resolve_device_request(gpu_inventory_, *config.device_request, start_backend);
            if (resolved.ok) {
                start_backend = resolved.backend;
                start_physical_device_id = gpu_inventory_.gpus[resolved.gpu_index].physical_device_id;
                if (!resolved.fallback_reason.empty()) {
                    Foundation::log_warn("Requested graphics device not available exactly: {}", resolved.fallback_reason);
                }
            } else {
                Foundation::log_warn("Requested graphics device cannot be used ({}); starting on the default device.",
                                     resolved.error);
            }
        }
#endif

        Core::RendererCreateInfo renderer_info{};
        renderer_info.backend = start_backend;
        renderer_info.physical_device_id = start_physical_device_id;
        renderer_info.xr_graphics_hooks = config.xr_graphics_hooks.get();
        renderer_info.features = config.features;
        renderer_info.app_name = config.app_name;
        renderer_info.window = &window;


        renderer_info.uncompiled_shaders = shaders_;
        renderer_info.enable_shader_disk_cache = config.enable_shader_disk_cache;

        auto surface = renderer_.initialize(renderer_info);
        if (!surface) {
            return unexpected(surface.error());
        }

        // Looked at once, at start-up: with no shader directory there is nothing to hot-reload from, so nothing is polled.
        renderer_.set_shader_hot_reload(shader_directory_found_, config.shaders_directory);
        initialized_ = true;
        config_ = config;
        config_.graphics_backend = start_backend;
        config_.graphics_physical_device_id = start_physical_device_id;
        primary_window_ = &window;
        capabilities_ = renderer_.capabilities();
        renderer_.set_device_change_callback([this](const Core::DeviceChangeNotice &notice) { dispatch_device_change(notice); });
        Foundation::log_info("Engine initialized in {}", stopwatch.elapsed_human());
        return *surface;
    }

    /// Adds window using the supplied arguments and current state.
    ///
    /// @param window Window used or affected by the operation.
    /// @param desired_frames_in_flight `desired_frames_in_flight` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererExpected<Core::RenderSurfaceHandle> Engine::add_window(WindowManager::Window &window,
                                                                         u32 desired_frames_in_flight) {
        if (!initialized_) {
            return unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                         "Engine renderer must be initialized before adding another window."});
        }
        return renderer_.create_window_surface(window, desired_frames_in_flight);
    }

    /// Removes the window from its owning collection or system.
    ///
    /// @param surface Surface used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Engine::remove_window(Core::RenderSurfaceHandle surface) noexcept {
        renderer_.destroy_window_surface(surface);
    }

    /// Creates a offscreen render target from the supplied parameters.
    ///
    /// @param description Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererExpected<RenderTargetHandle> Engine::create_offscreen_render_target(
        const OffscreenRenderTargetDescription &description) {
        auto target = renderer_.create_offscreen_render_target(to_renderer_description(description));
        if (!target) {
            return unexpected(target.error());
        }
        return RenderTargetHandle{.value = target->value};
    }

    Core::RendererResult Engine::reconfigure_offscreen_render_target(RenderTargetHandle target,
                                                                     const OffscreenRenderTargetDescription &description) {
        return renderer_.reconfigure_offscreen_render_target(RendererApi::OffscreenRenderTargetHandle{.value = target.value},
                                                             to_renderer_description(description));
    }

    Core::RendererResult Engine::dispatch_into_offscreen_render_target(RenderTargetHandle target, RendererApi::ComputeKernelId kernel,
                                                                       std::string_view target_binding, glm::uvec3 groups,
                                                                       std::span<const RendererApi::ComputeBinding> bindings,
                                                                       std::span<const std::byte> push_constants,
                                                                       std::span<const RendererApi::ComputeBufferBinding> buffers) {
        return renderer_.dispatch_into_offscreen_render_target(RendererApi::OffscreenRenderTargetHandle{.value = target.value}, kernel,
                                                               target_binding, groups, bindings, push_constants, buffers);
    }

    /// Destroys the offscreen render target identified by the supplied parameters.
    ///
    /// @param target `target` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Engine::destroy_offscreen_render_target(RenderTargetHandle target) noexcept {
        renderer_.destroy_offscreen_render_target(RendererApi::OffscreenRenderTargetHandle{.value = target.value});
    }

    Core::RendererResult Engine::resize_offscreen_render_target(RenderTargetHandle target, u32 width, u32 height) {
        return renderer_.resize_offscreen_render_target(RendererApi::OffscreenRenderTargetHandle{.value = target.value},
                                                        Core::Extent2D{width, height});
    }

    /// Performs the offscreen render target description operation for `Engine` using the supplied arguments.
    ///
    /// @param target `target` value used by the operation.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    /// @note Normal inability to produce a value is represented by an empty optional.
    optional<OffscreenRenderTargetDescription> Engine::offscreen_render_target_description(
        RenderTargetHandle target) const {
        const optional<RendererApi::OffscreenRenderTargetDescription> description =
            renderer_.offscreen_render_target_description(
                RendererApi::OffscreenRenderTargetHandle{.value = target.value});
        if (!description) {
            return std::nullopt;
        }
        return from_renderer_description(*description);
    }

    optional<RenderTargetConfig> Engine::offscreen_render_target_config(RenderTargetHandle target) const {
        const optional<RendererApi::ResolvedOffscreenRenderTargetConfig> config =
            renderer_.offscreen_render_target_config(RendererApi::OffscreenRenderTargetHandle{.value = target.value});
        if (!config) {
            return std::nullopt;
        }
        return from_renderer_config(*config);
    }

    /// Performs the offscreen render target texture operation for `Engine` using the supplied arguments.
    ///
    /// @param target `target` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    RendererApi::TextureHandle Engine::offscreen_render_target_texture(RenderTargetHandle target) const noexcept {
        return renderer_.offscreen_render_target_texture(
            RendererApi::OffscreenRenderTargetHandle{.value = target.value});
    }

    /// Recreates window using the supplied arguments and current state.
    ///
    /// @param old_surface Surface used or affected by the operation.
    /// @param new_window Window used or affected by the operation.
    /// @param desired_frames_in_flight `desired_frames_in_flight` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererExpected<Core::RenderSurfaceHandle> Engine::recreate_window(Core::RenderSurfaceHandle old_surface,
                                                                              WindowManager::Window &new_window,
                                                                              u32 desired_frames_in_flight) {
        remove_window(old_surface);
        return add_window(new_window, desired_frames_in_flight);
    }

    /// Handles the on surface resize needed callback and updates the associated platform state.
    ///
    /// @param surface Surface used or affected by the operation.
    /// @param extent `extent` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Engine::on_surface_resize_needed(Core::RenderSurfaceHandle surface, Core::Extent2D extent) noexcept {
        renderer_.on_surface_resize_needed(surface, extent);
    }

    /// Sets the presentation settings for this `Engine`.
    ///
    /// @param surface Surface used or affected by the operation.
    /// @param settings Configuration values controlling the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Engine::set_presentation_settings(Core::RenderSurfaceHandle surface,
                                                           const Core::PresentationSettings &settings) {
        return renderer_.set_presentation_settings(surface, settings);
    }

    /// Returns `surface`'s current presentation policy (vsync/HDR/transparent-composition/...).
    ///
    /// @param surface Surface to query.
    ///
    /// @return The value last accepted by set_presentation_settings() for this surface, or the
    ///         app-wide default it was created with if never overridden; default-constructed
    ///         Core::PresentationSettings{} if `surface` isn't registered.
    /// @note This function does not throw exceptions.
    Core::PresentationSettings Engine::presentation_settings(Core::RenderSurfaceHandle surface) const noexcept {
        return renderer_.presentation_settings(surface);
    }

    Core::PresentTimingFeedback Engine::present_timing_feedback(Core::RenderSurfaceHandle surface) const noexcept {
        return renderer_.present_timing_feedback(surface);
    }

    /// Queries HDR capabilities from the active backend or runtime state.
    ///
    /// @param surface Surface used or affected by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    RHI::RhiExpected<RHI::SurfaceHdrCapabilityQuery> Engine::query_hdr_capabilities(
        Core::RenderSurfaceHandle surface) const {
        return renderer_.query_hdr_capabilities(surface);
    }

    /// Updates HDR content light level from the supplied values.
    ///
    /// @param surface Surface used or affected by the operation.
    /// @param update `update` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    RHI::RhiResult Engine::update_hdr_content_light_level(Core::RenderSurfaceHandle surface,
                                                          const RHI::HdrContentLightLevelUpdate &update) {
        return renderer_.update_hdr_content_light_level(surface, update);
    }

    /// Presents the completed frame to the target surface or swapchain.
    ///
    /// @param surface Surface used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    RHI::PresentationResolution Engine::presentation_resolution(Core::RenderSurfaceHandle surface) const noexcept {
        return renderer_.presentation_resolution(surface);
    }

    /// Applies runtime settings using the supplied arguments and current state.
    ///
    /// @param primary_surface Surface used or affected by the operation.
    /// @param settings Configuration values controlling the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`, `GraphicsBackendErrorCode::Unsupported`, `GraphicsBackendErrorCode::InitializationFailed`.
    Core::RendererExpected<Core::RuntimeSettingsChangeResult>
    Engine::apply_runtime_settings(Core::RenderSurfaceHandle primary_surface,
                                   const EngineConfig &settings) {
        if (!initialized_ || primary_window_ == nullptr) {
            return unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                         "Engine must be initialized before applying runtime settings."});
        }

        Core::RuntimeSettingsChangeResult result{};
        const Core::PresentationSettings &old_presentation = config_.features.presentation;
        const Core::PresentationSettings &new_presentation = settings.features.presentation;

        const bool hdr_enabled_changed =
            static_cast<bool>(old_presentation.hdr_enabled) != static_cast<bool>(new_presentation.hdr_enabled);


        const bool hdr_color_space_setting_changed =
            old_presentation.hdr_color_space != new_presentation.hdr_color_space;
        const bool hdr_color_space_changed =
            static_cast<bool>(new_presentation.hdr_enabled) && hdr_color_space_setting_changed;
        const bool hdr_changed = hdr_enabled_changed || hdr_color_space_changed;
        const RHI::RhiDevice *active_rhi = renderer_.rhi_device();


        const bool hdr_colorspace_enabled = active_rhi != nullptr &&
                                            (active_rhi->backend_type() != RHI::BackendType::Vulkan ||
                                             active_rhi->is_extension_enabled(RHI::ExtensionId{"vulkan", "VK_EXT_swapchain_colorspace", 1}));
        if (hdr_enabled_changed && static_cast<bool>(new_presentation.hdr_enabled) &&
            !hdr_colorspace_enabled) {
            return unexpected(Core::GraphicsBackendError{
                Core::GraphicsBackendErrorCode::Unsupported,
                "HDR presentation is unavailable because VK_EXT_swapchain_colorspace is not supported.",
            });
        }
        const bool presentation_changed =
            old_presentation.vsync != new_presentation.vsync ||
            old_presentation.variable_refresh != new_presentation.variable_refresh ||
            old_presentation.latency != new_presentation.latency ||
            old_presentation.preference != new_presentation.preference ||
            static_cast<bool>(old_presentation.transparent_composition) !=
                static_cast<bool>(new_presentation.transparent_composition) ||
            old_presentation.swapchain_image_count != new_presentation.swapchain_image_count ||
            static_cast<bool>(old_presentation.allow_present_from_compute) != static_cast<bool>(new_presentation.allow_present_from_compute) ||
            hdr_changed;

        const bool backend_features_changed =
            static_cast<bool>(config_.features.raytracing) != static_cast<bool>(settings.features.raytracing) ||
            static_cast<bool>(config_.features.prefer_async_compute) != static_cast<bool>(settings.features.prefer_async_compute) ||
            config_.features.required_rhi_features != settings.features.required_rhi_features ||
            config_.features.optional_rhi_features != settings.features.optional_rhi_features ||
            config_.features.desired_frames_in_flight != settings.features.desired_frames_in_flight ||
            static_cast<bool>(config_.features.enable_native_access_extension) != static_cast<bool>(settings.features.enable_native_access_extension) ||
            config_.graphics_backend != settings.graphics_backend ||
            config_.graphics_physical_device_id != settings.graphics_physical_device_id ||
            config_.xr_graphics_hooks != settings.xr_graphics_hooks;

        const string_view old_app_name = config_.app_name != nullptr ? string_view{config_.app_name} : string_view{};
        const string_view new_app_name = settings.app_name != nullptr ? string_view{settings.app_name} : string_view{};
        const bool app_name_changed = old_app_name != new_app_name;

        if (!presentation_changed && !hdr_color_space_setting_changed &&
            !backend_features_changed && !app_name_changed &&
            config_.shaders_directory == settings.shaders_directory) {
            result.mode = Core::RuntimeSettingApplyMode::NoChange;
            result.message = "Runtime settings already match the active engine configuration.";
            return result;
        }

        if (backend_features_changed || app_name_changed || config_.shaders_directory != settings.shaders_directory) {
            if (config_.shaders_directory != settings.shaders_directory) {
                Core::Slang::ShaderDiscoveryReport report{};
                shaders_ = Core::Slang::discover_shaders(
                    settings.shaders_directory,
                    shader_compiler_,
                    Core::Slang::ShaderCompileOptions{},
                    settings.enable_shader_disk_cache,
                    settings.shader_selection,
                    &report);
                shader_directory_found_ = report.directory_found;
            }

            Core::RendererCreateInfo renderer_info{};
            renderer_info.backend = settings.graphics_backend;
            renderer_info.physical_device_id = settings.graphics_physical_device_id;
            renderer_info.xr_graphics_hooks = settings.xr_graphics_hooks.get();
            renderer_info.features = settings.features;
            renderer_info.app_name = settings.app_name;
            renderer_info.window = primary_window_;
            renderer_info.uncompiled_shaders = shaders_;
            renderer_info.enable_shader_disk_cache = settings.enable_shader_disk_cache;

            if (Core::RendererResult rebuilt = renderer_.reconfigure_backend(renderer_info); !rebuilt.has_value()) {
                return unexpected(rebuilt.error());
            }
            config_ = settings;
            capabilities_ = renderer_.capabilities();
            result.mode = Core::RuntimeSettingApplyMode::BackendRecreated;
            result.message = "Runtime settings required graphics backend/device recreation and were applied without restarting the game.";
            return result;
        }

        if (presentation_changed) {
            if (Core::RendererResult applied = renderer_.set_presentation_settings(primary_surface, new_presentation); !applied.has_value()) {
                return unexpected(applied.error());
            }
            config_.features.presentation = new_presentation;
            result.mode = Core::RuntimeSettingApplyMode::SurfaceRecreated;
            result.message = "Presentation settings were applied; the swapchain will be recreated on the next rendered frame.";
            return result;
        }

        if (hdr_color_space_setting_changed) {
            config_.features.presentation = new_presentation;
            result.mode = Core::RuntimeSettingApplyMode::HotApplied;
            result.message = "HDR color-space preference was stored and will take effect when HDR presentation is enabled.";
            return result;
        }

        result.mode = Core::RuntimeSettingApplyMode::HotApplied;
        result.message = "Runtime settings were applied.";
        return result;
    }

    /// Renders the requested content using the current rendering state.
    ///
    /// @param surface Surface used or affected by the operation.
    /// @param frame `frame` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Engine::render(Core::RenderSurfaceHandle surface, const Core::FrameInput &frame) {
        const PreparedRenderFrame prepared = prepare_render_frame(surface, frame);
        return render(prepared);
    }

    /// Prepares render frame for a later operation.
    ///
    /// @param surface Surface used or affected by the operation.
    /// @param frame `frame` value used by the operation.
    /// @param parameters `parameters` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    PreparedRenderFrame Engine::prepare_render_frame(Core::RenderSurfaceHandle surface,
                                                     const Core::FrameInput &frame,
                                                     const RenderFrameParameters &parameters) {
        // Progressive texture loads and SVG re-rasterizations land here, so an application that loads an image just
        // draws it and watches it get better; nothing has to be pumped.
        assets_.pump_texture_streaming();
        render_frame_requests_.begin_frame();
        light_frame_requests_.begin_frame();
        // Transforms changed during the update (or since) are what this frame shows.
        (void)propagate_transforms();
        render_extraction_schedule_.run(ecs_world_);

        const shared_ptr<const LightFrameRequests::ExtractedLights> lights = light_frame_requests_.finish_frame();

        if (RenderGraphResult graph_validation = parameters.render_graph.validate(); !graph_validation) {
            Foundation::log_error("Invalid high-level render graph: {} Using its normalized safe form.",
                                  graph_validation.error().message);
        }
        Camera camera = parameters.camera;
        // Temporal upscaler: a sub-pixel projection jitter that cycles through a Halton(2, 3) sequence, longer when
        // upscaling so every output pixel is covered. Applied before the camera history is recorded, so the motion
        // vectors are computed with the jittered matrices on both ends (the upscaler removes the jitter delta).
        glm::vec2 jitter_uv{0.0f};
        const bool temporal_upscaler = parameters.render_graph.description().temporal_upscaler.enabled &&
                                       camera.projection_mode() == CameraProjectionMode::Perspective &&
                                       frame.framebuffer_width > 0 && frame.framebuffer_height > 0;
        if (temporal_upscaler) {
            const f32 scale = std::clamp(parameters.render_graph.description().resolution_scale * camera.render_scale(), 0.1f, 2.0f);
            const glm::vec2 render_size{std::max(static_cast<f32>(frame.framebuffer_width) * scale, 1.0f),
                                        std::max(static_cast<f32>(frame.framebuffer_height) * scale, 1.0f)};
            const u32 phases = static_cast<u32>(std::clamp(std::ceil(8.0f / (scale * scale)), 8.0f, 64.0f));
            const u32 index = static_cast<u32>(frame.frame_index % phases) + 1u;
            const auto halton = [](u32 i, u32 base) {
                f32 f = 1.0f, r = 0.0f;
                while (i > 0) {
                    f /= static_cast<f32>(base);
                    r += f * static_cast<f32>(i % base);
                    i /= base;
                }
                return r;
            };
            const glm::vec2 offset_pixels{halton(index, 2) - 0.5f, halton(index, 3) - 0.5f};
            camera.set_jitter_pixels(offset_pixels, render_size);
            // The projection offset moves the image by -jitter_ndc; as a UV shift (Y down) that is (-x, +y) / 2.
            const glm::vec2 jitter_ndc = camera.jitter_ndc();
            jitter_uv = glm::vec2{-jitter_ndc.x * 0.5f, jitter_ndc.y * 0.5f};
        }
        glm::vec2 previous_jitter_uv = jitter_uv;
        {
            auto jitters = jitter_history_.lock();
            const usize surface_key = static_cast<usize>(surface.window_id);
            if (const auto found = jitters->find(surface_key); found != jitters->end()) {
                previous_jitter_uv = found->second;
            }
            (*jitters)[surface_key] = jitter_uv;
        }
        if (parameters.engine_managed_camera_history) {
            const usize surface_key = static_cast<usize>(surface.window_id);
            auto history = camera_history_.lock();
            if (const auto found = history->find(surface_key); found != history->end()) {
                camera.set_previous_view_projection(found->second);
            } else {
                camera.reset_history();
            }
            (*history)[surface_key] = camera.view_projection_matrix();
        }

        RenderGraph graph = parameters.render_graph.normalized();
        RenderGraphDescription &graph_settings = graph.description();
        graph_settings.resolution_scale = std::clamp(
            graph_settings.resolution_scale * camera.render_scale(),
            0.1f,
            2.0f);
        if (!graph_settings.scene.use_background_color) {
            const glm::vec4 clear = camera.clear_color();
            graph_settings.scene.use_background_color = true;
            std::copy_n(glm::value_ptr(clear), 4, graph_settings.scene.background_color);
        }
        // Depth of field follows the camera's lens (focus, aperture, focal length, sensor, blades) unless the caller sets its own.
        if (DepthOfFieldSettings &dof = graph_settings.depth_of_field; dof.from_camera) {
            dof.focus_distance = camera.focus_distance();
            dof.aperture_f_stop = camera.aperture_f_stop();
            dof.focal_length_mm = camera.focal_length_mm();
            dof.sensor_height_mm = camera.sensor_size_mm().y;
            dof.blades = camera.aperture_blades();
        }

        // Fisheye without stretching: render wider and bigger (see CameraEmulationSettings::fisheye_strength).
        // The factor is limited by what the 2x render-scale ceiling still allows on top of the requested scale.
        f32 overscan = 1.0f;
        f32 projection_widening = 1.0f;
        f32 lens_strength = 0.0f;
        CameraEmulationSettings &emulation = graph_settings.camera_emulation;
        if (emulation.enabled && std::isfinite(emulation.fisheye_strength) && emulation.fisheye_strength > 0.0f) {
            if (emulation.fisheye_mode == FisheyeMode::VertexWarp) {
                // The camera passes warp their vertices: the frame keeps the output resolution, only the
                // projection is widened to give the warp something to compress. Limited below 1 so the curve
                // stays monotonic (see sturdy_space.slang).
                lens_strength = std::clamp(emulation.fisheye_strength, 0.0f, 0.9f);
                projection_widening = 1.0f + lens_strength;
            } else {
                const f32 base_scale = std::max(graph_settings.resolution_scale, 0.1f);
                overscan = std::clamp(1.0f + std::min(emulation.fisheye_strength, 1.0f), 1.0f, std::max(2.0f / base_scale, 1.0f));
                graph_settings.resolution_scale = std::clamp(base_scale * overscan, 0.1f, 2.0f);
                projection_widening = overscan;
            }
        }
        emulation.overscan = overscan;
        emulation.lens_strength = lens_strength;
        // The widened projection also scales the jitter's screen shift.
        graph_settings.temporal_upscaler.enabled = temporal_upscaler;
        const glm::vec2 jitter = jitter_uv / projection_widening, previous_jitter = previous_jitter_uv / projection_widening;
        std::copy_n(glm::value_ptr(jitter), 2, graph_settings.temporal_upscaler.jitter_uv);
        std::copy_n(glm::value_ptr(previous_jitter), 2, graph_settings.temporal_upscaler.previous_jitter_uv);
        SFT::Renderer::CameraView camera_view = camera.renderer_view();
        Camera steady_camera = camera;
        steady_camera.clear_jitter();
        const SFT::Renderer::CameraView steady_view = steady_camera.renderer_view();
        glm::mat4 steady_projection = steady_view.projection;
        if (projection_widening > 1.0f) {
            // Scale the projection about the view axis: same position and orientation, `overscan` times the
            // tangent range, so the extra pixels show the extra field of view.
            const glm::mat4 widen = glm::scale(glm::mat4{1.0f}, glm::vec3{1.0f / projection_widening, 1.0f / projection_widening, 1.0f});
            camera_view.projection = widen * camera_view.projection;
            camera_view.previous_view_projection = widen * camera_view.previous_view_projection;
            camera_view.vertical_fov_radians = 2.0f * std::atan(std::tan(camera_view.vertical_fov_radians * 0.5f) * projection_widening);
            steady_projection = widen * steady_projection;
        }

        // The application's overlays first, then the UI trees that draw on this window (lowest layer first). Not on a frame aimed at
        // an off-screen target: that frame merely borrows the window's surface.
        std::vector<SFT::Renderer::OverlayPass> overlay_passes = parameters.overlay_passes;
        const bool presents_offscreen = std::ranges::any_of(parameters.render_graph.passes(), [](const RenderGraphPassDescription &pass) {
            return pass.kind == RenderGraphPassKind::Present && pass.target.is_valid();
        });
        if (!presents_offscreen) {
            ui_trees_.append_window_overlays(*this, surface, glm::uvec2{frame.framebuffer_width, frame.framebuffer_height}, overlay_passes);
        }

        return PreparedRenderFrame{
            .surface = surface,
            .frame = frame,
            .camera = camera_view,
            .steady_view_projection = steady_projection * steady_view.view,
            .debug_lines = debug_draw_.snapshot(),
            .text_3d = text_3d_.snapshot(),
            .camera_right = glm::vec3{steady_view.view[0][0], steady_view.view[1][0], steady_view.view[2][0]},
            .camera_up = glm::vec3{steady_view.view[0][1], steady_view.view[1][1], steady_view.view[2][1]},
            .lighting = SFT::Renderer::SceneLighting{
                .ambient_radiance = parameters.lighting.ambient_radiance,
                .exposure = parameters.lighting.exposure * camera.exposure_multiplier(),
                .sun = lights->sun.value_or(SFT::Renderer::DirectionalLight{}),
                .spot_lights = lights->spot_lights,
                .point_lights = lights->point_lights,
            },
            .deferred_formats = SFT::Renderer::DeferredTargetFormats{},
            .renderables = render_frame_requests_.finish_frame(),
            .gizmo_renderables = render_frame_requests_.finish_gizmo_frame(),
            .render_graph = std::move(graph),
            .overlay_passes = std::move(overlay_passes),
            .visibility_mask = camera.culling_mask(),
            .debug_label = parameters.debug_label,
        };
    }

    /// Renders the requested content using the current rendering state.
    ///
    /// @param frame `frame` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Engine::render(const PreparedRenderFrame &frame) {
        return render_impl(frame, nullptr);
    }

    Core::RendererResult Engine::queue_render(const PreparedRenderFrame &frame) {
        const auto held = std::make_shared<const PreparedRenderFrame>(frame);
        return render_impl(*held, held);
    }

    namespace {

        /// Which part of the post-process chain a texture belongs to, so a custom pass knows the stage it runs in.
        enum class TextureDomain : u8 { Unknown, BeforeBloom, AfterBloom, Display };

        RendererApi::LogicalRenderGraphTexture logical_texture(RenderGraphTextureHandle handle) {
            return handle ? RendererApi::LogicalRenderGraphTexture{.index = handle.index} : RendererApi::LogicalRenderGraphTexture{};
        }

        /// The domain a built-in pass writes into; passes that only forward their input keep its domain.
        TextureDomain output_domain_of(RenderGraphPassKind kind, TextureDomain input_domain) noexcept {
            switch (kind) {
                case RenderGraphPassKind::DeferredScene:
                case RenderGraphPassKind::AntiAliasing: return TextureDomain::BeforeBloom;
                case RenderGraphPassKind::Bloom: return TextureDomain::AfterBloom;
                case RenderGraphPassKind::ToneMapping: return TextureDomain::Display;
                case RenderGraphPassKind::FullscreenEffect:
                case RenderGraphPassKind::ComputeEffect:
                case RenderGraphPassKind::Copy:
                case RenderGraphPassKind::Present: break;
            }
            return input_domain;
        }

        RendererApi::PostProcessStage stage_for_domain(TextureDomain input_domain) noexcept {
            return input_domain == TextureDomain::Display      ? RendererApi::PostProcessStage::AfterToneMap
                   : input_domain == TextureDomain::AfterBloom ? RendererApi::PostProcessStage::AfterBloomBeforeToneMap
                                                               : RendererApi::PostProcessStage::BeforeBloom;
        }

        /// The renderer-side form of a user-authored pass (raster effect, compute effect, copy); nullopt for the built-in passes.
        std::optional<RendererApi::CustomGraphPass> custom_pass_for(const RenderGraphPassDescription &pass, RendererApi::PostProcessStage stage) {
            if (pass.kind == RenderGraphPassKind::FullscreenEffect) {
                RendererApi::CustomGraphPass custom{
                    .kind = RendererApi::CustomGraphPassKind::RasterEffect,
                    .stage = stage,
                    .input = logical_texture(pass.input),
                    .output = logical_texture(pass.output),
                    .raster = RendererApi::CustomPostProcessEffect{
                        .shader_path = pass.fullscreen_effect.shader_path.string(),
                        .module_name = pass.fullscreen_effect.module_name,
                        .fragment_entry_point = pass.fullscreen_effect.fragment_entry_point,
                        .push_constants = pass.fullscreen_effect.push_constants,
                        .label = pass.fullscreen_effect.label,
                        .stage = stage,
                        .extra_input_count = static_cast<u32>(pass.fullscreen_effect.extra_inputs.size()),
                    },
                    .label = pass.label,
                };
                for (RenderGraphTextureHandle extra : pass.fullscreen_effect.extra_inputs) custom.extra_inputs.push_back(logical_texture(extra));
                return custom;
            }
            if (pass.kind == RenderGraphPassKind::ComputeEffect) {
                return RendererApi::CustomGraphPass{
                    .kind = RendererApi::CustomGraphPassKind::ComputeEffect,
                    .stage = stage,
                    .input = logical_texture(pass.input),
                    .output = logical_texture(pass.output),
                    .compute = RendererApi::CustomComputeEffect{
                        .shader_path = pass.compute_effect.shader_path.string(),
                        .module_name = pass.compute_effect.module_name,
                        .compute_entry_point = pass.compute_effect.compute_entry_point,
                        .push_constants = pass.compute_effect.push_constants,
                        .label = pass.compute_effect.label,
                    },
                    .label = pass.label,
                };
            }
            if (pass.kind == RenderGraphPassKind::Copy) {
                return RendererApi::CustomGraphPass{
                    .kind = RendererApi::CustomGraphPassKind::Copy,
                    .stage = stage,
                    .input = logical_texture(pass.input),
                    .output = logical_texture(pass.output),
                    .label = pass.copy.label,
                };
            }
            return std::nullopt;
        }

        /// Marks, for each handle, whether it appears in `handles` (handles past `count` are ignored).
        vector<bool> mark_passes(std::span<const RenderGraphPassHandle> handles, usize count) {
            vector<bool> marks(count, false);
            for (RenderGraphPassHandle handle : handles) {
                if (handle.index < marks.size()) marks[handle.index] = true;
            }
            return marks;
        }

        /// Where the frame's presentation chain splits (before bloom, after bloom, after tone mapping), as the renderer reads it.
        void record_presentation_outputs(RendererApi::CustomGraphProgram &program, const RenderGraph &graph, const vector<RenderGraphPassHandle> &presentation_path) {
            for (RenderGraphPassHandle handle : presentation_path) {
                const RenderGraphPassDescription &pass = graph.passes()[handle.index];
                if (pass.kind == RenderGraphPassKind::Bloom) {
                    program.before_bloom_presentation_output = logical_texture(pass.input);
                } else if (pass.kind == RenderGraphPassKind::ToneMapping) {
                    if (!program.before_bloom_presentation_output) program.before_bloom_presentation_output = logical_texture(pass.input);
                    program.after_bloom_presentation_output = logical_texture(pass.input);
                }
            }
        }

        /// Lowers the user-visible render graph to the program the renderer executes: which texture each built-in pass writes, and the
        /// user-authored passes that are live, each tagged with the post-process stage its input sits in.
        RendererApi::CustomGraphProgram build_custom_graph(const RenderGraph &graph, const vector<RenderGraphPassHandle> &presentation_path) {
            RendererApi::CustomGraphProgram program{.texture_count = static_cast<u32>(graph.textures().size())};
            vector<TextureDomain> domains(graph.textures().size(), TextureDomain::Unknown);
            const vector<bool> presentation_pass = mark_passes(presentation_path, graph.passes().size());
            const vector<bool> live_pass = mark_passes(graph.execution_passes(), graph.passes().size());
            for (const RenderGraphPassDescription &pass : graph.passes()) {
                const TextureDomain input_domain = pass.input && pass.input.index < domains.size() ? domains[pass.input.index] : TextureDomain::Unknown;
                if (pass.output && pass.output.index < domains.size()) domains[pass.output.index] = output_domain_of(pass.kind, input_domain);

                if (pass.handle.index < presentation_pass.size() && presentation_pass[pass.handle.index]) {
                    if (pass.kind == RenderGraphPassKind::DeferredScene) program.deferred_scene_output = logical_texture(pass.output);
                    else if (pass.kind == RenderGraphPassKind::AntiAliasing) program.anti_aliasing_output = logical_texture(pass.output);
                    else if (pass.kind == RenderGraphPassKind::Bloom) program.bloom_output = logical_texture(pass.output);
                }
                if (pass.handle.index >= live_pass.size() || !live_pass[pass.handle.index]) continue;
                if (auto custom = custom_pass_for(pass, stage_for_domain(input_domain))) program.passes.push_back(std::move(*custom));
            }
            for (RenderGraphTextureHandle output : graph.outputs()) program.outputs.push_back(logical_texture(output));
            record_presentation_outputs(program, graph, presentation_path);
            return program;
        }

        /// Which built-in stages sit on the presentation path of the graph being rendered.
        struct PresentationFeatures {
            bool scene = false;
            bool anti_aliasing = false;
            bool bloom = false;
            bool tone_mapping = false;
        };

        PresentationFeatures presentation_features(const RenderGraph &graph, const vector<RenderGraphPassHandle> &presentation_path) {
            const auto path_contains = [&graph, &presentation_path](RenderGraphPassKind kind) {
                return std::ranges::any_of(presentation_path, [&graph, kind](RenderGraphPassHandle handle) {
                    return handle.index < graph.passes().size() && graph.passes()[handle.index].kind == kind;
                });
            };
            return {path_contains(RenderGraphPassKind::DeferredScene), path_contains(RenderGraphPassKind::AntiAliasing),
                    path_contains(RenderGraphPassKind::Bloom), path_contains(RenderGraphPassKind::ToneMapping)};
        }

        /// The renderer takes the caller's settings as they are (one shared type), adjusted for this frame: features whose pass is not on the
        /// presentation path are switched off, and a shadow debug view bypasses bloom and tone mapping so its raw diagnostic values stay
        /// readable as numbers.
        void adjust_frame_settings(RenderSettings::FrameSettings &adjusted, const RenderGraphDescription &graph, const PresentationFeatures &on_path,
                                   bool raytracing_supported) {
            // False while a shadow debug view is selected.
            const bool shadow_debug_view_off = graph.shadows.debug_view == ShadowDebugView::None;
            adjusted.restir_gi.enabled = on_path.scene && graph.restir_gi.enabled && raytracing_supported;
            adjusted.motion_blur.enabled = on_path.scene && graph.motion_blur.enabled;
            adjusted.temporal_upscaler.enabled = on_path.scene && graph.temporal_upscaler.enabled;
            adjusted.screen_space_gi.enabled = on_path.scene && graph.screen_space_gi.enabled;
            adjusted.volumetric_fog.enabled = on_path.scene && graph.volumetric_fog.enabled;
            adjusted.depth_of_field.enabled = on_path.scene && graph.depth_of_field.enabled;
            adjusted.color_grade.enabled = on_path.scene && graph.color_grade.enabled && shadow_debug_view_off;
            adjusted.shadows.enabled = on_path.scene && graph.shadows.enabled;
            adjusted.ambient_occlusion.enabled = on_path.scene && graph.ambient_occlusion.enabled;
            adjusted.bloom.enabled = on_path.bloom && graph.bloom.enabled && shadow_debug_view_off;
            adjusted.tone_mapping.enabled = on_path.tone_mapping && graph.tone_mapping.enabled && shadow_debug_view_off;
            if (!graph.scene.use_background_color) {
                adjusted.scene.background_color[0] = 0.0f;
                adjusted.scene.background_color[1] = 0.0f;
                adjusted.scene.background_color[2] = 0.0f;
                adjusted.scene.background_color[3] = 1.0f;
            }
            if (!on_path.anti_aliasing) {
                adjusted.anti_aliasing.msaa_samples = 1u;
                adjusted.anti_aliasing.post_process = PostProcessAntiAliasing::None;
            }
        }
    } // namespace

    Core::RendererResult Engine::render_impl(const PreparedRenderFrame &frame, const std::shared_ptr<const PreparedRenderFrame> &queue_holder) {
        optional<RenderGraph> normalized_graph;
        if (RenderGraphResult validation = frame.render_graph.validate(); !validation) {
            Foundation::log_error("Prepared frame contains an invalid high-level render graph: {} Using its normalized safe form.",
                                  validation.error().message);
            normalized_graph.emplace(frame.render_graph.normalized());
        }
        const RenderGraph &executable_graph = normalized_graph ? *normalized_graph : frame.render_graph;
        const RenderGraphDescription &graph = executable_graph.description();
        const vector<RenderGraphPassHandle> presentation_path = executable_graph.presentation_path();
        const PresentationFeatures on_path = presentation_features(executable_graph, presentation_path);

        RendererApi::RenderFrameDesc desc{};
        desc.surface = frame.surface;
        desc.offscreen_target = RendererApi::OffscreenRenderTargetHandle{
            .value = executable_graph.selected_render_target().value,
        };
        desc.frame = frame.frame;
        desc.view.camera = frame.camera;
        desc.view.lighting = frame.lighting;
        desc.view.deferred_formats = frame.deferred_formats;
        RendererApi::RenderGraphSettings &render_graph = desc.view.render_graph;
        render_graph.frame = graph;
        render_graph.render_scene = on_path.scene && graph.scene.enabled;
        render_graph.spectral_path_tracing = RendererApi::SpectralPathTracingSettings{
            .mode = lower_scene_integrator(graph.scene.integrator),
            .samples_per_pixel = graph.scene.path_samples_per_pixel,
            .max_bounces = graph.scene.path_max_bounces,
            .russian_roulette_start_bounce = graph.scene.path_russian_roulette_start_bounce,
            .photon_count = graph.scene.caustic_photon_count,
            .caustic_gather_radius = graph.scene.caustic_gather_radius,
            .wavelength_min_nm = graph.scene.wavelength_min_nm,
            .wavelength_max_nm = graph.scene.wavelength_max_nm,
        };
        adjust_frame_settings(render_graph.frame, graph, on_path, static_cast<bool>(capabilities().raytracing));
        render_graph.custom_graph = build_custom_graph(executable_graph, presentation_path);
        render_graph.overlay_passes = frame.overlay_passes;
        if (render_graph.render_scene) {
            // Last, so it neither decides the HDR reference white (the first overlay does) nor hides under an app's own UI.
            if (frame.text_3d && !frame.text_3d->empty()) {
                render_graph.overlay_passes.push_back(text_3d_renderer_.make_overlay(
                    frame.text_3d, frame.steady_view_projection, frame.camera_right, frame.camera_up, frame.camera.near_plane,
                    text_3d_.settings()));
            }
            if (frame.debug_lines && !frame.debug_lines->empty()) {
                render_graph.overlay_passes.push_back(debug_draw_renderer_.make_overlay(
                    frame.debug_lines, frame.steady_view_projection, frame.camera.near_plane, debug_draw_.settings()));
            }
        }
        desc.view.visibility_mask = frame.visibility_mask;
        if (frame.renderables) {
            desc.view.renderables = span<const RendererApi::SceneRenderable>{frame.renderables->data(), frame.renderables->size()};
        }
        if (frame.gizmo_renderables) {
            desc.view.gizmo_renderables = span<const RendererApi::SceneRenderable>{frame.gizmo_renderables->data(), frame.gizmo_renderables->size()};
        }
        desc.view.debug_label = frame.debug_label;
        return submit_frame(desc, queue_holder);
    }

    Core::RendererResult Engine::submit_frame(const RendererApi::RenderFrameDesc &desc, const std::shared_ptr<const PreparedRenderFrame> &queue_holder) {
        if (queue_holder) {
            if (!desc.offscreen_target.value) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed, "only a frame presenting into an offscreen target can be queued");
            }
            queued_frames_.lock()->push_back(queue_holder);
            renderer_.queue_view(desc);
            return {};
        }
        const usize queued_before = queued_frames_.lock()->size();
        Core::RendererResult rendered = renderer_.render_frame(desc);
        // render_frame drained the views queued before it started, so the frames backing those descs are no longer referenced
        // (anything queued while it ran waits for the next frame, and keeps its frame).
        {
            auto held = queued_frames_.lock();
            held->erase(held->begin(), held->begin() + static_cast<std::ptrdiff_t>(std::min(queued_before, held->size())));
        }
        return rendered;
    }

    Engine::RenderHealth Engine::render_health() const {
        auto health = render_health_.lock();
        return *health;
    }

    void Engine::record_frame_result(const Core::RendererResult &result) noexcept {
        try {
            auto health = render_health_.lock();
            if (result) {
                if (health->consecutive_failures > 0) {
                    Foundation::log_info("Rendering recovered after {} failed frame(s).", health->consecutive_failures);
                }
                ++health->frames_rendered;
                health->consecutive_failures = 0;
            } else {
                const bool new_reason = health->last_error != result.error().message.cpp_string();
                ++health->frames_failed;
                ++health->consecutive_failures;
                health->last_error = result.error().message;
                // Every path that renders (windows, offscreen views over the C and Rust FFIs) ends here, so this is the one place
                // that is certain to say why frames are failing; callers that only return a status would otherwise leave the
                // reason visible only to code that polls render_health.
                if (new_reason || health->consecutive_failures == 1) {
                    Foundation::log_error("Frame failed ({}): {}", Core::graphics_backend_error_code_name(result.error().code),
                                          result.error().message);
                } else {
                    SFT_LOG_ERROR_THROTTLED(10000, "Frame still failing ({} in a row): {}", health->consecutive_failures,
                                            result.error().message);
                }
            }
        } catch (...) {
        }
    }

    /// Waits for idle to complete.
    ///
    /// @return Returns the current wait idle value.
    /// @note This function does not throw exceptions.
    void Engine::wait_idle() noexcept {
        renderer_.wait_idle();
    }

    /// Returns the current GPU info.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    optional<Core::GpuInfo> Engine::gpu_info() const {
        return renderer_.gpu_info();
    }

    /// Returns the current or globally available GPU inventory value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const RHI::GpuInventory &Engine::gpu_inventory() const noexcept {
        return gpu_inventory_;
    }

    RHI::HostVisibleDeviceMemory Engine::host_visible_device_memory() const noexcept {
        const RHI::RhiDevice *device = renderer_.rhi_device();
        return device != nullptr ? device->host_visible_device_memory() : RHI::HostVisibleDeviceMemory{};
    }

    /// Returns the current or globally available graphics backend value.
    ///
    /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
    /// @note This function does not throw exceptions.
    Core::EngineBackend *Engine::graphics_backend() noexcept {
        return renderer_.graphics_backend();
    }

    /// Returns the current or globally available RHI device value.
    ///
    /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
    /// @note This function does not throw exceptions.
    RHI::RhiDevice *Engine::rhi_device() noexcept {
        return renderer_.rhi_device();
    }

    namespace {
        void wake_redraw(const RedrawHandle::State &state) noexcept {
            std::function<void()> wake;
            {
                auto guard = state.wake.lock();
                wake = *guard;
            }
            if (wake) {
                wake();
            }
        }
    } // namespace

    void RedrawHandle::request_redraw() const noexcept {
        if (!state_) {
            return;
        }
        state_->requested.store(true, std::memory_order_release);
        wake_redraw(*state_);
    }

    void RedrawHandle::request_redraw_after(std::chrono::nanoseconds delay) const noexcept {
        if (!state_) {
            return;
        }
        const i64 when = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch() + std::max(delay, std::chrono::nanoseconds{0}))
                             .count();
        i64 current = state_->deadline_ns.load(std::memory_order_acquire);
        while (when < current && !state_->deadline_ns.compare_exchange_weak(current, when, std::memory_order_acq_rel)) {
        }
        // The loop may already be asleep with a later deadline; wake it so it re-reads this one.
        wake_redraw(*state_);
    }

    void Engine::queue_drop_event(WindowManager::WindowId window, const WindowManager::WindowEvent &event) {
        using WindowManager::WindowEventKind;
        DropEvent drop;
        drop.window = window;
        drop.position = event.position;
        auto guard = drops_.lock();
        switch (event.kind) {
            case WindowEventKind::DropBegin: drop.kind = DropEvent::Kind::Begin; break;
            case WindowEventKind::DropPosition: drop.kind = DropEvent::Kind::Hover; break;
            case WindowEventKind::DropComplete: drop.kind = DropEvent::Kind::Complete; break;
            case WindowEventKind::DropFile:
            case WindowEventKind::DropText: {
                drop.kind = event.kind == WindowEventKind::DropFile ? DropEvent::Kind::File : DropEvent::Kind::Text;
                std::deque<WindowManager::DroppedItem> &pending = guard->unpaired[window];
                if (pending.empty()) {
                    for (WindowManager::DroppedItem &item : WindowManager::take_dropped_items(window)) {
                        pending.push_back(std::move(item));
                    }
                }
                if (pending.empty()) {
                    return; // the string was lost; drop the step rather than report an empty path
                }
                drop.data = std::move(pending.front().data);
                pending.pop_front();
                break;
            }
            default: return;
        }
        guard->bus_events.push_back(drop);
        guard->events.push_back(std::move(drop));
        redraw_.request_redraw(); // a drop is user input: an on-demand app must react to it
    }

    std::vector<Engine::DropEvent> Engine::take_bus_drops() {
        auto guard = drops_.lock();
        std::vector<DropEvent> out;
        out.swap(guard->bus_events);
        return out;
    }

    std::vector<Engine::DropEvent> Engine::take_drop_events() {
        auto guard = drops_.lock();
        std::vector<DropEvent> out;
        out.swap(guard->events);
        return out;
    }

    void Engine::set_frame_mode(FrameMode mode) noexcept {
        frame_mode_.store(mode, std::memory_order_release);
        redraw_.request_redraw();
    }

    vector<RHI::BackendType> Engine::available_backends() const {
        return ::SFT::Engine::available_backends(gpu_inventory_);
    }

    vector<AdapterDescription> Engine::available_adapters() {
        const RHI::RhiDevice *device = renderer_.rhi_device();
        if (device == nullptr) {
            return describe_adapters(gpu_inventory_, std::nullopt, {});
        }
        return describe_adapters(gpu_inventory_, device->backend_type(), device->adapter_info().physical_device_id,
                                 &device->adapter_info());
    }

    DeviceSwitchResult Engine::switch_device(const DeviceRequest &request) {
        DeviceSwitchResult result;
        const auto describe_running = [&] {
            result.generation = renderer_.device_generation();
            if (const RHI::RhiDevice *device = renderer_.rhi_device()) {
                result.backend = device->backend_type();
                result.adapter_name = device->adapter_info().name;
                for (const RHI::PhysicalGpu &gpu : gpu_inventory_.gpus) {
                    if (gpu.physical_device_id == device->adapter_info().physical_device_id) {
                        result.adapter_stable_id = adapter_stable_id(gpu);
                    }
                }
            }
        };
        describe_running();

        if (!initialized_ || primary_window_ == nullptr || renderer_.rhi_device() == nullptr) {
            result.reason = "The engine has no running graphics device to replace.";
            return result;
        }

        const RHI::BackendType running_backend = renderer_.rhi_device()->backend_type();
        const string running_physical_id = renderer_.rhi_device()->adapter_info().physical_device_id;
        const DeviceResolution resolved = resolve_device_request(gpu_inventory_, request, running_backend);
        if (!resolved.ok) {
            result.reason = resolved.error;
            return result;
        }
        const RHI::PhysicalGpu &gpu = gpu_inventory_.gpus[resolved.gpu_index];
        const DeviceSwitchOutcome success_outcome =
            resolved.fallback_reason.empty() ? DeviceSwitchOutcome::Switched : DeviceSwitchOutcome::SwitchedWithFallback;

        // Installing or removing an XR runtime's hooks changes who creates the device, so it is never "already on the requested device".
        const bool hooks_changed = request.xr_graphics_hooks.has_value() && request.xr_graphics_hooks->get() != config_.xr_graphics_hooks.get();
        if (!request.force_recreate && !hooks_changed && resolved.backend == running_backend && gpu.physical_device_id == running_physical_id) {
            // Already on the requested device: nothing to rebuild (and nothing to lose by doing nothing).
            result.outcome = success_outcome;
            result.reason = resolved.fallback_reason;
            return result;
        }

        EngineConfig settings = config_;
        settings.graphics_backend = resolved.backend;
        settings.graphics_physical_device_id = gpu.physical_device_id;
        if (request.xr_graphics_hooks.has_value()) {
            settings.xr_graphics_hooks = *request.xr_graphics_hooks;
            if (settings.xr_graphics_hooks) {
                // The session binding needs the raw API handles the device publishes through its native-access extension.
                settings.features.enable_native_access_extension = true;
            }
        }

        const u64 generation_before = renderer_.device_generation();
        wait_idle();
        auto applied = apply_runtime_settings(Core::RenderSurfaceHandle{}, settings);
        describe_running();
        if (!applied.has_value()) {
            // A failure that had already torn the old device down rebuilds it, which advances the generation.
            result.rolled_back = result.generation != generation_before && renderer_.rhi_device() != nullptr;
            result.reason = applied.error().message;
            return result;
        }
        result.outcome = success_outcome;
        result.reason = resolved.fallback_reason;
        return result;
    }

    vector<DeviceChangeEvent> Engine::take_device_change_events() {
        auto guard = device_observers_.lock();
        vector<DeviceChangeEvent> out;
        out.swap(guard->pending);
        return out;
    }

    usize Engine::add_device_observer(std::function<void(const DeviceChangeEvent &)> observer) {
        auto guard = device_observers_.lock();
        const usize token = guard->next_token++;
        guard->observers.emplace_back(token, std::move(observer));
        return token;
    }

    void Engine::remove_device_observer(usize token) {
        auto guard = device_observers_.lock();
        std::erase_if(guard->observers, [token](const auto &entry) { return entry.first == token; });
    }

    void Engine::dispatch_device_change(const Core::DeviceChangeNotice &notice) {
        DeviceChangeEvent event;
        event.generation = notice.generation;
        event.message = notice.message;
        const RHI::RhiDevice *device = renderer_.rhi_device();
        if (device != nullptr) {
            event.backend = device->backend_type();
            event.adapter_name = device->adapter_info().name;
        }
        switch (notice.phase) {
            case Core::DeviceChangePhase::Before: event.kind = DeviceChangeKind::Switching; break;
            case Core::DeviceChangePhase::After:
                event.kind = notice.reason == "GPU device loss" ? DeviceChangeKind::Recovered : DeviceChangeKind::Switched;
                break;
            case Core::DeviceChangePhase::Failed: event.kind = DeviceChangeKind::LostUnrecoverable; break;
        }
        // Observers run outside the lock so one may register or remove observers without deadlocking.
        vector<std::function<void(const DeviceChangeEvent &)>> to_call;
        {
            auto guard = device_observers_.lock();
            if (event.kind != DeviceChangeKind::Switching) {
                guard->pending.push_back(event);
            }
            for (const auto &entry : guard->observers) {
                to_call.push_back(entry.second);
            }
        }
        for (const auto &observer : to_call) {
            observer(event);
        }
        if (event.kind != DeviceChangeKind::Switching) {
            redraw_.request_redraw(); // the new device has nothing on screen yet
        }
    }

} // namespace SFT::Engine
