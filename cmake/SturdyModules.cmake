include_guard(GLOBAL)

# Module mode: compile the engine through C++ modules instead of plain headers, from the same source files (see tools/modstitch.py).
#
# A package in STURDY_MODULE_PACKAGES gets a generated module interface (`Sturdy.<Package>`, `export extern "C++" { #include <every header> }`,
# which keeps symbol names unchanged), and each of its sources is compiled from a stitched copy whose @pre section `import`s the engine
# packages instead of `#include`ing them. Header mode (this option OFF) compiles the files untouched.
#
# Only the packages listed below are converted so far; the list grows as each package is proven.

option(STURDY_MODULES "Compile the engine's packages through C++ modules (generated from the headers) instead of textual includes." ON)
set(STURDY_MODULE_PACKAGES "Foundation;RHI;Async;Reflection;Ecs;WindowManager;Core;Renderer;Animation;Physics;Audio;AudioGpu;Engine;Web;ApplicationHost;CxxApi;Runtime;WindowManagerGLFW;KeyboardTesterGameLogic;RuntimeDemoGameLogic;UiWorkbenchGameLogic" CACHE STRING "Packages built in module mode when STURDY_MODULES is ON.")

if(STURDY_MODULES)
    # Where it is known to work. Everything else keeps building from headers, with a note rather than a failure; the cache value stays as the
    # user set it, so the option takes effect on a platform the day that platform is supported.
    set(_sturdy_modules_reason)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(_sturdy_modules_reason "the compiler is ${CMAKE_CXX_COMPILER_ID}, not Clang")
    elseif(NOT STURDY_OS STREQUAL "Linux")
        set(_sturdy_modules_reason "it is only proven on Linux so far (STURDY_OS is ${STURDY_OS})")
    elseif(CMAKE_GENERATOR STREQUAL "Unix Makefiles" OR NOT CMAKE_GENERATOR MATCHES "^Ninja")
        set(_sturdy_modules_reason "it needs the Ninja generator")
    endif()
    if(_sturdy_modules_reason)
        message(STATUS "Module mode is off: ${_sturdy_modules_reason}.")
        set(STURDY_MODULES OFF)
    else()
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        message(STATUS "Module mode is on for: ${STURDY_MODULE_PACKAGES}")
    endif()
endif()

# Third-party include prefixes carried in a package's `Sturdy.Ext.<Package>` module (everything else third-party stays textual).
set(STURDY_MODULE_EXTERNAL_PREFIXES "fmt/;spdlog/;glm/;ngtcp2/;nghttp3/;nghttp2/;openssl/" CACHE STRING "Include prefixes of third-party libraries compiled into a module.")

