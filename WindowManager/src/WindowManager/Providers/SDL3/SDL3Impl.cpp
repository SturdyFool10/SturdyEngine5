#include <Foundation/Foundation.hpp>

#pragma region Imports
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <chrono>
#include <cmath>
#include <cstring>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>
#pragma endregion

#include <Async/Mutex.hpp>
#include <WindowManager/SdlLog.hpp>
#include <WindowManager/Window.hpp>
#include <WindowManager/WindowTextUtil.hpp>
#include <WindowManager/Providers/SDL3/Window.hpp>
#if defined(__linux__)
#include <WindowManager/Linux/WaylandColorManagement.hpp>
#endif

#include <tracy/Tracy.hpp>

using std::bad_alloc;
using std::expected;
using std::nullopt;
using std::numeric_limits;
using std::optional;
using std::memcpy;
using std::unexpected;
using std::unique_ptr;
using std::unordered_map;
using std::vector;

namespace SFT::WindowManager::SDL3 {
    namespace {

        /// The surface a finger is on: a touchscreen, or a trackpad of either kind.
        [[nodiscard]] TouchSurface touch_surface(SDL_TouchID touch) noexcept {
            switch (SDL_GetTouchDeviceType(touch)) {
                case SDL_TOUCH_DEVICE_DIRECT: return TouchSurface::Touchscreen;
                case SDL_TOUCH_DEVICE_INDIRECT_ABSOLUTE: return TouchSurface::TrackpadAbsolute;
                case SDL_TOUCH_DEVICE_INDIRECT_RELATIVE: return TouchSurface::TrackpadRelative;
                default: return TouchSurface::Unknown;
            }
        }

        /// Where a mouse event came from: SDL gives a touch or a pen its own pseudo mouse ids when it turns one into a click.
        [[nodiscard]] WindowEventSource event_source(SDL_MouseID which) noexcept {
            if (which == SDL_TOUCH_MOUSEID) {
                return WindowEventSource{0, EventOrigin::Touch};
            }
            if (which == SDL_PEN_MOUSEID) {
                return WindowEventSource{0, EventOrigin::Pen};
            }
            return WindowEventSource{static_cast<u32>(which), EventOrigin::Hardware};
        }

        /// Performs the keyboard key operation for `SDL3` using the supplied arguments.
        ///
        /// @param key Key used to identify the requested entry.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] KeyboardKey keyboard_key(SDL_Keycode key) noexcept {
            const KeyboardKey ascii_key = keyboard_key_from_ascii(static_cast<i32>(key));
            if (ascii_key != KeyboardKey::Unknown) {
                return ascii_key;
            }

            switch (key) {
                case SDLK_ESCAPE: return KeyboardKey::Escape;
                case SDLK_INSERT: return KeyboardKey::Insert;
                case SDLK_DELETE: return KeyboardKey::Delete;
                case SDLK_RIGHT: return KeyboardKey::Right;
                case SDLK_LEFT: return KeyboardKey::Left;
                case SDLK_DOWN: return KeyboardKey::Down;
                case SDLK_UP: return KeyboardKey::Up;
                case SDLK_PAGEUP: return KeyboardKey::PageUp;
                case SDLK_PAGEDOWN: return KeyboardKey::PageDown;
                case SDLK_HOME: return KeyboardKey::Home;
                case SDLK_END: return KeyboardKey::End;
                case SDLK_CAPSLOCK: return KeyboardKey::CapsLock;
                case SDLK_SCROLLLOCK: return KeyboardKey::ScrollLock;
                case SDLK_NUMLOCKCLEAR: return KeyboardKey::NumLock;
                case SDLK_PRINTSCREEN: return KeyboardKey::PrintScreen;
                case SDLK_PAUSE: return KeyboardKey::Pause;
                case SDLK_LSHIFT: return KeyboardKey::LeftShift;
                case SDLK_LCTRL: return KeyboardKey::LeftControl;
                case SDLK_LALT: return KeyboardKey::LeftAlt;
                case SDLK_LGUI: return KeyboardKey::LeftSuper;
                case SDLK_RSHIFT: return KeyboardKey::RightShift;
                case SDLK_RCTRL: return KeyboardKey::RightControl;
                case SDLK_RALT: return KeyboardKey::RightAlt;
                case SDLK_RGUI: return KeyboardKey::RightSuper;
                case SDLK_MENU:
                case SDLK_APPLICATION:
                    return KeyboardKey::Menu;
                default: return KeyboardKey::Unknown;
            }
        }

        /// Creates an error result describing the supplied SDL failure.
        ///
        /// @param code `code` value used by the operation.
        /// @param fallback Fallback value used when the primary value is unavailable.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        WindowError sdl_error(WindowErrorCode code, const char *fallback) noexcept {
            const char *message = SDL_GetError();
            return WindowError{code, message && message[0] != '\0' ? message : fallback};
        }

        /// Returns the current or globally available steady now ns value.
        ///
        /// @return Returns the current steady now ns value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u64 steady_now_ns() noexcept {
            return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
        }


        /// Performs the SDL event timestamp ns operation for `SDL3` using the supplied arguments.
        ///
        /// @param sdl_timestamp `sdl_timestamp` value used by the operation.
        /// @param offset_ns Offset from the beginning of the relevant range or buffer.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u64 sdl_event_timestamp_ns(Uint64 sdl_timestamp, i64 offset_ns) noexcept {
            return static_cast<u64>(static_cast<i64>(sdl_timestamp) + offset_ns);
        }

        /// Returns the current or globally available SDL to steady offset ns value.
        ///
        /// @return Returns the current SDL to steady offset ns value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] i64 sdl_to_steady_offset_ns() noexcept {
            return static_cast<i64>(steady_now_ns()) - static_cast<i64>(SDL_GetTicksNS());
        }

        /// Returns a human-readable name for the supplied graphics API value.
        ///
        /// @param api `api` value used by the operation.
        ///
        /// @return Returns a pointer to a static null-terminated label; the returned pointer is not owned by the caller.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const char *graphics_api_name(WindowGraphicsApi api) noexcept {
            switch (api) {
                case WindowGraphicsApi::Vulkan:
                    return "Vulkan";
                case WindowGraphicsApi::OpenGL:
                    return "OpenGL";
                case WindowGraphicsApi::Metal:
                    return "Metal";
                case WindowGraphicsApi::Direct3D:
                    return "Direct3D";
                case WindowGraphicsApi::WebGPU:
                    return "WebGPU";
                default:
                    return "None";
            }
        }

        /// Reports whether valid extent is valid for the current operation.
        ///
        /// @param extent `extent` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool valid_extent(WindowExtent extent) noexcept {
            return extent.x > 0 && extent.y > 0 && extent.x <= static_cast<u32>(numeric_limits<i32>::max()) && extent.y <= static_cast<u32>(numeric_limits<i32>::max());
        }

        /// Converts a physical-pixel extent into SDL window coordinates. SDL sizes windows in points on
        /// macOS/scaled Wayland/Web and in pixels elsewhere; SDL_GetWindowPixelDensity() is the ratio.
        ///
        /// @param window Live SDL window whose current density is used.
        /// @param extent Extent in physical pixels.
        ///
        /// @return The extent in SDL window coordinates.
        /// @note This function does not throw exceptions.
        [[nodiscard]] WindowExtent sdl_window_extent_from_physical(SDL_Window *window, WindowExtent extent) noexcept {
            const f32 density = SDL_GetWindowPixelDensity(window);
            return physical_to_window_extent(extent, glm::vec2{density});
        }

        /// Reads the window's content scale, falling back to 1.0 when SDL cannot report one yet.
        ///
        /// @param window Live SDL window.
        ///
        /// @return The content scale.
        /// @note This function does not throw exceptions.
        [[nodiscard]] f32 sdl_content_scale(SDL_Window *window) noexcept {
            const f32 scale = SDL_GetWindowDisplayScale(window);
            return scale > 0.0f ? scale : 1.0f;
        }

        /// Performs the window flags operation for `SDL3` using the supplied arguments.
        ///
        /// @param config Configuration values controlling the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] SDL_WindowFlags window_flags(const WindowConfig &config) noexcept {
            SDL_WindowFlags flags = 0;

            if (!config.visible) [[unlikely]] {
                flags |= SDL_WINDOW_HIDDEN;
            }
            if (config.resizable) [[likely]] {
                flags |= SDL_WINDOW_RESIZABLE;
            }
            if (!config.decorated || config.mode == WindowMode::BorderlessFullscreen) [[unlikely]] {
                flags |= SDL_WINDOW_BORDERLESS;
            }
            if (config.high_dpi) [[likely]] {
                flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
            }
            if (config.graphics_api == WindowGraphicsApi::Vulkan) {
                flags |= SDL_WINDOW_VULKAN;
            } else if (config.graphics_api == WindowGraphicsApi::OpenGL) {
                flags |= SDL_WINDOW_OPENGL;
            } else if (config.graphics_api == WindowGraphicsApi::Metal) {
                flags |= SDL_WINDOW_METAL;
            }
            if (config.mode != WindowMode::Windowed) [[unlikely]] {
                flags |= SDL_WINDOW_FULLSCREEN;
            }
            if (config.transparent) [[unlikely]] {
                flags |= SDL_WINDOW_TRANSPARENT;
            }

            return flags;
        }

#if defined(_WIN32)


        /// Performs the wants composition window style operation for `SDL3` using the supplied arguments.
        ///
        /// @param config Configuration values controlling the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool wants_composition_window_style(const WindowConfig &config) noexcept {
            return config.graphics_api == WindowGraphicsApi::Vulkan ||
                   config.graphics_api == WindowGraphicsApi::Direct3D;
        }


        /// Applies composition window style using the supplied arguments and current state.
        ///
        /// @param window Window used or affected by the operation.
        ///
        /// @note This function does not throw exceptions.
        void apply_composition_window_style(SDL_Window *window) noexcept {
            const SDL_PropertiesID properties = SDL_GetWindowProperties(window);
            void *hwnd_ptr = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
            if (hwnd_ptr == nullptr) [[unlikely]] {
                Foundation::log_error("SDL3 window missing its HWND while applying the DirectComposition window style.");
                return;
            }

            HWND hwnd = static_cast<HWND>(hwnd_ptr);
            const LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex_style | WS_EX_NOREDIRECTIONBITMAP);
        }
#endif

        /// Converts the value to SDL system cursor representation.
        ///
        /// @param icon `icon` value used by the operation.
        ///
        /// @return Returns the value converted to SDL system cursor representation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] SDL_SystemCursor to_sdl_system_cursor(CursorIcon icon) noexcept {
            switch (icon) {
                case CursorIcon::Default: return SDL_SYSTEM_CURSOR_DEFAULT;


                case CursorIcon::Pointer:
                case CursorIcon::Grab:
                case CursorIcon::Grabbing: return SDL_SYSTEM_CURSOR_POINTER;
                case CursorIcon::Text: return SDL_SYSTEM_CURSOR_TEXT;
                case CursorIcon::ResizeHorizontal: return SDL_SYSTEM_CURSOR_EW_RESIZE;
                case CursorIcon::ResizeVertical: return SDL_SYSTEM_CURSOR_NS_RESIZE;
                case CursorIcon::ResizeNwse: return SDL_SYSTEM_CURSOR_NWSE_RESIZE;
                case CursorIcon::ResizeNesw: return SDL_SYSTEM_CURSOR_NESW_RESIZE;
                case CursorIcon::NotAllowed: return SDL_SYSTEM_CURSOR_NOT_ALLOWED;
                case CursorIcon::Crosshair: return SDL_SYSTEM_CURSOR_CROSSHAIR;
                case CursorIcon::Move: return SDL_SYSTEM_CURSOR_MOVE;
                case CursorIcon::Wait: return SDL_SYSTEM_CURSOR_WAIT;
                case CursorIcon::Progress: return SDL_SYSTEM_CURSOR_PROGRESS;
                case CursorIcon::ResizeN: return SDL_SYSTEM_CURSOR_N_RESIZE;
                case CursorIcon::ResizeNe: return SDL_SYSTEM_CURSOR_NE_RESIZE;
                case CursorIcon::ResizeE: return SDL_SYSTEM_CURSOR_E_RESIZE;
                case CursorIcon::ResizeSe: return SDL_SYSTEM_CURSOR_SE_RESIZE;
                case CursorIcon::ResizeS: return SDL_SYSTEM_CURSOR_S_RESIZE;
                case CursorIcon::ResizeSw: return SDL_SYSTEM_CURSOR_SW_RESIZE;
                case CursorIcon::ResizeW: return SDL_SYSTEM_CURSOR_W_RESIZE;
                case CursorIcon::ResizeNw: return SDL_SYSTEM_CURSOR_NW_RESIZE;
            }
            return SDL_SYSTEM_CURSOR_DEFAULT;
        }

        /// Performs the SDL bool result operation for `SDL3` using the supplied arguments.
        ///
        /// @param result `result` value used by the operation.
        /// @param code `code` value used by the operation.
        /// @param fallback Fallback value used when the primary value is unavailable.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note This function does not throw exceptions.
        expected<void, WindowError> sdl_bool_result(bool result, WindowErrorCode code, const char *fallback) noexcept {
            if (result) [[likely]] {
                return {};
            }

            const WindowError error = sdl_error(code, fallback);
            Foundation::log_error("SDL3 operation failed: fallback='{}' message='{}' code={}", fallback, error.message, static_cast<i32>(error.code));
            return unexpected(error);
        }


        /// Returns the current or globally available SDL window mutex value.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        Async::Mutex<std::monostate> &sdl_window_mutex() noexcept {
            static Async::Mutex<std::monostate> mutex;
            return mutex;
        }

        /// Locks the SDL window mutex from the window (event-pump) thread without ever blocking its message loop.
        ///
        /// @note Other threads hold the mutex across SDL calls that, on Windows, `SendMessage` to the HWND's owning
        ///       thread (SDL_SetWindowIcon, SDL_SetWindowTitle, ...). That send only completes when this thread pumps
        ///       messages, so a plain `lock()` here would deadlock against it. Pump while waiting instead.
        /// @note Must only be called on the thread that owns the windows' message queues.
        Async::MutexGuard<std::monostate> lock_while_pumping() noexcept {
            for (;;) {
                if (auto guard = sdl_window_mutex().try_lock()) {
                    return std::move(*guard);
                }
                SDL_PumpEvents();
                std::this_thread::yield();
            }
        }

        /// Returns the current or globally available SDL window registry value.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        unordered_map<SDL_WindowID, SDL3Window *> &sdl_window_registry() noexcept {
            static unordered_map<SDL_WindowID, SDL3Window *> registry;
            return registry;
        }

#if defined(_WIN32)


        /// Returns the current or globally available SDL win32 window registry value.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        unordered_map<HWND, SDL3Window *> &sdl_win32_window_registry() noexcept {
            static unordered_map<HWND, SDL3Window *> registry;
            return registry;
        }
