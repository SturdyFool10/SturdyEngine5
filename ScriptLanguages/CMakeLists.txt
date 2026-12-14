# Sturdy.ScriptLanguages -- Lua, JavaScript and Python as languages for the engine's script system (Engine/Script.hpp). Each is optional and pays only
# for itself: built only when its option is ON, linked only into programs that register it, started only when a script in it loads. See
# src/ScriptLanguages/ScriptLanguages.hpp and plans/scripting-languages.md.
option(STURDY_SCRIPT_LUA "Build the Lua script language (Lua 5.4, vendored: about 0.3 MB in a program that registers it)." OFF)
option(STURDY_SCRIPT_JAVASCRIPT "Build the JavaScript script language (QuickJS-ng, vendored: about 1 MB in a program that registers it)." OFF)
option(STURDY_SCRIPT_PYTHON "Build the Python script language. Nothing is linked: libpython is opened at run time, only when a Python script loads." ON)
option(STURDY_SCRIPT_DOTNET "Build the .NET script language. Nothing is linked: hostfxr is opened at run time, only when a .NET script loads. Needs the .NET SDK to build the managed half." OFF)
option(STURDY_SCRIPT_JAVA "Build the Java script language. Nothing is linked: libjvm is opened at run time, only when a Java script loads. Needs a JDK (jni.h and javac) to build." OFF)

set(_sturdy_script_excluded)
set(_sturdy_script_definitions)
foreach(_language IN ITEMS Lua JavaScript Python Java DotNet)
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

