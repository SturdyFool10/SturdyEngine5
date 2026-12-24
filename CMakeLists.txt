cmake_minimum_required(VERSION 3.28)

if(NOT CMAKE_GENERATOR MATCHES "^Ninja")
    message(FATAL_ERROR
        "SturdyEngine5 uses C++ module file sets and requires the Ninja generator for "
        "module dependency scanning plus compile_commands.json export. Configure with "
        "one of the presets in CMakePresets.json."
    )
endif()

# Where this engine checkout is, whoever configures it (CMAKE_SOURCE_DIR is the parent project's when the engine is added as a subproject).
set(STURDY_ENGINE_ROOT "${CMAKE_CURRENT_LIST_DIR}")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/SturdyVersion.cmake") # STURDY_VERSION, from Foundation/Version.hpp

project(SturdyEngine5
    VERSION ${STURDY_VERSION}
    DESCRIPTION "Sturdy Engine 5"
    LANGUAGES C CXX
)

include(CTest)
include("${STURDY_ENGINE_ROOT}/cmake/SturdyStore.cmake") # where this version's build outputs live (tools/sturdy_store.py)

set(STURDY_CPP_STANDARD 26 CACHE STRING "C++ standard used by SturdyEngine targets. 26 is used ahead of ratification for the newest available toolchain features.")
set(CMAKE_CXX_STANDARD ${STURDY_CPP_STANDARD})
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# std::float_denorm_style and numeric_limits::has_denorm(_loss) are deprecated (not yet removed) as of
# C++23; Foundation/WideTraits.hpp's numeric_limits specializations for the wide numeric types still
# populate them for compatibility with existing generic code. Must be set here rather than in that
# header: the deprecation attribute attaches to the enum's declaration the first time any translation
# unit includes <limits>, so a leaf header's #define is too late once something upstream of it has
# already pulled <limits> in.
add_compile_definitions(_SILENCE_CXX23_DENORM_DEPRECATION_WARNING)
if(WIN32)
    # <windows.h> otherwise defines min/max as macros, breaking every std::min/std::max/numeric_limits::max after it.
    add_compile_definitions(NOMINMAX)
    # glm (and our own types) use std::aligned_storage/stable_sort with 16-byte alignment, which MSVC STL rejects by default.
    add_compile_definitions(_ENABLE_EXTENDED_ALIGNED_STORAGE)
endif()
if(MSVC)
    # The MSVC STL refuses std::aligned_storage with an alignment above max_align_t unless asked; the other standard
    # libraries the engine builds against honor it (C++ "extended alignment") without being asked.
    add_compile_definitions(_ENABLE_EXTENDED_ALIGNED_STORAGE)
endif()
if(APPLE)
    # Apple's libc++ drops std::wstring_convert / <codecvt> in C++26 mode (deprecated since C++17), but third-party
    # code (OpenEXR) still uses them. Keep them available; libc++ documents these macros as the opt-out.
    add_compile_definitions(_LIBCPP_ENABLE_CXX26_REMOVED_WSTRING_CONVERT _LIBCPP_ENABLE_CXX26_REMOVED_CODECVT)
endif()

# Forced empty and set as early as possible, before any dependency is fetched: several fetched
# projects (freetype, OpenEXR, ...) set this themselves internally to suffix Debug-config library
# filenames (e.g. "Imath-3_2_d.lib"), each guarded with its own "if (NOT DEFINED
# CMAKE_DEBUG_POSTFIX)" check. Once any one of them sets it, every OTHER dependency processed
# afterward sees it as already-defined and inherits that same suffix on its own output filenames --
# but only for targets whose OWN CMakeLists.txt actually consults the variable when creating the
# target, which was already true for most of them and NOT true for whichever specific new target
# tripped this (empirically: adding OpenEXR was what finally surfaced it, as a hard link failure --
# "Imath-3_2_d.lib" referenced by one generated ninja rule but never actually produced, because a
# different rule for the same logical target computed its filename before the suffix propagated).
# Forcing this to empty here, before any of that runs, keeps every fetched dependency's own
# defensive "if (NOT DEFINED ...)" check finding it already decided and moving on.
set(CMAKE_DEBUG_POSTFIX "" CACHE STRING "Suffix appended to library filenames in Debug configs." FORCE)

