include_guard(GLOBAL)

# The SturdyEngine store: one directory per user where every build output of the engine and its dependencies lives, organized by engine version and
# configuration, so each is compiled once and shared by every project, every language binding and every build directory that wants it.
# tools/sturdy_store.py is the single implementation of the layout (the Rust build script and anything else call the same tool), see its header for the
# tree. This module asks it where things are and sets:
#   STURDY_STORE_ROOT         the per-OS root (Linux ~/.local/share/SturdyEngine, macOS ~/Library/Application Support/SturdyEngine, Windows %LOCALAPPDATA%\SturdyEngine)
#   STURDY_STORE_VERSION_DIR  <root>/<version>
#   STURDY_STORE_SOURCES_DIR  <root>/<version>/sources: the downloaded third-party sources, shared by all configurations
#   STURDY_STORE_CONFIG_DIR   <root>/<version>/<config>: this configuration's directory (see sturdy_store_config_dir)
# STURDY_ENGINE_HOME (an environment variable or this cache variable) replaces the root.

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(STURDY_STORE_TOOL "${STURDY_ENGINE_ROOT}/tools/sturdy_store.py")
set(STURDY_ENGINE_HOME "" CACHE PATH "Replaces the SturdyEngine store's root directory (default: a per-user data directory, see tools/sturdy_store.py).")
option(STURDY_PUBLISH_TO_STORE "After building, publish the engine (merged static library, headers, find_package config) into the SturdyEngine store." OFF)

function(sturdy_store_tool out_var)
    set(_env)
    if(STURDY_ENGINE_HOME)
        set(_env "STURDY_ENGINE_HOME=${STURDY_ENGINE_HOME}")
    endif()
    execute_process(COMMAND ${CMAKE_COMMAND} -E env ${_env} "${Python3_EXECUTABLE}" "${STURDY_STORE_TOOL}" ${ARGN}
                    OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _result OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "sturdy_store.py ${ARGN} failed: ${_err}")
    endif()
    set(${out_var} "${_out}" PARENT_SCOPE)
endfunction()

sturdy_store_tool(STURDY_STORE_ROOT root)
sturdy_store_tool(_sturdy_store_version version --repo "${STURDY_ENGINE_ROOT}")
if(NOT _sturdy_store_version STREQUAL STURDY_VERSION_STRING)
    message(FATAL_ERROR "The store tool reads version ${_sturdy_store_version} but CMake read ${STURDY_VERSION_STRING} from Foundation/Version.hpp.")
endif()
set(STURDY_STORE_VERSION_DIR "${STURDY_STORE_ROOT}/${STURDY_VERSION_STRING}")
set(STURDY_STORE_SOURCES_DIR "${STURDY_STORE_VERSION_DIR}/sources")

# Options that do not change the compiled code, and so do not change which store directory the build belongs to.
set(_sturdy_store_ignored_options STURDY_PUBLISH_TO_STORE STURDY_BUILD_MERGED_ARCHIVE STURDY_USE_COMPILER_LAUNCHER STURDY_CCACHE_MAXSIZE
    STURDY_GLOB_CONFIGURE_DEPENDS STURDY_INCLUDE_HEADERS_IN_TARGETS STURDY_FETCH_UPDATES_DISCONNECTED STURDY_SHARED_DEPS_CACHE STURDY_SELF_CONTAINED_CHECK
    STURDY_ENGINE_HOME STURDY_MODULES STURDY_MODULE_PACKAGES STURDY_MODULE_EXTERNAL_PREFIXES STURDY_FETCH_SAMPLE_ASSETS)

# The directory of this build's configuration inside the store. STURDY_STORE_CONFIG_DIR (set by the store tool when it drives the build) wins;
# otherwise it is computed from the target OS and architecture, the compiler, the build type and every option that changes the binaries.
function(sturdy_store_config_dir out_var)
    if(STURDY_STORE_CONFIG_DIR)
        set(${out_var} "${STURDY_STORE_CONFIG_DIR}" PARENT_SCOPE)
        return()
    endif()
    string(TOLOWER "${STURDY_OS}" _os)
    set(_args)
    get_cmake_property(_variables CACHE_VARIABLES)
    foreach(_variable IN LISTS _variables)
        if(_variable MATCHES "^STURDY_" AND NOT _variable IN_LIST _sturdy_store_ignored_options)
            get_property(_type CACHE "${_variable}" PROPERTY TYPE)
            if(_type MATCHES "^(BOOL|STRING)$")
                get_property(_value CACHE "${_variable}" PROPERTY VALUE)
                list(APPEND _args "--arg=${_variable}=${_value}")
            endif()
        endif()
    endforeach()
    string(REGEX MATCH "^[0-9]+" _compiler_major "${CMAKE_CXX_COMPILER_VERSION}")
    string(TOLOWER "${CMAKE_CXX_COMPILER_ID}" _compiler)
    sturdy_store_tool(_dir dir --os "${_os}" --arch "${STURDY_ARCH}" --compiler "${_compiler}${_compiler_major}" --build-type "${CMAKE_BUILD_TYPE}"
                      --repo "${STURDY_ENGINE_ROOT}" ${_args})
    set(${out_var} "${_dir}" PARENT_SCOPE)
endfunction()

# Where the third-party sources live. A checkout that already downloaded them next to itself (.cache/deps) keeps using that copy rather than
# fetching tens of gigabytes again; everything else shares the store's.
if(EXISTS "${STURDY_ENGINE_ROOT}/.cache/deps")
    set(STURDY_DEFAULT_DEPS_CACHE_DIR "${STURDY_ENGINE_ROOT}/.cache/deps")
else()
    set(STURDY_DEFAULT_DEPS_CACHE_DIR "${STURDY_STORE_SOURCES_DIR}")
endif()

message(STATUS "SturdyEngine ${STURDY_VERSION_STRING}: store ${STURDY_STORE_ROOT}")