# Java: the engine's side of a Java script is a few classes (dev.sturdy.script.*) compiled here; the JNI header is needed to build the adapter, the JVM itself
# only at run time.
set(_sturdy_java_defines)
set(_sturdy_java_include)
if(STURDY_SCRIPT_JAVA)
    find_package(JNI REQUIRED)
    find_package(Java REQUIRED COMPONENTS Development)
    set(_java_runtime_dir "${CMAKE_CURRENT_BINARY_DIR}/java_runtime")
    file(GLOB _java_runtime_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ScriptLanguages/Java/dev/sturdy/script/*.java")
    add_custom_command(OUTPUT "${_java_runtime_dir}/dev/sturdy/script/Runner.class"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_java_runtime_dir}"
        COMMAND ${Java_JAVAC_EXECUTABLE} -d "${_java_runtime_dir}" ${_java_runtime_sources}
        DEPENDS ${_java_runtime_sources}
        COMMENT "Compiling the Java script runtime classes")
    add_custom_target(ScriptLanguagesJavaRuntime ALL DEPENDS "${_java_runtime_dir}/dev/sturdy/script/Runner.class")
    get_filename_component(_java_home "${JAVA_JVM_LIBRARY}" DIRECTORY)
    list(APPEND _sturdy_java_defines "STURDY_JAVA_RUNTIME_CLASSES=\"${_java_runtime_dir}\"")
    list(APPEND _sturdy_java_include ${JNI_INCLUDE_DIRS})
    if(JAVA_JVM_LIBRARY)
        get_filename_component(_jvm_dir "${JAVA_JVM_LIBRARY}" DIRECTORY)
        get_filename_component(_jvm_dir "${_jvm_dir}/../.." ABSOLUTE)
        list(APPEND _sturdy_java_defines "STURDY_JAVA_HOME=\"${_jvm_dir}\"")
    endif()
endif()

# .NET: the managed half (Sturdy.Script.dll: the IScript interface, Host, and the entry points the C++ side calls through hostfxr) is built with the SDK here.
set(_sturdy_dotnet_defines)
if(STURDY_SCRIPT_DOTNET)
    find_program(STURDY_DOTNET_EXECUTABLE dotnet REQUIRED)
    set(_dotnet_runtime_dir "${CMAKE_CURRENT_BINARY_DIR}/dotnet_runtime")
    file(GLOB _dotnet_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ScriptLanguages/DotNet/managed/*.cs" "${CMAKE_CURRENT_SOURCE_DIR}/src/ScriptLanguages/DotNet/managed/*.csproj")
    add_custom_command(OUTPUT "${_dotnet_runtime_dir}/Sturdy.Script.dll"
        COMMAND ${CMAKE_COMMAND} -E env DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 ${STURDY_DOTNET_EXECUTABLE} build "${CMAKE_CURRENT_SOURCE_DIR}/src/ScriptLanguages/DotNet/managed/Sturdy.Script.csproj" -c Release -o "${_dotnet_runtime_dir}" "-p:BaseIntermediateOutputPath=${CMAKE_CURRENT_BINARY_DIR}/dotnet_obj/"
        DEPENDS ${_dotnet_sources}
        COMMENT "Building the .NET script runtime (Sturdy.Script.dll)")
    add_custom_target(ScriptLanguagesDotNetRuntime ALL DEPENDS "${_dotnet_runtime_dir}/Sturdy.Script.dll")
    execute_process(COMMAND ${STURDY_DOTNET_EXECUTABLE} --list-runtimes OUTPUT_VARIABLE _dotnet_runtimes ERROR_QUIET)
    get_filename_component(_dotnet_real "${STURDY_DOTNET_EXECUTABLE}" REALPATH)
    get_filename_component(_dotnet_root "${_dotnet_real}" DIRECTORY)
    list(APPEND _sturdy_dotnet_defines "STURDY_DOTNET_RUNTIME_DIR=\"${_dotnet_runtime_dir}\"" "STURDY_DOTNET_ROOT=\"${_dotnet_root}\"")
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
        ${_sturdy_java_defines}
        ${_sturdy_dotnet_defines}
)

if(STURDY_SCRIPT_DOTNET)
    add_dependencies(ScriptLanguages ScriptLanguagesDotNetRuntime)
endif()

if(STURDY_SCRIPT_JAVA)
    target_include_directories(ScriptLanguages SYSTEM PRIVATE ${_sturdy_java_include})
    add_dependencies(ScriptLanguages ScriptLanguagesJavaRuntime)
endif()

set(_script_test_defines)
set(_script_test_depends)
if(STURDY_SCRIPT_DOTNET)
    # The .NET script fixtures (a small assembly built against Sturdy.Script.dll) the test loads.
    set(_dotnet_test_dir "${CMAKE_CURRENT_BINARY_DIR}/dotnet_test")
    add_custom_command(OUTPUT "${_dotnet_test_dir}/TestScripts.dll"
        COMMAND ${CMAKE_COMMAND} -E env DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 ${STURDY_DOTNET_EXECUTABLE} build "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dotnet/TestScripts.csproj" -c Release -o "${_dotnet_test_dir}"
                "-p:SturdyScriptDll=${_dotnet_runtime_dir}/Sturdy.Script.dll" "-p:SturdyValueSource=${PROJECT_SOURCE_DIR}/FFI/bindings/csharp/SturdyValue.cs" "-p:BaseIntermediateOutputPath=${CMAKE_CURRENT_BINARY_DIR}/dotnet_test_obj/"
        DEPENDS ScriptLanguagesDotNetRuntime tests/fixtures/dotnet/Scripts.cs tests/fixtures/dotnet/TestScripts.csproj "${PROJECT_SOURCE_DIR}/FFI/bindings/csharp/SturdyValue.cs"
        COMMENT "Building the .NET script fixtures")
    add_custom_target(ScriptLanguagesDotNetFixtures DEPENDS "${_dotnet_test_dir}/TestScripts.dll")
    list(APPEND _script_test_defines "STURDY_DOTNET_TEST_ASSEMBLY=\"${_dotnet_test_dir}/TestScripts.dll\"")
    list(APPEND _script_test_depends ScriptLanguagesDotNetFixtures)
endif()
if(STURDY_SCRIPT_JAVA)
    # The Java script fixtures the test loads (compiled against the runtime classes), and where to find both.
    set(_java_test_dir "${CMAKE_CURRENT_BINARY_DIR}/java_test_classes")
    add_custom_command(OUTPUT "${_java_test_dir}/JavaTestScript.class"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_java_test_dir}"
        COMMAND ${Java_JAVAC_EXECUTABLE} -cp "${_java_runtime_dir}" -d "${_java_test_dir}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/JavaTestScript.java" "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/JavaEntityScript.java" "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/JavaTypedScript.java" "${PROJECT_SOURCE_DIR}/FFI/bindings/java/dev/sturdy/Value.java"
        DEPENDS ScriptLanguagesJavaRuntime tests/fixtures/JavaTestScript.java tests/fixtures/JavaEntityScript.java tests/fixtures/JavaTypedScript.java
        COMMENT "Compiling the Java script fixtures")
    add_custom_target(ScriptLanguagesJavaFixtures DEPENDS "${_java_test_dir}/JavaTestScript.class")
    list(APPEND _script_test_defines "STURDY_JAVA_TEST_CLASSES=\"${_java_test_dir}\"")
    list(APPEND _script_test_depends ScriptLanguagesJavaFixtures)
endif()
if(_script_test_defines)
    sturdy_add_tests(ScriptLanguages TIMEOUT 60 EXCLUDE ScriptLanguagesTest)
    sturdy_add_test(ScriptLanguages tests/ScriptLanguagesTest.cpp TIMEOUT 60 DEPENDS ${_script_test_depends} DEFINES ${_script_test_defines})
else()
    sturdy_add_tests(ScriptLanguages TIMEOUT 60)
endif()