# Same shape of problem, same fix, different variables: openjpeg's own CMakeLists.txt does
#     set(EXECUTABLE_OUTPUT_PATH ${OPENJPEG_BINARY_DIR}/bin CACHE PATH "...")
# (and the same for LIBRARY_OUTPUT_PATH). Those are CMake's *legacy* global output-path variables,
# not the modern per-target CMAKE_RUNTIME_OUTPUT_DIRECTORY, so they retarget the output location of
# every target in this entire project -- engine libraries, demos, and every test executable -- into
# openjpeg's own build directory. The visible symptom is the whole CTest suite failing as "Not Run"
# / "does not exist", because each test's registered command still points at the path the target
# was declared with. Seeding both as empty cache entries here makes openjpeg's own non-FORCE
# set(... CACHE ...) calls find them already present and leave them alone.
set(EXECUTABLE_OUTPUT_PATH "" CACHE PATH "Legacy global executable output path; deliberately unset." FORCE)
set(LIBRARY_OUTPUT_PATH "" CACHE PATH "Legacy global library output path; deliberately unset." FORCE)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

option(STURDY_FETCH_DEPENDENCIES "Download third-party dependencies with FetchContent when packages are not already available." ON)
# Off by default: KhronosGroup/glTF-Sample-Assets is a large, ever-growing asset repo, not a build
# dependency — only needed when exercising the glTF import path (plans/gltf-import.md) against real
# content. Turn on to let the external RuntimeDemoGameLogic package find real sample models via
# FetchContent's usual
# shared-cache mechanism, same as any other STURDY_FETCH_DEPENDENCIES source.
option(STURDY_FETCH_SAMPLE_ASSETS "Fetch KhronosGroup/glTF-Sample-Assets for local glTF import testing." OFF)
option(
    STURDY_BUILD_RUNTIME_DEMO
    "Build the external Runtime demo logic and executable packages."
    ON
)
option(
    STURDY_BUILD_GLFW_WINDOW_PROVIDER
    "Build the GLFW desktop window provider alongside the default SDL3 provider. Turn off for leaner builds."
    ON
)
option(STURDY_BUILD_SHARED_LIBS "Build SturdyEngine targets as shared libraries." OFF)
option(
    STURDY_ENABLE_STATIC_DEAD_STRIPPING
    "Compile static Sturdy targets into dead-strippable sections and propagate linker GC."
    ON
)
option(STURDY_WARNINGS_AS_ERRORS "Treat compiler warnings as errors for SturdyEngine targets." OFF)
# Controls Tracy's own TRACY_ENABLE (see sturdy_fetch_tracy() in cmake/SturdyDependencies.cmake).
# The Tracy 0.13.1 client library is always fetched and linked so instrumented source always
# compiles; this only decides whether its zone/frame macros record anything or are no-ops. Turn
# ON to capture with Tracy Profiler 0.13.1, and OFF for Dist (shipping) builds that should carry
# zero profiling overhead.
option(STURDY_ENABLE_TRACY "Compile Tracy 0.13.1 profiler instrumentation into Sturdy targets." OFF)
# Executables export their symbols to the dynamic symbol table (-rdynamic / --export-dynamic) so the engine's native stack traces
# (Foundation/Trace, the FFI sturdy_last_error_trace_* functions, the crash handler) can name functions instead of printing bare
# offsets. The cost is a larger dynamic symbol table and symbols that cannot be dropped as unused; turn it OFF for a shipping build that
# prefers the smaller binary (traces still resolve offline from module offsets). Has no effect on Windows (PDBs + DbgHelp name frames)
# or WebAssembly.
option(STURDY_EXPORT_SYMBOLS "Export executable symbols so native stack traces are symbolized at runtime." ON)
option(STURDY_USE_COMPILER_LAUNCHER "Use sccache/ccache when available to speed repeated C/C++ builds." ON)
set(STURDY_CCACHE_DIR "${STURDY_STORE_ROOT}/ccache" CACHE PATH "ccache's store for the engine and everything built with it (empty keeps ccache's own default location).")
set(STURDY_CCACHE_MAXSIZE "60G" CACHE STRING "ccache size limit for the project store.")
set(STURDY_COMPILER_LAUNCHER "" CACHE FILEPATH "Explicit compiler launcher executable. Overrides auto-detected sccache/ccache when set.")
option(STURDY_GLOB_CONFIGURE_DEPENDS "Re-check source globs during every build. Disable for faster incremental Ninja builds; re-run CMake after adding/removing files." OFF)
option(STURDY_INCLUDE_HEADERS_IN_TARGETS "Add headers to generated target source lists for IDE visibility. Disable for faster configure/generate." OFF)
option(STURDY_FETCH_UPDATES_DISCONNECTED "Skip FetchContent git update checks after dependencies are populated." ON)
# Force the Windows GUI (WinMain, no console) entry point in every configuration. When OFF, WinMain
# is used only for Windows Dist builds; Debug/RelWithDebInfo/Release keep the console main().
option(SFT_USE_WINMAIN "Always use the Windows WinMain entry point, regardless of build type." OFF)

