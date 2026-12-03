# Sturdy.WindowManager — window creation, input/event pumping, and native window effects.
# SDL3 is the built-in provider. Additional providers remain separate opt-in packages so normal
# WindowManager consumers do not inherit another window-system dependency.

# One per-OS source tree is compiled (FreeBSD shares Linux's); the rest are excluded.
sturdy_inactive_os_dirs(_sturdy_window_manager_excluded_source_dirs DIRS Linux MacOS Windows Web)
string(TOUPPER "${STURDY_OS}" _sturdy_window_manager_platform_upper)
set(_sturdy_window_manager_definitions
    STURDY_PLATFORM_${_sturdy_window_manager_platform_upper}=1
    STURDY_VIEW_OS_${_sturdy_window_manager_platform_upper}=1)

message(STATUS "WindowManager source view: ${STURDY_OS}")
message(STATUS "WindowManager built-in window provider: SDL3")

# Providers/GLFW is a separate optional package: sturdy_add_package() leaves out nested directories
# that have their own CMakeLists.txt, so its sources are not compiled into this target.
sturdy_add_package(WindowManager
    ENGINE_OPTIMIZED

    EXCLUDE_SOURCE_DIRS
        ${_sturdy_window_manager_excluded_source_dirs}

    PUBLIC_DEPS
        Sturdy::Foundation
        Sturdy::Async
        Sturdy::SDL3
        Sturdy::GLM
)

target_compile_definitions(WindowManager PUBLIC ${_sturdy_window_manager_definitions})

if(WIN32 AND STURDY_OS STREQUAL "Windows")
    target_link_libraries(WindowManager PUBLIC dwmapi)
endif()

# Windows GameInput: the engine's own gamepad backend for Xbox-class pads (Gamepads/GameInputBackend.cpp). It needs GameInput.h at build time and
# loads gameinput.dll at run time, so a machine without the service just has no GameInput pads. The header comes from, in order:
#   - STURDY_GAMEINPUT_INCLUDE_DIR, a folder holding GameInput.h (a Microsoft.GameInput NuGet package's native/include/vN, or the GDK's);
#   - the compiler's own include paths (a Windows SDK that has it);
#   - the Microsoft.GameInput package from nuget.org, pinned by hash, whose headers are MIT licensed.
# STURDY_GAMEINPUT_API picks which of the package's API versions (1-4) to build against; 3 runs on every runtime that has GameInput v3 or newer.
if(WIN32 AND STURDY_OS STREQUAL "Windows")
    option(STURDY_ENABLE_GAMEINPUT "Build the Windows GameInput gamepad backend." ON)
    set(STURDY_GAMEINPUT_API "3" CACHE STRING "GameInput API version (1-4) to build against.")
    set(STURDY_GAMEINPUT_INCLUDE_DIR "" CACHE PATH "A folder holding GameInput.h; empty finds or downloads one.")
    set(STURDY_GAMEINPUT_NUGET_VERSION "4.1.315")
    set(STURDY_GAMEINPUT_NUGET_SHA256 "7573fefd17c17969db561064cdfa6cdfdbc580067df91858423e70ef349e3214")
    if(STURDY_ENABLE_GAMEINPUT)
        set(_sturdy_gameinput_dir "${STURDY_GAMEINPUT_INCLUDE_DIR}")
        if(NOT _sturdy_gameinput_dir)
            include(CheckIncludeFileCXX)
            unset(STURDY_HAVE_GAMEINPUT_H CACHE)
            check_include_file_cxx("GameInput.h" STURDY_HAVE_GAMEINPUT_H)
            if(NOT STURDY_HAVE_GAMEINPUT_H)
                set(_sturdy_gameinput_root "${CMAKE_BINARY_DIR}/_gameinput/${STURDY_GAMEINPUT_NUGET_VERSION}")
                set(_sturdy_gameinput_header "${_sturdy_gameinput_root}/native/include/v${STURDY_GAMEINPUT_API}/GameInput.h")
                if(NOT EXISTS "${_sturdy_gameinput_header}")
                    set(_sturdy_gameinput_package "${_sturdy_gameinput_root}/microsoft.gameinput.nupkg")
                    file(DOWNLOAD
                        "https://api.nuget.org/v3-flatcontainer/microsoft.gameinput/${STURDY_GAMEINPUT_NUGET_VERSION}/microsoft.gameinput.${STURDY_GAMEINPUT_NUGET_VERSION}.nupkg"
                        "${_sturdy_gameinput_package}"
                        EXPECTED_HASH SHA256=${STURDY_GAMEINPUT_NUGET_SHA256}
                        STATUS _sturdy_gameinput_status)
                    list(GET _sturdy_gameinput_status 0 _sturdy_gameinput_code)
                    if(_sturdy_gameinput_code EQUAL 0)
                        # A NuGet package is a zip file.
                        file(ARCHIVE_EXTRACT INPUT "${_sturdy_gameinput_package}" DESTINATION "${_sturdy_gameinput_root}" PATTERNS "native/include/*")
                    else()
                        message(STATUS "GameInput: could not fetch the Microsoft.GameInput package (${_sturdy_gameinput_status}); building without the GameInput backend")
                    endif()
                endif()
                if(EXISTS "${_sturdy_gameinput_header}")
                    set(_sturdy_gameinput_dir "${_sturdy_gameinput_root}/native/include/v${STURDY_GAMEINPUT_API}")
                endif()
            endif()
        endif()
        if(_sturdy_gameinput_dir)
            target_include_directories(WindowManager PRIVATE "${_sturdy_gameinput_dir}")
            message(STATUS "GameInput: building the backend against ${_sturdy_gameinput_dir}")
        elseif(STURDY_HAVE_GAMEINPUT_H)
            message(STATUS "GameInput: building the backend against the compiler's GameInput.h")
        endif()
    endif()
