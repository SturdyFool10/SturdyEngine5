# Sturdy.Core — concrete graphics implementation layer. RHI defines the neutral contract; Core owns
# API backends (Vulkan/WebGPU/D3D12), shader integration, backend discovery, and graphics-adjacent
# OS/display presentation services.
set(_sturdy_core_excluded_source_dirs)
set(_sturdy_core_graphics_deps Sturdy::VMA Sturdy::Volk Sturdy::Vulkan)
set(_sturdy_core_graphics_defines VK_NO_PROTOTYPES)
if(STURDY_OS STREQUAL "Web")
    list(APPEND _sturdy_core_excluded_source_dirs Vulkan D3D12)
    set(_sturdy_core_graphics_deps Sturdy::WebGPU)
    set(_sturdy_core_graphics_defines)
elseif(NOT STURDY_OS STREQUAL "Windows")
    list(APPEND _sturdy_core_excluded_source_dirs D3D12)
endif()

# The WebGPU RHI backend compiles on native only when Dawn was fetched to provide it; on Web the
# same sources compile against the browser's WebGPU through the Emscripten port, which is always
# present. Excluded rather than #if-d out inside each file so a build without Dawn does not pay
# for parsing thousands of lines that would compile to nothing.
if(STURDY_ENABLE_WEBGPU AND NOT STURDY_OS STREQUAL "Web")
    list(APPEND _sturdy_core_graphics_deps Sturdy::WebGPU)
elseif(NOT STURDY_OS STREQUAL "Web")
    list(APPEND _sturdy_core_excluded_source_dirs WebGPU)
endif()

# The Metal RHI backend is Objective-C++ and exists only on Apple platforms. Best effort: it has been written without access to a Mac, so it
# has never been compiled or run (see plans/metal-backend.md). STURDY_ENABLE_METAL turns it off should it fail to build on a given SDK.
if(APPLE AND STURDY_OS STREQUAL "MacOS" AND STURDY_ENABLE_METAL)
    list(APPEND _sturdy_core_graphics_platform_definitions_extra STURDY_ENABLE_METAL=1)
else()
    list(APPEND _sturdy_core_excluded_source_dirs Metal)
endif()

if(NOT STURDY_OS STREQUAL "Windows")
    list(APPEND _sturdy_core_excluded_source_dirs DirectStorage Win32)
endif()
if(NOT STURDY_OS STREQUAL "MacOS")
    list(APPEND _sturdy_core_excluded_source_dirs Dispatch)
endif()
if(NOT STURDY_OS STREQUAL "Linux")
    list(APPEND _sturdy_core_excluded_source_dirs IoUring)
endif()

# Select one GraphicsPlatform OS subtree, then one architecture folder within it.
set(_sturdy_core_graphics_platform_definitions)
# Gates the WebGPU backend's registration in BackendInventory.cpp. Public because Core's headers do
# not expose it, but the definition has to match the sources that were actually compiled in.
if(STURDY_ENABLE_WEBGPU)
    list(APPEND _sturdy_core_graphics_platform_definitions STURDY_ENABLE_WEBGPU=1)
endif()
sturdy_inactive_os_dirs(_sturdy_core_inactive_os_dirs
    DIRS
        GraphicsPlatform/Linux
        GraphicsPlatform/MacOS
        GraphicsPlatform/Windows
        GraphicsPlatform/FreeBSD
        GraphicsPlatform/Web)
string(TOUPPER "${STURDY_OS}" _sturdy_core_os_define)
list(APPEND _sturdy_core_graphics_platform_definitions "STURDY_GRAPHICS_PLATFORM_${_sturdy_core_os_define}=1")
# Makes openxr_platform.h declare its Vulkan types (Vulkan/Xr/VulkanXr.hpp). A definition rather than a #define in the header: the module-mode build hoists includes.
list(APPEND _sturdy_core_graphics_platform_definitions XR_USE_GRAPHICS_API_VULKAN)
# The same for the other graphics bindings that exist on a platform (D3D12 on Windows, Metal on Apple); each is only used by files in its own directory, which are
# excluded where the API does not exist.
if(STURDY_OS STREQUAL "Windows")
    list(APPEND _sturdy_core_graphics_platform_definitions XR_USE_GRAPHICS_API_D3D12)
elseif(STURDY_OS STREQUAL "MacOS")
    list(APPEND _sturdy_core_graphics_platform_definitions XR_USE_GRAPHICS_API_METAL)
endif()

sturdy_inactive_dirs(_sturdy_core_inactive_arch_dirs KEY "${STURDY_ARCH}" DIRS x86-64 Arm64 RISCV)
if(STURDY_ARCH STREQUAL "x86-64")
    set(_sturdy_core_arch_define X86_64)
elseif(STURDY_ARCH STREQUAL "Arm64")
    set(_sturdy_core_arch_define ARM64)
else()
    set(_sturdy_core_arch_define RISCV64)