# Builds the WebGPU (Dawn) RHI backend, a native graphics backend over the platform's D3D12 / Vulkan / Metal. Dawn is configured with exactly
# that matrix (see sturdy_fetch_dawn): D3D12 + Vulkan on Windows, Metal on macOS, Vulkan elsewhere, never D3D11, OpenGL or Null. At run time the
# platform's own API is tried first (Metal on macOS, D3D12 on Windows), the rest of the platform's matrix after it; set the environment variable
# STURDY_WEBGPU_BACKENDS (for example "vulkan" or "vulkan,d3d12") to restrict or reorder them. Turn this OFF to drop Dawn (Abseil, SPIRV-Tools
# and Tint roughly double a clean build when Dawn is built from source rather than taken from the pinned prebuilt) from the build and from the
# backend registry, leaving the other backends exactly as they were.
option(STURDY_ENABLE_WEBGPU "Build the WebGPU (Dawn) RHI backend." ON)

# Builds the Metal RHI backend (macOS only). Off by default because it was written without access to a Mac and has never been compiled
# or run: opting in is how testers find out what is wrong with it, and an opt-out default keeps a compile error in it from breaking every
# other macOS build. See plans/metal-backend.md.
option(STURDY_ENABLE_METAL "Build the experimental, untested Metal RHI backend (macOS only)." OFF)
if(STURDY_OS STREQUAL "Web")
    # Web reaches WebGPU through Emscripten's own emdawnwebgpu port (see sturdy_configure_webgpu()
    # in SturdyDependencies.cmake), not the Dawn/Abseil/SPIRV-Tools/Tint FetchContent checkout the
    # option's cost comment above is about -- so none of that build-cost tradeoff applies here.
    # WebGPU is also Web's *only* possible backend (Core/Vulkan is excluded from the Web build
    # entirely, D3D12/Metal are platform-gated to Windows/never reached on Web), so leaving this at
    # its native-facing OFF default would leave create_engine_backend() with nothing to return.
    set(STURDY_ENABLE_WEBGPU ON CACHE BOOL "Build the WebGPU (Dawn) RHI backend." FORCE)
endif()
# Off by default: registers FfiNativeHandleProbe (see FFI/CMakeLists.txt) as real CTest cases
# instead of a manual-only tool. It creates a real window and GPU device, which a headless CI
# runner does not have — turn this ON on a developer machine with a GPU and a display to get
# automatic pass/fail coverage of the RHI/pipeline paths CTest otherwise never exercises.
option(STURDY_ENABLE_GPU_TESTS "Register GPU-backed FFI probe tests with CTest (requires a real GPU and display)." OFF)

if(NOT STURDY_BUILD_SHARED_LIBS)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build third-party dependencies as shared libraries." FORCE)
else()
    # A shared engine links third-party static libraries (FLAC, Opus, Ogg, ...) into its shared objects, which fails on x86-64 unless
    # they were compiled position-independent. Set before any dependency is configured so every one of them inherits it.
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

if(STURDY_FETCH_UPDATES_DISCONNECTED)
    set(FETCHCONTENT_UPDATES_DISCONNECTED ON CACHE BOOL "Skip FetchContent update checks" FORCE)
endif()

if(CMAKE_CONFIGURATION_TYPES)
    list(APPEND CMAKE_CONFIGURATION_TYPES Dist)
    list(REMOVE_DUPLICATES CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_CONFIGURATION_TYPES "${CMAKE_CONFIGURATION_TYPES}" CACHE STRING "Available build configurations." FORCE)
endif()

