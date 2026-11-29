include_guard(GLOBAL)

# For a project that USES the engine rather than builds it. Include this file from the engine checkout (or a copy of it next to tools/) and call
#
#     include(<engine>/cmake/SturdyEngineStore.cmake)
#     sturdy_use_engine([VERSION 0.0.1] [BUILD_TYPE Release] [OPTIONS STURDY_ENABLE_WEBGPU=ON ...])
#     target_link_libraries(my_app PRIVATE Sturdy::Engine)
#
# The engine and every third-party library under it are built once per version and configuration, in the SturdyEngine store (a per-user directory,
# see tools/sturdy_store.py), and found there afterwards: a second project, another build directory or a clean re-configure links the finished
# library without compiling anything. The first call for a configuration builds it (under a lock, so two projects asking at once take turns).
# `Sturdy::Engine` carries the headers, the compile definitions and the system libraries; `SturdyEngine_VERSION` and `SturdyEngine_CONFIG_DIR` are set.
#
#   VERSION      refuse an engine older than this (default: the version of this checkout)
#   BUILD_TYPE   the engine's build type (default: the project's CMAKE_BUILD_TYPE, else Release)
#   OPTIONS      engine options (NAME=VALUE) that change the binaries; each distinct set is its own configuration in the store
#   REBUILD      rebuild even if a current build exists
function(sturdy_use_engine)
    cmake_parse_arguments(ARG "REBUILD" "VERSION;BUILD_TYPE" "OPTIONS" ${ARGN})
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(_engine_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    set(_tool "${_engine_root}/tools/sturdy_store.py")
    if(NOT ARG_BUILD_TYPE)
        set(ARG_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
    endif()
    if(NOT ARG_BUILD_TYPE)
        set(ARG_BUILD_TYPE Release)
    endif()
    set(_args --repo "${_engine_root}" --build-type "${ARG_BUILD_TYPE}")
    if(CMAKE_CXX_COMPILER)
        list(APPEND _args --cxx "${CMAKE_CXX_COMPILER}")
    endif()
    if(CMAKE_C_COMPILER)
        list(APPEND _args --cc "${CMAKE_C_COMPILER}")
    endif()
    foreach(_option IN LISTS ARG_OPTIONS)
        list(APPEND _args "--arg=${_option}")
    endforeach()
    if(ARG_REBUILD)
        list(APPEND _args --force)
    endif()
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${_tool}" ensure ${_args}
                    OUTPUT_VARIABLE _config_dir OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0 OR NOT EXISTS "${_config_dir}/SturdyEngineConfig.cmake")
        message(FATAL_ERROR "Could not build or find SturdyEngine in the store (see the output above).")
    endif()
    set(_find_args CONFIG REQUIRED PATHS "${_config_dir}" NO_DEFAULT_PATH)
    if(ARG_VERSION)
        find_package(SturdyEngine ${ARG_VERSION} ${_find_args})
    else()
        find_package(SturdyEngine ${_find_args})
    endif()
    message(STATUS "SturdyEngine ${SturdyEngine_VERSION} from ${SturdyEngine_CONFIG_DIR}")
    set(SturdyEngine_VERSION "${SturdyEngine_VERSION}" PARENT_SCOPE)
    set(SturdyEngine_CONFIG_DIR "${SturdyEngine_CONFIG_DIR}" PARENT_SCOPE)
endfunction()
