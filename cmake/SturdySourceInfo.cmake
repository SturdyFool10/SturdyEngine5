include_guard(GLOBAL)

# Makes a library report which sources it was built from. tools/sturdy_store.py writes a small translation unit on every build (git-source): the hash of
# the tree a commit of the sources would contain (the same for the same contents, committed or not), the HEAD commit, whether they differ, and a fixed
# marker string a tool can read out of the built archive. The file is rewritten only when its contents change, so an unchanged tree rebuilds nothing.
function(sturdy_add_source_info target)
    set(_out "${CMAKE_BINARY_DIR}/generated/source-info/${target}SourceInfo.cpp")
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${STURDY_STORE_TOOL}" git-source --repo "${STURDY_ENGINE_ROOT}" --output "${_out}" RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "Could not write ${_out} (tools/sturdy_store.py git-source failed)")
    endif()
    add_custom_target(${target}SourceInfo
        COMMAND "${Python3_EXECUTABLE}" "${STURDY_STORE_TOOL}" git-source --repo "${STURDY_ENGINE_ROOT}" --output "${_out}"
        BYPRODUCTS "${_out}"
        COMMENT ""
        VERBATIM)
    add_dependencies(${target} ${target}SourceInfo)
    target_sources(${target} PRIVATE "${_out}")
    # Not a module unit and not part of the package's sources: nothing for the module scanner to read, and nothing to stitch.
    set_source_files_properties("${_out}" PROPERTIES GENERATED TRUE CXX_SCAN_FOR_MODULES OFF)
endfunction()
