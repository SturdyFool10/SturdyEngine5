# Optional image codecs (cmake/SturdyCodecs.cmake): each one contributes its library and a 0/1 switch that
# ImageDecode.cpp compiles its decoder out with.
set(_sturdy_image_codec_deps)
set(_sturdy_image_codec_defines)
foreach(_codec IN LISTS STURDY_IMAGE_CODEC_LIST)
    if(STURDY_IMAGE_${_codec})
        list(APPEND _sturdy_image_codec_defines STURDY_IMAGE_${_codec}=1)
    else()
        list(APPEND _sturdy_image_codec_defines STURDY_IMAGE_${_codec}=0)
    endif()
endforeach()
if(STURDY_IMAGE_WEBP)
    list(APPEND _sturdy_image_codec_deps Sturdy::WebP Sturdy::WebPDemux)
endif()
if(STURDY_IMAGE_AVIF)
    list(APPEND _sturdy_image_codec_deps Sturdy::libavif)
endif()
if(STURDY_IMAGE_JXL)
    list(APPEND _sturdy_image_codec_deps Sturdy::libjxl)
endif()
if(STURDY_IMAGE_JP2)
    list(APPEND _sturdy_image_codec_deps Sturdy::openjpeg)
endif()
if(STURDY_IMAGE_TIFF)
    list(APPEND _sturdy_image_codec_deps Sturdy::libtiff)
endif()
if(STURDY_IMAGE_EXR)
    list(APPEND _sturdy_image_codec_deps Sturdy::OpenEXR)
endif()

sturdy_add_package(Engine
    ENGINE_OPTIMIZED

    PUBLIC_DEPS
        Sturdy::Foundation
        Sturdy::Reflection
        Sturdy::Async
        Sturdy::Ecs
        Sturdy::Animation
        Sturdy::Physics
        Sturdy::Audio
        Sturdy::AudioGpu
        Sturdy::Core
        Sturdy::Renderer
        Sturdy::WindowManager
        Sturdy::Gaze
        Sturdy::XR

    PRIVATE_DEPS
        Sturdy::StbImage
        Sturdy::cgltf
        Sturdy::ufbx
        Sturdy::bc7enc
        ${_sturdy_image_codec_deps}
        Sturdy::Tracy

    PRIVATE_DEFINES
        ${_sturdy_image_codec_defines}
)

# Every one of these states its expectations with assert(), which Release and Dist compile to nothing
# via NDEBUG -- the test would "pass" without checking anything, hence KEEP_ASSERTS. (Every other
# assert-based test in this repo has the same hole.)
sturdy_add_tests(Engine
    KEEP_ASSERTS TextureStreamingCompressionTest ColorSpaceTest ImageDecodeTest
    EXCLUDE HotReloadTest JxlProgressiveDecodeTest)

if(STURDY_IMAGE_JXL)
    # Encodes real multi-group JPEG XL files with libjxl itself, so it links the codec directly.
    sturdy_add_test(Engine tests/JxlProgressiveDecodeTest.cpp KEEP_ASSERTS LINK Sturdy::libjxl_full)
endif()

if(STURDY_TESTS_ENABLED)
    # Two real, separately built shared libraries standing in for "the game logic got rebuilt" —
    # HotReloadTest.cpp loads/unloads/reloads them for real (real dlopen/LoadLibrary), not a
    # simulation. Deliberately built by hand with add_library(... MODULE ...) rather than through
    # sturdy_add_package(): that helper only offers one global STATIC/SHARED toggle
    # (STURDY_BUILD_SHARED_LIBS) applied uniformly to every package, with no per-package "always
    # build this one as a loadable module" option, and a hot-reload fixture must always be a real
    # shared library regardless of how the rest of the build is configured. Linked against
    # Sturdy::Reflection only (not Sturdy::Engine) — the fixture only needs TypeRegistry/TypeInfo,
    # and linking the whole Engine static archive into every loadable module would be enormously
    # wasteful and risks duplicate-symbol clashes with graphics/platform globals it never uses.
    foreach(_version 1 2)
        set(_fixture "EngineHotReloadFixtureV${_version}")
        add_library(${_fixture} MODULE tests/fixtures/HotReloadFixtureModule.cpp)
        target_link_libraries(${_fixture} PRIVATE Sturdy::Reflection)
        target_include_directories(${_fixture} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_compile_definitions(${_fixture} PRIVATE FIXTURE_VERSION=${_version})
        sturdy_enable_warnings(${_fixture})
    endforeach()

    # The same contract from a module written in plain C, which only ever sees the host's function
    # table (SturdyModuleReflectionApi), never the C++ TypeRegistry.
    add_library(EngineHotReloadCFixture MODULE tests/fixtures/HotReloadCFixtureModule.c)
    set_target_properties(EngineHotReloadCFixture PROPERTIES C_VISIBILITY_PRESET hidden)

    sturdy_add_test(Engine tests/HotReloadTest.cpp TIMEOUT 20
        DEPENDS EngineHotReloadFixtureV1 EngineHotReloadFixtureV2 EngineHotReloadCFixture
        DEFINES
            "STURDY_HOT_RELOAD_FIXTURE_V1=\"$<TARGET_FILE:EngineHotReloadFixtureV1>\""
            "STURDY_HOT_RELOAD_FIXTURE_V2=\"$<TARGET_FILE:EngineHotReloadFixtureV2>\""
            "STURDY_HOT_RELOAD_C_FIXTURE=\"$<TARGET_FILE:EngineHotReloadCFixture>\"")
endif()

sturdy_add_static_unused_test(Engine NAME_STEM EngineStaticAggregateUnused)
sturdy_add_script_test(EngineBaseDependencyBoundaryTest AssertBaseDependencyBoundary
    DEFINES "STURDY_SOURCE_DIR=${CMAKE_SOURCE_DIR}")