#endif

        /// Returns the SDL window count for this `SDL3`.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        i32 &sdl_window_count() noexcept {
            static i32 count = 0;
            return count;
        }

        /// Creates an error result describing the supplied destroyed window failure.
        ///
        /// @return Returns the current destroyed window error value.
        /// @note This function does not throw exceptions.
        WindowError destroyed_window_error() noexcept {
            return WindowError{WindowErrorCode::OperationFailed, "SDL3 window has already been destroyed."};
        }

        /// Performs the require live window operation for `SDL3` using the supplied arguments.
        ///
        /// @param window Window used or affected by the operation.
        /// @param operation `operation` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note This function does not throw exceptions.
        expected<void, WindowError> require_live_window(SDL_Window *window, const char *operation) noexcept {
            if (window) [[likely]] {
                return {};
            }

            Foundation::log_error("SDL3 operation rejected destroyed window: operation='{}'", operation);
            return unexpected(destroyed_window_error());
        }

        /// Performs the live window ID operation for `SDL3` using the supplied arguments.
        ///
        /// @param window Window used or affected by the operation.
        /// @param operation `operation` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note This function does not throw exceptions.
        expected<SDL_WindowID, WindowError> live_window_id(SDL_Window *window, const char *operation) noexcept {
            if (!window) [[unlikely]] {
                Foundation::log_error("SDL3 operation rejected destroyed window id query: operation='{}'", operation);
                return unexpected(destroyed_window_error());
            }

            return SDL_GetWindowID(window);
        }

    } // namespace

    /// Performs the sdl3 window operation for `SDL3` using the supplied arguments.
    ///
    /// @param key Key used to identify the requested entry.
    /// @param window Window used or affected by the operation.
    ///
    /// @note This function does not throw exceptions.
    SDL3Window::SDL3Window(ConstructorKey key, SDL_Window *window) noexcept
        : Window(key), window_(window) {
        ZoneScopedN("SDL3Window::SDL3Window");
        if (window_) [[likely]] {
            i32 width = 0;
            i32 height = 0;
            if (SDL_GetWindowSize(window_, &width, &height)) [[likely]] {
                last_size_ = WindowExtent{static_cast<u32>(width), static_cast<u32>(height)};
            }
            if (SDL_GetWindowSizeInPixels(window_, &width, &height)) [[likely]] {
                last_framebuffer_size_ = WindowExtent{static_cast<u32>(width), static_cast<u32>(height)};
            } else [[unlikely]] {
                last_framebuffer_size_ = last_size_;
            }
            last_live_resize_extent_ = last_framebuffer_size_;
            content_scale_.store(sdl_content_scale(window_), std::memory_order_relaxed);
        }
    }


    /// Performs the SDL live resize watch operation for `SDL3` using the supplied arguments.
    ///
    /// @param userdata `userdata` value used by the operation.
    /// @param event Event used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    bool SDLCALL SDL3Window::sdl_live_resize_watch(void *userdata, SDL_Event *event) noexcept {
        ZoneScopedN("SDL3Window::sdl_live_resize_watch");
#if defined(_WIN32)
        const bool pixel_size_changed = event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
        const bool modal_repaint = event->type == SDL_EVENT_WINDOW_EXPOSED;
        if (!pixel_size_changed && !modal_repaint) {
            return true;
        }

        auto *self = static_cast<SDL3Window *>(userdata);


        auto lock = sdl_window_mutex().try_lock();
        if (!lock || self->window_ == nullptr ||
            SDL_GetWindowID(self->window_) != event->window.windowID ||
            !self->live_resize_callback_) {
            return true;
        }
        if (self->use_windows_sizing_hook_) {


            return true;
        }

        WindowExtent extent{};
        if (pixel_size_changed) {
            if (event->window.data1 <= 0 || event->window.data2 <= 0) {
                return true;
            }
            extent = WindowExtent{
                static_cast<u32>(event->window.data1),
                static_cast<u32>(event->window.data2),
            };
        } else {
            i32 width = 0;
            i32 height = 0;
            if (!SDL_GetWindowSizeInPixels(self->window_, &width, &height) ||
                width <= 0 || height <= 0) {
                return true;
            }
            extent = WindowExtent{static_cast<u32>(width), static_cast<u32>(height)};
        }

        if (extent.x == self->last_live_resize_extent_.x &&
            extent.y == self->last_live_resize_extent_.y) {
            return true;
        }
        self->last_live_resize_extent_ = extent;


        self->live_resize_callback_(extent);
#else
        (void)userdata;
        (void)event;
#endif
        return true;
    }

#if defined(_WIN32)


    /// Performs the SDL windows message hook operation for `SDL3` using the supplied arguments.
    ///
    /// @param userdata `userdata` value used by the operation.
    /// @param message Text consumed by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    bool SDLCALL SDL3Window::sdl_windows_message_hook(void *userdata, MSG *message) noexcept {
        ZoneScopedN("SDL3Window::sdl_windows_message_hook");
        (void)userdata;
        if (message == nullptr) {
            return true;
        }
        // While a border or title-bar drag runs Windows' own modal loop, the event thread never returns to its poll loop, and everything other
        // threads queued for it (window queries from a frame callback, say) would wait for the mouse button to come up. A timer keeps a
        // message flowing while the loop runs; each message is a chance to run what is queued.
        constexpr UINT_PTR modal_service_timer = 0x5354;
        switch (message->message) {
            case WM_ENTERSIZEMOVE: SetTimer(message->hwnd, modal_service_timer, 8, nullptr); break;
            case WM_EXITSIZEMOVE: KillTimer(message->hwnd, modal_service_timer); break;
            default: break;
        }
        service_event_thread_operations();
        if (message->message != WM_SIZING) {
            return true;
        }

        auto lock = sdl_window_mutex().try_lock();
        if (!lock) {
            return true;
        }
        const auto found = sdl_win32_window_registry().find(message->hwnd);
        if (found == sdl_win32_window_registry().end() ||
            found->second == nullptr || !found->second->live_resize_callback_) {
            return true;
        }

        const auto *sizing_rect = reinterpret_cast<const RECT *>(message->lParam);
        if (sizing_rect == nullptr) {
            return true;
        }

        RECT current_window_rect{};
        RECT current_client_rect{};
        if (!GetWindowRect(message->hwnd, &current_window_rect) ||
            !GetClientRect(message->hwnd, &current_client_rect)) {
            return true;
        }

        const LONG current_outer_width = current_window_rect.right - current_window_rect.left;
        const LONG current_outer_height = current_window_rect.bottom - current_window_rect.top;
        const LONG current_client_width = current_client_rect.right - current_client_rect.left;
        const LONG current_client_height = current_client_rect.bottom - current_client_rect.top;
        const LONG non_client_width = current_outer_width - current_client_width;
        const LONG non_client_height = current_outer_height - current_client_height;
        const LONG width = (sizing_rect->right - sizing_rect->left) - non_client_width;
        const LONG height = (sizing_rect->bottom - sizing_rect->top) - non_client_height;
        if (width <= 0 || height <= 0) {
            return true;
        }

        SDL3Window *self = found->second;
        const WindowExtent extent{static_cast<u32>(width), static_cast<u32>(height)};
        if (extent.x == self->last_live_resize_extent_.x &&
            extent.y == self->last_live_resize_extent_.y) {
            return true;
        }
        self->last_live_resize_extent_ = extent;
        self->live_resize_callback_(extent);
        return true;
    }
#endif

    /// Destroys the `SDL3` and releases resources owned by it.
    ///
    /// @note This function does not throw exceptions.
    SDL3Window::~SDL3Window() noexcept {
        ZoneScopedN("SDL3Window::~SDL3Window");


        SDL_RemoveEventWatch(sdl_live_resize_watch, this);

        auto lock = sdl_window_mutex().lock();
        live_resize_callback_ = {};
#if defined(_WIN32)
        for (auto it = sdl_win32_window_registry().begin(); it != sdl_win32_window_registry().end();) {
            if (it->second == this) {
                it = sdl_win32_window_registry().erase(it);
            } else {
                ++it;
            }
        }
#endif

        if (current_cursor_ != nullptr) {
            SDL_DestroyCursor(current_cursor_);
            current_cursor_ = nullptr;
        }

        if (window_) [[likely]] {
            const SDL_WindowID id = SDL_GetWindowID(window_);
            sdl_window_registry().erase(id);
            bool released_effects = false;
            if (auto native = ::SFT::WindowManager::Detail::native_window_handle_from_sdl(window_)) {
                release_native_window_effects(*native, sdl_window_count() == 1);
                released_effects = true;
            }
            if (!released_effects && native_effect_handle_) {
                release_native_window_effects(*native_effect_handle_, sdl_window_count() == 1);
            }
            active_blur_effect_.reset();
            active_corner_effect_.reset();
            active_transparency_effect_.reset();
            native_effect_handle_.reset();
            Foundation::log_info("Closing window via SDL3");
            SDL_DestroyWindow(window_);
            window_ = nullptr;

            i32 &count = sdl_window_count();
            if (count > 0) [[likely]] {
                --count;
            }

            if (count == 0) {
                SDL_QuitSubSystem(SDL_INIT_VIDEO);
            }
        }
    }

    /// Handles the set live resize callback callback and updates the associated platform state.
    ///
    /// @param callback Callable invoked by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void SDL3Window::set_live_resize_callback(std::function<void(WindowExtent)> callback) noexcept {
        ZoneScopedN("SDL3Window::set_live_resize_callback");
        auto lock = sdl_window_mutex().lock();
        if (live_resize_callback_) {
            SDL_RemoveEventWatch(sdl_live_resize_watch, this);
        }
#if defined(_WIN32)
        for (auto it = sdl_win32_window_registry().begin(); it != sdl_win32_window_registry().end();) {
            if (it->second == this) {
                it = sdl_win32_window_registry().erase(it);
            } else {
                ++it;
            }
        }
        use_windows_sizing_hook_ = false;
#endif
        live_resize_callback_ = std::move(callback);
        if (live_resize_callback_) {
            SDL_AddEventWatch(sdl_live_resize_watch, this);
#if defined(_WIN32)


            if (auto native = native_window_handle_locked(); native &&
                native->system == NativeWindowSystem::Win32 && native->window != nullptr) {
                sdl_win32_window_registry().emplace(static_cast<HWND>(native->window), this);
                use_windows_sizing_hook_ = true;
                SDL_SetWindowsMessageHook(sdl_windows_message_hook, nullptr);
            }
#endif
        }
    }

    /// Returns the current or globally available clipboard text value.
    ///
    /// @return Returns the current clipboard text value.
    /// @note This function does not throw exceptions.
    std::string SDL3Window::clipboard_text() const noexcept {
        ZoneScopedN("SDL3Window::clipboard_text");
        if (!SDL_HasClipboardText()) {
            return {};
        }
        char *text = SDL_GetClipboardText();
        if (!text) {
            return {};
        }
        std::string result(text);
        SDL_free(text);
        return result;
    }

    /// Sets the clipboard text for this `SDL3`.
    ///
    /// @param text Text consumed by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_clipboard_text(std::string_view text) noexcept {
        ZoneScopedN("SDL3Window::set_clipboard_text");


        const std::string owned(text);
        if (!SDL_SetClipboardText(owned.c_str())) {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL_SetClipboardText failed."));
        }
        return {};
    }

    namespace {
        /// SDL event type used only to wake `SDL_WaitEventTimeout`; registered once, ignored by `pump_events`.
        [[nodiscard]] u32 wake_event_type() noexcept {
            static const u32 type = SDL_RegisterEvents(1);
            return type;
        }

        void push_wake_event() noexcept {
            const u32 type = wake_event_type();
            if (type == static_cast<u32>(-1)) {
                return;
            }
            SDL_Event event{};
            event.type = type;
            (void)SDL_PushEvent(&event);
        }
    } // namespace

    bool SDL3Window::wait_for_native_events(std::chrono::microseconds timeout) noexcept {
        ZoneScopedN("SDL3Window::wait_for_native_events");
        // A null event pointer waits for an event without removing it, so `pump_events` still sees everything.
        const auto millis = std::max<std::int64_t>(1, (timeout.count() + 999) / 1000);
        (void)SDL_WaitEventTimeout(nullptr, static_cast<Sint32>(std::min<std::int64_t>(millis, 1000)));
        return true;
    }

    void (*SDL3Window::native_event_waker() const noexcept)() noexcept { return &push_wake_event; }

    bool SDL3Window::clipboard_has_mime(std::string_view mime_type) const noexcept {
        const std::string owned(mime_type);
        return SDL_HasClipboardData(owned.c_str());
    }

    std::vector<std::byte> SDL3Window::clipboard_data(std::string_view mime_type) const noexcept {
        const std::string owned(mime_type);
        if (!SDL_HasClipboardData(owned.c_str())) {
            return {};
        }
        std::size_t size = 0;
        void *data = SDL_GetClipboardData(owned.c_str(), &size);
        if (data == nullptr) {
            return {};
        }
        std::vector<std::byte> result(static_cast<const std::byte *>(data), static_cast<const std::byte *>(data) + size);
        SDL_free(data);
        return result;
    }

    expected<void, WindowError> SDL3Window::set_clipboard_data(std::string_view mime_type,
                                                               std::span<const std::byte> bytes) noexcept {
        // SDL owns the callback userdata until cleanup runs, so the payload lives in one heap block.
        struct Payload {
            std::string mime;
            std::vector<std::byte> bytes;
        };
        auto *payload = new (std::nothrow) Payload{std::string(mime_type), std::vector<std::byte>(bytes.begin(), bytes.end())};
        if (payload == nullptr) {
            return unexpected(WindowError{WindowErrorCode::OperationFailed, "Out of memory copying clipboard data."});
        }
        const char *mime_list[1] = {payload->mime.c_str()};
        const bool ok = SDL_SetClipboardData(
            [](void *userdata, const char *mime, std::size_t *size) -> const void * {
                const auto *held = static_cast<const Payload *>(userdata);
                if (mime == nullptr || held->mime != mime) {
                    *size = 0;
                    return nullptr;
                }
                *size = held->bytes.size();
                return held->bytes.data();
            },
            [](void *userdata) { delete static_cast<Payload *>(userdata); }, payload, mime_list, 1);
        if (!ok) {
            // SDL does not run cleanup when the call itself fails.
            delete payload;
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL_SetClipboardData failed."));
        }
        return {};
    }

    /// Starts text input using the supplied arguments and current state.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::start_text_input() noexcept {
        ZoneScopedN("SDL3Window::start_text_input");
        if (!SDL_StartTextInput(window_)) [[unlikely]] {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL_StartTextInput failed."));
        }
        return {};
    }

    /// Stops text input using the supplied arguments and current state.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::stop_text_input() noexcept {
        ZoneScopedN("SDL3Window::stop_text_input");
        if (!SDL_StopTextInput(window_)) [[unlikely]] {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL_StopTextInput failed."));
        }
        return {};
    }

    /// Sets the text input area for this `SDL3`.
    ///
    /// @param area `area` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_text_input_area(TextInputArea area) noexcept {
        ZoneScopedN("SDL3Window::set_text_input_area");
        // TextInputArea is in physical pixels; SDL wants window coordinates.
        const f32 density = window_ != nullptr ? SDL_GetWindowPixelDensity(window_) : 1.0f;
        const f32 to_window = density > 0.0f ? 1.0f / density : 1.0f;
        const SDL_Rect rect{
            .x = static_cast<int>(area.x * to_window),
            .y = static_cast<int>(area.y * to_window),
            .w = static_cast<int>(area.width * to_window),
            .h = static_cast<int>(area.height * to_window),
        };
        if (!SDL_SetTextInputArea(window_, &rect, static_cast<int>(area.cursor_offset_x * to_window))) [[unlikely]] {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL_SetTextInputArea failed."));
        }
        return {};
    }

    /// Constructs the supplied or associated value/state using the supplied arguments and current state.
    ///
    /// @param key Key used to identify the requested entry.
    /// @param config Configuration values controlling the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::InvalidArgument`, `WindowErrorCode::BackendUnavailable`, `WindowErrorCode::CreationFailed`, `WindowErrorCode::OperationFailed`, `WindowErrorCode::OutOfMemory`.
    /// @note Allocation failure is converted to the implementation's out-of-memory error/status rather than escaping as `std::bad_alloc`.
    /// @note This function does not throw exceptions.
    expected<unique_ptr<SDL3Window>, WindowError> SDL3Window::construct(ConstructorKey key, const WindowConfig &config) noexcept {
        ZoneScopedN("SDL3Window::construct");
        auto lock = sdl_window_mutex().lock();

        Foundation::log_info("Opening window '{}' ({}x{}) via SDL3 [{}]",
                            config.title ? config.title : "<null>",
                            config.extent.x,
                            config.extent.y,
                            graphics_api_name(config.graphics_api));

        if (!config.title || !valid_extent(config.extent)) [[unlikely]] {
            Foundation::log_error(
                "SDL3 window create rejected invalid config: title_ptr={} size={}x{}",
                static_cast<const void *>(config.title),
                config.extent.x,
                config.extent.y);
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "Invalid SDL3 window configuration."});
        }


        // Native pointer capture: SDL grabs the pointer while a button is held, so a drag keeps its motion and its release when the
        // cursor leaves the window. (The default, set explicitly because the UI's drag handling relies on it.)
        SDL_SetHint(SDL_HINT_MOUSE_AUTO_CAPTURE, "1");
        SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "0");
        SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_WARP_MOTION, "0");


        SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
