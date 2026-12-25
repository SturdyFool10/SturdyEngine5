#pragma once

// Plain-data types for launching the engine and driving frames. bindgen-safe: <cstddef>/<cstdint>
// and other Types/ headers only (see plans/cxx-api.md).

#include <cstddef>
#include <cstdint>

namespace SFT::CxxApi {

    /// Mirrors `WindowManager::WindowMode`.
    enum class WindowMode : std::uint32_t {
        Windowed = 0,
        BorderlessFullscreen = 1,
        ExclusiveFullscreen = 2,
    };

    /// Mirrors `Core::VSyncMode`.
    enum class VSync : std::uint32_t {
        Off = 0,
        On = 1,
        Adaptive = 2,
    };

    /// Mirrors `Core::VariableRefreshMode`.
    enum class VariableRefresh : std::uint32_t {
        Disabled = 0,
        Automatic = 1,
        Preferred = 2,
    };

    /// Mirrors `Core::LatencyMode`.
    enum class LatencyMode : std::uint32_t {
        Normal = 0,
        Low = 1,
        Ultra = 2,
    };

    /// Mirrors `Core::PresentationPreference`.
    enum class PresentationPreference : std::uint32_t {
        Automatic = 0,
        LowestLatency = 1,
        Smoothest = 2,
        PowerEfficient = 3,
    };

    /// Mirrors `Core::HdrColorSpaceMode`.
    enum class HdrColorSpace : std::uint32_t {
        Hdr10St2084 = 0,
        ScrgbLinear = 1,
        Hdr10Hlg = 2,
        DolbyVision = 3,
    };

    /// Mirrors `Core::FrameRateLimitMode`.
    enum class FrameRateLimit : std::uint32_t {
        Unlimited = 0,
        Custom = 1,
        MatchDisplayRefresh = 2,
    };

    /// Mirrors `RHI::BackendType`.
    enum class GraphicsBackend : std::uint32_t {
        Vulkan = 0,
        D3D12 = 1,
        Metal = 2,
        WebGpu = 3,
    };

    /// Every field of `Core::PresentationSettings`.
    /// Members are grouped by alignment (doubles, then 4-byte values, then flags) so the struct carries no interior padding.
    struct PresentationOptions {
        double frame_rate_limit_fps = 0.0;
        double variable_refresh_margin_fps = 3.0;
        /// 0 disables the unfocused cap.
        double unfocused_frame_rate_limit_fps = 0.0;
        VSync vsync = VSync::On;
        VariableRefresh variable_refresh = VariableRefresh::Disabled;
        LatencyMode latency = LatencyMode::Normal;
        PresentationPreference preference = PresentationPreference::Automatic;
        HdrColorSpace hdr_color_space = HdrColorSpace::Hdr10St2084;
        /// 0 lets the engine choose.
        std::uint32_t swapchain_image_count = 0;
        FrameRateLimit frame_rate_limit = FrameRateLimit::Unlimited;
        bool hdr_enabled = false;
        bool transparent_composition = false;
        bool allow_present_from_compute = false;
        bool snap_frame_rate_limit_to_refresh = true;
    };

    /// The numeric part of a runtime configuration. Strings (window title, app name, shader
    /// directory, device id) and RHI feature names are set on `RuntimeConfig` directly.
    struct RuntimeOptions {
        /// Seconds between window-title refreshes (FPS readout); <= 0 disables.
        double title_update_interval_seconds = 0.0;
        PresentationOptions presentation{};
        /// Primary window client-area size in physical pixels.
        std::uint32_t width = 1280;
        std::uint32_t height = 720;
        WindowMode window_mode = WindowMode::Windowed;
        std::int32_t window_x = 0;
        std::int32_t window_y = 0;
        GraphicsBackend graphics_backend = GraphicsBackend::Vulkan;
        /// 0 keeps the engine default.
        std::uint32_t desired_frames_in_flight = 0;
        bool resizable = true;
        bool decorated = true;
        bool high_dpi = true;
        bool window_transparent = false;
        bool window_visible = true;
        bool has_window_position = false;
        bool runtime_window_management = false;
        bool raytracing = false;
        bool prefer_async_compute = false;
        /// Enables the native-access RHI extension (raw Vulkan/D3D12 handles).
        bool enable_native_access = false;
        bool enable_shader_disk_cache = true;
    };

    /// Per-frame input handed to `GameLogicCallbacks::request_render_frame`.
    struct FrameInfo {
        double delta_seconds = 0.0;
        std::uint64_t frame_index = 0;
        std::uint32_t framebuffer_width = 0;
        std::uint32_t framebuffer_height = 0;
        bool live_resize = false;
        std::uint64_t window_id = 0;
    };

    /// Scene-wide lighting for one frame (`Engine::SceneLighting`).
    struct SceneLightingDesc {
        float ambient_radiance[3] = {0.02f, 0.02f, 0.02f};
        float exposure = 1.0f;
    };

    /// Numeric identity of the active GPU. The strings (name, vendor, driver, API version, device
    /// type) are read with `engine_gpu_string`.
    struct GpuDescription {
        std::uint32_t vendor_id = 0;
        std::uint32_t device_id = 0;
    };

    /// Selects one of the GPU's descriptive strings.
    enum class GpuString : std::uint32_t {
        Name = 0,
        Vendor = 1,
        DriverVersion = 2,
        ApiVersion = 3,
        DeviceType = 4,
    };

    /// `Core::RendererCapabilities`.
    struct RendererCapabilities {
        bool multithreaded_command_recording = false;
        bool async_compute = false;
        bool raytracing = false;
        bool mesh_shaders = false;
        bool bindless = false;
        bool timeline_semaphores = false;
        std::uint32_t max_frames_in_flight = 2;
    };

    /// How the CPU can reach the GPU's memory (`RHI::HostVisibleDeviceMemoryKind`).
    enum class HostVisibleMemoryKind : std::uint8_t { None, SmallAperture, ResizableBar, Unified };

    /// `RHI::HostVisibleDeviceMemory`: whether Resizable BAR (or unified memory) is in use on the active GPU.
    struct HostVisibleMemory {
        HostVisibleMemoryKind kind = HostVisibleMemoryKind::None;
        /// Size of the CPU-mappable fast memory; zero when the backend cannot say.
        std::uint64_t bytes = 0;
        /// The engine uses it: device-local buffers are written directly and per-frame GPU-read data lives in fast memory.
        bool usable = false;

        /// Resizable BAR (or the D3D12 GPU upload heap) is enabled on a discrete GPU.
        [[nodiscard]] bool resizable_bar() const noexcept { return kind == HostVisibleMemoryKind::ResizableBar; }
    };

} // namespace SFT::CxxApi
