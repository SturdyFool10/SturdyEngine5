include_guard(GLOBAL)

# One static library for the whole engine: lib/libSturdyEngine.a holds every package archive and every third-party static library beneath them
# (Slang, SDL, Boost's compiled parts, audio codecs, ...), merged. A project that consumes the engine as a binary links this one archive plus the
# system libraries listed in lib/SturdyEngine.system-libs.txt, instead of ~20 archives in a fragile order. Needs lld (its dependency file lists the
# archives of a link, which is how the merge knows the transitive closure without re-implementing CMake's).
option(STURDY_BUILD_MERGED_ARCHIVE "Build lib/libSturdyEngine.a, the engine and its dependencies merged into one static library." ON)

function(sturdy_add_merged_engine_archive)
    # A shared build has one thing worth publishing for other languages: the C ABI library (FFI), as `libsturdy.so` / `sturdy.dll` / `libsturdy.dylib`,
    # which the Python, Java and C# bindings find in the store (FFI/bindings).
    if(STURDY_BUILD_SHARED_LIBS AND STURDY_PUBLISH_TO_STORE AND TARGET FFI)
        string(TOLOWER "${STURDY_OS}" _store_os)
        sturdy_store_config_dir(_store_config_dir)
        add_custom_target(SturdyEnginePublish ALL
            COMMAND "${Python3_EXECUTABLE}" "${STURDY_STORE_TOOL}" publish --repo "${STURDY_ENGINE_ROOT}" --cfg-dir "${_store_config_dir}"
                    --shared-library "$<TARGET_FILE:FFI>" --os "${_store_os}"
            DEPENDS FFI
            COMMENT "Publishing the SturdyEngine ${STURDY_VERSION_STRING} C ABI library to ${_store_config_dir}"
            VERBATIM)
        return()
    endif()
    if(NOT STURDY_BUILD_MERGED_ARCHIVE OR STURDY_BUILD_SHARED_LIBS OR NOT STURDY_OS STREQUAL "Linux" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT STURDY_USE_LLD)
        return()
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    string(TOLOWER "${STURDY_OS}" _store_os)

    set(_roots Engine Runtime ApplicationHost CxxApi FFI WindowManager WindowManagerGLFW Renderer Core)
    set(_links)
    foreach(_root IN LISTS _roots)
        if(TARGET ${_root})
            list(APPEND _links ${_root})
        endif()
    endforeach()

    add_executable(SturdyEngineProbe EXCLUDE_FROM_ALL "${STURDY_ENGINE_ROOT}/cmake/archive/probe.cpp")
    target_link_libraries(SturdyEngineProbe PRIVATE ${_links})
    set_target_properties(SturdyEngineProbe PROPERTIES CXX_SCAN_FOR_MODULES OFF RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/archive")
    set(_depfile "${CMAKE_BINARY_DIR}/archive/SturdyEngineProbe.link-inputs")
    target_link_options(SturdyEngineProbe PRIVATE "-Wl,--print-archive-stats=${_depfile}")
    sturdy_apply_self_contained(SturdyEngineProbe)

    set(_archive "${CMAKE_BINARY_DIR}/lib/libSturdyEngine.a")
    set(_system_libs "${CMAKE_BINARY_DIR}/lib/SturdyEngine.system-libs.txt")
    set(_runtime_libs "${CMAKE_BINARY_DIR}/lib/SturdyEngine.runtime-libs.txt")
    add_custom_command(
        OUTPUT "${_archive}" "${_system_libs}" "${_runtime_libs}"
        COMMAND "${Python3_EXECUTABLE}" "${STURDY_ENGINE_ROOT}/tools/merge_archive.py"
                --depfile "${_depfile}" --output "${_archive}" --link-libs-out "${_system_libs}" --runtime-libs-out "${_runtime_libs}" --ar "${CMAKE_AR}"
        DEPENDS SturdyEngineProbe "${STURDY_ENGINE_ROOT}/tools/merge_archive.py"
        COMMENT "Merging the engine and its dependencies into libSturdyEngine.a"
        VERBATIM)
    add_custom_target(SturdyEngineArchive ALL DEPENDS "${_archive}")

    # Published into the store: the archive (hard-linked, not copied), the engine's headers, the system libraries, a find_package config and a marker
    # that says which sources this build was made from. Nothing is copied unless STURDY_PUBLISH_TO_STORE is on (the store tool turns it on when it
    # drives the build for another project or for Rust).
    if(STURDY_PUBLISH_TO_STORE)
        sturdy_store_config_dir(_store_config_dir)
        add_custom_target(SturdyEnginePublish ALL
            COMMAND "${Python3_EXECUTABLE}" "${STURDY_STORE_TOOL}" publish --repo "${STURDY_ENGINE_ROOT}" --cfg-dir "${_store_config_dir}"
                    --archive "${_archive}" --system-libs "${_system_libs}" --runtime-libs "${_runtime_libs}" --compile-commands "${CMAKE_BINARY_DIR}/compile_commands.json"
                    --os "${_store_os}"
            DEPENDS SturdyEngineArchive
            COMMENT "Publishing SturdyEngine ${STURDY_VERSION_STRING} to ${_store_config_dir}"
            VERBATIM)
    endif()

    # In-tree proof that the merged archive is complete: a program linked against nothing else.
    add_executable(SturdyEngineArchiveConsumer EXCLUDE_FROM_ALL "${STURDY_ENGINE_ROOT}/cmake/archive/consumer.cpp")
    add_dependencies(SturdyEngineArchiveConsumer SturdyEngineArchive)
    target_include_directories(SturdyEngineArchiveConsumer PRIVATE "${STURDY_ENGINE_ROOT}/Foundation/src")
    target_compile_definitions(SturdyEngineArchiveConsumer PRIVATE SPDLOG_COMPILED_LIB SPDLOG_FMT_EXTERNAL)
    get_target_property(_fmt_inc fmt INTERFACE_INCLUDE_DIRECTORIES)
    get_target_property(_spdlog_inc spdlog INTERFACE_INCLUDE_DIRECTORIES)
    target_include_directories(SturdyEngineArchiveConsumer SYSTEM PRIVATE ${_fmt_inc} ${_spdlog_inc})
    target_link_libraries(SturdyEngineArchiveConsumer PRIVATE "${_archive}" pthread dl)
    sturdy_apply_self_contained(SturdyEngineArchiveConsumer)
    set_target_properties(SturdyEngineArchiveConsumer PROPERTIES CXX_SCAN_FOR_MODULES OFF)
    if(STURDY_TESTS_ENABLED)
        add_test(NAME SturdyEngineArchiveLinkTest
                 COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --target SturdyEngineArchiveConsumer)
        add_test(NAME SturdyEngineArchiveRunTest COMMAND SturdyEngineArchiveConsumer)
        set_tests_properties(SturdyEngineArchiveRunTest PROPERTIES DEPENDS SturdyEngineArchiveLinkTest)
    endif()
endfunction()