#if defined(_WIN32)
        // By default SDL keeps WS_CAPTION | WS_SYSMENU on borderless windows. With the DWM frame extended into the client
        // area (transparent windows) Windows 11 then paints its own caption buttons over an app's custom title bar, so
        // an undecorated window gets plain WS_POPUP instead.
        SDL_SetHint("SDL_BORDERLESS_WINDOWED_STYLE", "0");
#endif

        // The app id names the Wayland app_id / X11 WM_CLASS; SDL reads it when the video subsystem first starts, so
        // only the first window's value matters.
        if (config.app_id != nullptr && config.app_id[0] != '\0') {
            SDL_SetHint(SDL_HINT_APP_ID, config.app_id);
            SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING, config.app_id);
        }

        ::SFT::WindowManager::Detail::route_sdl_logging_to_foundation();
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) [[unlikely]] {
            const WindowError error = sdl_error(WindowErrorCode::BackendUnavailable, "SDL3 video subsystem initialization failed.");
            Foundation::log_error("SDL3 video subsystem init failed: message='{}'", error.message);
            return unexpected(error);
        }

        SDL_WindowFlags flags = window_flags(config);
#if defined(_WIN32)


        const bool needs_composition_style = wants_composition_window_style(config);
        const bool force_hidden_for_composition_style =
            needs_composition_style && config.visible && !(flags & SDL_WINDOW_HIDDEN);
        if (force_hidden_for_composition_style) {
            flags |= SDL_WINDOW_HIDDEN;
        }
#endif
        SDL_Window *window = SDL_CreateWindow(
            config.title,
            static_cast<i32>(config.extent.x),
            static_cast<i32>(config.extent.y),
            flags);

        if (!window) [[unlikely]] {
            const WindowError error = sdl_error(WindowErrorCode::CreationFailed, "SDL3 window creation failed.");
            Foundation::log_error(
                "SDL3_CreateWindow failed: title='{}' size={}x{} flags={} message='{}'",
                config.title,
                config.extent.x,
                config.extent.y,
                static_cast<unsigned long long>(flags),
                error.message);
            return unexpected(error);
        }
#if defined(_WIN32)
        if (needs_composition_style) {
            apply_composition_window_style(window);
        }
        if (force_hidden_for_composition_style) {
            if (!SDL_ShowWindow(window)) [[unlikely]] {
                Foundation::log_error("SDL3 failed to show window after applying the DirectComposition window style: {}", SDL_GetError());
            }
        }