endif()
list(APPEND _sturdy_core_graphics_platform_definitions "STURDY_GRAPHICS_PLATFORM_ARCH_${_sturdy_core_arch_define}=1")
list(APPEND _sturdy_core_graphics_platform_definitions ${_sturdy_core_graphics_platform_definitions_extra})
list(APPEND _sturdy_core_excluded_source_dirs
    ${_sturdy_core_inactive_os_dirs}
    ${_sturdy_core_inactive_arch_dirs})

set(_sturdy_core_streaming_io_deps)
set(_sturdy_core_windows_public_deps)
set(_sturdy_core_windows_private_deps)
if(STURDY_OS STREQUAL "Windows")
    list(APPEND _sturdy_core_streaming_io_deps Sturdy::DirectStorage)
    # DirectX headers appear in the explicit Core/D3D12/RHI escape-hatch headers.
    list(APPEND _sturdy_core_windows_public_deps Sturdy::DirectX)
    list(APPEND _sturdy_core_windows_private_deps Sturdy::D3D12MA dcomp)
endif()

# The archive guard wraps static-library archive steps; sturdy_add_package rejects it for a shared build, so a shared configuration
# (STURDY_BUILD_SHARED_LIBS=ON) would never configure with the default timeout. 0 disables it.
set(_sturdy_core_archive_timeout ${STURDY_STATIC_ARCHIVE_TIMEOUT_SECONDS})
if(STURDY_BUILD_SHARED_LIBS)
    set(_sturdy_core_archive_timeout 0)
endif()

sturdy_add_package(Core
    ENGINE_OPTIMIZED
    ARCHIVE_TIMEOUT_SECONDS ${_sturdy_core_archive_timeout}

    SOURCES
        "${STURDY_LICENSES_EMBED_CPP}"
        "${STURDY_SHADERS_EMBED_CPP}"
        "${STURDY_DXC_EMBED_CPP}"
        "${STURDY_AGILITY_EMBED_CPP}"

    EXCLUDE_SOURCE_DIRS
        ${_sturdy_core_excluded_source_dirs}

    PUBLIC_DEPS
        Sturdy::Foundation
        Sturdy::Async
        Sturdy::RHI
        Sturdy::WindowManager
        Sturdy::GLM
        Sturdy::SDL3
        Sturdy::Slang
        Sturdy::XR
        ${_sturdy_core_graphics_deps}
        ${_sturdy_core_windows_public_deps}

    PRIVATE_DEPS
        Sturdy::Tracy
        Sturdy::gdeflate
        ${_sturdy_core_streaming_io_deps}
        ${_sturdy_core_windows_private_deps}

    PRIVATE_DEFINES
        ${_sturdy_core_graphics_defines}

    PUBLIC_DEFINES
        ${_sturdy_core_graphics_platform_definitions}
)

if(WIN32 AND STURDY_OS STREQUAL "Windows")
    # GraphicsPlatform's composition-present path uses DXGI + DirectComposition + D3D11 + DWM.
    target_link_libraries(Core PRIVATE dxgi dcomp d3d11 dwmapi)
endif()

if(APPLE AND STURDY_OS STREQUAL "MacOS" AND STURDY_ENABLE_METAL)
    # Apple's Foundation framework is linked by path: a bare "-framework Foundation" is mistaken for the engine's own Foundation library.
    sturdy_apple_foundation_framework(_sturdy_apple_foundation)
    target_link_libraries(Core PRIVATE "${_sturdy_apple_foundation}" "-framework Metal" "-framework QuartzCore" "-framework AppKit")
endif()

if(STURDY_ENABLE_WEBGPU AND NOT STURDY_OS STREQUAL "Web")
    # WebGpuAdapter.cpp derives from dawn::platform::Platform/CachingInterface to wire up Dawn's own
    # shader/pipeline disk cache. Dawn's own library is built with RTTI disabled (its own translation units
    # define these classes' vtables without emitting typeinfo for them), so a derived class compiled with
    # RTTI on -- the engine's default -- fails to link: its own emitted typeinfo needs to chain to the
    # (never emitted) base class typeinfo. This file does not use dynamic_cast/typeid itself, so matching
    # Dawn's -fno-rtti here has no effect beyond making the link succeed.
    sturdy_module_twin(_sturdy_webgpu_adapter Core src/Core/WebGPU/RHI/WebGpuAdapter.cpp)
    set_property(SOURCE src/Core/WebGPU/RHI/WebGpuAdapter.cpp "${_sturdy_webgpu_adapter}" APPEND PROPERTY
        COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-fno-rtti>$<$<CXX_COMPILER_ID:MSVC>:/GR->")
endif()

sturdy_add_tests(Core EXCLUDE WebGpuResourceTest)
if(STURDY_ENABLE_WEBGPU)
    sturdy_add_test(Core tests/WebGpuResourceTest.cpp TIMEOUT 60)
endif()