set(CMAKE_C_FLAGS_DIST "${CMAKE_C_FLAGS_RELEASE}" CACHE STRING "C flags for Dist builds." FORCE)
set(CMAKE_CXX_FLAGS_DIST "${CMAKE_CXX_FLAGS_RELEASE}" CACHE STRING "C++ flags for Dist builds." FORCE)
set(CMAKE_EXE_LINKER_FLAGS_DIST "${CMAKE_EXE_LINKER_FLAGS_RELEASE}" CACHE STRING "Executable linker flags for Dist builds." FORCE)
set(CMAKE_SHARED_LINKER_FLAGS_DIST "${CMAKE_SHARED_LINKER_FLAGS_RELEASE}" CACHE STRING "Shared library linker flags for Dist builds." FORCE)
set(CMAKE_STATIC_LINKER_FLAGS_DIST "${CMAKE_STATIC_LINKER_FLAGS_RELEASE}" CACHE STRING "Static library linker flags for Dist builds." FORCE)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# Arch/OS/Profile build matrix (validates STURDY_ARCH/STURDY_OS, applies cross --target flags)
# and build-throughput settings (ThinLTO for optimized profiles, lld, split DWARF). Both must
# run before dependencies and subdirectories so every target inherits them.
include(SturdyMatrix)
sturdy_apply_matrix()

# Linux executables that need only the C library (see cmake/SturdySelfContained.cmake). Must run before any dependency is configured:
# it turns off system-package lookup and rewrites the compile/link flags every dependency inherits.
include(SturdySelfContained)
sturdy_self_contained_configure()
sturdy_self_contained_verify()
include(SturdyNetLibs)
include(SturdyPipeWire)

if(APPLE)
    # SDL3 enables Objective-C from inside the sturdy_fetch_* functions. CMake keeps a language's rule variables
    # (CMAKE_OBJC_COMPILE_OBJECT, ...) in the calling scope, so they are gone once that function returns and the
    # generator fails with "required internal CMake variable not set". Enable it here, at directory scope.
    enable_language(OBJC)
    # The Metal RHI backend (Core/src/Core/Metal) is Objective-C++, compiled with ARC. ARC is switched on per engine target in
    # sturdy_add_package(), not here: a directory-wide option would also reach third-party Objective-C++ (Dawn's ObjCUtils.mm
    # retains and releases by hand) and break it.
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 23)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

set(
    STURDY_STATIC_ARCHIVE_TIMEOUT_SECONDS
    120
    CACHE STRING
    "Maximum duration of a guarded Windows or Linux static-library archive step; 0 disables the guard."
)
if(NOT STURDY_STATIC_ARCHIVE_TIMEOUT_SECONDS MATCHES "^[0-9]+$")
    message(FATAL_ERROR
        "STURDY_STATIC_ARCHIVE_TIMEOUT_SECONDS must be a non-negative integer."
    )
endif()

if(STURDY_BUILD_GLFW_WINDOW_PROVIDER AND STURDY_OS STREQUAL "Web")
    # GLFW is on by default but has no Web port here; the browser build just goes without it.
    message(STATUS "GLFW window provider skipped: not available for Web builds.")
    set(STURDY_BUILD_GLFW_WINDOW_PROVIDER OFF)
endif()

if(STURDY_FETCH_SAMPLE_ASSETS AND NOT STURDY_BUILD_RUNTIME_DEMO)
    message(FATAL_ERROR
        "STURDY_FETCH_SAMPLE_ASSETS requires STURDY_BUILD_RUNTIME_DEMO."
    )
endif()

include(SturdyBuildSpeed)
include(SturdyCodecs)

function(sturdy_configure_compiler_launcher)
    if(NOT STURDY_USE_COMPILER_LAUNCHER)
        return()
    endif()

    if(STURDY_COMPILER_LAUNCHER)
        set(_sturdy_compiler_launcher "${STURDY_COMPILER_LAUNCHER}")
    else()
        find_program(_sturdy_compiler_launcher NAMES sccache ccache)
    endif()

    if(_sturdy_compiler_launcher)
        # ccache gets its own store and a limit that holds the whole dependency set (a default 5 GiB cache thrashes: Slang, SDL, Boost, Dawn... are
        # evicted and recompiled), so a clean re-configure of the same build directory reuses every dependency object instead of compiling it again.
        # (Not CCACHE_BASEDIR: it makes __FILE__ relative to the compile directory, which breaks tests that find their fixtures through it.)
        if(_sturdy_compiler_launcher MATCHES "ccache$" AND NOT STURDY_COMPILER_LAUNCHER AND STURDY_CCACHE_DIR)
            set(_sturdy_compiler_launcher /usr/bin/env "CCACHE_DIR=${STURDY_CCACHE_DIR}" "CCACHE_MAXSIZE=${STURDY_CCACHE_MAXSIZE}"
                "CCACHE_NOHASHDIR=1" "CCACHE_COMPRESS=1" "CCACHE_SLOPPINESS=include_file_mtime,time_macros,pch_defines"
                "${_sturdy_compiler_launcher}")
        endif()
        set(CMAKE_C_COMPILER_LAUNCHER "${_sturdy_compiler_launcher}" CACHE STRING "C compiler launcher" FORCE)
        set(CMAKE_CXX_COMPILER_LAUNCHER "${_sturdy_compiler_launcher}" CACHE STRING "C++ compiler launcher" FORCE)
        message(STATUS "Compiler launcher: ${_sturdy_compiler_launcher}")
    endif()
