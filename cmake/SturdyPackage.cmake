include_guard(GLOBAL)

# Applies the engine stack's effective build profile to one first-party target. CMake configurations
# are build-tree-wide, so a Debug product cannot give only its static-library dependencies a distinct
# CMAKE_BUILD_TYPE. Appending RelWithDebInfo's language flags after the active configuration flags is
# the supported target-level equivalent: -O/-g/NDEBUG override Debug or Release for this target while
# the executable and product code retain the profile the user selected. Dist already has its own
# shipping flags and must never be overridden. Packages opt in with sturdy_add_package(ENGINE_OPTIMIZED).
function(sturdy_apply_engine_optimized_profile target_name)
  get_target_property(_sturdy_target_type "${target_name}" TYPE)
  if(_sturdy_target_type STREQUAL "INTERFACE_LIBRARY")
    return()
  endif()

  foreach(_sturdy_language C CXX)
    separate_arguments(
      _sturdy_relwithdebinfo_options
      NATIVE_COMMAND
      "${CMAKE_${_sturdy_language}_FLAGS_RELWITHDEBINFO}"
    )
    foreach(_sturdy_option IN LISTS _sturdy_relwithdebinfo_options)
      target_compile_options("${target_name}" PRIVATE
        "$<$<AND:$<OR:$<CONFIG:Debug>,$<CONFIG:Release>>,$<COMPILE_LANGUAGE:${_sturdy_language}>>:${_sturdy_option}>"
      )
    endforeach()
  endforeach()
endfunction()

# file(GLOB) honoring STURDY_GLOB_CONFIGURE_DEPENDS, so every glob in the build re-checks (or does
# not) on the same switch. Results are sorted. Usage: sturdy_glob(<out> [RECURSE] <pattern>...)
function(sturdy_glob out_var)
  cmake_parse_arguments(GLOB "RECURSE" "" "" ${ARGN})
  set(_sturdy_glob_options)
  if(STURDY_GLOB_CONFIGURE_DEPENDS)
    list(APPEND _sturdy_glob_options CONFIGURE_DEPENDS)
  endif()
  if(GLOB_RECURSE)
    file(GLOB_RECURSE _matches ${_sturdy_glob_options} ${GLOB_UNPARSED_ARGUMENTS})
  else()
    file(GLOB _matches ${_sturdy_glob_options} ${GLOB_UNPARSED_ARGUMENTS})
  endif()
  list(SORT _matches)
  set(${out_var} ${_matches} PARENT_SCOPE)
endfunction()

# add_subdirectory() for every immediate child of <root> that has a CMakeLists.txt, so adding a package
# (or a demo) is just creating its directory. Order is alphabetical and must not matter: packages
# refer to each other only through Sturdy:: targets, which resolve at generate time.
# Usage: sturdy_add_subdirectories(<root> [EXCLUDE <dir-name>...])
function(sturdy_add_subdirectories root)
  cmake_parse_arguments(SUB "" "" "EXCLUDE" ${ARGN})
  sturdy_glob(_lists "${root}/*/CMakeLists.txt")
  foreach(_list IN LISTS _lists)
    cmake_path(GET _list PARENT_PATH _dir)
    cmake_path(GET _dir FILENAME _name)
    if(NOT _name IN_LIST SUB_EXCLUDE AND NOT _name MATCHES "^\\.")
      add_subdirectory("${_dir}")
    endif()
  endforeach()
endfunction()

# Per-OS / per-arch source trees. <out> receives every directory in DIRS that is NOT the one named
# <key> (matched on the last path component, so DIRS may be prefixed: GraphicsPlatform/Linux), ready
# for sturdy_add_package(EXCLUDE_SOURCE_DIRS). A key matching nothing is a configuration error.
# Usage: sturdy_inactive_dirs(<out> KEY <name> DIRS <dir>...)
function(sturdy_inactive_dirs out_var)
  cmake_parse_arguments(INACTIVE "" "KEY" "DIRS" ${ARGN})
  set(_inactive)
  set(_found FALSE)
  foreach(_dir IN LISTS INACTIVE_DIRS)
    cmake_path(GET _dir FILENAME _name)
    if(_name STREQUAL INACTIVE_KEY)
      set(_found TRUE)
    else()
      list(APPEND _inactive "${_dir}")
    endif()
  endforeach()
  if(NOT _found)
    message(FATAL_ERROR "No '${INACTIVE_KEY}' directory among: ${INACTIVE_DIRS}")
  endif()
  set(${out_var} ${_inactive} PARENT_SCOPE)