if(STURDY_MODULES)
    # CMake builds `std` and `std.compat` from the standard library's own module sources; the build is only wired for libc++ (the stub
    # headers are derived from its std/*.inc), and the self-contained build's private copy of it is not the one CMake detects.
    if(STURDY_LIBCXX_ROOT)
        set(CMAKE_CXX_STDLIB_MODULES_JSON "${STURDY_LIBCXX_ROOT}/lib/libc++.modules.json")
    elseif(NOT CMAKE_CXX_FLAGS MATCHES "-stdlib=libc\\+\\+")
        # A libc++ install on the machine does not mean the build uses it: with libstdc++ the std module would not match the headers it is
        # compiled against (the Rust build is one: it links the system C++ runtime).
        set(CMAKE_CXX_STDLIB_MODULES_JSON)
    else()
        execute_process(COMMAND "${CMAKE_CXX_COMPILER}" ${CMAKE_CXX_FLAGS} -print-file-name=libc++.modules.json
                        OUTPUT_VARIABLE _sturdy_modules_json OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(IS_ABSOLUTE "${_sturdy_modules_json}")
            set(CMAKE_CXX_STDLIB_MODULES_JSON "${_sturdy_modules_json}")
        else()
            set(CMAKE_CXX_STDLIB_MODULES_JSON)
        endif()
    endif()
    if(NOT CMAKE_CXX_STDLIB_MODULES_JSON OR NOT EXISTS "${CMAKE_CXX_STDLIB_MODULES_JSON}")
        message(STATUS "Module mode is off: the build does not use libc++ (the self-contained runtime or -stdlib=libc++), or its module manifest (libc++.modules.json) was not found.")
        set(STURDY_MODULES OFF)
    endif()
endif()

if(NOT STURDY_MODULES)
    # Without module mode nothing here imports `std`, but CMake still finds the compiler's libc++ module manifest on its own and builds the std
    # module for any dependency that asks for it. In a cross build that manifest belongs to the host's libc++ while the headers come from
    # another one (zig's, for macOS), so scanning its std.cppm fails. No manifest, no std module.
    set(CMAKE_CXX_STDLIB_MODULES_JSON)
endif()

# The file a package source is compiled from: its stitched copy when the package is built in module mode, the source itself otherwise. For
# properties set on a source file after sturdy_add_package() (the stitched copy is a different file and does not inherit them).
function(sturdy_module_twin out_var package source)
    set(_twin "${source}")
    if(STURDY_MODULES AND package IN_LIST STURDY_MODULE_PACKAGES)
        cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" OUTPUT_VARIABLE _absolute)
        file(RELATIVE_PATH _relative "${CMAKE_CURRENT_SOURCE_DIR}/src" "${_absolute}")
        set(_twin "${CMAKE_BINARY_DIR}/modules/${package}/stitched/${_relative}")
    endif()
    set(${out_var} "${_twin}" PARENT_SCOPE)
endfunction()

# Rewrites `sources_var` (a list of source paths) so the package's .cpp files are compiled from stitched copies, and returns the generated
# module interfaces (the package's and its third-party one) in `interface_var`. `exclude_dirs` are the package's inactive-platform directory
# names, left out of the interface. `dep_packages` are the module packages this one depends on.
function(sturdy_module_stitch_sources package sources_var interface_var exclude_dirs dep_packages)
    set(_root "${CMAKE_BINARY_DIR}/modules/${package}")
    set(_interface "${_root}/Sturdy.${package}.cppm")
    set(_ext_interface "${_root}/Sturdy.Ext.${package}.cppm")
    set(_manifest "${_root}/${package}.json")
    set(_shadow "${_root}/shadow")
    set(_shadow_ext "${_root}/shadow-ext")
    set(_shadow_own "${_root}/shadow-own")
    set(_tool "${STURDY_ENGINE_ROOT}/tools/modstitch.py")
    set(_src "${CMAKE_CURRENT_SOURCE_DIR}/src")

    sturdy_glob(_headers RECURSE "${_src}/${package}/*.hpp" "${_src}/${package}/*.h")
    # The inactive-platform directory names go through a file: they are not part of the build graph's own text.
    set(_exclude_names)
    foreach(_dir IN LISTS exclude_dirs)
        cmake_path(GET _dir FILENAME _name)
        list(APPEND _exclude_names "${_name}")
    endforeach()
    list(JOIN _exclude_names "\n" _exclude_text)
    file(CONFIGURE OUTPUT "${_root}/exclude.txt" CONTENT "${_exclude_text}\n" @ONLY)
    set(_exclude_args --exclude-file "${_root}/exclude.txt")
    set(_dep_args)
    set(_dep_manifests)
    foreach(_dep IN LISTS dep_packages)
        list(APPEND _dep_args --dep "${CMAKE_BINARY_DIR}/modules/${_dep}/${_dep}.json")
        list(APPEND _dep_manifests "${CMAKE_BINARY_DIR}/modules/${_dep}/${_dep}.json")
    endforeach()
    set(_prefix_args)
    foreach(_prefix IN LISTS STURDY_MODULE_EXTERNAL_PREFIXES)
        list(APPEND _prefix_args --ext-prefix "${_prefix}")
    endforeach()

    add_custom_command(
        OUTPUT "${_interface}" "${_ext_interface}" "${_manifest}" "${_shadow}/.stamp" "${_shadow_ext}/.stamp" "${_shadow_own}/.stamp"
        COMMAND "${Python3_EXECUTABLE}" "${_tool}" wrapper
                --package "${package}" --src-dir "${_src}" --out "${_interface}" --ext-out "${_ext_interface}" --manifest-out "${_manifest}"
                --shadow-dir "${_shadow}" --shadow-ext-dir "${_shadow_ext}" --shadow-own-dir "${_shadow_own}" --std-modules-json "${CMAKE_CXX_STDLIB_MODULES_JSON}"
                ${_exclude_args} ${_dep_args} ${_prefix_args}
                --compile-commands "${CMAKE_BINARY_DIR}/compile_commands.json"
        DEPENDS "${_tool}" ${_headers} ${_dep_manifests} "${_root}/exclude.txt" "${CMAKE_BINARY_DIR}/compile_commands.json"
        COMMENT "Module interface for ${package}"
        VERBATIM)

    # Include directories searched ahead of every other: a header a module import already provides is an empty stub there.
    set(_include_dirs "${_shadow_ext}" "${_shadow}")
    set(_source_include_dirs "${_shadow_own}" "${_shadow_ext}" "${_shadow}")
    # The generated units themselves: the third-party module sees only the base stubs (it provides its own headers), the package interface
    # also its third-party module's.
    set_source_files_properties("${_ext_interface}" PROPERTIES INCLUDE_DIRECTORIES "${_shadow}" OBJECT_DEPENDS "${_shadow}/.stamp")
    set_source_files_properties("${_interface}" PROPERTIES INCLUDE_DIRECTORIES "${_include_dirs}" OBJECT_DEPENDS "${_shadow_ext}/.stamp")
    set_property(SOURCE "${_interface}" "${_ext_interface}" APPEND PROPERTY COMPILE_OPTIONS -Wno-include-angled-in-module-purview -Wno-gnu-include-next)

    set(_stitched)
    foreach(_source IN LISTS ${sources_var})
        if(_source MATCHES "\\.(cpp|cc|cxx)$" AND _source MATCHES "^${_src}/")
            file(RELATIVE_PATH _relative "${_src}" "${_source}")
            set(_out "${_root}/stitched/${_relative}")
            cmake_path(GET _source PARENT_PATH _source_dir) # quoted includes in the code section are found next to the original
            add_custom_command(
                OUTPUT "${_out}"
                COMMAND "${Python3_EXECUTABLE}" "${_tool}" stitch --input "${_source}" --output "${_out}" --manifest "${_manifest}"
                DEPENDS "${_source}" "${_manifest}" "${_tool}"
                VERBATIM)
            # What the original source carried as per-file properties follows it to the stitched copy.
            set_source_files_properties("${_out}" PROPERTIES INCLUDE_DIRECTORIES "${_source_include_dirs};${_source_dir}" OBJECT_DEPENDS "${_shadow}/.stamp;${_shadow_ext}/.stamp;${_shadow_own}/.stamp")
            foreach(_property COMPILE_OPTIONS COMPILE_DEFINITIONS COMPILE_FLAGS SKIP_UNITY_BUILD_INCLUSION)
                get_source_file_property(_value "${_source}" ${_property})
                if(_value)
                    set_source_files_properties("${_out}" PROPERTIES ${_property} "${_value}")
                endif()
            endforeach()
            set_property(SOURCE "${_out}" APPEND PROPERTY COMPILE_OPTIONS -Wno-gnu-include-next) # the stub headers forward with #include_next
            list(APPEND _stitched "${_out}")
        else()
            list(APPEND _stitched "${_source}")
        endif()
    endforeach()
    set(${sources_var} ${_stitched} PARENT_SCOPE)
    set(${interface_var} "${_interface};${_ext_interface}" PARENT_SCOPE)
endfunction()