endif()

if(STURDY_OS STREQUAL "Linux")
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(STURDY_WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
    # wayland-protocols is only XML data. Older distributions (Ubuntu 24.04 ships 1.34) predate the protocols used here,
    # so fall back to fetching the pinned release; its source tree has the same stable/staging layout as pkgdatadir.
    pkg_check_modules(STURDY_WAYLAND_PROTOCOLS wayland-protocols>=1.49)
    if(STURDY_WAYLAND_PROTOCOLS_FOUND)
        pkg_get_variable(STURDY_WAYLAND_PROTOCOLS_DATA_DIR wayland-protocols pkgdatadir)
    else()
        message(STATUS "wayland-protocols >= 1.49 not installed; fetching it")
        sturdy_fetchcontent_declare(wayland_protocols
            GIT_REPOSITORY https://gitlab.freedesktop.org/wayland/wayland-protocols.git
            GIT_TAG 1.49
            SOURCE_SUBDIR "__sturdy_populate_only__"
        )
        FetchContent_MakeAvailable(wayland_protocols)
        set(STURDY_WAYLAND_PROTOCOLS_DATA_DIR "${wayland_protocols_SOURCE_DIR}")
    endif()
    find_program(STURDY_WAYLAND_SCANNER NAMES wayland-scanner REQUIRED)

    set(_sturdy_wayland_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/wayland")
    set(_sturdy_wayland_protocols_dir "${STURDY_WAYLAND_PROTOCOLS_DATA_DIR}/staging")
    set(_sturdy_wayland_protocol_sources)
    # <name> is the protocol's file stem: wayland-<name>-client-protocol.{h,c} come out of <xml>.
    foreach(_protocol IN ITEMS
        "ext-background-effect-v1|${_sturdy_wayland_protocols_dir}/ext-background-effect/ext-background-effect-v1.xml"
        "alpha-modifier-v1|${_sturdy_wayland_protocols_dir}/alpha-modifier/alpha-modifier-v1.xml"
        "org-kde-kwin-blur|${CMAKE_CURRENT_SOURCE_DIR}/protocols/org-kde-kwin-blur.xml"
        "color-management-v1|${_sturdy_wayland_protocols_dir}/color-management/color-management-v1.xml")
        string(REPLACE "|" ";" _protocol "${_protocol}")
        list(GET _protocol 0 _name)
        list(GET _protocol 1 _xml)
        if(NOT EXISTS "${_xml}")
            message(FATAL_ERROR "Wayland protocol XML for ${_name} is missing at ${_xml} (wayland-protocols >= 1.49 required).")
        endif()

        set(_header "${_sturdy_wayland_generated_dir}/wayland-${_name}-client-protocol.h")
        set(_code "${_sturdy_wayland_generated_dir}/wayland-${_name}-client-protocol.c")
        add_custom_command(
            OUTPUT "${_header}" "${_code}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_sturdy_wayland_generated_dir}"
            COMMAND "${STURDY_WAYLAND_SCANNER}" client-header "${_xml}" "${_header}"
            COMMAND "${STURDY_WAYLAND_SCANNER}" private-code "${_xml}" "${_code}"
            DEPENDS "${_xml}"
            VERBATIM
        )
        list(APPEND _sturdy_wayland_protocol_sources "${_header}" "${_code}")
    endforeach()

    target_sources(WindowManager PRIVATE ${_sturdy_wayland_protocol_sources})
    target_include_directories(WindowManager PRIVATE "${_sturdy_wayland_generated_dir}")
    # Headers only. libwayland-client is opened at run time (Linux/WaylandClientLoader.cpp defines the wl_* symbols this code calls),
    # so a machine without it can still start the program; SDL3 does the same for its own Wayland driver.
    target_include_directories(WindowManager PRIVATE ${STURDY_WAYLAND_CLIENT_INCLUDE_DIRS})
endif()

sturdy_add_tests(WindowManager TIMEOUTS WindowManagerHighRateInputTest=30)
if(STURDY_OS STREQUAL "Linux" AND TARGET WindowManagerWaylandClientLoaderTest)
    # The test calls the wl_* functions the loader binds, so it needs the same headers as the library.
    target_include_directories(WindowManagerWaylandClientLoaderTest PRIVATE ${STURDY_WAYLAND_CLIENT_INCLUDE_DIRS})
endif()

get_target_property(_sturdy_window_manager_sources WindowManager SOURCES)
foreach(_sturdy_window_manager_source IN LISTS _sturdy_window_manager_sources)
    file(TO_CMAKE_PATH "${_sturdy_window_manager_source}" _sturdy_window_manager_source_normalized)
    if(_sturdy_window_manager_source_normalized MATCHES "(^|/)Providers/GLFW(/|$)")
        message(FATAL_ERROR
            "Base WindowManager must not compile optional GLFW provider source: "
            "${_sturdy_window_manager_source}")
    endif()
endforeach()

get_target_property(_sturdy_window_manager_link_interface WindowManager INTERFACE_LINK_LIBRARIES)
foreach(_sturdy_window_manager_dependency IN LISTS _sturdy_window_manager_link_interface)
    if(_sturdy_window_manager_dependency MATCHES "[Gg][Ll][Ff][Ww]")
        message(FATAL_ERROR
            "Base WindowManager must not link optional GLFW provider dependencies: "
            "${_sturdy_window_manager_dependency}")
    endif()
endforeach()
