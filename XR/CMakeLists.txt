# Sturdy.XR — virtual reality support (plans/vr-support.md). Everything here sits above the graphics API: stereo view maths, a function-pointer table over
# the OpenXR loader (opened at run time, never linked), and the instance / session / swapchain / frame-loop state machine. A graphics backend adds
# its own swapchain image type and session binding through `GraphicsBackend`, so this package knows nothing about Vulkan, D3D12 or Metal.
# Only the Khronos OpenXR headers are a build input; a machine without the loader simply reports VR as unavailable.
sturdy_add_package(XR
    PUBLIC_DEPS
        Sturdy::Foundation
        Sturdy::GLM
        Sturdy::OpenXrHeaders
        Sturdy::Gaze
)

# openxr_platform.h declares the time-conversion extension's signatures only when these are defined; they are definitions of the target (not #defines in a
# header) because the module-mode build hoists includes. Time.cpp is the only file that includes that header.
if(WIN32 OR STURDY_OS STREQUAL "Windows")
    target_compile_definitions(XR PRIVATE XR_USE_PLATFORM_WIN32)
else()
    target_compile_definitions(XR PRIVATE XR_USE_TIMESPEC)
endif()

sturdy_add_tests(XR TIMEOUT 30)