endfunction()

# sturdy_inactive_dirs() keyed on STURDY_OS. FreeBSD shares the Linux (POSIX) tree unless DIRS has a
# FreeBSD directory of its own.
function(sturdy_inactive_os_dirs out_var)
  cmake_parse_arguments(OS "" "" "DIRS" ${ARGN})
  set(_key "${STURDY_OS}")
  if(_key STREQUAL "FreeBSD" AND NOT "${OS_DIRS}" MATCHES "(^|;|/)FreeBSD(;|$)")
    set(_key Linux)
  endif()
  sturdy_inactive_dirs(_inactive KEY "${_key}" DIRS ${OS_DIRS})
  set(${out_var} ${_inactive} PARENT_SCOPE)
endfunction()

function(sturdy_add_package package_name)
  set(options EXECUTABLE ENGINE_OPTIMIZED)
  set(one_value_args ARCHIVE_TIMEOUT_SECONDS)
  set(multi_value_args
        SOURCES
        MODULES
        PUBLIC_DEPS
        PRIVATE_DEPS
        DEBUG_PUBLIC_DEPS
        DEBUG_PRIVATE_DEPS
        PUBLIC_DEFINES
        PRIVATE_DEFINES
        EXCLUDE_SOURCE_DIRS
    )
  cmake_parse_arguments(STURDY_PACKAGE
        "${options}"
        "${one_value_args}"
        "${multi_value_args}"
        ${ARGN}
    )

  if(STURDY_PACKAGE_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR
      "Unknown sturdy_add_package arguments for ${package_name}: "
      "${STURDY_PACKAGE_UNPARSED_ARGUMENTS}"
    )
  endif()

  # Never part of the package's own sources: its tests (see SturdyTests.cmake) and any nested
  # directory with a CMakeLists.txt of its own, which is a separate package/target.
  list(APPEND STURDY_PACKAGE_EXCLUDE_SOURCE_DIRS tests)
  sturdy_glob(_nested_lists RECURSE "${CMAKE_CURRENT_SOURCE_DIR}/*/CMakeLists.txt")
  foreach(_nested_list IN LISTS _nested_lists)
    cmake_path(GET _nested_list PARENT_PATH _nested_dir)
    list(APPEND STURDY_PACKAGE_EXCLUDE_SOURCE_DIRS "${_nested_dir}")
  endforeach()

  set(_sturdy_source_globs
        "${CMAKE_CURRENT_SOURCE_DIR}/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/*.cxx"
    )
  if(APPLE)
    # Objective-C++ (the Metal RHI backend), compiled with ARC; see the OBJCXX language enabled in the root CMakeLists.txt.
    list(APPEND _sturdy_source_globs "${CMAKE_CURRENT_SOURCE_DIR}/*.mm")
  endif()
  if(STURDY_INCLUDE_HEADERS_IN_TARGETS)
    list(APPEND _sturdy_source_globs
        "${CMAKE_CURRENT_SOURCE_DIR}/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/*.hh"
        "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/*.hxx"
    )
  endif()

  sturdy_glob(_auto_sources RECURSE ${_sturdy_source_globs})
  sturdy_glob(_auto_modules RECURSE
        "${CMAKE_CURRENT_SOURCE_DIR}/*.ixx"
        "${CMAKE_CURRENT_SOURCE_DIR}/*.cppm"
    )

  foreach(_source_list _auto_sources _auto_modules)
    set(_filtered_sources)
    foreach(_source IN LISTS ${_source_list})
      file(RELATIVE_PATH _source_relative
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${_source}"
      )
      file(TO_CMAKE_PATH "${_source_relative}" _source_relative)

      set(_excluded FALSE)
      foreach(_exclude_dir IN LISTS STURDY_PACKAGE_EXCLUDE_SOURCE_DIRS)
        if(IS_ABSOLUTE "${_exclude_dir}")
          file(RELATIVE_PATH _exclude_relative
            "${CMAKE_CURRENT_SOURCE_DIR}"
            "${_exclude_dir}"
          )
        else()
          set(_exclude_relative "${_exclude_dir}")
        endif()

        file(TO_CMAKE_PATH "${_exclude_relative}" _exclude_relative)
        string(REGEX REPLACE "^\\./" "" _exclude_relative
          "${_exclude_relative}"
        )
        string(REGEX REPLACE "/$" "" _exclude_relative
          "${_exclude_relative}"
        )
        if(_exclude_relative STREQUAL "")
          continue()
        endif()

        # Match _exclude_relative as a whole run of path segments occurring anywhere in
        # _source_relative (at "/" or string boundaries) — not just as a prefix from the package
        # root. Sources commonly live nested (e.g. src/Platform/Linux/...), so a bare directory
        # name like "Linux" must still exclude everything under it regardless of nesting depth.
        string(REGEX REPLACE "([.^$+*?()\\[\\]{}|\\\\])" "\\\\\\1" _exclude_escaped
          "${_exclude_relative}"
        )
        if(_source_relative MATCHES "(^|/)${_exclude_escaped}(/|$)")
          set(_excluded TRUE)
          break()
        endif()
      endforeach()

      if(NOT _excluded)
        list(APPEND _filtered_sources "${_source}")
      endif()
    endforeach()
    set(${_source_list} ${_filtered_sources})
  endforeach()

  set(_auto_module_interfaces)
  set(_auto_module_implementations)
  set(_sturdy_named_module_sources)
  foreach(_module IN LISTS _auto_modules)
    file(READ "${_module}" _module_contents LIMIT 4096)
    if(_module_contents MATCHES
        "(^|[\r\n])[ \t]*export[ \t]+module[ \t]+")
      list(APPEND _auto_module_interfaces "${_module}")
      list(APPEND _sturdy_named_module_sources "${_module}")
    else()
      list(APPEND _auto_module_implementations "${_module}")
      if(_module_contents MATCHES
          "(^|[\r\n])[ \t]*module[ \t]+[A-Za-z_][A-Za-z0-9_.:]*[ \t]*;")
        list(APPEND _sturdy_named_module_sources "${_module}")
      endif()
    endif()
  endforeach()

  foreach(_source IN LISTS _auto_sources STURDY_PACKAGE_SOURCES)
    if(_source MATCHES "\\.(cc|cpp|cxx)$")
      file(READ "${_source}" _source_contents LIMIT 4096)
      if(_source_contents MATCHES
          "(^|[\r\n])[ \t]*module[ \t]+[A-Za-z_][A-Za-z0-9_.:]*[ \t]*;")
        list(APPEND _sturdy_named_module_sources "${_source}")
      endif()
    endif()
  endforeach()
  list(REMOVE_DUPLICATES _sturdy_named_module_sources)

  set(_all_sources
    ${_auto_sources}
    ${_auto_module_implementations}
    ${STURDY_PACKAGE_SOURCES}
  )
  set(_all_modules ${_auto_module_interfaces} ${STURDY_PACKAGE_MODULES})
  list(REMOVE_DUPLICATES _all_sources)
  list(REMOVE_DUPLICATES _all_modules)

  # Module mode: the package's sources are compiled from stitched copies that `import` the engine packages (tools/modstitch.py), next to a
  # generated module interface. Header mode compiles the very same files as they are.
  set(_sturdy_module_interface)
  if(STURDY_MODULES AND package_name IN_LIST STURDY_MODULE_PACKAGES)
    set(_sturdy_module_deps)
    foreach(_dep IN LISTS STURDY_PACKAGE_PUBLIC_DEPS STURDY_PACKAGE_PRIVATE_DEPS)
      string(REGEX REPLACE "^Sturdy::" "" _dep "${_dep}")
      if(_dep IN_LIST STURDY_MODULE_PACKAGES)
        list(APPEND _sturdy_module_deps "${_dep}")
      endif()
    endforeach()
    sturdy_module_stitch_sources("${package_name}" _all_sources _sturdy_module_interface "${STURDY_PACKAGE_EXCLUDE_SOURCE_DIRS}" "${_sturdy_module_deps}")
    list(APPEND _sturdy_named_module_sources ${_sturdy_module_interface})
    list(APPEND _all_modules ${_sturdy_module_interface})
  endif()

  # Every library carries a function that says which engine build it came from: `sturdy_<package>_version()`. Generated, so a package cannot
  # forget it, and outside the package's src tree, so module mode does not stitch it. Skipped for executables.
  if(NOT STURDY_PACKAGE_EXECUTABLE AND _all_sources)
    string(TOLOWER "${package_name}" _sturdy_version_symbol)
    set(_sturdy_version_source "${CMAKE_BINARY_DIR}/generated/version/${package_name}Version.cpp")
    file(CONFIGURE OUTPUT "${_sturdy_version_source}" @ONLY CONTENT
"// Generated by cmake/SturdyPackage.cmake. The version of the SturdyEngine this @package_name@ library was built from.
extern \"C\" const char *sturdy_@_sturdy_version_symbol@_version(void) { return \"@STURDY_VERSION_STRING@\"; }
")
    list(APPEND _all_sources "${_sturdy_version_source}")
  endif()

  set(_compile_sources)
  foreach(_source IN LISTS _all_sources)
    if(_source MATCHES "\\.(c|cc|cpp|cxx|cppm|ixx)$")
      list(APPEND _compile_sources "${_source}")
    endif()
  endforeach()

  if(_compile_sources OR _all_modules)
    if(STURDY_PACKAGE_EXECUTABLE)
      add_executable("${package_name}" ${_all_sources})
      sturdy_apply_self_contained("${package_name}")
    elseif(STURDY_BUILD_SHARED_LIBS)
      add_library("${package_name}" SHARED ${_all_sources})
    else()
      add_library("${package_name}" STATIC ${_all_sources})
    endif()

    if(APPLE)
      target_compile_options("${package_name}" PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
    endif()

    # Only module mode (cmake/SturdyModules.cmake) has module interface or import translation units, and only for the packages it converts.
    # Everywhere else the P1689 pre-scan stays off: it cannot discover anything, and on Ninja it adds avoidable dyndep state to the build.
    set(_sturdy_package_scan_for_modules OFF)
    if(_sturdy_module_interface)
      set(_sturdy_package_scan_for_modules ON) # module mode: the stitched sources import the generated interface
    endif()
    set_target_properties("${package_name}" PROPERTIES
            ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
            CXX_SCAN_FOR_MODULES ${_sturdy_package_scan_for_modules}
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
            OPTIMIZE_DEPENDENCIES ON
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        )

    if(STURDY_PACKAGE_ARCHIVE_TIMEOUT_SECONDS)
      if(NOT STURDY_PACKAGE_ARCHIVE_TIMEOUT_SECONDS MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR
          "${package_name}: ARCHIVE_TIMEOUT_SECONDS must be a positive integer or omitted."
        )
      endif()
      if(STURDY_PACKAGE_EXECUTABLE OR STURDY_BUILD_SHARED_LIBS)
        message(FATAL_ERROR
          "${package_name}: ARCHIVE_TIMEOUT_SECONDS is only supported for static libraries."
        )
      endif()

      # CMake has no public target-level archive launcher. RULE_LAUNCH_LINK is the only Ninja
      # hook that wraps each archive subcommand without changing archive rules for dependencies.
      if(CMAKE_HOST_WIN32 AND STURDY_OS STREQUAL "Windows")
        set(_sturdy_archive_timeout_script "${CMAKE_SOURCE_DIR}/cmake/RunWithTimeout.ps1")
        set_property(TARGET "${package_name}" PROPERTY RULE_LAUNCH_LINK
          "powershell.exe -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"${_sturdy_archive_timeout_script}\" -TimeoutSeconds ${STURDY_PACKAGE_ARCHIVE_TIMEOUT_SECONDS}"
        )
      elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" AND STURDY_OS STREQUAL "Linux")
        find_program(_sturdy_archive_timeout_executable NAMES timeout NO_CACHE)
        if(NOT _sturdy_archive_timeout_executable)
          message(FATAL_ERROR
            "${package_name}: ARCHIVE_TIMEOUT_SECONDS on Linux requires the 'timeout' utility (normally provided by GNU coreutils)."
          )
        endif()
        set_property(TARGET "${package_name}" PROPERTY RULE_LAUNCH_LINK
          "\"${_sturdy_archive_timeout_executable}\" --kill-after=5s ${STURDY_PACKAGE_ARCHIVE_TIMEOUT_SECONDS}s"
        )
      else()
        # The guard below exists for a specific, observed archiver-hang on native Windows/Linux
        # hosts (see STURDY_STATIC_ARCHIVE_TIMEOUT_SECONDS's own doc comment in the top-level
        # CMakeLists.txt); it has never been exercised against, and there is no evidence it applies
        # to, any other host/target combination -- cross-compiling to Emscripten's emar included.
        # Rather than block configuration entirely on every other platform, the guard is simply
        # skipped there: an unguarded archive step is exactly what every platform already got before
        # this option existed.
        message(STATUS
          "${package_name}: ARCHIVE_TIMEOUT_SECONDS is only implemented for native Windows and Linux static libraries; skipping the guard for this target/host combination."
        )
      endif()
    endif()

    # Clang ThinLTO currently miscompiles some C++20 named-module TUs in Dist: objects that cross
    # module boundaries can corrupt the process heap before the first spdlog allocation. Keep IPO/LTO
    # enabled globally, but compile named-module translation units as native objects so LTO still covers
    # ordinary .cpp/.cxx files and third-party code.
    if(STURDY_ENABLE_LTO AND CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND _sturdy_named_module_sources)
      set_property(SOURCE ${_sturdy_named_module_sources} APPEND PROPERTY
        COMPILE_OPTIONS "$<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:Dist>>:-fno-lto>"
      )
    endif()

    # thirdparty/licenses/ is regenerated (and gitignored), so make sure it's populated before
    # this target's compiler invocations rather than only when CMake happens to reconfigure.
    add_dependencies("${package_name}" sturdy_collect_licenses)

    if(_sturdy_module_interface)
      # Public: the module packages that depend on this one import its modules. Dependents that are not converted keep including headers
      # and never scan (CXX_SCAN_FOR_MODULES is per target).
      list(REMOVE_ITEM _all_modules ${_sturdy_module_interface})
      target_sources("${package_name}"
                PUBLIC
                    FILE_SET sturdy_generated_cxx_modules TYPE CXX_MODULES BASE_DIRS "${CMAKE_BINARY_DIR}/modules" FILES
                        ${_sturdy_module_interface}
            )
      # `import std.compat;` in every stitched source: CMake builds the std modules from libc++'s sources for this target.
      # OPTIMIZE_DEPENDENCIES (set above) makes CMake drop the std modules from the target's build-order dependencies, so the objects that
      # `import std.compat` would compile before the BMI exists.
      set_target_properties("${package_name}" PROPERTIES CXX_MODULE_STD ON OPTIMIZE_DEPENDENCIES OFF)
    endif()
    if(_all_modules)
      target_sources("${package_name}"
                PUBLIC
                    FILE_SET sturdy_cxx_modules TYPE CXX_MODULES FILES
                        ${_all_modules}
            )
    endif()

    target_include_directories("${package_name}"
            PUBLIC
                "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
                "$<INSTALL_INTERFACE:include>"
            PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}"
        )
  else()
    add_library("${package_name}" INTERFACE)
    target_include_directories("${package_name}"
            INTERFACE
                "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
                "$<INSTALL_INTERFACE:include>"
        )
    message(STATUS
      "${package_name}: no compile sources found; "
      "creating an INTERFACE target for now."
    )
  endif()

  if(NOT (STURDY_PACKAGE_EXECUTABLE AND _compile_sources))
    add_library("Sturdy::${package_name}" ALIAS "${package_name}")
  endif()

  set(_sturdy_engine_optimized)
  if(STURDY_PACKAGE_ENGINE_OPTIMIZED)
    set(_sturdy_engine_optimized ENGINE_OPTIMIZED)
  endif()
  sturdy_configure_package_target("${package_name}"
        ${_sturdy_engine_optimized}
        PUBLIC_DEPS ${STURDY_PACKAGE_PUBLIC_DEPS}
        PRIVATE_DEPS ${STURDY_PACKAGE_PRIVATE_DEPS}
        DEBUG_PUBLIC_DEPS ${STURDY_PACKAGE_DEBUG_PUBLIC_DEPS}
        DEBUG_PRIVATE_DEPS ${STURDY_PACKAGE_DEBUG_PRIVATE_DEPS}
        PUBLIC_DEFINES ${STURDY_PACKAGE_PUBLIC_DEFINES}
        PRIVATE_DEFINES ${STURDY_PACKAGE_PRIVATE_DEFINES}
    )
  if(STURDY_PACKAGE_ENGINE_OPTIMIZED)
    sturdy_apply_engine_optimized_profile("${package_name}")
  endif()
  sturdy_enable_static_dead_stripping("${package_name}")

  if(STURDY_PACKAGE_EXECUTABLE AND _compile_sources)
    set(_sturdy_debuggable_path
      "${CMAKE_BINARY_DIR}/bin/${package_name}.exe"
    )

    add_custom_command(TARGET "${package_name}" POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory
              "${CMAKE_BINARY_DIR}/bin"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
              "$<TARGET_FILE:${package_name}>"
              "${_sturdy_debuggable_path}"
            VERBATIM
        )

    # DirectStorage ships as two DLLs (dstorage.dll + its own dstoragecore.dll dependency) that
    # must sit next to any executable that transitively links Sturdy::Core on Windows -- see
    # sturdy_fetch_directstorage()'s own doc comment for why both are required. Centralized here
    # (rather than in every product's own CMakeLists.txt) so it automatically covers every demo/
    # test executable this function builds, present or future.
    if(STURDY_OS STREQUAL "Windows" AND TARGET Sturdy::DirectStorage)
      get_target_property(_sturdy_dstorage_dll Sturdy::DirectStorage STURDY_DIRECTSTORAGE_DLL)
      get_target_property(_sturdy_dstorage_core_dll Sturdy::DirectStorage STURDY_DIRECTSTORAGE_CORE_DLL)
      if(_sturdy_dstorage_dll AND _sturdy_dstorage_core_dll)
        add_custom_command(TARGET "${package_name}" POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                  "${_sturdy_dstorage_dll}"
                  "${_sturdy_dstorage_core_dll}"
                  "$<TARGET_FILE_DIR:${package_name}>"
                VERBATIM
            )
      endif()
    endif()

    # Generic runtime-DLL copy for every SHARED library actually in this target's link graph. Not
    # needed for Slang today -- sturdy_fetch_slang() forces SLANG_LIB_TYPE=STATIC precisely so no
    # slang-compiler.dll exists to copy in the first place -- but kept as a general safety net for
    # any dependency that does produce a real CMake SHARED target (unlike the DirectStorage copy
    # above, a bare extracted NuGet .lib/.dll pair CMake has no target-level knowledge of): the
    # generic $<TARGET_RUNTIME_DLLS:...> generator expression (CMake's own recommended mechanism
    # for exactly this) finds those without hardcoding any dependency-internal target names.
    #
    # $<TARGET_RUNTIME_DLLS:...> is empty on an all-static build like this one's default, and
    # `cmake -E copy_if_different <files...> <dest>` errors with no <files...> at all -- the
    # $<IF:...> below swaps in the `true` no-op subcommand for that case (which, unlike
    # copy_if_different, tolerates and ignores the dangling <dest> argument) rather than skipping
    # the whole COMMAND, since COMMAND_EXPAND_LISTS does not drop an empty-list COMMAND for us.
    add_custom_command(TARGET "${package_name}" POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E "$<IF:$<BOOL:$<TARGET_RUNTIME_DLLS:${package_name}>>,copy_if_different,true>"
              "$<TARGET_RUNTIME_DLLS:${package_name}>"
              "$<TARGET_FILE_DIR:${package_name}>"
            COMMAND_EXPAND_LISTS
            VERBATIM
        )

    set_target_properties("${package_name}" PROPERTIES
            VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            XCODE_SCHEME_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        )

    add_custom_target("run_${package_name}"
            COMMAND "$<TARGET_FILE:${package_name}>"
            DEPENDS "${package_name}"
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            USES_TERMINAL
            VERBATIM
        )
  endif()
endfunction()

function(sturdy_configure_package_target target_name)
  set(options ENGINE_OPTIMIZED)
  set(one_value_args)
  set(multi_value_args
        PUBLIC_DEPS
        PRIVATE_DEPS
        DEBUG_PUBLIC_DEPS
        DEBUG_PRIVATE_DEPS
        PUBLIC_DEFINES
        PRIVATE_DEFINES
    )
  cmake_parse_arguments(STURDY_TARGET
        "${options}"
        "${one_value_args}"
        "${multi_value_args}"
        ${ARGN}
    )

  get_target_property(_target_type "${target_name}" TYPE)
  if(_target_type STREQUAL "INTERFACE_LIBRARY")
    set(_public_scope INTERFACE)
    set(_private_scope INTERFACE)
  else()
    set(_public_scope PUBLIC)
    set(_private_scope PRIVATE)

    sturdy_enable_warnings("${target_name}")
  endif()

  target_link_libraries("${target_name}"
        ${_public_scope}
            ${STURDY_TARGET_PUBLIC_DEPS}
        ${_private_scope}
            ${STURDY_TARGET_PRIVATE_DEPS}
    )

  foreach(_debug_dep IN LISTS STURDY_TARGET_DEBUG_PUBLIC_DEPS)
    target_link_libraries("${target_name}"
      ${_public_scope}
        "$<$<CONFIG:Debug>:${_debug_dep}>"
    )
  endforeach()

  foreach(_debug_dep IN LISTS STURDY_TARGET_DEBUG_PRIVATE_DEPS)
    target_link_libraries("${target_name}"
      ${_private_scope}
        "$<$<CONFIG:Debug>:${_debug_dep}>"
    )
  endforeach()

  set(_sturdy_debug_definition "$<$<CONFIG:Debug>:DEBUG>")
  if(STURDY_TARGET_ENGINE_OPTIMIZED)
    # The engine stack is compiled with RelWithDebInfo flags even while a consuming product is Debug,
    # so DEBUG would incorrectly enable debug-only behavior (notably Vulkan validation) in optimized
    # engine code. RelWithDebInfo's own -DNDEBUG flag is added by sturdy_apply_engine_optimized_profile.
    set(_sturdy_debug_definition)
  endif()

  target_compile_definitions("${target_name}"
        ${_public_scope}
            ${STURDY_TARGET_PUBLIC_DEFINES}
            ${_sturdy_debug_definition}
            # STURDY_DIST marks a shipping build (Release-optimized, no console). It is defined ONLY for the
            # Dist configuration — a plain Release build is optimized but keeps STURDY_DIST undefined, so it
            # still gets the console main(). On Windows this gates the WinMain entry point.
            "$<$<CONFIG:Dist>:STURDY_DIST>"
            # Forces the Windows GUI (WinMain) entry point regardless of configuration.
            "$<$<BOOL:${SFT_USE_WINMAIN}>:SFT_USE_WINMAIN>"
        ${_private_scope}
            ${STURDY_TARGET_PRIVATE_DEFINES}
    )
endfunction()

function(sturdy_enable_static_dead_stripping target_name)
  if(NOT STURDY_ENABLE_STATIC_DEAD_STRIPPING OR STURDY_BUILD_SHARED_LIBS)
    return()
  endif()

  get_target_property(_target_type "${target_name}" TYPE)
  if(_target_type STREQUAL "INTERFACE_LIBRARY" OR
     _target_type STREQUAL "SHARED_LIBRARY" OR
     _target_type STREQUAL "MODULE_LIBRARY")
    return()
  endif()

  if(MSVC)
    set(_sturdy_section_options /Gy /Gw)
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(_sturdy_section_options -ffunction-sections -fdata-sections)
  else()
    message(WARNING
      "Static dead stripping is enabled, but ${CMAKE_CXX_COMPILER_ID} "
      "has no configured section-emission policy."
    )
    return()
  endif()

  # The dead-stripping *linker* flag depends on which linker actually runs, not which compiler
  # frontend invoked it: Clang targeting Windows still drives lld-link (a COFF linker), not a
  # GNU-style one, so it needs the MSVC spelling even though CMAKE_CXX_COMPILER_ID reads "Clang"
  # there (that mismatch is what previously sent lld-link an unrecognized "--gc-sections").
  if(STURDY_OS STREQUAL "Windows")
    set(_sturdy_dead_strip_link_option "LINKER:/OPT:REF")
  elseif(STURDY_OS STREQUAL "MacOS")
    set(_sturdy_dead_strip_link_option "LINKER:-dead_strip")
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(_sturdy_dead_strip_link_option "LINKER:--gc-sections")
  else()
    message(WARNING
      "Static dead stripping is enabled, but ${CMAKE_CXX_COMPILER_ID} on ${STURDY_OS} "
      "has no configured linker policy."
    )
    return()
  endif()

  target_compile_options("${target_name}" PRIVATE ${_sturdy_section_options})
  if(_target_type STREQUAL "EXECUTABLE")
    target_link_options(
      "${target_name}"
      PRIVATE "${_sturdy_dead_strip_link_option}"
    )
  else()
    # Static archives do not perform a link step. Propagate section GC to
    # the final consumer instead of forcing whole-archive semantics.
    target_link_options(
      "${target_name}"
      INTERFACE "${_sturdy_dead_strip_link_option}"
    )
  endif()
endfunction()

function(sturdy_enable_warnings target_name)
  if(MSVC)
    target_compile_options("${target_name}" PRIVATE /W4)
    if(STURDY_WARNINGS_AS_ERRORS)
      target_compile_options("${target_name}" PRIVATE /WX)
    endif()
  else()
    target_compile_options("${target_name}" PRIVATE -Wall -Wextra -Wpedantic)
    if(STURDY_WARNINGS_AS_ERRORS)
      target_compile_options("${target_name}" PRIVATE -Werror)
    endif()
  endif()
endfunction()

# Executable composition root for a product: links Runtime and one GameLogic package and applies the
# per-platform entry-point plumbing every such host needs. Extra per-host settings go on the target
# afterwards. Usage: sturdy_add_host_executable(<name> <GameLogic package>)

# Exports an executable's symbols to the dynamic symbol table so runtime stack traces can name functions (see STURDY_EXPORT_SYMBOLS in the
# root CMakeLists.txt). Linux/FreeBSD use --export-dynamic; Apple's linker spells it -export_dynamic. Windows and WebAssembly need nothing.
# Usage: sturdy_export_symbols(<executable target>)
function(sturdy_export_symbols target)
  if(NOT STURDY_EXPORT_SYMBOLS)
    return()
  endif()
  if(APPLE)
    target_link_options("${target}" PRIVATE "LINKER:-export_dynamic")
  elseif(UNIX AND NOT EMSCRIPTEN)
    target_link_options("${target}" PRIVATE "LINKER:--export-dynamic")
  endif()
endfunction()

function(sturdy_add_host_executable name game_logic)
  sturdy_add_package("${name}"
    EXECUTABLE
    PUBLIC_DEPS
      Sturdy::Foundation
      Sturdy::Runtime
      "Sturdy::${game_logic}"
  )

  sturdy_export_symbols("${name}")

  if(WIN32)
    # Foundation's WinMain command-line tokenizer currently uses CommandLineToArgvW.
    target_link_libraries("${name}" PRIVATE Shell32)
    target_link_options("${name}" PRIVATE
      "$<$<OR:$<CONFIG:Dist>,$<BOOL:${SFT_USE_WINMAIN}>>:LINKER:/subsystem:windows>")
  endif()

  if(UNIX AND NOT APPLE AND STURDY_BUILD_GLFW_WINDOW_PROVIDER)
    # SDL3 and GLFW both vendor generated Wayland protocol symbols when both providers are selected.
    target_link_options("${name}" PRIVATE "LINKER:--allow-multiple-definition")
  endif()
endfunction()
