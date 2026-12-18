# Deletes the cached SturdyEngine instances: every per-configuration directory (build tree, libraries, find_package config) of the store.
#
#   cmake [-DSTURDY_ENGINE_HOME=<root>] [-DSTURDY_CLEAN_ALL_VERSIONS=ON] [-DSTURDY_CLEAN_SOURCES=ON] -P cmake/CleanStore.cmake
#
# By default only the current engine version is cleaned, and the downloaded third-party sources and the shared headers are kept (they are slow
# to fetch and do not depend on a configuration). STURDY_CLEAN_SOURCES=ON removes those too; STURDY_CLEAN_ALL_VERSIONS=ON cleans every version
# in the store. The ccache directory is never touched. The next build recreates what it needs.
cmake_minimum_required(VERSION 3.28)

get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(_env)
if(STURDY_ENGINE_HOME)
    set(_env "STURDY_ENGINE_HOME=${STURDY_ENGINE_HOME}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E env ${_env} "${Python3_EXECUTABLE}" "${_root}/tools/sturdy_store.py" root
                OUTPUT_VARIABLE _store RESULT_VARIABLE _result OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _result EQUAL 0 OR NOT _store)
    message(FATAL_ERROR "Could not ask tools/sturdy_store.py for the store root.")
endif()

if(STURDY_CLEAN_ALL_VERSIONS)
    file(GLOB _versions LIST_DIRECTORIES true "${_store}/*")
else()
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${_root}/tools/sturdy_store.py" version --repo "${_root}"
                    OUTPUT_VARIABLE _version RESULT_VARIABLE _result OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _result EQUAL 0 OR NOT _version)
        message(FATAL_ERROR "Could not read the engine version.")
    endif()
    set(_versions "${_store}/${_version}")
endif()

set(_removed 0)
foreach(_version_dir IN LISTS _versions)
    if(NOT IS_DIRECTORY "${_version_dir}")
        continue()
    endif()
    get_filename_component(_name "${_version_dir}" NAME)
    if(_name STREQUAL "ccache")
        continue()
    endif()
    file(GLOB _entries LIST_DIRECTORIES true "${_version_dir}/*")
    foreach(_entry IN LISTS _entries)
        get_filename_component(_entry_name "${_entry}" NAME)
        if(NOT IS_DIRECTORY "${_entry}")
            continue()
        endif()
        if(NOT STURDY_CLEAN_SOURCES AND (_entry_name STREQUAL "sources" OR _entry_name STREQUAL "include"))
            continue()
        endif()
        message(STATUS "Removing ${_entry}")
        file(REMOVE_RECURSE "${_entry}")
        math(EXPR _removed "${_removed} + 1")
    endforeach()
endforeach()
message(STATUS "Removed ${_removed} cached SturdyEngine directories from ${_store}")
