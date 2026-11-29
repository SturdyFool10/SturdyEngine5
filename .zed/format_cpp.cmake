cmake_minimum_required(VERSION 3.20)

get_filename_component(_script_dir "${CMAKE_CURRENT_LIST_FILE}" DIRECTORY)
get_filename_component(_root "${_script_dir}/.." ABSOLUTE)

find_program(CLANG_FORMAT_EXECUTABLE NAMES clang-format)
if(NOT CLANG_FORMAT_EXECUTABLE)
    message(FATAL_ERROR "clang-format was not found in PATH. Install clang-format or launch the editor from a shell where clang-format is available.")
endif()

set(_patterns
    "*.c"
    "*.cc"
    "*.cpp"
    "*.cxx"
    "*.h"
    "*.hh"
    "*.hpp"
    "*.hxx"
    "*.ipp"
    "*.ixx"
    "*.cppm"
    "*.ccm"
    "*.cxxm"
)

# Only the project's own sources. With git, that is exactly what git considers part of the project (tracked files and new files that are not ignored),
# so build trees, the dependency cache (.cache), cargo's target directory and every other ignored directory are never touched. Without git the
# directories that hold generated or third-party code are skipped by name.
set(_files)
find_program(_git NAMES git)
set(_listed FALSE)
if(_git AND EXISTS "${_root}/.git")
    set(_git_patterns)
    foreach(_pattern IN LISTS _patterns)
        list(APPEND _git_patterns ":(glob)**/${_pattern}")
    endforeach()
    execute_process(
        COMMAND "${_git}" -C "${_root}" ls-files --cached --others --exclude-standard -- ${_git_patterns}
        OUTPUT_VARIABLE _listing
        RESULT_VARIABLE _listing_result
    )
    if(_listing_result EQUAL 0)
        # One path per line (a source file whose name holds a newline or a semicolon is not something this project has).
        string(REPLACE "\n" ";" _listing "${_listing}")
        foreach(_relative IN LISTS _listing)
            if(_relative AND EXISTS "${_root}/${_relative}")
                list(APPEND _files "${_root}/${_relative}")
            endif()
        endforeach()
        set(_listed TRUE)
    endif()
endif()
if(NOT _listed)
    foreach(_pattern IN LISTS _patterns)
        file(GLOB_RECURSE _matched "${_root}/${_pattern}")
        list(APPEND _files ${_matched})
    endforeach()
endif()

list(REMOVE_DUPLICATES _files)

# Vendored or generated code that is part of the repository must not be reformatted either.
set(_format_files)
foreach(_file IN LISTS _files)
    file(RELATIVE_PATH _relative "${_root}" "${_file}")

    if(_relative MATCHES "^(\\.git|\\.lore|\\.cache|build[^/]*|out|cmake-build-[^/]*|thirdparty|Rust/target|node_modules)(/|$)")
        continue()
    endif()

    list(APPEND _format_files "${_file}")
endforeach()

if(NOT _format_files)
    message(STATUS "No C++ files found to format.")
    return()
endif()

# In batches: a command line cannot hold every file of a repository this size.
list(LENGTH _format_files _total)
set(_start 0)
while(_start LESS _total)
    math(EXPR _count "${_total} - ${_start}")
    if(_count GREATER 200)
        set(_count 200)
    endif()
    list(SUBLIST _format_files ${_start} ${_count} _batch)
    execute_process(
        COMMAND "${CLANG_FORMAT_EXECUTABLE}" -i --style=file ${_batch}
        WORKING_DIRECTORY "${_root}"
        RESULT_VARIABLE _result
    )
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "clang-format failed with exit code ${_result}.")
    endif()
    math(EXPR _start "${_start} + ${_count}")
endwhile()

list(LENGTH _format_files _format_file_count)
message(STATUS "Formatted ${_format_file_count} C++ files.")
