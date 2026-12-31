# Dawn's disk cache for compiled shaders and pipelines, as a Dawn `Platform` (see include/DawnCache/DiskCachePlatform.hpp for the why).
#
# A library of its own, and a plain one -- not built through sturdy_add_package -- for two reasons that meet here:
#  * Dawn is built without RTTI, so the classes that derive from its Platform and CachingInterface must be too (otherwise the link fails on the base
#    classes' missing type information). Core is built with RTTI.
#  * In module mode (STURDY_MODULES) every Core source imports the engine modules, which were built with RTTI, and clang rejects loading them into a
#    translation unit with RTTI off. This library's one source imports nothing from the engine, so it is free to differ.
# Core links it privately and sees only the plain header. The directory has its own CMakeLists.txt, which is what keeps Core's source glob out of it.
#
# It stays compatible with the engine being used piecemeal as modules: it is an ordinary static library with a plain header, it is part of Core's link
# closure (so the merged archive and the store carry it), and it uses Foundation only through its plain `CacheDirectory.hpp`.

add_library(CoreDawnCache STATIC DiskCachePlatform.cpp)
target_include_directories(CoreDawnCache PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options(CoreDawnCache PRIVATE
    "$<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-fno-rtti>"
    "$<$<CXX_COMPILER_ID:MSVC>:/GR->")
# A plain translation unit: nothing to scan for modules (and nothing for the P1689 pre-scan to add to the Ninja graph).
set_target_properties(CoreDawnCache PROPERTIES
    CXX_SCAN_FOR_MODULES OFF
    POSITION_INDEPENDENT_CODE ON)
target_link_libraries(CoreDawnCache
    PUBLIC
        Sturdy::Foundation
    PRIVATE
        Sturdy::WebGPU)
