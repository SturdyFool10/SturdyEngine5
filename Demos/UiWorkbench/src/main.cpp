#include <Foundation/Foundation.hpp>

#include <Runtime/Runtime.hpp>
#include <UiWorkbenchGameLogic/UiWorkbenchGameLogic.hpp>

#include <CrashHandler.hpp>

using SFT::Foundation::CliArgs;

namespace {

    /// Returns the current or globally available UI workbench config value.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] SFT::Runtime::RuntimeConfig ui_workbench_config() {
        SFT::Runtime::RuntimeConfig config{};
        config.application.primary_window.title = "Sturdy Engine 5 UI Workbench";
        config.application.primary_window.extent = {1440, 900};


        config.application.primary_window.transparent = true;
        config.application.primary_window.graphics_api =
            SFT::WindowManager::WindowGraphicsApi::Vulkan;
        config.application.enable_runtime_window_management = true;
        config.application.engine.app_name = "Sturdy Engine 5 UI Workbench";
        config.application.engine.shaders_directory = "Shaders";
        config.application.engine.features.presentation.hdr_enabled = false;


        config.application.engine.features.presentation.hdr_color_space =
            SFT::Core::HdrColorSpaceMode::ScrgbLinear;
        config.application.engine.features.presentation.vsync = SFT::Core::VSyncMode::Off;
        config.application.engine.features.presentation.latency = SFT::Core::LatencyMode::Ultra;
        config.application.primary_window_title_update_interval_seconds = 0.25;
        config.primary_window_title = UString{"SturdyEngine 5 UI Workbench"};

        // Development override. The workbench's GPU picker can switch backends at runtime, but a
        // problem in a backend's startup path has to be reproduced with the choice already made
        // before the first frame, and clicking through the picker every launch does not scale while
        // bringing one up. Unset in normal use, in which case the default above stands.
        if (const char *requested = std::getenv("STURDY_GRAPHICS_BACKEND"); requested != nullptr) {
            const std::string_view name{requested};
            if (name == "webgpu") {
                config.application.engine.graphics_backend = SFT::RHI::BackendType::WebGpu;
            } else if (name == "vulkan") {
                config.application.engine.graphics_backend = SFT::RHI::BackendType::Vulkan;
            } else if (name == "d3d12") {
                config.application.engine.graphics_backend = SFT::RHI::BackendType::D3D12;
            } else if (name == "metal") {
                config.application.engine.graphics_backend = SFT::RHI::BackendType::Metal;
            } else {
                SFT::Foundation::log_warn(
                    "STURDY_GRAPHICS_BACKEND='{}' names no known backend; expected one of "
                    "vulkan, webgpu, d3d12, metal. Using the default instead.",
                    name);
            }
        }

        // Benchmark override: STURDY_LATENCY = normal | low | ultra (the workbench defaults to ultra).
        if (const char *latency = std::getenv("STURDY_LATENCY"); latency != nullptr) {
            const std::string_view name{latency};
            if (name == "normal") {
                config.application.engine.features.presentation.latency = SFT::Core::LatencyMode::Normal;
            } else if (name == "low") {
                config.application.engine.features.presentation.latency = SFT::Core::LatencyMode::Low;
            } else if (name == "ultra") {
                config.application.engine.features.presentation.latency = SFT::Core::LatencyMode::Ultra;
            }
        }

        // Benchmark/test override: STURDY_TRANSPARENT=1 starts with the transparent (premultiplied-alpha) swapchain, where the UI's
        // backgrounds are translucent (UiWorkbench's background opacity) instead of opaque.
        if (const char *transparent = std::getenv("STURDY_TRANSPARENT"); transparent != nullptr && std::string_view{transparent} == "1") {
            config.application.engine.features.presentation.transparent_composition = true;
        }

        // Benchmark override: start on a particular kind of GPU, e.g. the integrated one to stand in for a cheaper machine.
        // STURDY_GPU = integrated | discrete | lowpower | highperformance. The API still comes from STURDY_GRAPHICS_BACKEND.
        if (const char *requested = std::getenv("STURDY_GPU"); requested != nullptr) {
            const std::string_view name{requested};
            SFT::Engine::DeviceRequest request{};
            request.backend = config.application.engine.graphics_backend;
            if (name == "integrated") {
                request.preference = SFT::Engine::DevicePreference::IntegratedOnly;
            } else if (name == "discrete") {
                request.preference = SFT::Engine::DevicePreference::DiscreteOnly;
            } else if (name == "lowpower") {
                request.preference = SFT::Engine::DevicePreference::LowPower;
            } else if (name == "highperformance") {
                request.preference = SFT::Engine::DevicePreference::HighPerformance;
            } else {
                SFT::Foundation::log_warn("STURDY_GPU='{}' is not one of integrated, discrete, lowpower, highperformance; ignored.", name);
            }
            config.application.engine.device_request = request;
        }
        return config;
    }

#ifndef SFT_CUSTOM_MAIN
    /// Runs the Sturdy application entry point using the supplied command-line arguments.
    ///
    /// @param args `args` value used by the operation.
    ///
    /// @return Returns the process/application exit status; zero conventionally indicates successful completion.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    i32 sturdy_run(const CliArgs &args) {
        SFT::UiWorkbench::install_crash_handler();
        SFT::Foundation::init_file_logging("Logs/UiWorkbench.log");
        return SFT::Runtime::run(
            args,
            ui_workbench_config(),
            &SFT::UiWorkbench::create_ui_workbench_game_logic);
    }
#else
    /// Runs the Sturdy application entry point using the supplied command-line arguments.
    ///
    /// @param args `args` value used by the operation.
    ///
    /// @return Returns the process/application exit status; zero conventionally indicates successful completion.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    i32 sturdy_run(const CliArgs &args);
#endif

} // namespace

#if defined(STURDY_PLATFORM_WINDOWS) && (defined(STURDY_DIST) || defined(SFT_USE_WINMAIN))

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/// Runs the executable entry point and returns its process exit status.
///
/// @return Returns the process/application exit status; zero conventionally indicates successful completion.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
i32 WINAPI WinMain(HINSTANCE             , HINSTANCE                  , LPSTR             , int             ) {
    return sturdy_run(SFT::Foundation::args_from_windows_command_line());
}

#else

/// Runs the executable entry point and returns its process exit status.
///
/// @param argc `argc` value used by the operation.
/// @param argv `argv` value used by the operation.
///
/// @return Returns the process/application exit status; zero conventionally indicates successful completion.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
i32 main(int argc, char **argv) {
    return sturdy_run(SFT::Foundation::args_from_argv(argc, argv));
}

#endif
