# Sturdy.ScriptLanguages -- Lua, JavaScript and Python as languages for the engine's script system (Engine/Script.hpp). Each is optional and pays only
# for itself: built only when its option is ON, linked only into programs that register it, started only when a script in it loads. See
# src/ScriptLanguages/ScriptLanguages.hpp and plans/scripting-languages.md.
option(STURDY_SCRIPT_LUA "Build the Lua script language (Lua 5.4, vendored: about 0.3 MB in a program that registers it)." OFF)
option(STURDY_SCRIPT_JAVASCRIPT "Build the JavaScript script language (QuickJS-ng, vendored: about 1 MB in a program that registers it)." OFF)
option(STURDY_SCRIPT_PYTHON "Build the Python script language. Nothing is linked: libpython is opened at run time, only when a Python script loads." ON)

set(_sturdy_script_excluded)
set(_sturdy_script_definitions)
foreach(_language IN ITEMS Lua JavaScript Python)
    string(TOUPPER "${_language}" _upper)
    if(STURDY_SCRIPT_${_upper})
        list(APPEND _sturdy_script_definitions "STURDY_SCRIPT_${_upper}=1")
    else()
        list(APPEND _sturdy_script_excluded "${CMAKE_CURRENT_SOURCE_DIR}/src/ScriptLanguages/${_language}")
        list(APPEND _sturdy_script_definitions "STURDY_SCRIPT_${_upper}=0")
    endif()
endforeach()

set(_sturdy_script_deps)
include(FetchContent)

# Lua has no build system of its own: the library is its src/*.c without the interpreter (lua.c) and the compiler (luac.c).
if(STURDY_SCRIPT_LUA)
    FetchContent_Declare(sturdy_lua_source
        URL https://www.lua.org/ftp/lua-5.4.9.tar.gz
        URL_HASH SHA256=2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6
        SOURCE_DIR "${STURDY_DEPS_CACHE_DIR}/lua-5.4.9-src"
        SUBBUILD_DIR "${STURDY_DEPS_CACHE_DIR}/lua-5.4.9-subbuild"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(sturdy_lua_source)
    file(GLOB _sturdy_lua_sources CONFIGURE_DEPENDS "${sturdy_lua_source_SOURCE_DIR}/src/*.c")
    list(FILTER _sturdy_lua_sources EXCLUDE REGEX "/(lua|luac)\\.c$")
    add_library(sturdy_lua STATIC ${_sturdy_lua_sources})
    target_include_directories(sturdy_lua SYSTEM PUBLIC "${sturdy_lua_source_SOURCE_DIR}/src")
    target_compile_options(sturdy_lua PRIVATE -w)
    set_target_properties(sturdy_lua PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
    if(NOT WIN32)
        target_compile_definitions(sturdy_lua PRIVATE LUA_USE_POSIX)
    endif()
    list(APPEND _sturdy_script_deps sturdy_lua)
endif()

# QuickJS-ng: four C files make the engine (its own CMake project also builds a command-line interpreter and tests that are not wanted here).
if(STURDY_SCRIPT_JAVASCRIPT)
    FetchContent_Declare(sturdy_quickjs_source
        URL https://github.com/quickjs-ng/quickjs/archive/refs/tags/v0.18.0.tar.gz
        URL_HASH SHA256=28bcd89aa3683fd2a946537e5ce3f11cc46b5cbf3383c7561aaef3df5ff9f1dd
        SOURCE_DIR "${STURDY_DEPS_CACHE_DIR}/quickjs-ng-0.18.0-src"
        SUBBUILD_DIR "${STURDY_DEPS_CACHE_DIR}/quickjs-ng-0.18.0-subbuild"
        SOURCE_SUBDIR sturdy-do-not-add-subdirectory  # download only: QuickJS's own project would also build an interpreter and its tests
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(sturdy_quickjs_source)
    set(_quickjs_dir "${sturdy_quickjs_source_SOURCE_DIR}")
    add_library(sturdy_quickjs STATIC "${_quickjs_dir}/dtoa.c" "${_quickjs_dir}/libregexp.c" "${_quickjs_dir}/libunicode.c" "${_quickjs_dir}/quickjs.c")
    target_include_directories(sturdy_quickjs SYSTEM PUBLIC "${_quickjs_dir}")
    target_compile_definitions(sturdy_quickjs PRIVATE _GNU_SOURCE)
    target_compile_options(sturdy_quickjs PRIVATE -w)
    set_target_properties(sturdy_quickjs PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 11)
    if(NOT WIN32)
        target_link_libraries(sturdy_quickjs PUBLIC m ${CMAKE_DL_LIBS} Threads::Threads)
    endif()
    list(APPEND _sturdy_script_deps sturdy_quickjs)
endif()

sturdy_add_package(ScriptLanguages
    ENGINE_OPTIMIZED

    EXCLUDE_SOURCE_DIRS
        ${_sturdy_script_excluded}

    PUBLIC_DEPS
        Sturdy::Foundation
        Sturdy::Engine

    PRIVATE_DEPS
        ${_sturdy_script_deps}

    PRIVATE_DEFINES
        ${_sturdy_script_definitions}
)

sturdy_add_tests(ScriptLanguages TIMEOUT 60)