endfunction()

sturdy_configure_compiler_launcher()

include(SturdyDependencies)
include(SturdyPrebuilt)
include(SturdyLicenses)
include(SturdyShaders)
include(SturdyFonts)
include(SturdyModules)
include(SturdyPackage)
include(SturdyTests)

# The reusable engine stack (Foundation ... Engine) is performance-sensitive infrastructure. Its
# packages declare ENGINE_OPTIMIZED in sturdy_add_package(), and compile as RelWithDebInfo unless the
# whole build is Dist; product layers above it (Runtime, hosts, demos, tests) keep the requested
# profile for normal debugging.

sturdy_configure_dependencies()
# Must run before the package subdirectories are added below, since Core/CMakeLists.txt's
# sturdy_add_package() call consumes STURDY_SHADERS_EMBED_CPP as one of its SOURCES.
sturdy_generate_shader_embeds()
# The bundled DXC (Windows) is a Core source too; the table is empty everywhere else.
sturdy_generate_dxc_embed()
# And the bundled Agility SDK runtime (Windows); empty everywhere else.
sturdy_generate_agility_embed()
# Likewise for Renderer/CMakeLists.txt, which consumes STURDY_FONTS_EMBED_CPP as one of its SOURCES.
sturdy_generate_font_embeds()

# Every top-level directory with a CMakeLists.txt is a package; adding one is just creating it.
# Demos are demonstration content (hosts + sample game logic), the only packages gated by
# STURDY_BUILD_RUNTIME_DEMO; the reusable host infrastructure (ApplicationHost, Runtime, EngineKit,
# FFI) is always available. The optional GLFW window provider is a package nested inside
# WindowManager, so it is opted into explicitly.
sturdy_add_subdirectories("${CMAKE_CURRENT_SOURCE_DIR}" EXCLUDE Demos)
if(STURDY_BUILD_GLFW_WINDOW_PROVIDER)
    add_subdirectory(WindowManager/Providers/GLFW)
endif()
if(STURDY_BUILD_RUNTIME_DEMO)
    sturdy_add_subdirectories("${CMAKE_CURRENT_SOURCE_DIR}/Demos")
endif()

include(SturdyEngineArchive)
sturdy_add_merged_engine_archive()
if(STURDY_TESTS_ENABLED)
    add_test(NAME SturdyStoreToolTest COMMAND "${Python3_EXECUTABLE}" "${STURDY_ENGINE_ROOT}/tools/tests/test_sturdy_store.py")
    set_tests_properties(SturdyStoreToolTest PROPERTIES TIMEOUT 60)
endif()

# Pay-for-use regression coverage for the root-level opt-out options above: each disables a whole
# dependency/subdirectory, so (unlike Box3D's AssertBaseDependencyBoundary.cmake source-text scan,
# which works because Box3D must never appear anywhere) the only real proof the option works is a
# fresh configure with it off, checked against the resulting build graph — see
# AssertFreshConfigureBoundary.cmake's own header comment. These were previously verified by hand in
# a throwaway build tree and never turned into a persistent regression test.
sturdy_add_fresh_configure_test(GlfwProviderOffDependencyBoundaryTest
    LABEL glfw-off
    OPTION STURDY_BUILD_GLFW_WINDOW_PROVIDER=OFF
    FORBIDDEN glfw)
sturdy_add_fresh_configure_test(RuntimeDemoOffDependencyBoundaryTest
    LABEL runtime-demo-off
    OPTION STURDY_BUILD_RUNTIME_DEMO=OFF
    FORBIDDEN RuntimeDemo)