#endif
        if (!config.use_default_position) [[unlikely]] {
            if (!SDL_SetWindowPosition(window, config.position.x, config.position.y)) [[unlikely]] {
                const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 window positioning failed.");
                Foundation::log_error(
                    "SDL3 initial window position failed: ptr={} x={} y={} message='{}'",
                    static_cast<void *>(window),
                    config.position.x,
                    config.position.y,
                    error.message);
                SDL_DestroyWindow(window);
                return unexpected(error);
            }
        }


        if (config.mode == WindowMode::Windowed) {
            const WindowExtent window_extent = sdl_window_extent_from_physical(window, config.extent);
            if (window_extent != config.extent && !SDL_SetWindowSize(window, static_cast<i32>(window_extent.x), static_cast<i32>(window_extent.y))) [[unlikely]] {
                Foundation::log_warn("SDL3 could not resize window to its physical-pixel extent {}x{}: {}", config.extent.x, config.extent.y, SDL_GetError());
            }
        }


        if (!SDL_StartTextInput(window)) [[unlikely]] {
            Foundation::log_error("SDL3 SDL_StartTextInput failed for window '{}': {}", config.title, SDL_GetError());
        }

        SDL3Window *raw_wrapper = nullptr;
        try {
            raw_wrapper = new SDL3Window(key, window);


            raw_wrapper->fullscreen_mode_ = config.mode;
            sdl_window_registry().emplace(SDL_GetWindowID(window), raw_wrapper);
            auto wrapper = unique_ptr<SDL3Window>(raw_wrapper);
            raw_wrapper = nullptr;
            ++sdl_window_count();
            return wrapper;
        } catch (const bad_alloc &) {
            Foundation::log_error("SDL3 window wrapper allocation failed: native_ptr={} id={}", static_cast<void *>(window), SDL_GetWindowID(window));
            if (raw_wrapper) {
                delete raw_wrapper;
            } else {
                SDL_DestroyWindow(window);
            }
            return unexpected(WindowError{WindowErrorCode::OutOfMemory, "Out of memory while creating SDL3 window wrapper."});
        }
    }

    /// Returns the current or globally available backend kind value.
    ///
    /// @return Returns the current backend kind value.
    /// @note This function does not throw exceptions.
    WindowBackendKind SDL3Window::backend_kind() const noexcept {
        ZoneScopedN("SDL3Window::backend_kind");
        return WindowBackendKind::SDL3;
    }

    /// Returns the runtime or backend type represented by `SDL3`.
    ///
    /// @return Returns the current type value.
    /// @note This function does not throw exceptions.
    WindowingSystem SDL3Window::type() const noexcept {
        ZoneScopedN("SDL3Window::type");
        return WindowingSystem::SDL3;
    }

    /// Returns the native backend handle associated with this `SDL3`.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note This function does not throw exceptions.
    expected<void *, WindowError> SDL3Window::native_backend_handle() const noexcept {
        ZoneScopedN("SDL3Window::native_backend_handle");
        auto lock = sdl_window_mutex().lock();
        if (!window_) [[unlikely]] {
            Foundation::log_error("SDL3 native backend handle query rejected destroyed window: wrapper={}", static_cast<const void *>(this));
            return unexpected(destroyed_window_error());
        }

        return window_;
    }

    /// Returns the native window handle associated with this `SDL3`.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note This function does not throw exceptions.
    expected<NativeWindowHandle, WindowError> SDL3Window::native_window_handle() const noexcept {
        ZoneScopedN("SDL3Window::native_window_handle");
        auto lock = sdl_window_mutex().lock();
        return native_window_handle_locked();
    }

    /// Returns the current or globally available HDR properties value.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    /// @note Normal inability to produce a value is represented by an empty optional.
    /// @note This function does not throw exceptions.
    optional<WindowHdrProperties> SDL3Window::hdr_properties() const noexcept {
        ZoneScopedN("SDL3Window::hdr_properties");
        auto lock = sdl_window_mutex().lock();
        if (!window_) {
            return nullopt;
        }
        const SDL_PropertiesID properties = SDL_GetWindowProperties(window_);
        optional<WindowHdrProperties> result;
        if (properties != 0 &&
            SDL_HasProperty(properties, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT)) {
            const f32 sdr_white_level = SDL_GetFloatProperty(
                properties, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 0.0f);
            if (std::isfinite(sdr_white_level) && sdr_white_level > 0.0f) {
                const f32 hdr_headroom = SDL_GetFloatProperty(
                    properties, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f);
                result = WindowHdrProperties{
                    .hdr_enabled = SDL_GetBooleanProperty(
                        properties, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false),
                    .sdr_white_level = sdr_white_level,
                    .hdr_headroom = std::isfinite(hdr_headroom) && hdr_headroom > 0.0f
                        ? hdr_headroom
                        : 1.0f,
                };
            }
        }

#if defined(__linux__)
        constexpr u64 reference_white_refresh_interval_ns = 5'000'000'000ull;
        const u64 now_ns = steady_now_ns();
        const bool refresh_wayland_reference = !wayland_reference_white_queried_ ||
            now_ns < wayland_reference_white_query_time_ns_ ||
            now_ns - wayland_reference_white_query_time_ns_ >= reference_white_refresh_interval_ns;
        if (refresh_wayland_reference) {
            wayland_reference_white_queried_ = true;
            wayland_reference_white_query_time_ns_ = now_ns;
            if (auto handle = ::SFT::WindowManager::Detail::native_window_handle_from_sdl(window_);
                handle && handle->system == NativeWindowSystem::Wayland) {
                wayland_reference_white_nits_ =
                    ::SFT::WindowManager::Detail::query_wayland_surface_reference_white(*handle);
            }
        }
        if (wayland_reference_white_nits_ && *wayland_reference_white_nits_ > 0.0f) {
            if (!result) {
                result = WindowHdrProperties{};
            }
            result->hdr_enabled = true;
            result->sdr_white_level = *wayland_reference_white_nits_ / 80.0f;
        }
#endif
        return result;
    }

    expected<NativeWindowHandle, WindowError> SDL3Window::native_window_handle_locked() const noexcept {
        ZoneScopedN("SDL3Window::native_window_handle_locked");
        if (!window_) [[unlikely]] {
            Foundation::log_error("SDL3 native window handle query rejected destroyed window: wrapper={}", static_cast<const void *>(this));
            return unexpected(destroyed_window_error());
        }

        auto handle = ::SFT::WindowManager::Detail::native_window_handle_from_sdl(window_);
        if (!handle) [[unlikely]] {
            return unexpected(handle.error());
        }

        Foundation::log_debug(
            "SDL3 native window handle queried: wrapper={} native_ptr={} system={} display={} window={}",
            static_cast<const void *>(this),
            static_cast<void *>(window_),
            static_cast<i32>(handle->system),
            handle->display,
            handle->window);
        return *handle;
    }

    expected<void, WindowError> SDL3Window::pump_events() noexcept {
        ZoneScopedN("SDL3Window::pump_events");
        SDL_WindowID window_id{};
        {
            auto lock = lock_while_pumping();
            const auto maybe_window_id = live_window_id(window_, "pump_events");
            if (!maybe_window_id) [[unlikely]] {
                return unexpected(maybe_window_id.error());
            }
            window_id = *maybe_window_id;
        }

        SDL_Event event;
        i32 event_count = 0;
        i32 close_event_count = 0;
        i32 queued_event_count = 0;
        constexpr i32 max_events_per_pump = 128;
        // Computed once per pump rather than per event -- see sdl_to_steady_offset_ns()'s doc comment.


        const i64 timestamp_offset_ns = sdl_to_steady_offset_ns();


        while (event_count < max_events_per_pump && SDL_PollEvent(&event)) {
            auto lock = lock_while_pumping();
            ++event_count;

            const u64 event_timestamp_ns = sdl_event_timestamp_ns(event.common.timestamp, timestamp_offset_ns);
            if (event.type == SDL_EVENT_QUIT) [[unlikely]] {
                for (auto &[registered_id, registered_window] : sdl_window_registry()) {
                    if (registered_window) [[likely]] {
                        registered_window->close_requested_.store(true);
                        WindowEvent close_event{WindowEventKind::CloseRequested};
                        close_event.timestamp_ns = event_timestamp_ns;
                        registered_window->events_.push_back(close_event);
                        Foundation::log_warn("SDL3 global quit routed to window: target_wrapper={} target_id={}", static_cast<void *>(registered_window), registered_id);
                    }
                }
                ++close_event_count;
                Foundation::log_warn("SDL3 global quit event observed while pumping window: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), window_id);
            } else if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                if (auto found = sdl_window_registry().find(event.window.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    found->second->close_requested_.store(true);
                    WindowEvent close_event{WindowEventKind::CloseRequested};
                    close_event.timestamp_ns = event_timestamp_ns;
                    found->second->events_.push_back(close_event);
                    ++close_event_count;
                    ++queued_event_count;
                    Foundation::log_warn("SDL3 close requested event routed: pump_wrapper={} target_wrapper={} target_id={}", static_cast<void *>(this), static_cast<void *>(found->second), event.window.windowID);
                } else [[unlikely]] {
                    Foundation::log_warn("SDL3 close requested event had no registered window: pump_wrapper={} target_id={}", static_cast<void *>(this), event.window.windowID);
                }
            } else if (event.type == SDL_EVENT_WINDOW_RESIZED || event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                if (auto found = sdl_window_registry().find(event.window.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    SDL3Window *target = found->second;
                    const WindowExtent previous_size = target->last_size_;
                    const WindowExtent previous_framebuffer = target->last_framebuffer_size_;
                    WindowEvent window_event{event.type == SDL_EVENT_WINDOW_RESIZED ? WindowEventKind::Resized : WindowEventKind::FramebufferResized};
                    window_event.timestamp_ns = event_timestamp_ns;

                    if (event.type == SDL_EVENT_WINDOW_RESIZED) {
                        target->last_size_ = WindowExtent{static_cast<u32>(event.window.data1), static_cast<u32>(event.window.data2)};
                    } else {
                        target->last_framebuffer_size_ = WindowExtent{static_cast<u32>(event.window.data1), static_cast<u32>(event.window.data2)};
                        target->last_live_resize_extent_ = target->last_framebuffer_size_;
                    }

                    window_event.resize = WindowResize{
                        previous_size,
                        target->last_size_,
                        target->last_framebuffer_size_,
                        previous_framebuffer.x != target->last_framebuffer_size_.x || previous_framebuffer.y != target->last_framebuffer_size_.y,
                    };
                    target->pending_resize_ = window_event.resize;
                    target->events_.push_back(window_event);
                    ++queued_event_count;
                    if (event.type == SDL_EVENT_WINDOW_RESIZED) {
                        // A rounded-corner blur region is built from the window size, so it follows every resize.
                        target->reapply_blur_region_locked();
                        target->reapply_corner_outline_locked();
                        target->reapply_transparency_locked();
                    }
                }
            } else if (event.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED) {
                if (auto found = sdl_window_registry().find(event.window.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    const f32 scale = sdl_content_scale(found->second->window_);
                    found->second->content_scale_.store(scale, std::memory_order_relaxed);
                    WindowEvent window_event{WindowEventKind::ContentScaleChanged};
                    window_event.timestamp_ns = event_timestamp_ns;
                    window_event.content_scale = scale;
                    found->second->events_.push_back(window_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_WINDOW_MOVED) {
                if (auto found = sdl_window_registry().find(event.window.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    found->second->wayland_reference_white_queried_ = false;
                    found->second->wayland_reference_white_nits_.reset();
                    found->second->wayland_reference_white_query_time_ns_ = 0;
                    WindowEvent window_event{WindowEventKind::Moved};
                    window_event.timestamp_ns = event_timestamp_ns;
                    window_event.position = WindowPosition{event.window.data1, event.window.data2};
                    found->second->events_.push_back(window_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_WINDOW_HDR_STATE_CHANGED) {
                if (auto found = sdl_window_registry().find(event.window.windowID);
                    found != sdl_window_registry().end() && found->second) {
                    found->second->wayland_reference_white_queried_ = false;
                    found->second->wayland_reference_white_nits_.reset();
                    found->second->wayland_reference_white_query_time_ns_ = 0;
                }
            } else if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED || event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_WINDOW_MOUSE_ENTER || event.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
                if (auto found = sdl_window_registry().find(event.window.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    WindowEventKind kind = WindowEventKind::FocusGained;
                    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                        kind = WindowEventKind::FocusLost;
                    } else if (event.type == SDL_EVENT_WINDOW_MOUSE_ENTER) {
                        kind = WindowEventKind::MouseEntered;
                    } else if (event.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
                        kind = WindowEventKind::MouseLeft;
                    }
                    WindowEvent state_event{kind};
                    state_event.timestamp_ns = event_timestamp_ns;
                    found->second->events_.push_back(state_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_WINDOW_SHOWN || event.type == SDL_EVENT_WINDOW_HIDDEN ||
                       event.type == SDL_EVENT_WINDOW_EXPOSED || event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
                       event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) {
                if (auto found = sdl_window_registry().find(event.window.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    WindowEvent state_event{event.type == SDL_EVENT_WINDOW_SHOWN              ? WindowEventKind::Shown
                                            : event.type == SDL_EVENT_WINDOW_HIDDEN           ? WindowEventKind::Hidden
                                            : event.type == SDL_EVENT_WINDOW_EXPOSED          ? WindowEventKind::Exposed
                                            : event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ? WindowEventKind::EnteredFullscreen
                                                                                              : WindowEventKind::LeftFullscreen};
                    state_event.timestamp_ns = event_timestamp_ns;
                    found->second->events_.push_back(state_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_DISPLAY_ADDED || event.type == SDL_EVENT_DISPLAY_REMOVED ||
                       event.type == SDL_EVENT_DISPLAY_MOVED || event.type == SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED ||
                       event.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED || event.type == SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED ||
                       event.type == SDL_EVENT_DISPLAY_ORIENTATION || event.type == SDL_EVENT_CLIPBOARD_UPDATE) {
                // Not tied to one window: every window hears about a monitor change or a clipboard update.
                const WindowEventKind kind = event.type == SDL_EVENT_DISPLAY_ADDED      ? WindowEventKind::DisplayAdded
                                             : event.type == SDL_EVENT_DISPLAY_REMOVED  ? WindowEventKind::DisplayRemoved
                                             : event.type == SDL_EVENT_CLIPBOARD_UPDATE ? WindowEventKind::ClipboardUpdated
                                                                                        : WindowEventKind::DisplayChanged;
                for (auto &[id, target] : sdl_window_registry()) {
                    (void)id;
                    if (target != nullptr) {
                        WindowEvent display_event{kind};
                        display_event.timestamp_ns = event_timestamp_ns;
                        target->events_.push_back(display_event);
                        ++queued_event_count;
                    }
                }
            } else if (event.type == SDL_EVENT_WINDOW_MAXIMIZED || event.type == SDL_EVENT_WINDOW_MINIMIZED ||
                       event.type == SDL_EVENT_WINDOW_RESTORED) {
                if (auto found = sdl_window_registry().find(event.window.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    WindowEvent state_event{event.type == SDL_EVENT_WINDOW_MAXIMIZED   ? WindowEventKind::Maximized
                                            : event.type == SDL_EVENT_WINDOW_MINIMIZED ? WindowEventKind::Minimized
                                                                                       : WindowEventKind::Restored};
                    state_event.timestamp_ns = event_timestamp_ns;
                    found->second->events_.push_back(state_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_FINGER_DOWN || event.type == SDL_EVENT_FINGER_UP || event.type == SDL_EVENT_FINGER_MOTION ||
                       event.type == SDL_EVENT_FINGER_CANCELED) {
                // SDL reports fingers normalized to the window they are over; the engine works in window coordinates.
                if (auto found = sdl_window_registry().find(event.tfinger.windowID); found != sdl_window_registry().end() && found->second) {
                    int width = 0;
                    int height = 0;
                    SDL_GetWindowSize(found->second->window_, &width, &height);
                    WindowEvent touch_event{event.type == SDL_EVENT_FINGER_DOWN     ? WindowEventKind::TouchDown
                                            : event.type == SDL_EVENT_FINGER_UP     ? WindowEventKind::TouchUp
                                            : event.type == SDL_EVENT_FINGER_MOTION ? WindowEventKind::TouchMotion
                                                                                    : WindowEventKind::TouchCanceled};
                    touch_event.timestamp_ns = event_timestamp_ns;
                    touch_event.touch = WindowTouchEvent{static_cast<u64>(event.tfinger.touchID),
                                                         static_cast<u64>(event.tfinger.fingerID),
                                                         event.tfinger.x * static_cast<f32>(width),
                                                         event.tfinger.y * static_cast<f32>(height),
                                                         event.tfinger.dx * static_cast<f32>(width),
                                                         event.tfinger.dy * static_cast<f32>(height),
                                                         event.tfinger.pressure,
                                                         touch_surface(event.tfinger.touchID)};
                    found->second->events_.push_back(touch_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_PEN_PROXIMITY_IN || event.type == SDL_EVENT_PEN_PROXIMITY_OUT || event.type == SDL_EVENT_PEN_DOWN ||
                       event.type == SDL_EVENT_PEN_UP || event.type == SDL_EVENT_PEN_MOTION || event.type == SDL_EVENT_PEN_BUTTON_DOWN ||
                       event.type == SDL_EVENT_PEN_BUTTON_UP || event.type == SDL_EVENT_PEN_AXIS) {
                // All the pen event structs share their leading fields; the type says which one this is.
                if (auto found = sdl_window_registry().find(event.pmotion.windowID); found != sdl_window_registry().end() && found->second) {
                    WindowEvent pen_event{WindowEventKind::PenMotion};
                    pen_event.timestamp_ns = event_timestamp_ns;
                    pen_event.pen.pen = static_cast<u32>(event.pmotion.which);
                    switch (event.type) {
                        case SDL_EVENT_PEN_PROXIMITY_IN: pen_event.kind = WindowEventKind::PenProximityIn; break;
                        case SDL_EVENT_PEN_PROXIMITY_OUT: pen_event.kind = WindowEventKind::PenProximityOut; break;
                        case SDL_EVENT_PEN_DOWN:
                        case SDL_EVENT_PEN_UP:
                            pen_event.kind = event.ptouch.down ? WindowEventKind::PenDown : WindowEventKind::PenUp;
                            pen_event.pen.x = event.ptouch.x;
                            pen_event.pen.y = event.ptouch.y;
                            pen_event.pen.eraser = event.ptouch.eraser;
                            break;
                        case SDL_EVENT_PEN_MOTION:
                            pen_event.pen.x = event.pmotion.x;
                            pen_event.pen.y = event.pmotion.y;
                            break;
                        case SDL_EVENT_PEN_BUTTON_DOWN:
                        case SDL_EVENT_PEN_BUTTON_UP:
                            pen_event.kind = event.pbutton.down ? WindowEventKind::PenButtonDown : WindowEventKind::PenButtonUp;
                            pen_event.pen.x = event.pbutton.x;
                            pen_event.pen.y = event.pbutton.y;
                            pen_event.pen.button = event.pbutton.button;
                            break;
                        case SDL_EVENT_PEN_AXIS:
                            pen_event.kind = WindowEventKind::PenAxis;
                            pen_event.pen.x = event.paxis.x;
                            pen_event.pen.y = event.paxis.y;
                            pen_event.pen.axis = static_cast<PenAxis>(event.paxis.axis);
                            pen_event.pen.value = event.paxis.value;
                            break;
                        default: break;
                    }
                    found->second->events_.push_back(pen_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_DROP_BEGIN || event.type == SDL_EVENT_DROP_FILE || event.type == SDL_EVENT_DROP_TEXT ||
                       event.type == SDL_EVENT_DROP_POSITION || event.type == SDL_EVENT_DROP_COMPLETE) {
                if (auto found = sdl_window_registry().find(event.drop.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    WindowEventKind kind = WindowEventKind::DropBegin;
                    switch (event.type) {
                        case SDL_EVENT_DROP_FILE: kind = WindowEventKind::DropFile; break;
                        case SDL_EVENT_DROP_TEXT: kind = WindowEventKind::DropText; break;
                        case SDL_EVENT_DROP_POSITION: kind = WindowEventKind::DropPosition; break;
                        case SDL_EVENT_DROP_COMPLETE: kind = WindowEventKind::DropComplete; break;
                        default: break;
                    }
                    // Strings travel in the drop store, not in the (fixed-size) event; the event says one arrived.
                    if ((kind == WindowEventKind::DropFile || kind == WindowEventKind::DropText) && event.drop.data != nullptr) {
                        push_dropped_item(found->second->id(), DroppedItem{kind == WindowEventKind::DropText, event.drop.data});
                    }
                    WindowEvent drop_event{kind};
                    drop_event.timestamp_ns = event_timestamp_ns;
                    drop_event.position = WindowPosition{static_cast<i32>(event.drop.x), static_cast<i32>(event.drop.y)};
                    found->second->events_.push_back(drop_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_SYSTEM_THEME_CHANGED) {
                for (auto &[id, target] : sdl_window_registry()) {
                    (void)id;
                    if (target != nullptr) {
                        WindowEvent theme_event{WindowEventKind::SystemThemeChanged};
                        theme_event.timestamp_ns = event_timestamp_ns;
                        target->events_.push_back(theme_event);
                        ++queued_event_count;
                    }
                }
            } else if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) {
                if (auto found = sdl_window_registry().find(event.key.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    WindowEvent window_event{event.type == SDL_EVENT_KEY_DOWN ? WindowEventKind::KeyPressed : WindowEventKind::KeyReleased};
                    window_event.timestamp_ns = event_timestamp_ns;
                    window_event.keyboard = WindowKeyboardEvent{
                        .key = static_cast<i32>(event.key.key),
                        .scancode = static_cast<i32>(event.key.scancode),
                        .modifiers = key_modifiers_from_sdl(static_cast<u32>(event.key.mod)),
                        .repeat = event.key.repeat,
                        .key_code = keyboard_key(event.key.key),
                    };
                    window_event.source = WindowEventSource{static_cast<u32>(event.key.which), EventOrigin::Hardware};
                    found->second->events_.push_back(window_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_TEXT_INPUT) {
                if (auto found = sdl_window_registry().find(event.text.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    WindowEvent window_event{WindowEventKind::TextInput};
                    window_event.timestamp_ns = event_timestamp_ns;
                    if (event.text.text) [[likely]] {
                        copy_utf8_truncated(window_event.text.utf8, sizeof(window_event.text.utf8), event.text.text);
                    }
                    found->second->events_.push_back(window_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_TEXT_EDITING) {


                if (auto found = sdl_window_registry().find(event.edit.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    WindowEvent window_event{WindowEventKind::TextEditing};
                    window_event.timestamp_ns = event_timestamp_ns;
                    if (event.edit.text) [[likely]] {
                        copy_utf8_truncated(window_event.editing.utf8, sizeof(window_event.editing.utf8), event.edit.text);
                    }
                    window_event.editing.cursor = event.edit.start;
                    window_event.editing.selection_length = event.edit.length;
                    found->second->events_.push_back(window_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_MOUSE_MOTION) {
                if (auto found = sdl_window_registry().find(event.motion.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    // Where the platform gives no capture (or loses it), the release of a drag that ended outside the window never
                    // arrives. The motion event says which buttons are really held: end any press it contradicts.
                    for (u32 bit = 0; bit < 32; ++bit) {
                        const u32 mask = 1U << bit;
                        if ((found->second->held_mouse_buttons_ & mask) == 0 || (static_cast<u32>(event.motion.state) & mask) != 0) {
                            continue;
                        }
                        found->second->held_mouse_buttons_ &= ~mask;
                        WindowEvent release{WindowEventKind::MouseButtonReleased};
                        release.timestamp_ns = event_timestamp_ns;
                        release.mouse_button = WindowMouseButtonEvent{
                            .button = static_cast<u8>(bit + 1),
                            .clicks = 1,
                            .x = event.motion.x,
                            .y = event.motion.y,
                            .button_code = Detail::normalize_mouse_button(static_cast<u8>(bit + 1)),
                        };
                        release.source = event_source(event.motion.which);
                        found->second->events_.push_back(release);
                        ++queued_event_count;
                    }
                    WindowEvent window_event{WindowEventKind::MouseMoved};
                    window_event.timestamp_ns = event_timestamp_ns;
                    window_event.mouse_move = WindowMouseMoveEvent{
                        event.motion.x,
                        event.motion.y,
                        event.motion.xrel,
                        event.motion.yrel,
                        static_cast<u32>(event.motion.state),
                    };
                    window_event.source = event_source(event.motion.which);
                    found->second->events_.push_back(window_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                if (auto found = sdl_window_registry().find(event.button.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    WindowEvent window_event{event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? WindowEventKind::MouseButtonPressed : WindowEventKind::MouseButtonReleased};
                    window_event.timestamp_ns = event_timestamp_ns;
                    window_event.mouse_button = WindowMouseButtonEvent{
                        .button = event.button.button,
                        .clicks = event.button.clicks,
                        .x = event.button.x,
                        .y = event.button.y,
                        .button_code = Detail::normalize_mouse_button(event.button.button),
                    };
                    window_event.source = event_source(event.button.which);
                    if (event.button.button >= 1 && event.button.button <= 32) {
                        const u32 mask = 1U << (event.button.button - 1);
                        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                            found->second->held_mouse_buttons_ |= mask;
                        } else {
                            found->second->held_mouse_buttons_ &= ~mask;
                        }
                    }
                    found->second->events_.push_back(window_event);
                    ++queued_event_count;
                }
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
                if (auto found = sdl_window_registry().find(event.wheel.windowID); found != sdl_window_registry().end() && found->second) [[likely]] {
                    WindowEvent window_event{WindowEventKind::MouseWheel};
                    window_event.timestamp_ns = event_timestamp_ns;
                    window_event.mouse_wheel = WindowMouseWheelEvent{event.wheel.x, event.wheel.y, event.wheel.mouse_x, event.wheel.mouse_y};
                    window_event.source = event_source(event.wheel.which);
                    found->second->events_.push_back(window_event);
                    ++queued_event_count;
                }
            }
        }

        {
            auto lock = lock_while_pumping();
            Foundation::log_trace(
                "SDL3 event pump complete: wrapper={} native_ptr={} id={} events={} queued_events={} close_events={} close_requested={}",
                static_cast<void *>(this),
                static_cast<void *>(window_),
                window_id,
                event_count,
                queued_event_count,
                close_event_count,
                close_requested_.load());
        }
        return {};
    }

    /// Polls event for available work or state changes.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    /// @note Normal inability to produce a value is represented by an empty optional.
    /// @note This function does not throw exceptions.
    optional<WindowEvent> SDL3Window::poll_event() noexcept {
        ZoneScopedN("SDL3Window::poll_event");
        auto lock = sdl_window_mutex().lock();
        if (events_.empty()) {
            return nullopt;
        }

        WindowEvent event = events_.front();
        events_.pop_front();
        return event;
    }

    /// Closes requested using the supplied arguments and current state.
    ///
    /// @return Returns the current close requested value.
    /// @note This function does not throw exceptions.
    bool SDL3Window::close_requested() const noexcept {
        ZoneScopedN("SDL3Window::close_requested");
        return close_requested_.load();
    }

    /// Requests close using the supplied arguments and current state.
    ///
    /// @return Returns the current request close value.
    /// @note This function does not throw exceptions.
    void SDL3Window::request_close() noexcept {
        ZoneScopedN("SDL3Window::request_close");
        auto lock = sdl_window_mutex().lock();
        close_requested_.store(true);
        const SDL_WindowID id = window_ ? SDL_GetWindowID(window_) : 0;
        WindowEvent close_event{WindowEventKind::CloseRequested};
        close_event.timestamp_ns = steady_now_ns();
        events_.push_back(close_event);
        Foundation::log_warn("SDL3 close requested by engine: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), id);
    }

    /// Changes the logical size to the requested value, creating or removing elements as needed.
    ///
    /// @return Returns the current resized value.
    /// @note This function does not throw exceptions.
    bool SDL3Window::resized() const noexcept {
        ZoneScopedN("SDL3Window::resized");
        auto lock = sdl_window_mutex().lock();
        return pending_resize_.has_value();
    }

    /// Returns the current or globally available consume resize value.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    /// @note This function does not throw exceptions.
    optional<WindowResize> SDL3Window::consume_resize() noexcept {
        ZoneScopedN("SDL3Window::consume_resize");
        auto lock = sdl_window_mutex().lock();
        optional<WindowResize> resize = pending_resize_;
        pending_resize_.reset();
        return resize;
    }

    /// Returns the current or globally available show value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::show() noexcept {
        ZoneScopedN("SDL3Window::show");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "show"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 show window: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_));
        auto shown = sdl_bool_result(SDL_ShowWindow(window_), WindowErrorCode::OperationFailed, "SDL3 show window failed.");
        if (!shown) {
            return shown;
        }
        wayland_reference_white_queried_ = false;
        wayland_reference_white_nits_.reset();
        wayland_reference_white_query_time_ns_ = 0;
        if (active_blur_effect_) {
            if (auto handle = native_window_handle_locked()) {
                native_effect_handle_ = *handle;
                fill_effect_geometry_locked(*active_blur_effect_);
                const WindowEffectResult applied = enable_native_window_effect(*handle, *active_blur_effect_);
                if (!applied.succeeded()) {
                    Foundation::log_warn("SDL3 could not reapply blur after showing a recreated native surface: {}", applied.details);
                }
            }
        }
        return {};
    }

    /// Returns the current or globally available hide value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::hide() noexcept {
        ZoneScopedN("SDL3Window::hide");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "hide"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 hide window: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_));
        optional<NativeWindowHandle> released_handle;
        if (active_blur_effect_) {
            if (auto handle = native_window_handle_locked()) {
                released_handle = *handle;
                native_effect_handle_ = *handle;
                release_native_window_effects(*handle, false);
            }
        }
        auto hidden = sdl_bool_result(SDL_HideWindow(window_), WindowErrorCode::OperationFailed, "SDL3 hide window failed.");
        if (!hidden && released_handle && active_blur_effect_) {
            (void)enable_native_window_effect(*released_handle, *active_blur_effect_);
        }
        return hidden;
    }

    /// Returns the current or globally available focus value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::focus() noexcept {
        ZoneScopedN("SDL3Window::focus");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "focus"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 focus window: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_));
        return sdl_bool_result(SDL_RaiseWindow(window_), WindowErrorCode::OperationFailed, "SDL3 focus window failed.");
    }

    /// Returns the current or globally available raise value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::raise() noexcept {
        ZoneScopedN("SDL3Window::raise");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "raise"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 raise window: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_));
        return sdl_bool_result(SDL_RaiseWindow(window_), WindowErrorCode::OperationFailed, "SDL3 raise window failed.");
    }

    /// Returns the current or globally available maximize value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::maximize() noexcept {
        ZoneScopedN("SDL3Window::maximize");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "maximize"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 maximize window: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_));
        return sdl_bool_result(SDL_MaximizeWindow(window_), WindowErrorCode::OperationFailed, "SDL3 maximize window failed.");
    }

    /// Returns the current or globally available minimize value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::minimize() noexcept {
        ZoneScopedN("SDL3Window::minimize");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "minimize"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 minimize window: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_));
        return sdl_bool_result(SDL_MinimizeWindow(window_), WindowErrorCode::OperationFailed, "SDL3 minimize window failed.");
    }

    /// Returns the current or globally available restore value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::restore() noexcept {
        ZoneScopedN("SDL3Window::restore");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "restore"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 restore window: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_));
        return sdl_bool_result(SDL_RestoreWindow(window_), WindowErrorCode::OperationFailed, "SDL3 restore window failed.");
    }

    /// Sets the title for this `SDL3`.
    ///
    /// @param title `title` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::InvalidArgument`, `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_title(const char *title) noexcept {
        ZoneScopedN("SDL3Window::set_title");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_title"); !live) [[unlikely]] {
            return live;
        }
        if (!title) [[unlikely]] {
            Foundation::log_error("SDL3 set title rejected null title: wrapper={} native_ptr={} id={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_));
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "Window title cannot be null."});
        }

        return sdl_bool_result(SDL_SetWindowTitle(window_, title), WindowErrorCode::OperationFailed, "SDL3 set title failed.");
    }

    /// Returns the current or globally available position value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<WindowPosition, WindowError> SDL3Window::position() const noexcept {
        ZoneScopedN("SDL3Window::position");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "position"); !live) [[unlikely]] {
            return unexpected(live.error());
        }
        i32 x = 0;
        i32 y = 0;

        if (!SDL_GetWindowPosition(window_, &x, &y)) [[unlikely]] {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 get window position failed.");
            Foundation::log_error("SDL3 get position failed: wrapper={} native_ptr={} id={} message='{}'", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), error.message);
            return unexpected(error);
        }

        Foundation::log_trace("SDL3 get position: wrapper={} native_ptr={} id={} x={} y={}", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), x, y);
        return WindowPosition{x, y};
    }

    /// Sets the position for this `SDL3`.
    ///
    /// @param position `position` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_position(WindowPosition position) noexcept {
        ZoneScopedN("SDL3Window::set_position");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_position"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 set position: wrapper={} native_ptr={} id={} x={} y={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), position.x, position.y);
        return sdl_bool_result(SDL_SetWindowPosition(window_, position.x, position.y), WindowErrorCode::OperationFailed, "SDL3 set position failed.");
    }

    /// Returns the current or globally available global cursor position value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::Unsupported`.
    /// @note This function does not throw exceptions.
    expected<WindowPosition, WindowError> SDL3Window::global_cursor_position() const noexcept {
        ZoneScopedN("SDL3Window::global_cursor_position");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "global_cursor_position"); !live) [[unlikely]] {
            return unexpected(live.error());
        }
        const char *video_driver = SDL_GetCurrentVideoDriver();
        const string_view driver = video_driver != nullptr ? string_view{video_driver} : string_view{};
        if (driver == "wayland" || driver == "emscripten") {
            return unexpected(WindowError{
                WindowErrorCode::Unsupported,
                "SDL3 global cursor position is unavailable on this video driver.",
            });
        }


        f32 x = 0.0f;
        f32 y = 0.0f;
        SDL_GetGlobalMouseState(&x, &y);
        return WindowPosition{static_cast<i32>(x), static_cast<i32>(y)};
    }

    /// Returns the size for this `SDL3`.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<WindowExtent, WindowError> SDL3Window::size() const noexcept {
        ZoneScopedN("SDL3Window::size");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "size"); !live) [[unlikely]] {
            return unexpected(live.error());
        }
        i32 width = 0;
        i32 height = 0;

        if (!SDL_GetWindowSize(window_, &width, &height)) [[unlikely]] {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 get window size failed.");
            Foundation::log_error("SDL3 get size failed: wrapper={} native_ptr={} id={} message='{}'", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), error.message);
            return unexpected(error);
        }

        Foundation::log_trace("SDL3 get size: wrapper={} native_ptr={} id={} width={} height={}", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), width, height);
        return WindowExtent{static_cast<u32>(width), static_cast<u32>(height)};
    }

    /// Sets the size for this `SDL3`.
    ///
    /// @param extent `extent` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::InvalidArgument`, `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_size(WindowExtent extent) noexcept {
        ZoneScopedN("SDL3Window::set_size");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_size"); !live) [[unlikely]] {
            return live;
        }
        if (!valid_extent(extent)) [[unlikely]] {
            Foundation::log_error("SDL3 set size rejected invalid extent: wrapper={} native_ptr={} id={} width={} height={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), extent.x, extent.y);
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "Window size must be positive and fit in an i32."});
        }

        Foundation::log_debug("SDL3 set size: wrapper={} native_ptr={} id={} width={} height={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), extent.x, extent.y);
        const WindowExtent window_extent = sdl_window_extent_from_physical(window_, extent);
        return sdl_bool_result(
            SDL_SetWindowSize(window_, static_cast<i32>(window_extent.x), static_cast<i32>(window_extent.y)),
            WindowErrorCode::OperationFailed,
            "SDL3 set window size failed.");
    }

    /// Returns the framebuffer size for this `SDL3`.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<WindowExtent, WindowError> SDL3Window::framebuffer_size() const noexcept {
        ZoneScopedN("SDL3Window::framebuffer_size");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "framebuffer_size"); !live) [[unlikely]] {
            return unexpected(live.error());
        }
        i32 width = 0;
        i32 height = 0;

        if (!SDL_GetWindowSizeInPixels(window_, &width, &height)) [[unlikely]] {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 get framebuffer size failed.");
            Foundation::log_error("SDL3 get framebuffer size failed: wrapper={} native_ptr={} id={} message='{}'", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), error.message);
            return unexpected(error);
        }

        Foundation::log_trace("SDL3 get framebuffer size: wrapper={} native_ptr={} id={} width={} height={}", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), width, height);
        return WindowExtent{static_cast<u32>(width), static_cast<u32>(height)};
    }

    /// Returns the cached content scale.
    ///
    /// @return The window's content scale.
    /// @note This function does not throw exceptions.
    f32 SDL3Window::content_scale() const noexcept { return content_scale_.load(std::memory_order_relaxed); }

    /// Returns the current refresh rate, in Hz, of whichever display this window is presently on.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note This function does not throw exceptions.
    expected<f32, WindowError> SDL3Window::refresh_rate_hz() const noexcept {
        ZoneScopedN("SDL3Window::refresh_rate_hz");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "refresh_rate_hz"); !live) [[unlikely]] {
            return unexpected(live.error());
        }

        const SDL_DisplayID display = SDL_GetDisplayForWindow(window_);
        if (display == 0) {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 get display for window failed.");
            Foundation::log_error("SDL3 get display for window failed: wrapper={} native_ptr={} id={} message='{}'", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), error.message);
            return unexpected(error);
        }

        const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(display);
        if (mode == nullptr) {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 get current display mode failed.");
            Foundation::log_error("SDL3 get current display mode failed: wrapper={} native_ptr={} id={} message='{}'", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), error.message);
            return unexpected(error);
        }
        // The numerator/denominator pair is the precise rate (e.g. 60000/1001 for "59.94Hz"); prefer it
        // over the rounded float field whenever the display actually reports one.
        const f32 refresh_rate = mode->refresh_rate_denominator > 0
            ? static_cast<f32>(mode->refresh_rate_numerator) / static_cast<f32>(mode->refresh_rate_denominator)
            : mode->refresh_rate;
        if (!(refresh_rate > 0.0f)) {
            return unexpected(WindowError{WindowErrorCode::OperationFailed,
                                          "SDL3 reported no usable refresh rate for this display."});
        }
        return refresh_rate;
    }

    /// Sets the minimum size for this `SDL3`.
    ///
    /// @param extent `extent` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::InvalidArgument`, `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_minimum_size(WindowExtent extent) noexcept {
        ZoneScopedN("SDL3Window::set_minimum_size");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_minimum_size"); !live) [[unlikely]] {
            return live;
        }
        if (!valid_extent(extent)) [[unlikely]] {
            Foundation::log_error("SDL3 set minimum size rejected invalid extent: wrapper={} native_ptr={} id={} width={} height={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), extent.x, extent.y);
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "Minimum size must be positive and fit in an i32."});
        }

        Foundation::log_debug("SDL3 set minimum size: wrapper={} native_ptr={} id={} width={} height={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), extent.x, extent.y);
        const WindowExtent window_extent = sdl_window_extent_from_physical(window_, extent);
        return sdl_bool_result(
            SDL_SetWindowMinimumSize(window_, static_cast<i32>(window_extent.x), static_cast<i32>(window_extent.y)),
            WindowErrorCode::OperationFailed,
            "SDL3 set minimum size failed.");
    }

    /// Sets the maximum size for this `SDL3`.
    ///
    /// @param extent `extent` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::InvalidArgument`, `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_maximum_size(WindowExtent extent) noexcept {
        ZoneScopedN("SDL3Window::set_maximum_size");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_maximum_size"); !live) [[unlikely]] {
            return live;
        }
        if (!valid_extent(extent)) [[unlikely]] {
            Foundation::log_error("SDL3 set maximum size rejected invalid extent: wrapper={} native_ptr={} id={} width={} height={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), extent.x, extent.y);
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "Maximum size must be positive and fit in an i32."});
        }

        Foundation::log_debug("SDL3 set maximum size: wrapper={} native_ptr={} id={} width={} height={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), extent.x, extent.y);
        const WindowExtent window_extent = sdl_window_extent_from_physical(window_, extent);
        return sdl_bool_result(
            SDL_SetWindowMaximumSize(window_, static_cast<i32>(window_extent.x), static_cast<i32>(window_extent.y)),
            WindowErrorCode::OperationFailed,
            "SDL3 set maximum size failed.");
    }

    /// Sets the resizable for this `SDL3`.
    ///
    /// @param enabled Whether the associated behavior is enabled.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_resizable(bool enabled) noexcept {
        ZoneScopedN("SDL3Window::set_resizable");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_resizable"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 set resizable: wrapper={} native_ptr={} id={} enabled={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), enabled);
        return sdl_bool_result(SDL_SetWindowResizable(window_, enabled), WindowErrorCode::OperationFailed, "SDL3 set resizable failed.");
    }

    /// Sets the decorated for this `SDL3`.
    ///
    /// @param enabled Whether the associated behavior is enabled.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_decorated(bool enabled) noexcept {
        ZoneScopedN("SDL3Window::set_decorated");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_decorated"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 set decorated: wrapper={} native_ptr={} id={} enabled={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), enabled);
        return sdl_bool_result(SDL_SetWindowBordered(window_, enabled), WindowErrorCode::OperationFailed, "SDL3 set decorations failed.");
    }

    /// Sets the fullscreen for this `SDL3`.
    ///
    /// @param mode Mode controlling how the operation is performed.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    namespace {

        /// Enters or leaves fullscreen on the target display in the target mode. Borderless fullscreen uses the
        /// desktop mode (no mode switch); exclusive fullscreen uses the requested mode, or the desktop mode when none
        /// was asked for. SDL goes fullscreen on the display the window is on, so the window is moved there first.
        bool apply_sdl_fullscreen(SDL_Window *window, WindowMode mode, const FullscreenTarget &target) noexcept {
            if (mode == WindowMode::Windowed) {
                return SDL_SetWindowFullscreen(window, false);
            }
            SDL_DisplayID display = target.display_id.has_value() ? static_cast<SDL_DisplayID>(*target.display_id) : SDL_GetDisplayForWindow(window);
            if (target.display_id.has_value()) {
                SDL_Rect bounds{};
                if (SDL_GetDisplayBounds(display, &bounds)) {
                    // Leave fullscreen first: a fullscreen window cannot be moved to another display.
                    SDL_SetWindowFullscreen(window, false);
                    SDL_SyncWindow(window);
                    SDL_SetWindowPosition(window, bounds.x, bounds.y);
                }
            }
            SDL_DisplayMode chosen{};
            const SDL_DisplayMode *mode_pointer = nullptr; // null = borderless at the desktop mode
            // Only an explicit mode makes the fullscreen exclusive; without one both kinds stay at the desktop mode, as
            // they always have here.
            if (mode == WindowMode::ExclusiveFullscreen && target.mode.has_value()) {
                if (SDL_GetClosestFullscreenDisplayMode(display, static_cast<int>(target.mode->width), static_cast<int>(target.mode->height),
                                                        target.mode->refresh_rate_hz, true, &chosen)) {
                    mode_pointer = &chosen;
                }
            }
            SDL_SetWindowFullscreenMode(window, mode_pointer);
            return SDL_SetWindowFullscreen(window, true);
        }

    } // namespace

    expected<void, WindowError> SDL3Window::set_fullscreen(WindowMode mode) noexcept {
        ZoneScopedN("SDL3Window::set_fullscreen");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_fullscreen"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_info("SDL3 set fullscreen: wrapper={} native_ptr={} id={} mode={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), static_cast<i32>(mode));


        auto result = sdl_bool_result(apply_sdl_fullscreen(window_, mode, fullscreen_target_),
                                      WindowErrorCode::OperationFailed, "SDL3 set fullscreen failed.");
        if (result) {
            fullscreen_mode_ = mode;
        }
        return result;
    }

    /// Returns the current or globally available fullscreen mode value.
    ///
    /// @return Returns the current fullscreen mode value.
    /// @note This function does not throw exceptions.
    WindowMode SDL3Window::fullscreen_mode() const noexcept {
        return fullscreen_mode_;
    }

    /// Sets the opacity for this `SDL3`.
    ///
    /// @param opacity `opacity` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::InvalidArgument`, `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_opacity(f32 opacity) noexcept {
        ZoneScopedN("SDL3Window::set_opacity");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_opacity"); !live) [[unlikely]] {
            return live;
        }
        if (opacity < 0.0F || opacity > 1.0F) [[unlikely]] {
            Foundation::log_error("SDL3 set opacity rejected invalid opacity: wrapper={} native_ptr={} opacity={}", static_cast<void *>(this), static_cast<void *>(window_), opacity);
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "Window opacity must be between 0.0 and 1.0."});
        }
        Foundation::log_debug("SDL3 set opacity: wrapper={} native_ptr={} id={} opacity={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), opacity);
        return sdl_bool_result(SDL_SetWindowOpacity(window_, opacity), WindowErrorCode::OperationFailed, "SDL3 set opacity failed.");
    }

    /// Returns the current or globally available opacity value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<f32, WindowError> SDL3Window::opacity() const noexcept {
        ZoneScopedN("SDL3Window::opacity");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "opacity"); !live) [[unlikely]] {
            return unexpected(live.error());
        }
        const f32 result = SDL_GetWindowOpacity(window_);
        if (result < 0.0F) [[unlikely]] {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 get opacity failed.");
            Foundation::log_error("SDL3 get opacity failed: wrapper={} native_ptr={} id={} result={} message='{}'", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), result, error.message);
            return unexpected(error);
        }

        Foundation::log_trace("SDL3 get opacity: wrapper={} native_ptr={} id={} opacity={}", static_cast<const void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), result);
        return result;
    }

    /// Sets the cursor visible for this `SDL3`.
    ///
    /// @param visible `visible` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_cursor_visible(bool visible) noexcept {
        ZoneScopedN("SDL3Window::set_cursor_visible");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_cursor_visible"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 set cursor visible: wrapper={} native_ptr={} id={} visible={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), visible);
        return sdl_bool_result(visible ? SDL_ShowCursor() : SDL_HideCursor(), WindowErrorCode::OperationFailed, "SDL3 set cursor visibility failed.");
    }

    /// Sets the cursor icon for this `SDL3`.
    ///
    /// @param icon `icon` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_cursor_icon(CursorIcon icon) noexcept {
        ZoneScopedN("SDL3Window::set_cursor_icon");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_cursor_icon"); !live) [[unlikely]] {
            return live;
        }


        if (current_cursor_icon_.has_value() && *current_cursor_icon_ == icon) {
            return {};
        }
        SDL_Cursor *cursor = SDL_CreateSystemCursor(to_sdl_system_cursor(icon));
        if (cursor == nullptr) [[unlikely]] {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 create system cursor failed.");
            Foundation::log_error("SDL3 set cursor icon failed: wrapper={} native_ptr={} id={} icon={} message='{}'", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), static_cast<i32>(icon), error.message);
            return unexpected(error);
        }
        if (!SDL_SetCursor(cursor)) [[unlikely]] {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 set cursor failed.");
            Foundation::log_error("SDL3 set cursor icon failed: wrapper={} native_ptr={} id={} icon={} message='{}'", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), static_cast<i32>(icon), error.message);
            SDL_DestroyCursor(cursor);
            return unexpected(error);
        }
        if (current_cursor_ != nullptr) {
            SDL_DestroyCursor(current_cursor_);
        }
        current_cursor_ = cursor;
        current_cursor_icon_ = icon;
        custom_cursor_active_ = false;
        Foundation::log_trace("SDL3 set cursor icon: wrapper={} native_ptr={} id={} icon={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), static_cast<i32>(icon));
        return {};
    }

    /// Sets the cursor grabbed for this `SDL3`.
    ///
    /// @param grabbed `grabbed` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_cursor_grabbed(bool grabbed) noexcept {
        ZoneScopedN("SDL3Window::set_cursor_grabbed");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_cursor_grabbed"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 set cursor grabbed: wrapper={} native_ptr={} id={} grabbed={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), grabbed);
        return sdl_bool_result(SDL_SetWindowMouseGrab(window_, grabbed), WindowErrorCode::OperationFailed, "SDL3 set cursor grab failed.");
    }

    /// Sets the relative mouse mode for this `SDL3`.
    ///
    /// @param enabled Whether the associated behavior is enabled.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_relative_mouse_mode(bool enabled) noexcept {
        ZoneScopedN("SDL3Window::set_relative_mouse_mode");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_relative_mouse_mode"); !live) [[unlikely]] {
            return live;
        }
        Foundation::log_debug("SDL3 set relative mouse mode: wrapper={} native_ptr={} id={} enabled={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), enabled);
        return sdl_bool_result(SDL_SetWindowRelativeMouseMode(window_, enabled), WindowErrorCode::OperationFailed, "SDL3 set relative mouse mode failed.");
    }

    /// Sets the mouse locked for this `SDL3`.
    ///
    /// @param locked `locked` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_mouse_locked(bool locked) noexcept {
        ZoneScopedN("SDL3Window::set_mouse_locked");
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_mouse_locked"); !live) [[unlikely]] {
            return live;
        }

        Foundation::log_debug("SDL3 set mouse locked: wrapper={} native_ptr={} id={} locked={}", static_cast<void *>(this), static_cast<void *>(window_), SDL_GetWindowID(window_), locked);
        if (auto result = sdl_bool_result(SDL_SetWindowMouseGrab(window_, locked), WindowErrorCode::OperationFailed, "SDL3 set mouse grab failed."); !result) [[unlikely]] {
            return result;
        }
        if (auto result = sdl_bool_result(SDL_SetWindowRelativeMouseMode(window_, locked), WindowErrorCode::OperationFailed, "SDL3 set relative mouse mode failed."); !result) [[unlikely]] {
            return result;
        }
        if (auto result = sdl_bool_result(locked ? SDL_HideCursor() : SDL_ShowCursor(), WindowErrorCode::OperationFailed, "SDL3 set cursor visibility failed."); !result) [[unlikely]] {
            return result;
        }

        mouse_locked_ = locked;
        WindowEvent lock_event{locked ? WindowEventKind::MouseLocked : WindowEventKind::MouseUnlocked};
        lock_event.timestamp_ns = steady_now_ns();
        events_.push_back(lock_event);
        return {};
    }

    /// Returns the current or globally available mouse locked value.
    ///
    /// @return Returns the current mouse locked value.
    /// @note This function does not throw exceptions.
    bool SDL3Window::mouse_locked() const noexcept {
        ZoneScopedN("SDL3Window::mouse_locked");
        auto lock = sdl_window_mutex().lock();
        return mouse_locked_;
    }

    /// Enables window effect using the supplied arguments and current state.
    ///
    /// @param effect `effect` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note This function does not throw exceptions.
    void SDL3Window::fill_effect_geometry_locked(WindowEffect &effect) const noexcept {
        int width = 0;
        int height = 0;
        if (window_ != nullptr && SDL_GetWindowSize(window_, &width, &height)) {
            effect.options.window_width = static_cast<u32>(std::max(width, 0));
            effect.options.window_height = static_cast<u32>(std::max(height, 0));
        }
        const float density = window_ != nullptr ? SDL_GetWindowPixelDensity(window_) : 1.0f;
        effect.options.pixel_scale = density > 0.0f ? density : 1.0f;
    }

    void SDL3Window::reapply_blur_region_locked() noexcept {
        if (!active_blur_effect_ || !active_blur_effect_->options.region_follows_window_size()) {
            return;
        }
        const auto handle = native_window_handle_locked();
        if (!handle) {
            return;
        }
        fill_effect_geometry_locked(*active_blur_effect_);
        (void)enable_native_window_effect(*handle, *active_blur_effect_);
    }

    void SDL3Window::reapply_transparency_locked() noexcept {
        if (!active_transparency_effect_) {
            return;
        }
        const auto handle = native_window_handle_locked();
        if (!handle || handle->system != NativeWindowSystem::Wayland) {
            return;
        }
        (void)enable_native_window_effect(*handle, *active_transparency_effect_);
    }

    void SDL3Window::reapply_corner_outline_locked() noexcept {
        if (!active_corner_effect_ || !active_corner_effect_->options.outline_follows_window_size()) {
            return;
        }
        const auto handle = native_window_handle_locked();
        if (!handle) {
            return;
        }
        fill_effect_geometry_locked(*active_corner_effect_);
        (void)enable_native_window_effect(*handle, *active_corner_effect_);
    }

    WindowEffectResult SDL3Window::enable_window_effect(WindowEffect effect) noexcept {
        ZoneScopedN("SDL3Window::enable_window_effect");
        auto lock = sdl_window_mutex().lock();
        if (!window_) [[unlikely]] {
            Foundation::log_error("SDL3 enable native window effect rejected destroyed window: wrapper={} kind={}", static_cast<void *>(this), static_cast<i32>(effect.kind));
            return WindowEffectResult::failed("SDL3 window has already been destroyed.");
        }
        Foundation::log_info(
            "SDL3 enable native window effect: wrapper={} native_ptr={} id={} kind={} enabled={} color_argb=0x{:08X} linux_blur_protocol={}",
            static_cast<void *>(this),
            static_cast<void *>(window_),
            SDL_GetWindowID(window_),
            static_cast<i32>(effect.kind),
            effect.enabled,
            effect.color_argb,
            static_cast<i32>(effect.linux_blur_protocol));


        auto handle = native_window_handle_locked();
        if (!handle) [[unlikely]] {


            if (effect.kind == WindowEffectKind::Blur && native_effect_handle_ &&
                native_effect_handle_->system == NativeWindowSystem::Wayland) {
                if (effect.enabled) {
                    active_blur_effect_ = effect;
                } else {
                    active_blur_effect_.reset();
                }
                return WindowEffectResult::success(
                    "Wayland blur state saved until SDL recreates the hidden window surface.");
            }
            return WindowEffectResult::failed("SDL3 native window handle is unavailable.");
        }

        if (effect.kind == WindowEffectKind::Blur) {


            native_effect_handle_ = *handle;
        }
        fill_effect_geometry_locked(effect);
        WindowEffectResult result = enable_native_window_effect(*handle, effect);
        if (result.succeeded() && effect.kind == WindowEffectKind::Blur) {
            if (effect.enabled) {
                active_blur_effect_ = effect;
            } else {
                active_blur_effect_.reset();
            }
        }
        if (result.succeeded() && effect.kind == WindowEffectKind::Transparent) {
            active_transparency_effect_ = effect;
        }
        if (result.succeeded() && effect.kind == WindowEffectKind::CornerRadius) {
            if (effect.enabled && effect.options.outline_follows_window_size()) {
                active_corner_effect_ = effect;
            } else {
                active_corner_effect_.reset();
            }
        }
        return result;
    }

    /// Sets the effect for this `SDL3`.
    ///
    /// @param effect `effect` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_effect(WindowEffect effect) noexcept {
        ZoneScopedN("SDL3Window::set_effect");
        return window_result_from_effect_result(enable_window_effect(effect));
    }

    /// Sets the blur enabled for this `SDL3`.
    ///
    /// @param enabled Whether the associated behavior is enabled.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_blur_enabled(bool enabled) noexcept {
        ZoneScopedN("SDL3Window::set_blur_enabled");
        return set_effect(WindowEffect::blur(enabled));
    }

    /// Sets the transparent for this `SDL3`.
    ///
    /// @param enabled Whether the associated behavior is enabled.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::set_transparent(bool enabled) noexcept {
        ZoneScopedN("SDL3Window::set_transparent");
        return set_effect(WindowEffect::transparent(enabled));
    }

    namespace {

        SDL_HitTestResult sdl_hit_test_callback(SDL_Window *, const SDL_Point *area, void *data) {
            auto *window = static_cast<SDL3Window *>(data);
            switch (window->hit_test(WindowPosition{area->x, area->y})) {
                case HitTestResult::Normal: return SDL_HITTEST_NORMAL;
                case HitTestResult::Draggable: return SDL_HITTEST_DRAGGABLE;
                case HitTestResult::ResizeTopLeft: return SDL_HITTEST_RESIZE_TOPLEFT;
                case HitTestResult::ResizeTop: return SDL_HITTEST_RESIZE_TOP;
                case HitTestResult::ResizeTopRight: return SDL_HITTEST_RESIZE_TOPRIGHT;
                case HitTestResult::ResizeRight: return SDL_HITTEST_RESIZE_RIGHT;
                case HitTestResult::ResizeBottomRight: return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
                case HitTestResult::ResizeBottom: return SDL_HITTEST_RESIZE_BOTTOM;
                case HitTestResult::ResizeBottomLeft: return SDL_HITTEST_RESIZE_BOTTOMLEFT;
                case HitTestResult::ResizeLeft: return SDL_HITTEST_RESIZE_LEFT;
            }
            return SDL_HITTEST_NORMAL;
        }

        WindowRect rect_from_sdl(const SDL_Rect &rect) noexcept { return WindowRect{rect.x, rect.y, rect.w, rect.h}; }

    } // namespace

    HitTestResult SDL3Window::hit_test(WindowPosition point) noexcept {
        HitTestRegions regions;
        {
            auto guard = hit_test_.lock();
            if (!guard->enabled) {
                return HitTestResult::Normal;
            }
            regions = *guard;
        }
        int width = 0;
        int height = 0;
        bool resizable = true;
        if (window_ != nullptr) {
            SDL_GetWindowSize(window_, &width, &height);
            const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
            resizable = (flags & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) == 0 && (flags & SDL_WINDOW_RESIZABLE) != 0;
        }
        return classify_hit(regions, WindowExtent{static_cast<u32>(std::max(width, 0)), static_cast<u32>(std::max(height, 0))},
                            point, resizable);
    }

    expected<void, WindowError> SDL3Window::set_hit_test_regions(HitTestRegions regions) noexcept {
        ZoneScopedN("SDL3Window::set_hit_test_regions");
        const bool enabled = regions.enabled;
        bool was_enabled = false;
        {
            auto guard = hit_test_.lock();
            was_enabled = guard->enabled;
            *guard = std::move(regions);
        }
        if (enabled == was_enabled) {
            return {}; // only the rectangles changed; the installed callback reads them live
        }
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_hit_test_regions"); !live) [[unlikely]] {
            return live;
        }
        return sdl_bool_result(SDL_SetWindowHitTest(window_, enabled ? sdl_hit_test_callback : nullptr, enabled ? this : nullptr),
                               WindowErrorCode::Unsupported, "SDL3 could not install the window hit test.");
    }

    expected<void, WindowError> SDL3Window::show_system_menu(WindowPosition position) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "show_system_menu"); !live) [[unlikely]] {
            return live;
        }
        return sdl_bool_result(SDL_ShowWindowSystemMenu(window_, position.x, position.y), WindowErrorCode::Unsupported,
                               "The window system has no window menu.");
    }

    bool SDL3Window::maximized() const noexcept {
        auto lock = sdl_window_mutex().lock();
        return window_ != nullptr && (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) != 0;
    }

    bool SDL3Window::minimized() const noexcept {
        auto lock = sdl_window_mutex().lock();
        return window_ != nullptr && (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0;
    }

    expected<void, WindowError> SDL3Window::set_icon(u32 width, u32 height, std::span<const std::byte> rgba) noexcept {
        if (width == 0 || height == 0 || rgba.size() < static_cast<usize>(width) * height * 4) {
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "Window icon needs width * height * 4 bytes of RGBA8."});
        }
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_icon"); !live) [[unlikely]] {
            return live;
        }
        // SDL_PIXELFORMAT_RGBA32 is byte order R, G, B, A on every endianness, matching the caller's bytes.
        SDL_Surface *surface = SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_RGBA32,
                                                     const_cast<std::byte *>(rgba.data()), static_cast<int>(width * 4));
        if (surface == nullptr) {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL3 could not wrap the icon pixels."));
        }
        const bool ok = SDL_SetWindowIcon(window_, surface);
        SDL_DestroySurface(surface);
        return sdl_bool_result(ok, WindowErrorCode::Unsupported, "The window system rejected the window icon.");
    }

    expected<void, WindowError> SDL3Window::request_attention(AttentionRequest request) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "request_attention"); !live) [[unlikely]] {
            return live;
        }
        const SDL_FlashOperation operation = request == AttentionRequest::Cancel     ? SDL_FLASH_CANCEL
                                             : request == AttentionRequest::Briefly ? SDL_FLASH_BRIEFLY
                                                                                    : SDL_FLASH_UNTIL_FOCUSED;
        return sdl_bool_result(SDL_FlashWindow(window_, operation), WindowErrorCode::Unsupported,
                               "The window system cannot request attention.");
    }

    expected<void, WindowError> SDL3Window::set_taskbar_progress(TaskbarProgress state, f32 value) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_taskbar_progress"); !live) [[unlikely]] {
            return live;
        }
        SDL_ProgressState sdl_state = SDL_PROGRESS_STATE_NONE;
        switch (state) {
            case TaskbarProgress::None: sdl_state = SDL_PROGRESS_STATE_NONE; break;
            case TaskbarProgress::Indeterminate: sdl_state = SDL_PROGRESS_STATE_INDETERMINATE; break;
            case TaskbarProgress::Normal: sdl_state = SDL_PROGRESS_STATE_NORMAL; break;
            case TaskbarProgress::Paused: sdl_state = SDL_PROGRESS_STATE_PAUSED; break;
            case TaskbarProgress::Error: sdl_state = SDL_PROGRESS_STATE_ERROR; break;
        }
        if (!SDL_SetWindowProgressState(window_, sdl_state)) {
            return unexpected(sdl_error(WindowErrorCode::Unsupported, "The window system has no taskbar progress."));
        }
        if (state == TaskbarProgress::Normal || state == TaskbarProgress::Paused || state == TaskbarProgress::Error) {
            return sdl_bool_result(SDL_SetWindowProgressValue(window_, std::clamp(value, 0.0f, 1.0f)),
                                   WindowErrorCode::Unsupported, "The window system rejected the progress value.");
        }
        return {};
    }

    SystemTheme SDL3Window::system_theme() const noexcept {
        switch (SDL_GetSystemTheme()) {
            case SDL_SYSTEM_THEME_LIGHT: return SystemTheme::Light;
            case SDL_SYSTEM_THEME_DARK: return SystemTheme::Dark;
            default: return SystemTheme::Unknown;
        }
    }

    std::vector<DisplayInfo> SDL3Window::displays() const noexcept {
        std::vector<DisplayInfo> out;
        int count = 0;
        SDL_DisplayID *ids = SDL_GetDisplays(&count);
        if (ids == nullptr) {
            return out;
        }
        const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
        for (int i = 0; i < count; ++i) {
            DisplayInfo info;
            info.id = ids[i];
            if (const char *name = SDL_GetDisplayName(ids[i])) {
                info.name = name;
            }
            SDL_Rect bounds{};
            if (SDL_GetDisplayBounds(ids[i], &bounds)) {
                info.bounds = rect_from_sdl(bounds);
            }
            SDL_Rect usable{};
            if (SDL_GetDisplayUsableBounds(ids[i], &usable)) {
                info.usable_bounds = rect_from_sdl(usable);
            }
            info.content_scale = SDL_GetDisplayContentScale(ids[i]);
            if (const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(ids[i])) {
                info.refresh_rate_hz = mode->refresh_rate;
            }
            switch (SDL_GetCurrentDisplayOrientation(ids[i])) {
                case SDL_ORIENTATION_LANDSCAPE: info.orientation = DisplayOrientation::Landscape; break;
                case SDL_ORIENTATION_LANDSCAPE_FLIPPED: info.orientation = DisplayOrientation::LandscapeFlipped; break;
                case SDL_ORIENTATION_PORTRAIT: info.orientation = DisplayOrientation::Portrait; break;
                case SDL_ORIENTATION_PORTRAIT_FLIPPED: info.orientation = DisplayOrientation::PortraitFlipped; break;
                default: info.orientation = DisplayOrientation::Unknown; break;
            }
            if (const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(ids[i])) {
                info.current_mode =DisplayMode{static_cast<u32>(mode->w), static_cast<u32>(mode->h), mode->refresh_rate, mode->pixel_density};
            }
            int mode_count = 0;
            if (SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(ids[i], &mode_count)) {
                for (int m = 0; m < mode_count; ++m) {
                    info.modes.push_back(DisplayMode{static_cast<u32>(modes[m]->w), static_cast<u32>(modes[m]->h), modes[m]->refresh_rate,
                                                     modes[m]->pixel_density});
                }
                SDL_free(modes);
            }
            info.hdr_enabled = SDL_GetBooleanProperty(SDL_GetDisplayProperties(ids[i]), SDL_PROP_DISPLAY_HDR_ENABLED_BOOLEAN, false);
            info.primary = ids[i] == primary;
            out.push_back(std::move(info));
        }
        SDL_free(ids);
        return out;
    }

    /// Returns the current or globally available required vulkan instance extensions value.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::OperationFailed`, `WindowErrorCode::OutOfMemory`.
    /// @note This function does not throw exceptions.
    expected<vector<const char *>, WindowError>
    SDL3Window::required_vulkan_instance_extensions() const noexcept {
        ZoneScopedN("SDL3Window::required_vulkan_instance_extensions");
        u32 count = 0;
        const char *const *extensions = SDL_Vulkan_GetInstanceExtensions(&count);
        if (!extensions) {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed,
                                        "SDL_Vulkan_GetInstanceExtensions failed."));
        }
        try {
            return vector<const char *>{extensions, extensions + count};
        } catch (...) {
            return unexpected(WindowError{WindowErrorCode::OutOfMemory,
                                          "Out of memory querying Vulkan WSI extensions."});
        }
    }

    /// Creates a vulkan surface from the supplied parameters.
    ///
    /// @param instance Instance used or affected by the operation.
    /// @param allocation_callbacks Callable invoked by the operation.
    /// @param surface_out Surface used or affected by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `WindowErrorCode::InvalidArgument`, `WindowErrorCode::CreationFailed`.
    /// @note This function does not throw exceptions.
    expected<void, WindowError> SDL3Window::create_vulkan_surface(
        void *instance,
        const void *allocation_callbacks,
        void *surface_out) const noexcept {
        ZoneScopedN("SDL3Window::create_vulkan_surface");
        auto lock = sdl_window_mutex().lock();
        if (!window_ || instance == nullptr || surface_out == nullptr) {
            return unexpected(WindowError{
                WindowErrorCode::InvalidArgument,
                "SDL3 Vulkan surface creation requires a live window, instance, and output pointer.",
            });
        }
        if (!SDL_Vulkan_CreateSurface(
                window_,
                static_cast<VkInstance>(instance),
                static_cast<const VkAllocationCallbacks *>(allocation_callbacks),
                static_cast<VkSurfaceKHR *>(surface_out))) {
            return unexpected(sdl_error(WindowErrorCode::CreationFailed,
                                        "SDL_Vulkan_CreateSurface failed."));
        }
        return {};
    }

    // ---------------------------------------------------------------------------------------------------------------
    // The union surface (WindowFeatures.hpp)
    // ---------------------------------------------------------------------------------------------------------------

    FeatureSupport SDL3Window::feature_support(WindowFeature feature) const noexcept {
        switch (feature) {
            case WindowFeature::AlwaysOnTop:
            case WindowFeature::AspectRatio:
            case WindowFeature::Focusable:
            case WindowFeature::ParentWindow:
            case WindowFeature::ModalWindow:
            case WindowFeature::KeyboardGrab:
            case WindowFeature::MouseConfineRect:
            case WindowFeature::WarpCursor:
            case WindowFeature::CustomCursor:
            case WindowFeature::FrameExtents:
            case WindowFeature::SafeArea:
            case WindowFeature::FullscreenTarget:
            case WindowFeature::TextInputOptions:
            case WindowFeature::ScreenKeyboard:
            case WindowFeature::ClipboardMimeTypes:
            case WindowFeature::TypedClipboard:
            case WindowFeature::HitTestRegions:
            case WindowFeature::SystemMenu:
            case WindowFeature::WindowIcon:
            case WindowFeature::RequestAttention:
            case WindowFeature::TaskbarProgress:
            case WindowFeature::SystemTheme:
            case WindowFeature::DisplayList:
            case WindowFeature::DisplayModes:
            case WindowFeature::DisplayEvents:
            case WindowFeature::WaitForEvents:
            case WindowFeature::FileDrop:
            case WindowFeature::TextDrop:
                return FeatureSupport::yes();
            case WindowFeature::TouchInput:
            case WindowFeature::PenInput:
            case WindowFeature::WindowShape:
            case WindowFeature::AnimatedCursor:
            case WindowFeature::KeyboardQuery:
            case WindowFeature::WarpCursorGlobal:
            case WindowFeature::MouseCapture:
            case WindowFeature::IccProfile:
                return FeatureSupport::yes();
            case WindowFeature::AutoMinimizeOnFocusLoss:
                return FeatureSupport::yes("an SDL hint shared by every window");
            case WindowFeature::LiveResizeCallback:
                return FeatureSupport::yes("Windows only: it is the one platform whose resize loop blocks polling");
            default:
                // Click-through is the shared native layer's.
                return Window::feature_support(feature);
        }
    }

    expected<void, WindowError> SDL3Window::set_always_on_top(bool enabled) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_always_on_top"); !live) [[unlikely]] {
            return live;
        }
        return sdl_bool_result(SDL_SetWindowAlwaysOnTop(window_, enabled), WindowErrorCode::Unsupported, "The window system cannot keep a window on top.");
    }

    expected<void, WindowError> SDL3Window::set_aspect_ratio(f32 min_ratio, f32 max_ratio) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_aspect_ratio"); !live) [[unlikely]] {
            return live;
        }
        if (min_ratio < 0.0f || max_ratio < 0.0f || (max_ratio != 0.0f && min_ratio > max_ratio)) {
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "Aspect ratios must satisfy 0 <= min <= max."});
        }
        return sdl_bool_result(SDL_SetWindowAspectRatio(window_, min_ratio, max_ratio), WindowErrorCode::Unsupported, "SDL3 set aspect ratio failed.");
    }

    expected<void, WindowError> SDL3Window::set_focusable(bool enabled) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_focusable"); !live) [[unlikely]] {
            return live;
        }
        return sdl_bool_result(SDL_SetWindowFocusable(window_, enabled), WindowErrorCode::Unsupported, "The window system cannot make a window unfocusable.");
    }

    expected<void, WindowError> SDL3Window::set_auto_minimize_on_focus_loss(bool enabled) noexcept {
        return sdl_bool_result(SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, enabled ? "1" : "0"), WindowErrorCode::OperationFailed,
                               "SDL3 could not set the minimize-on-focus-loss hint.");
    }

    expected<void, WindowError> SDL3Window::set_parent(Window *parent, bool modal) noexcept {
        // The parent's handle is read before this window's lock is taken: SDL3 windows share one lock.
        SDL_Window *parent_window = nullptr;
        if (parent != nullptr) {
            if (parent->backend_kind() != WindowBackendKind::SDL3) {
                return Window::set_parent(parent, modal); // another provider's window: the native handles still relate them
            }
            const auto handle = parent->native_backend_handle();
            if (!handle) {
                return unexpected(handle.error());
            }
            parent_window = static_cast<SDL_Window *>(*handle);
        }
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_parent"); !live) [[unlikely]] {
            return live;
        }
        if (parent_window == nullptr) {
            (void)SDL_SetWindowModal(window_, false);
        }
        if (auto parented = sdl_bool_result(SDL_SetWindowParent(window_, parent_window), WindowErrorCode::Unsupported,
                                            "The window system cannot parent this window.");
            !parented) {
            return parented;
        }
        if (parent_window != nullptr) {
            return sdl_bool_result(SDL_SetWindowModal(window_, modal), WindowErrorCode::Unsupported, "The window system cannot make this window modal.");
        }
        return {};
    }

    expected<void, WindowError> SDL3Window::set_keyboard_grab(bool enabled) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_keyboard_grab"); !live) [[unlikely]] {
            return live;
        }
        return sdl_bool_result(SDL_SetWindowKeyboardGrab(window_, enabled), WindowErrorCode::Unsupported, "The window system cannot grab the keyboard.");
    }

    expected<void, WindowError> SDL3Window::set_mouse_confine_rect(std::optional<WindowRect> rect) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_mouse_confine_rect"); !live) [[unlikely]] {
            return live;
        }
        if (!rect.has_value()) {
            return sdl_bool_result(SDL_SetWindowMouseRect(window_, nullptr), WindowErrorCode::Unsupported, "SDL3 could not clear the mouse rectangle.");
        }
        const SDL_Rect sdl_rect{rect->x, rect->y, rect->width, rect->height};
        return sdl_bool_result(SDL_SetWindowMouseRect(window_, &sdl_rect), WindowErrorCode::Unsupported, "The window system cannot confine the cursor to a rectangle.");
    }

    expected<void, WindowError> SDL3Window::set_cursor_position(WindowPosition position) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_cursor_position"); !live) [[unlikely]] {
            return live;
        }
        SDL_WarpMouseInWindow(window_, static_cast<float>(position.x), static_cast<float>(position.y));
        return {};
    }

    expected<void, WindowError> SDL3Window::set_custom_cursor(const CursorImage &image) noexcept {
        if (image.width == 0 || image.height == 0 || image.rgba.size() < static_cast<usize>(image.width) * image.height * 4) {
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "A cursor image needs width * height * 4 bytes of RGBA8."});
        }
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_custom_cursor"); !live) [[unlikely]] {
            return live;
        }
        SDL_Surface *surface = SDL_CreateSurfaceFrom(static_cast<int>(image.width), static_cast<int>(image.height), SDL_PIXELFORMAT_RGBA32,
                                                     const_cast<std::byte *>(image.rgba.data()), static_cast<int>(image.width * 4));
        if (surface == nullptr) {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL3 could not wrap the cursor pixels."));
        }
        SDL_Cursor *cursor = SDL_CreateColorCursor(surface, image.hot_x, image.hot_y); // SDL copies the pixels
        SDL_DestroySurface(surface);
        if (cursor == nullptr) {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL3 could not create the cursor."));
        }
        if (!SDL_SetCursor(cursor)) {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 set cursor failed.");
            SDL_DestroyCursor(cursor);
            return unexpected(error);
        }
        if (current_cursor_ != nullptr) {
            SDL_DestroyCursor(current_cursor_);
        }
        current_cursor_ = cursor;
        current_cursor_icon_.reset(); // the next set_cursor_icon must really change the cursor
        custom_cursor_active_ = true;
        return {};
    }

    expected<void, WindowError> SDL3Window::clear_custom_cursor() noexcept {
        {
            auto lock = sdl_window_mutex().lock();
            if (!custom_cursor_active_) {
                return {};
            }
            current_cursor_icon_.reset();
            custom_cursor_active_ = false;
        }
        return set_cursor_icon(CursorIcon::Default);
    }

    expected<FrameExtents, WindowError> SDL3Window::frame_extents() const noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "frame_extents"); !live) [[unlikely]] {
            return unexpected(live.error());
        }
        int top = 0;
        int left = 0;
        int bottom = 0;
        int right = 0;
        if (!SDL_GetWindowBordersSize(window_, &top, &left, &bottom, &right)) {
            return unexpected(sdl_error(WindowErrorCode::Unsupported, "The window system cannot report the decoration size."));
        }
        return FrameExtents{left, top, right, bottom};
    }

    expected<WindowRect, WindowError> SDL3Window::safe_area() const noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "safe_area"); !live) [[unlikely]] {
            return unexpected(live.error());
        }
        SDL_Rect rect{};
        if (!SDL_GetWindowSafeArea(window_, &rect)) {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL3 could not read the safe area."));
        }
        return rect_from_sdl(rect);
    }

    expected<void, WindowError> SDL3Window::start_text_input_with(const TextInputOptions &options) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "start_text_input_with"); !live) [[unlikely]] {
            return live;
        }
        const SDL_PropertiesID properties = SDL_CreateProperties();
        if (properties == 0) {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL3 could not create text input properties."));
        }
        // The engine's enumerations are in SDL's order.
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTINPUT_TYPE_NUMBER, static_cast<Sint64>(options.type));
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTINPUT_CAPITALIZATION_NUMBER, static_cast<Sint64>(options.capitalization));
        SDL_SetBooleanProperty(properties, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, options.autocorrect);
        SDL_SetBooleanProperty(properties, SDL_PROP_TEXTINPUT_MULTILINE_BOOLEAN, options.multiline);
        const bool started = SDL_StartTextInputWithProperties(window_, properties);
        SDL_DestroyProperties(properties);
        return sdl_bool_result(started, WindowErrorCode::OperationFailed, "SDL_StartTextInputWithProperties failed.");
    }

    bool SDL3Window::has_screen_keyboard() const noexcept { return SDL_HasScreenKeyboardSupport(); }

    bool SDL3Window::screen_keyboard_shown() const noexcept {
        auto lock = sdl_window_mutex().lock();
        return window_ != nullptr && SDL_ScreenKeyboardShown(window_);
    }

    std::vector<std::string> SDL3Window::clipboard_mime_types() const noexcept {
        std::vector<std::string> out;
        std::size_t count = 0;
        char **types = SDL_GetClipboardMimeTypes(&count);
        if (types == nullptr) {
            return out;
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (types[i] != nullptr) {
                out.emplace_back(types[i]);
            }
        }
        SDL_free(types);
        return out;
    }

    expected<void, WindowError> SDL3Window::set_shape(const WindowShapeMask &mask) noexcept {
        bool transparent = false;
        {
            auto lock = sdl_window_mutex().lock();
            if (auto live = require_live_window(window_, "set_shape"); !live) [[unlikely]] {
                return live;
            }
            transparent = (SDL_GetWindowFlags(window_) & SDL_WINDOW_TRANSPARENT) != 0;
        }
        if (!transparent) {
            // SDL shapes only windows created transparent (it uses the alpha channel); any other window gets the
            // platform's own hard-edged outline, which the shared native layer provides.
            return Window::set_shape(mask);
        }
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_shape"); !live) [[unlikely]] {
            return live;
        }
        if (mask.coverage.empty()) {
            return sdl_bool_result(SDL_SetWindowShape(window_, nullptr), WindowErrorCode::Unsupported, "SDL3 could not clear the window shape.");
        }
        if (mask.width == 0 || mask.height == 0 || mask.coverage.size() < static_cast<usize>(mask.width) * mask.height) {
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "A shape mask needs width * height coverage bytes."});
        }
        // SDL takes a surface the size of the window, with the alpha channel as the outline.
        int width = 0;
        int height = 0;
        SDL_GetWindowSizeInPixels(window_, &width, &height);
        if (width <= 0 || height <= 0) {
            return unexpected(WindowError{WindowErrorCode::OperationFailed, "The window has no size to shape."});
        }
        SDL_Surface *surface = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
        if (surface == nullptr) {
            return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL3 could not create the shape surface."));
        }
        auto *pixels = static_cast<std::uint8_t *>(surface->pixels);
        for (int y = 0; y < height; ++y) {
            const usize source_row = static_cast<usize>(static_cast<u64>(y) * mask.height / static_cast<u64>(height));
            for (int x = 0; x < width; ++x) {
                const usize source_column = static_cast<usize>(static_cast<u64>(x) * mask.width / static_cast<u64>(width));
                const auto coverage = std::to_integer<std::uint8_t>(mask.coverage[source_row * mask.width + source_column]);
                std::uint8_t *pixel = pixels + static_cast<usize>(y) * surface->pitch + static_cast<usize>(x) * 4;
                pixel[0] = pixel[1] = pixel[2] = 0xFF;
                pixel[3] = coverage;
            }
        }
        const bool ok = SDL_SetWindowShape(window_, surface);
        SDL_DestroySurface(surface);
        return sdl_bool_result(ok, WindowErrorCode::Unsupported, "The window system cannot shape a window.");
    }

    expected<void, WindowError> SDL3Window::set_animated_cursor(std::span<const CursorFrame> frames) noexcept {
        if (frames.empty()) {
            return unexpected(WindowError{WindowErrorCode::InvalidArgument, "An animated cursor needs at least one frame."});
        }
        const CursorImage &first = frames.front().image;
        std::vector<SDL_Surface *> surfaces;
        std::vector<SDL_CursorFrameInfo> infos;
        const auto release = [&] {
            for (SDL_Surface *surface : surfaces) {
                SDL_DestroySurface(surface);
            }
        };
        for (const CursorFrame &frame : frames) {
            const CursorImage &image = frame.image;
            if (image.width != first.width || image.height != first.height ||
                image.rgba.size() < static_cast<usize>(image.width) * image.height * 4 || image.width == 0 || image.height == 0) {
                release();
                return unexpected(WindowError{WindowErrorCode::InvalidArgument, "Every cursor frame needs the same size and width * height * 4 bytes of RGBA8."});
            }
            SDL_Surface *surface = SDL_CreateSurfaceFrom(static_cast<int>(image.width), static_cast<int>(image.height), SDL_PIXELFORMAT_RGBA32,
                                                         const_cast<std::byte *>(image.rgba.data()), static_cast<int>(image.width * 4));
            if (surface == nullptr) {
                release();
                return unexpected(sdl_error(WindowErrorCode::OperationFailed, "SDL3 could not wrap the cursor pixels."));
            }
            surfaces.push_back(surface);
            infos.push_back(SDL_CursorFrameInfo{surface, frame.duration_ms});
        }
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_animated_cursor"); !live) [[unlikely]] {
            release();
            return live;
        }
        SDL_Cursor *cursor = SDL_CreateAnimatedCursor(infos.data(), static_cast<int>(infos.size()), first.hot_x, first.hot_y);
        release();
        if (cursor == nullptr) {
            return unexpected(sdl_error(WindowErrorCode::Unsupported, "SDL3 could not create the animated cursor."));
        }
        if (!SDL_SetCursor(cursor)) {
            const WindowError error = sdl_error(WindowErrorCode::OperationFailed, "SDL3 set cursor failed.");
            SDL_DestroyCursor(cursor);
            return unexpected(error);
        }
        if (current_cursor_ != nullptr) {
            SDL_DestroyCursor(current_cursor_);
        }
        current_cursor_ = cursor;
        current_cursor_icon_.reset();
        custom_cursor_active_ = true;
        return {};
    }

    expected<void, WindowError> SDL3Window::set_global_cursor_position(WindowPosition position) noexcept {
        return sdl_bool_result(SDL_WarpMouseGlobal(static_cast<float>(position.x), static_cast<float>(position.y)), WindowErrorCode::Unsupported,
                               "The window system cannot move the cursor on the desktop.");
    }

    expected<void, WindowError> SDL3Window::set_mouse_capture(bool enabled) noexcept {
        return sdl_bool_result(SDL_CaptureMouse(enabled), WindowErrorCode::Unsupported, "The window system cannot capture the mouse.");
    }

    namespace {
        /// The scancode whose key is `key` on the current layout, or `SDL_SCANCODE_UNKNOWN`. The engine's key enumeration
        /// is keyed by layout key, so this walks the scancodes through the same mapping the event path uses.
        [[nodiscard]] SDL_Scancode scancode_for(KeyboardKey key) noexcept {
            for (int scancode = SDL_SCANCODE_A; scancode < SDL_SCANCODE_COUNT; ++scancode) {
                const SDL_Keycode keycode = SDL_GetKeyFromScancode(static_cast<SDL_Scancode>(scancode), SDL_KMOD_NONE, false);
                if (keycode != SDLK_UNKNOWN && keyboard_key(keycode) == key) {
                    return static_cast<SDL_Scancode>(scancode);
                }
            }
            return SDL_SCANCODE_UNKNOWN;
        }
    } // namespace

    std::string SDL3Window::key_name(KeyboardKey key) const noexcept {
        const SDL_Scancode scancode = scancode_for(key);
        if (scancode == SDL_SCANCODE_UNKNOWN) {
            return {};
        }
        const char *name = SDL_GetKeyName(SDL_GetKeyFromScancode(scancode, SDL_KMOD_NONE, false));
        return name != nullptr ? name : "";
    }

    bool SDL3Window::key_down(KeyboardKey key) const noexcept {
        const SDL_Scancode scancode = scancode_for(key);
        if (scancode == SDL_SCANCODE_UNKNOWN) {
            return false;
        }
        int count = 0;
        const bool *state = SDL_GetKeyboardState(&count);
        return state != nullptr && static_cast<int>(scancode) < count && state[scancode];
    }

    expected<std::vector<std::byte>, WindowError> SDL3Window::icc_profile() const noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "icc_profile"); !live) [[unlikely]] {
            return unexpected(live.error());
        }
        std::size_t size = 0;
        void *profile = SDL_GetWindowICCProfile(window_, &size);
        if (profile == nullptr) {
            return unexpected(sdl_error(WindowErrorCode::Unsupported, "The display has no ICC profile."));
        }
        std::vector<std::byte> bytes(static_cast<const std::byte *>(profile), static_cast<const std::byte *>(profile) + size);
        SDL_free(profile);
        return bytes;
    }

    std::optional<u32> SDL3Window::current_display_id() const noexcept {
        auto lock = sdl_window_mutex().lock();
        if (window_ == nullptr) {
            return std::nullopt;
        }
        const SDL_DisplayID display = SDL_GetDisplayForWindow(window_);
        return display != 0 ? std::optional<u32>{display} : std::nullopt;
    }

    expected<void, WindowError> SDL3Window::set_fullscreen_target(FullscreenTarget target) noexcept {
        auto lock = sdl_window_mutex().lock();
        if (auto live = require_live_window(window_, "set_fullscreen_target"); !live) [[unlikely]] {
            return live;
        }
        fullscreen_target_ = target;
        if (fullscreen_mode_ == WindowMode::Windowed) {
            return {};
        }
        return sdl_bool_result(apply_sdl_fullscreen(window_, fullscreen_mode_, fullscreen_target_), WindowErrorCode::OperationFailed,
                               "SDL3 could not move the fullscreen window to the new target.");
    }

} // namespace SFT::WindowManager::SDL3
