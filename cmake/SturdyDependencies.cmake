include_guard(GLOBAL)

include(FetchContent)

set(STURDY_DEPS_FOLDER "ThirdParty")
set(STURDY_GLM_TAG "1.0.3" CACHE STRING "glm git tag to fetch.")
set(STURDY_VMA_TAG "v3.4.0" CACHE STRING "Vulkan Memory Allocator git tag to fetch.")
# GPUOpen's D3D12 sibling to VMA above; only fetched on Windows, where the D3D12 backend lives.
# Verify this tag against the upstream repo's releases before relying on it -- it was picked from
# memory of the project's release history, not confirmed against a live checkout.
set(STURDY_D3D12MA_TAG "v2.0.1" CACHE STRING "D3D12 Memory Allocator git tag to fetch.")
set(STURDY_VOLK_TAG "1.4.350" CACHE STRING "volk git tag to fetch.")
set(STURDY_VULKAN_HEADERS_TAG "v1.4.363" CACHE STRING "Vulkan-Headers git tag fetched when cross compiling (native builds use the installed SDK). New enough for Dawn's pinned vulkan-utility-libraries.")
set(STURDY_SDL3_TAG "release-3.4.10" CACHE STRING "SDL3 git tag to fetch.")
if(STURDY_BUILD_GLFW_WINDOW_PROVIDER)
    set(STURDY_GLFW_TAG "3.4" CACHE STRING "GLFW git tag to fetch.")
endif()
# {fmt} is fetched as a standalone library and spdlog is pointed at it via SPDLOG_FMT_EXTERNAL
# (see sturdy_fetch_spdlog), so the engine's direct <fmt/...> includes and spdlog share one fmt
# instead of spdlog's private bundled copy (two copies would collide in the fmt:: namespace).
# Keep this tag in sync with the fmt version spdlog bundles at STURDY_SPDLOG_TAG (v1.17.0 -> 12.1.0).
set(STURDY_FMT_TAG "12.1.0" CACHE STRING "{fmt} git tag to fetch; shared with spdlog via SPDLOG_FMT_EXTERNAL.")
set(STURDY_SPDLOG_TAG "v1.17.0" CACHE STRING "spdlog git tag to fetch.")
set(STURDY_MIMALLOC_TAG "v2.1.7" CACHE STRING "mimalloc git tag to fetch.")
set(STURDY_HARFBUZZ_TAG "14.2.1" CACHE STRING "HarfBuzz git tag to fetch.")
# Complete UAX #9 paragraph/line resolution. HarfBuzz deliberately shapes one directional run at
# a time; SheenBidi supplies the standards-based run ordering around it without pulling in ICU.
set(STURDY_SHEENBIDI_TAG "v3.0.0" CACHE STRING "SheenBidi git tag to fetch.")
# UAX #14 line breaks plus UAX #29 grapheme/word boundaries. This is kept separate from bidi:
# those standards answer different questions and are deliberately separate in Unicode itself.
set(STURDY_LIBUNIBREAK_TAG "libunibreak_7_0" CACHE STRING "libunibreak git tag to fetch.")
# Only used to give HarfBuzz's hb-ft backend (HB_HAVE_FREETYPE) a real hinting engine — Text's own
# outline extraction (hb-draw) stays FreeType-agnostic either way; see sturdy_fetch_freetype().
set(STURDY_FREETYPE_TAG "VER-2-14-1" CACHE STRING "FreeType git tag to fetch.")
set(STURDY_MINIAUDIO_TAG "0.11.25" CACHE STRING "miniaudio git tag to fetch.")
# Xiph + libFLAC (all BSD-style): libogg is the container layer for Vorbis and Opus, libvorbis (with its encoder) writes Ogg
# Vorbis, libopus does Opus both ways (including the multistream API behind surround and exotic microphone arrays) and libFLAC
# writes FLAC. Decoding of FLAC/MP3/WAV is miniaudio, Vorbis decode is stb_vorbis; these libraries exist for what they add.
set(STURDY_LIBOGG_TAG "v1.3.6" CACHE STRING "libogg git tag to fetch.")
set(STURDY_LIBVORBIS_TAG "v1.3.7" CACHE STRING "libvorbis git tag to fetch.")
set(STURDY_LIBOPUS_TAG "v1.5.2" CACHE STRING "libopus git tag to fetch.")
set(STURDY_LIBFLAC_TAG "1.5.0" CACHE STRING "libFLAC git tag to fetch.")
# Apple's reference ALAC codec (Apache-2.0, ships no tags, so a pinned commit). The checkout stays pristine apart from
# cmake/patches/alac-bounds-checks.patch (decoder hardening for hostile files), applied at configure time.
set(STURDY_ALAC_TAG "c38887c5c5e64a4b31108733bd79ca9b2496d987" CACHE STRING "Apple ALAC git commit to fetch.")
# Slang is built from source so we get a static library with SPIRV-Tools baked in.
# The first configure is slow because Slang's CMake fetches and builds spirv-tools.
# Python3 must be available on the build machine for that step.
#
# KNOWN GAP (Web/wasm32): Slang's build compiles host-side code generators (slang-generate,
# slang-embed, ...) that must run natively mid-build to produce C++ sources, then links the
# result into the target library. Its CMake has no host/target split for cross-compiling those
# generators separately from the target library, so under the Emscripten toolchain they get
# built as .js/.wasm too and CMake tries to execute them as native tools, which fails. Core (which
# links Sturdy::Slang, and whose Renderer.cppm bakes Slang::UnCompiledShader into the
# backend-agnostic RendererCreateInfo) is therefore not buildable for STURDY_OS=Web yet — fixing
# this needs either a proper Slang host/target build split or decoupling shader compilation from
# Core's interface for Web (precompiled/offline shaders instead of in-engine compilation).
# Foundation and Platform are unaffected and build/link cleanly for Web today.
set(STURDY_SLANG_TAG "v2026.11" CACHE STRING "Slang git tag to fetch and build from source.")
# Clay is no longer a dependency: the engine's fork lives in-tree as SEClay (Renderer/src/Renderer/UI/SEClay/),
# a derivative of Clay v0.14 under Clay's zlib license (see sturdy_register_seclay_license()).
# msdfgen-core has no dependency on FreeType/PNG/Skia — those only gate msdfgen-ext (font loading)
# and the msdfgen-standalone CLI, neither of which this engine uses: HarfBuzz's hb-draw already
# supplies glyph outlines directly (see Text/Outline.cppm), so msdfgen only ever consumes shapes
# built from those, never loads a font itself.
set(STURDY_MSDFGEN_TAG "v1.13" CACHE STRING "msdfgen git tag to fetch.")
# lunasvg (github.com/sammycage/lunasvg, MIT) — full SVG 1.1/SVG-Tiny-1.2 parser+rasterizer
# (gradients, clip-path, mask, pattern, <use>/<defs>/<symbol>, CSS <style> blocks; only animation/
# filters/scripts are unsupported), replacing this engine's own hand-rolled single-tint SVG reader
# so UI icon content isn't limited to what that reader could parse. Depends on its own rasterizer,
# plutovg (also MIT) — bundled as plain source under lunasvg's own repo (plutovg/), not a git
# submodule, so no extra GIT_SUBMODULES handling is needed to pull it in.
set(STURDY_LUNASVG_TAG "v3.5.0" CACHE STRING "lunasvg git tag to fetch.")
# stb (github.com/nothings/stb) ships no releases/tags — pinning a known-good commit is the
# standard way to consume it. Only stb_image.h is used (decoding the PNG blobs HarfBuzz's
# hb-ot-color API returns for bitmap-format color emoji glyphs — CBDT/sbix).
set(STURDY_STB_TAG "31c1ad37456438565541f4919958214b6e762fb4" CACHE STRING "stb git commit to fetch.")
# cgltf (github.com/jkuhlmann/cgltf, MIT) — single-header glTF 2.0 (.gltf/.glb) parser used by the
# glTF import path (plans/gltf-import.md). Thin parser only; engine code owns GPU upload.
set(STURDY_CGLTF_TAG "v1.15" CACHE STRING "cgltf git tag to fetch.")
# OpenXR-SDK (github.com/KhronosGroup/OpenXR-SDK, Apache-2.0 OR MIT) — headers only, for the XR package (plans/vr-support.md).
# The loader library itself is opened at run time, never linked.
set(STURDY_OPENXR_SDK_TAG "release-1.1.65" CACHE STRING "OpenXR-SDK git tag whose headers are fetched.")
# nlohmann/json (MIT) — the JSON parser behind the Bedrock/Blockbench importers and animation graph
# documents. It accepts // and /* */ comments when asked to (Bedrock files carry them).
set(STURDY_NLOHMANN_JSON_TAG "v3.12.0" CACHE STRING "nlohmann/json git tag to fetch.")
# ufbx (github.com/ufbx/ufbx, MIT/public domain) — single-source FBX/OBJ/glTF-less scene loader behind the
# FBX import path (Maya, 3ds Max, Blender, Mixamo, marketplace assets).
set(STURDY_UFBX_TAG "v0.23.1" CACHE STRING "ufbx git tag to fetch.")
# richgel999/bc7enc (MIT/public-domain, ships no releases/tags — pinning a known-good commit like
# stb above) — BC7 texture-compression encoder used by Engine::AssetManager::create_texture's
# lossy VRAM-savings pipeline. Only bc7enc.c/.h are vendored (the actual BC7 encoder); the repo's
# own CMakeLists.txt builds an unrelated CLI test tool (bc7decomp.cpp/lodepng.cpp/test.cpp) that
# this engine has no use for, so it's built from source files directly rather than via
# add_subdirectory.
set(STURDY_BC7ENC_TAG "f66c2e489b07138f2673a2fb3d27c1aa1d565c48" CACHE STRING "bc7enc git commit to fetch.")
# webmproject/libwebp (BSD-3-Clause) — WebP decode for Engine::Detail::decode_image_rgba8
# (ImageDecode.cpp), part of the browser-parity image-format effort (plans/image-format-support.md).
# Built via its own CMakeLists.txt (unlike bc7enc above): libwebp's build is clean enough to just
# add_subdirectory with the CLI-tool options turned off, keeping only the webp/webpdemux/
# libwebpmux/sharpyuv libraries this engine actually links.
set(STURDY_WEBP_TAG "v1.6.0" CACHE STRING "libwebp git tag to fetch.")

# Dawn has no release tags at all -- it is branched per Chromium milestone. A branch name rather
# than a commit because the shallow clone this uses (see sturdy_fetch_dawn) cannot fetch an
# arbitrary SHA; chromium/NNNN branches are frozen once their milestone ships, so a named one is
# stable in practice. Bumping means picking a newer branch from https://dawn.googlesource.com/dawn.
set(STURDY_DAWN_BRANCH "chromium/8040" CACHE STRING "Dawn (WebGPU) git branch to fetch.")
# google/libgav1 (BSD-3-Clause, Chromium's own AV1 decoder) — the AV1 decode backend for AVIF
# support (part of plans/image-format-support.md). Chosen over dav1d (the other common AV1
# decoder) specifically because libgav1 builds with plain CMake; dav1d's own build is Meson-based,
# which would add a whole second build toolchain to this project for one codec. Decode-only,
# royalty-free by design (AV1 has no patent-pool licensing the way HEVC/H.265 does).
set(STURDY_LIBGAV1_TAG "v0.19.0" CACHE STRING "libgav1 git tag to fetch.")
# AOMediaCodec/libavif (BSD-2-Clause) — parses the AVIF (HEIF/ISOBMFF-based) container and hands
# its AV1 payload to libgav1 above. AOM/dav1d/rav1e/SVT-AV1 encoders are all disabled: this engine
# only ever decodes AVIF, never encodes it.
set(STURDY_LIBAVIF_TAG "v1.4.2" CACHE STRING "libavif git tag to fetch.")
# libjxl/libjxl (BSD-3-Clause) — JPEG XL decode, part of plans/image-format-support.md. The
# heaviest dependency in that effort: unlike webp/libavif above, libjxl vendors several of its own
# dependencies (highway for SIMD, brotli, lcms2 for color management) as git submodules rather
# than letting a consumer swap in an already-fetched copy the way libavif's codec options do, so
# GIT_SUBMODULES_RECURSE is needed on top of the usual pinned tag.
set(STURDY_LIBJXL_TAG "v0.12.0" CACHE STRING "libjxl git tag to fetch.")
# uclouvain/openjpeg (BSD-2-Clause; JPEG 2000's own patents have all expired) — JPEG 2000 decode,
# part of plans/image-format-support.md. Safari-only on the web today, but in scope per "any
# browser supports it." A clean, single-repo CMake build with no submodules.
set(STURDY_OPENJPEG_TAG "v2.5.4" CACHE STRING "openjpeg git tag to fetch.")
# libtiff/libtiff (libtiff license, a permissive BSD-like license) — TIFF decode, part of
# plans/image-format-support.md. Safari-only on the web today, in scope per "any browser supports
# it." Scoped to uncompressed/LZW/PackBits, which are built into libtiff itself with no external
# dependency; Deflate-compressed TIFF is deliberately not wired up (libtiff's own DeflateCodec.cmake
# calls plain find_package(ZLIB) with no "already a target" escape hatch the way libavif's codec
# options have, so using a locally-fetched zlib here would need CMake's OVERRIDE_FIND_PACKAGE
# mechanism -- not worth the added complexity for what is already the least common of the three
# baseline TIFF compressions).
set(STURDY_LIBTIFF_TAG "v4.7.2" CACHE STRING "libtiff git tag to fetch.")
# AcademySoftwareFoundation/openexr (BSD-3-Clause) — OpenEXR decode, part of
# plans/image-format-support.md (Blender-format-parity addition). Self-contained: OpenEXR's own
# CMakeLists.txt auto-fetches Imath (its math library dependency) via FetchContent when not found,
# and falls back to a vendored internal deflate implementation when libdeflate/zlib aren't found --
# no separate dependency wiring needed on this project's side for either.
set(STURDY_OPENEXR_TAG "v3.4.15" CACHE STRING "openexr git tag to fetch.")
# KhronosGroup/glTF-Sample-Assets (CC-BY, per-model licensing) — real-world glTF content used only
# to exercise the glTF import path locally (STURDY_FETCH_SAMPLE_ASSETS). Not a build dependency, so
# pinned to a commit like every other fetched source but never fetched unless explicitly requested.
set(STURDY_GLTF_SAMPLE_ASSETS_TAG "2bac6f8c57bf471df0d2a1e8a8ec023c7801dddf" CACHE STRING "glTF-Sample-Assets git commit to fetch.")
# microsoft/DirectStorage (MIT) — only the GDeflate/ reference CPU decoder subfolder is vendored
# (see sturdy_fetch_gdeflate()'s own comment for why the rest of this large repo, mostly the
# DirectStorage SDK samples, is deliberately never built). Used by Core::decompress_gdeflate on
# every platform (not just Windows) as the CPU-side GDeflate decompression fallback for the texture
# streaming pipeline -- Windows' DirectStorage backend has its own separate, GPU-side decompressor
# and does not go through this path at all. Pinned to "main" (a branch, not a commit) deliberately:
# this repo has no stable release tags for the GDeflate subfolder specifically as of this writing.
set(STURDY_GDEFLATE_TAG "main" CACHE STRING "microsoft/DirectStorage git tag/branch to fetch (for its GDeflate/ subfolder).")
# Microsoft's official, MIT-licensed native D3D12/DXGI headers (no NuGet/.NET tooling involved —
# plain C/C++ headers only). Only fetched when STURDY_OS is Windows.
set(STURDY_DIRECTX_HEADERS_TAG "v1.721.2-preview" CACHE STRING "DirectX-Headers git tag to fetch.")
# Microsoft.Direct3D.DirectStorage's NuGet package version (verified to exist via the live NuGet
# v3 flat-container API for this package at https://api.nuget.org/v3-flatcontainer/
# microsoft.direct3d.directstorage/index.json when this was written -- 1.3.0 was the newest
# non-preview release). Only fetched when STURDY_OS is Windows.
set(STURDY_DIRECTSTORAGE_VERSION "1.3.0" CACHE STRING "Microsoft.Direct3D.DirectStorage NuGet package version to fetch.")
# Apple's official, Apache-2.0-licensed C++ bindings for Metal (headers only; Apple ships no
# prebuilt binary, this just wraps the Objective-C API). Tags track macOS/iOS SDK releases. Only
# fetched when STURDY_OS is MacOS.
set(STURDY_METALCPP_TAG "release/metal-cpp_macOS27_iOS27" CACHE STRING "apple/metal-cpp git tag to fetch.")
# wolfpld/tracy (BSD-3-Clause) — the Tracy profiler client library (TracyClient). Fetched
# unconditionally (not gated behind STURDY_ENABLE_TRACY) so <tracy/Tracy.hpp> is always available to
# include; STURDY_ENABLE_TRACY instead controls TRACY_ENABLE, which decides whether its zone/frame
# macros record anything or compile down to no-ops. Only the client is built here, not the separate
# Tracy profiler GUI/server application.
# Pinned to the v0.13.1 release commit, which speaks protocol 76 and is therefore wire-compatible
# with the Tracy Profiler 0.13.1 GUI. Client and GUI must use the same protocol; do not update this
# client independently of the profiler application.
set(_sturdy_tracy_pre_0131_tag "92f0e0e9511164a21dfc25dd92b38bfb87598aa2")
set(_sturdy_tracy_0131_tag "05cceee0df3b8d7c6fa87e9638af311dbabc63cb")
if(NOT DEFINED STURDY_TRACY_TAG OR "${STURDY_TRACY_TAG}" STREQUAL "${_sturdy_tracy_pre_0131_tag}")
    # Migrate build trees configured with the previous engine default. Explicit custom pins remain
    # intact and are the caller's responsibility to keep protocol-compatible with their GUI.
    set(STURDY_TRACY_TAG "${_sturdy_tracy_0131_tag}" CACHE STRING "Tracy Profiler git tag/commit to fetch." FORCE)
else()
    set(STURDY_TRACY_TAG "${STURDY_TRACY_TAG}" CACHE STRING "Tracy Profiler git tag/commit to fetch.")
endif()
unset(_sturdy_tracy_pre_0131_tag)
unset(_sturdy_tracy_0131_tag)

set(STURDY_VULKAN_LIBRARY "" CACHE FILEPATH "Optional explicit Vulkan loader library. Set this to a static loader library when available.")
set(STURDY_SLANG_ROOT "" CACHE PATH "Root of a Slang SDK/install containing include/ and lib/ or a SlangConfig.cmake package.")
set(STURDY_SLANG_LIBRARY "" CACHE FILEPATH "Optional explicit Slang library. Overrides automatic fetch when set together with STURDY_SLANG_INCLUDE_DIR.")
set(STURDY_SLANG_INCLUDE_DIR "" CACHE PATH "Optional explicit Slang include directory containing slang.h. Overrides automatic fetch when set together with STURDY_SLANG_LIBRARY.")
option(STURDY_PREFER_SYSTEM_DEPENDENCIES "Try find_package before downloading FetchContent dependencies." ON)
option(STURDY_SYSTEM_VERSION_WINDOW "Use a system copy of a dependency only when its version is the pinned release's major.minor up to the next major; otherwise fetch the pinned release. OFF accepts any system version." ON)

# Every build/<arch>/<os>/<profile> tree normally gets its own _deps, so each configuration
# re-clones every third-party source. With this on, the git checkouts (and their download
# subbuilds) live in one shared cache instead, so a source is fetched once and reused by all
# trees. Per-configuration build artifacts stay isolated (each tree still builds the deps into
# its own _deps/<name>-build), so Debug/Release/arch outputs never collide. Turn OFF for fully
# independent trees — e.g. CI matrix jobs that configure the same source concurrently and could
# race on the shared checkout.
option(STURDY_SHARED_DEPS_CACHE "Share downloaded third-party sources across all build trees so each configuration does not re-download them." ON)
set(STURDY_DEPS_CACHE_DIR "${STURDY_DEFAULT_DEPS_CACHE_DIR}" CACHE PATH "Directory holding the shared FetchContent source cache when STURDY_SHARED_DEPS_CACHE is ON.")

# "1.17.0" / "v1.17.0" / "release-3.4.10" / "VER-2-14-1" -> "1.17...<2" (same major, at least the pinned minor); empty when the tag carries no
# version (a commit hash, a branch), in which case no window applies.
function(sturdy_system_version_window tag out_var)
    set(${out_var} "" PARENT_SCOPE)
    if(tag MATCHES "([0-9]+)[._-]([0-9]+)")
        set(_major "${CMAKE_MATCH_1}")
        set(_minor "${CMAKE_MATCH_2}")
        # Before 1.0 a minor release may break the API, so there the window is the one minor release.
        if(_major EQUAL 0)
            math(EXPR _next_minor "${_minor} + 1")
            set(${out_var} "0.${_minor}...<0.${_next_minor}" PARENT_SCOPE)
        else()
            math(EXPR _next "${_major} + 1")
            set(${out_var} "${_major}.${_minor}...<${_next}" PARENT_SCOPE)
        endif()
    endif()
endfunction()

function(sturdy_fetchcontent_declare name)
    set(options)
    set(one_value_args GIT_REPOSITORY GIT_TAG CACHE_KEY SOURCE_SUBDIR)
    set(multi_value_args FIND_PACKAGE_ARGS)
    cmake_parse_arguments(STURDY_FETCH "${options}" "${one_value_args}" "${multi_value_args}" ${ARGN})

    set(_find_package_args)
    if(STURDY_PREFER_SYSTEM_DEPENDENCIES AND STURDY_FETCH_FIND_PACKAGE_ARGS)
        set(_system_args ${STURDY_FETCH_FIND_PACKAGE_ARGS})
        # A system copy is used only when its version is one this engine can be built against: the pinned release's major.minor up to (not
        # including) the next major version. Anything else (an older distribution package, a new major release with a changed API, a stray
        # copy under some SDK prefix such as /opt/cuda) is not an error: the pinned release is fetched and built instead.
        list(GET _system_args 0 _first_system_arg)
        if(STURDY_SYSTEM_VERSION_WINDOW AND NOT _first_system_arg MATCHES "^[0-9]")
            sturdy_system_version_window("${STURDY_FETCH_GIT_TAG}" _window)
            if(_window)
                list(INSERT _system_args 0 "${_window}")
            endif()
        endif()
        set(_find_package_args FIND_PACKAGE_ARGS ${_system_args})
    endif()

    # Stashed so sturdy_register_license() can still fetch just this dependency's license later
    # even when find_package() satisfies it and FetchContent never populates its source — it
    # can't reuse this Declare to do that (FetchContent refuses to re-populate a name already
    # resolved via find_package()), so it needs the repo/tag to do its own independent fetch.
    # Keyed by lowercased name to match FetchContent's own <lowercaseName>_SOURCE_DIR convention
    # (and thus the name sturdy_register_license() is actually called with, e.g. "sdl3" for a
    # Declare of "SDL3").
    string(TOLOWER "${name}" _sturdy_dep_key)
    set_property(GLOBAL PROPERTY STURDY_DEP_GIT_REPOSITORY_${_sturdy_dep_key} "${STURDY_FETCH_GIT_REPOSITORY}")
    set_property(GLOBAL PROPERTY STURDY_DEP_GIT_TAG_${_sturdy_dep_key} "${STURDY_FETCH_GIT_TAG}")

    # Redirect only the source checkout and its download subbuild into the shared cache; normal
    # dependencies keep FetchContent's default per-build binary directory. CACHE_KEY lets a
    # dependency intentionally start fresh source, subbuild, and per-build binary directories when
    # its ABI/protocol compatibility boundary changes, without forcing update checks on every
    # existing shared dependency checkout.
    set(_cache_key "${name}")
    if(STURDY_FETCH_CACHE_KEY)
        set(_cache_key "${STURDY_FETCH_CACHE_KEY}")
    endif()

    set(_cache_dirs)
    if(STURDY_SHARED_DEPS_CACHE)
        set(_cache_dirs
            SOURCE_DIR "${STURDY_DEPS_CACHE_DIR}/${_cache_key}-src"
            SUBBUILD_DIR "${STURDY_DEPS_CACHE_DIR}/${_cache_key}-subbuild"
        )
    endif()

    set(_binary_dir)
    if(STURDY_FETCH_CACHE_KEY)
        set(_binary_dir BINARY_DIR "${CMAKE_BINARY_DIR}/_deps/${_cache_key}-build")
    endif()

    set(_source_subdir)
    if(STURDY_FETCH_SOURCE_SUBDIR)
        set(_source_subdir SOURCE_SUBDIR "${STURDY_FETCH_SOURCE_SUBDIR}")
    endif()

    # GIT_SHALLOW is only safe when GIT_TAG names a branch/tag that IS the remote's current tip:
    # CMake's generated clone script runs `git clone --depth 1` (fetching only that tip) as a
    # separate step *before* `git checkout <tag>`, so pinning an arbitrary historical commit SHA
    # under GIT_SHALLOW TRUE deterministically fails checkout with "unable to read tree" the
    # object for that commit was simply never fetched, on every attempt, regardless of cache
    # state (this bit stb/tracy, both pinned to a commit SHA that isn't their repo's current
    # branch tip). Detect a raw 40-hex-char SHA and fall back to a full clone for it instead.
    # (CMake's `MATCHES` regex dialect doesn't reliably support the `{40}` bounded-repeat form --
    # verified empirically -- so length and character-set are checked separately.)
    set(_shallow_args GIT_SHALLOW TRUE)
    string(LENGTH "${STURDY_FETCH_GIT_TAG}" _sturdy_dep_tag_length)
    if(_sturdy_dep_tag_length EQUAL 40 AND STURDY_FETCH_GIT_TAG MATCHES "^[0-9a-fA-F]+$")
        set(_shallow_args)
    endif()

    FetchContent_Declare(${name}
        GIT_REPOSITORY ${STURDY_FETCH_GIT_REPOSITORY}
        GIT_TAG ${STURDY_FETCH_GIT_TAG}
        ${_shallow_args}
        GIT_PROGRESS FALSE
        EXCLUDE_FROM_ALL
        SYSTEM
        ${_cache_dirs}
        ${_binary_dir}
        ${_source_subdir}
        ${_find_package_args}
    )
endfunction()

function(sturdy_mark_dependency_targets_exclude_from_all)
    foreach(_target IN LISTS ARGN)
        if(NOT TARGET "${_target}")
            continue()
        endif()

        get_target_property(_aliased_target "${_target}" ALIASED_TARGET)
        if(_aliased_target)
            set(_real_target "${_aliased_target}")
        else()
            set(_real_target "${_target}")
        endif()

        get_target_property(_imported "${_real_target}" IMPORTED)
        if(NOT _imported)
            set_target_properties("${_real_target}" PROPERTIES EXCLUDE_FROM_ALL TRUE)
        endif()
    endforeach()
endfunction()

function(sturdy_patch_slang_header_copy_target slang_source_dir)
    set(_slang_cmake "${slang_source_dir}/source/slang/CMakeLists.txt")
    if(NOT EXISTS "${_slang_cmake}")
        return()
    endif()

    file(READ "${_slang_cmake}" _slang_cmake_contents)
    if(_slang_cmake_contents MATCHES "SturdyEngine incremental header-copy stamp")
        return()
    endif()

    set(_slang_header_copy_target [=[add_custom_target(
    copy_slang_headers
    COMMAND
        ${CMAKE_COMMAND} -E make_directory
        "${CMAKE_BINARY_DIR}/$<CONFIG>/include"
    COMMAND
        ${CMAKE_COMMAND} -E copy_directory "${slang_SOURCE_DIR}/include"
        "${CMAKE_BINARY_DIR}/$<CONFIG>/include"
    COMMAND
        ${CMAKE_COMMAND} -E copy
        "${CMAKE_CURRENT_BINARY_DIR}/slang-version-header/slang-tag-version.h"
        "${CMAKE_BINARY_DIR}/$<CONFIG>/include/slang-tag-version.h"
)
set_target_properties(copy_slang_headers PROPERTIES FOLDER "generated")]=])
    set(_slang_header_copy_stamp [=[# SturdyEngine incremental header-copy stamp: upstream Slang's original custom target has no
# output, so Ninja rebuilds it for every target that links Slang. The fetched source is pinned;
# listing the current public headers as dependencies still refreshes the staged headers whenever
# one changes, while the stamp makes ordinary incremental builds no-ops.
file(GLOB_RECURSE _slang_public_headers LIST_DIRECTORIES FALSE
    "${slang_SOURCE_DIR}/include/*.h"
)
list(SORT _slang_public_headers)
set(_slang_header_copy_stamp
    "${CMAKE_CURRENT_BINARY_DIR}/copy_slang_headers-$<CONFIG>.stamp"
)
add_custom_command(
    OUTPUT "${_slang_header_copy_stamp}"
    COMMAND
        ${CMAKE_COMMAND} -E make_directory
        "${CMAKE_BINARY_DIR}/$<CONFIG>/include"
    COMMAND
        ${CMAKE_COMMAND} -E copy_directory "${slang_SOURCE_DIR}/include"
        "${CMAKE_BINARY_DIR}/$<CONFIG>/include"
    COMMAND
        ${CMAKE_COMMAND} -E copy
        "${CMAKE_CURRENT_BINARY_DIR}/slang-version-header/slang-tag-version.h"
        "${CMAKE_BINARY_DIR}/$<CONFIG>/include/slang-tag-version.h"
    COMMAND
        ${CMAKE_COMMAND} -E touch "${_slang_header_copy_stamp}"
    DEPENDS
        ${_slang_public_headers}
        "${CMAKE_CURRENT_BINARY_DIR}/slang-version-header/slang-tag-version.h"
    VERBATIM
)
add_custom_target(copy_slang_headers DEPENDS "${_slang_header_copy_stamp}")
set_target_properties(copy_slang_headers PROPERTIES FOLDER "generated")]=])

    string(FIND "${_slang_cmake_contents}" "${_slang_header_copy_target}" _slang_header_copy_target_offset)
    if(_slang_header_copy_target_offset EQUAL -1)
        return()
    endif()

    string(REPLACE "${_slang_header_copy_target}" "${_slang_header_copy_stamp}"
        _slang_cmake_contents "${_slang_cmake_contents}")
    file(WRITE "${_slang_cmake}" "${_slang_cmake_contents}")
endfunction()

# Boost (Asio, Beast, Process) for Async. The official CMake release archive carries every Boost library plus a superproject
# CMakeLists, so nothing needs to be installed by hand (the Windows pain point): a system Boost is used when find_package finds
# one, otherwise this archive is downloaded and only the libraries Async needs (and their dependencies) are built.
set(STURDY_BOOST_VERSION "1.92.0" CACHE STRING "Boost release to download when no suitable system Boost is found.")
function(sturdy_fetch_boost)
    set(BOOST_INCLUDE_LIBRARIES "asio;beast;process" CACHE STRING "" FORCE)
    set(BOOST_ENABLE_MPI OFF CACHE BOOL "" FORCE)
    set(BOOST_ENABLE_PYTHON OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF)
    set(_cache_dirs)
    if(STURDY_SHARED_DEPS_CACHE)
        set(_cache_dirs
            SOURCE_DIR "${STURDY_DEPS_CACHE_DIR}/Boost-${STURDY_BOOST_VERSION}-src"
            SUBBUILD_DIR "${STURDY_DEPS_CACHE_DIR}/Boost-${STURDY_BOOST_VERSION}-subbuild"
        )
    endif()
    set(_find_package_args)
    if(STURDY_PREFER_SYSTEM_DEPENDENCIES)
        set(_find_package_args FIND_PACKAGE_ARGS 1.74 CONFIG QUIET)
    endif()
    FetchContent_Declare(Boost
        URL "https://github.com/boostorg/boost/releases/download/boost-${STURDY_BOOST_VERSION}/boost-${STURDY_BOOST_VERSION}-cmake.tar.xz"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        EXCLUDE_FROM_ALL
        SYSTEM
        ${_cache_dirs}
        ${_find_package_args}
    )
    # Boost.Context assembles its context switch with MASM (ml64). A clang-cl cross build has no ml64; LLVM's llvm-ml64 takes the same
    # command line.
    if(WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_C_SIMULATE_ID STREQUAL "MSVC")
        find_program(_sturdy_real_ml64 NAMES ml64 NO_CMAKE_FIND_ROOT_PATH)
        if(NOT _sturdy_real_ml64)
            find_program(_sturdy_llvm_ml64 NAMES llvm-ml64 llvm-ml NO_CMAKE_FIND_ROOT_PATH)
            if(_sturdy_llvm_ml64)
                set(CMAKE_ASM_MASM_COMPILER "${_sturdy_llvm_ml64}" CACHE FILEPATH "MASM assembler" FORCE)
            endif()
        endif()
        # Windows on ARM64 assembles the context switch with armasm64, which only a real Visual Studio ships and LLVM has no stand-in
        # for. Without it Boost.Context switches stacks with Windows fibers instead, which needs no assembler.
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64|AARCH64)$" OR STURDY_ARCH STREQUAL "Arm64")
            find_program(_sturdy_armasm64 NAMES armasm64 NO_CMAKE_FIND_ROOT_PATH)
            if(NOT _sturdy_armasm64)
                set(BOOST_CONTEXT_IMPLEMENTATION "winfib" CACHE STRING "Boost.Context implementation" FORCE)
            endif()
        endif()
    endif()
    FetchContent_MakeAvailable(Boost)
    # Boost.Container's bundled dlmalloc passes `int *` to the Interlocked intrinsics (`volatile long *`). Older clang-cl accepted that;
    # clang 21+ makes it an error. It is harmless on Windows (both are 32 bits), so keep it a warning.
    if(TARGET boost_container AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
        target_compile_options(boost_container PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wno-error=incompatible-pointer-types>)
    endif()
endfunction()

# OpenSSL for Async's TLS. OpenSSL has no CMake build of its own, so when no system copy is found it is built from source through
# jimmy-park/openssl-cmake, which needs Perl (Windows: also NASM unless assembly is disabled, done below; Git for Windows ships a Perl).
option(STURDY_BUNDLE_OPENSSL "Always build OpenSSL from source (static) instead of linking the system's, so the executable carries its own TLS library." OFF)
set(STURDY_OPENSSL_CMAKE_TAG "4.1.0" CACHE STRING "jimmy-park/openssl-cmake tag used to build OpenSSL when no system OpenSSL is found.")
set(STURDY_OPENSSL_ROOT "" CACHE PATH "A prebuilt static Windows OpenSSL (include/ and lib/libssl.lib, lib/libcrypto.lib), used instead of building one; required when cross-compiling to Windows.")
set(STURDY_OPENSSL_VERSION "3.5.4" CACHE STRING "OpenSSL release built when no system OpenSSL is found (3.5 is the current LTS; Async needs 3.0+).")
# A Windows build made on a machine that is not Windows (clang-cl against an xwin SDK, say) cannot build OpenSSL with openssl-cmake:
# that drives nmake through vcvarsall.bat, which only a real Visual Studio has. Two ways around it, tried in this order:
#   1. STURDY_OPENSSL_ROOT (a CMake variable or an environment variable) names a prebuilt static OpenSSL: a folder holding
#      include/openssl/*.h and lib/libssl.lib + lib/libcrypto.lib. See sturdy_use_prebuilt_openssl.
#   2. Otherwise OpenSSL is built here, once, with the toolchain that is already doing the cross build (sturdy_build_openssl_windows_cross):
#      the same source and flags as VC-WIN64A, but driven by OpenSSL's unix Makefile (GNU make + perl) with clang-cl as the compiler,
#      since the nmake makefile of the VC-WIN64A target needs Windows. The result is cached beside the other dependencies.
set(STURDY_OPENSSL_SHA256_3.5.4 "967311f84955316969bdb1d8d4b983718ef42338639c621ec4c34fddef355e99")
# Bump when the recipe below changes in a way that must invalidate an already built copy.
set(STURDY_OPENSSL_CROSS_RECIPE "1")

# Sets ${out_root} to a folder with a static OpenSSL for Windows x64 built through clang-cl, or to "" with a reason in ${out_reason}.
function(sturdy_build_openssl_windows_cross out_root out_reason)
    set(${out_root} "" PARENT_SCOPE)
    if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_C_SIMULATE_ID STREQUAL "MSVC")
        set(${out_reason} "the C compiler is not clang-cl" PARENT_SCOPE)
        return()
    endif()
    set(_version "${STURDY_OPENSSL_VERSION}")
    if(NOT DEFINED STURDY_OPENSSL_SHA256_${_version})
        set(${out_reason} "no SHA-256 is pinned for OpenSSL ${_version} (set STURDY_OPENSSL_SHA256_${_version})" PARENT_SCOPE)
        return()
    endif()
    find_program(_perl NAMES perl NO_CMAKE_FIND_ROOT_PATH)
    find_program(_make NAMES gmake make NO_CMAKE_FIND_ROOT_PATH)
    find_program(_llvm_ar NAMES llvm-ar NO_CMAKE_FIND_ROOT_PATH)
    foreach(_tool _perl _make _llvm_ar)
        if(NOT ${_tool})
            string(SUBSTRING "${_tool}" 1 -1 _name)
            set(${out_reason} "${_name} was not found on this machine" PARENT_SCOPE)
            return()
        endif()
    endforeach()

    # The Windows SDK / CRT header folders the toolchain gave clang-cl as /imsvc <dir>.
    string(REGEX MATCHALL "/imsvc +[^ ]+" _imsvc "${CMAKE_C_FLAGS}")
    set(_include_flags "")
    foreach(_flag IN LISTS _imsvc)
        string(REGEX REPLACE "^/imsvc +" "" _dir "${_flag}")
        string(APPEND _include_flags " /imsvc ${_dir}")
    endforeach()
    if(NOT _include_flags)
        set(${out_reason} "the toolchain gives clang-cl no /imsvc header folders to find the Windows SDK" PARENT_SCOPE)
        return()
    endif()

    if(STURDY_DEPS_CACHE_DIR)
        set(_base "${STURDY_DEPS_CACHE_DIR}")
    else()
        set(_base "${CMAKE_BINARY_DIR}/_deps")
    endif()
    # The machine the library is for: x64 unless this is a Windows on ARM64 build (an x64 library cannot be linked into an ARM64 binary).
    if(STURDY_ARCH STREQUAL "Arm64" OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64|AARCH64)$")
        set(_arch_name "arm64")
        set(_arch_triple "aarch64-pc-windows-msvc")
        set(_arch_bn_ops "SIXTY_FOUR_BIT RC4_CHAR")
    else()
        set(_arch_name "x64")
        set(_arch_triple "x86_64-pc-windows-msvc")
        set(_arch_bn_ops "SIXTY_FOUR_BIT")
    endif()
    set(_dir "${_base}/openssl-${_version}-windows-${_arch_name}-r${STURDY_OPENSSL_CROSS_RECIPE}")
    set(_root "${_dir}/root")
    if(EXISTS "${_root}/lib/libssl.lib" AND EXISTS "${_root}/lib/libcrypto.lib" AND EXISTS "${_root}/include/openssl/ssl.h")
        set(${out_root} "${_root}" PARENT_SCOPE)
        return()
    endif()

    message(STATUS "Building OpenSSL ${_version} for Windows with clang-cl (once; cached in ${_dir})")
    file(MAKE_DIRECTORY "${_dir}")
    set(_tarball "${_dir}/openssl-${_version}.tar.gz")
    if(NOT EXISTS "${_tarball}")
        file(DOWNLOAD
            "https://github.com/openssl/openssl/releases/download/openssl-${_version}/openssl-${_version}.tar.gz"
            "${_tarball}"
            EXPECTED_HASH SHA256=${STURDY_OPENSSL_SHA256_${_version}}
            TLS_VERIFY ON
            STATUS _status)
        list(GET _status 0 _code)
        if(NOT _code EQUAL 0)
            file(REMOVE "${_tarball}")
            set(${out_reason} "OpenSSL ${_version} could not be downloaded (${_status})" PARENT_SCOPE)
            return()
        endif()
    endif()
    set(_src "${_dir}/src")
    file(REMOVE_RECURSE "${_src}")
    file(ARCHIVE_EXTRACT INPUT "${_tarball}" DESTINATION "${_dir}")
    file(RENAME "${_dir}/openssl-${_version}" "${_src}")

    # The target: VC-WIN64A's flags and defines on the unix Makefile template, with clang-cl as the compiler.
    set(_conf "${_dir}/xwin.conf")
    file(WRITE "${_conf}" "## -*- mode: perl; -*-
my %targets = (
    \"VC-WIN64A-xwin\" => {
        inherit_from     => [ \"BASE_unix\" ],
        CC               => \"${CMAKE_C_COMPILER}\",
        CFLAGS           => \"/W3 /wd4090 /nologo /O2 --target=${_arch_triple} -Wno-unused-command-line-argument -Wno-pragma-pack -Wno-ignored-attributes${_include_flags}\",
        cflags           => \"/Gs0 /GF /Gy\",
        lib_cflags       => \"/MT /Zl\",
        bin_cflags       => \"/MT\",
        AR               => \"${_llvm_ar}\",
        ARFLAGS          => \"qc\",
        RANLIB           => undef,
        defines          => [ \"OPENSSL_SYS_WIN32\", \"WIN32_LEAN_AND_MEAN\", \"UNICODE\", \"_UNICODE\", \"_CRT_SECURE_NO_DEPRECATE\", \"_WINSOCK_DEPRECATED_NO_WARNINGS\" ],
        lib_defines      => [ \"L_ENDIAN\" ],
        bn_ops           => \"${_arch_bn_ops}\",
        sys_id           => \"WIN64A\",
        thread_scheme    => \"winthreads\",
        dso_scheme       => \"win32\",
        shared_target    => \"\",
        ex_libs          => \"ws2_32.lib gdi32.lib advapi32.lib crypt32.lib user32.lib\",
        multilib         => \"-${_arch_name}\",
    },
);
")
    # OpenSSL's Configure reads CFLAGS/CPPFLAGS/LDFLAGS from the environment and lets them replace the target's own, so none may leak in.
    set(_clean_env ${CMAKE_COMMAND} -E env --unset=CFLAGS --unset=CXXFLAGS --unset=CPPFLAGS --unset=LDFLAGS --unset=CC --unset=AR)
    execute_process(
        COMMAND ${_clean_env} ${_perl} Configure VC-WIN64A-xwin --config=${_conf}
                no-shared no-asm no-tests no-docs no-makedepend no-apps no-module --prefix=${_root}
        WORKING_DIRECTORY "${_src}"
        RESULT_VARIABLE _result
        OUTPUT_FILE "${_dir}/configure.log" ERROR_FILE "${_dir}/configure.log")
    if(NOT _result EQUAL 0)
        set(${out_reason} "OpenSSL's Configure failed; see ${_dir}/configure.log" PARENT_SCOPE)
        return()
    endif()
    cmake_host_system_information(RESULT _jobs QUERY NUMBER_OF_LOGICAL_CORES)
    execute_process(
        COMMAND ${_clean_env} ${_make} build_libs -j${_jobs}
        WORKING_DIRECTORY "${_src}"
        RESULT_VARIABLE _result
        OUTPUT_FILE "${_dir}/build.log" ERROR_FILE "${_dir}/build.log")
    if(NOT _result EQUAL 0)
        set(${out_reason} "building OpenSSL failed; see ${_dir}/build.log" PARENT_SCOPE)
        return()
    endif()

    # The layout sturdy_use_prebuilt_openssl wants: headers, and the archives under the names MSVC's linker looks for.
    file(REMOVE_RECURSE "${_root}")
    file(MAKE_DIRECTORY "${_root}/include" "${_root}/lib")
    file(GLOB _headers "${_src}/include/openssl/*.h")
    file(COPY ${_headers} DESTINATION "${_root}/include/openssl")
    file(COPY_FILE "${_src}/libssl.a" "${_root}/lib/libssl.lib")
    file(COPY_FILE "${_src}/libcrypto.a" "${_root}/lib/libcrypto.lib")
    file(REMOVE_RECURSE "${_src}")
    set(${out_root} "${_root}" PARENT_SCOPE)
endfunction()

function(sturdy_use_prebuilt_openssl root)
    set(_include "${root}/include")
    set(_ssl "${root}/lib/libssl.lib")
    set(_crypto "${root}/lib/libcrypto.lib")
    foreach(_needed "${_include}/openssl/ssl.h" "${_include}/openssl/opensslv.h" "${_ssl}" "${_crypto}")
        if(NOT EXISTS "${_needed}")
            message(FATAL_ERROR "STURDY_OPENSSL_ROOT=${root} is missing ${_needed}. It must hold include/openssl/*.h and the static "
                                "lib/libssl.lib and lib/libcrypto.lib of a Windows (VC-WIN64A, no-shared) OpenSSL 3.x build.")
        endif()
    endforeach()
    file(STRINGS "${_include}/openssl/opensslv.h" _major REGEX "^# *define OPENSSL_VERSION_MAJOR +[0-9]+")
    file(STRINGS "${_include}/openssl/opensslv.h" _minor REGEX "^# *define OPENSSL_VERSION_MINOR +[0-9]+")
    string(REGEX MATCH "[0-9]+$" _major "${_major}")
    string(REGEX MATCH "[0-9]+$" _minor "${_minor}")
    if(NOT _major VERSION_GREATER_EQUAL 3)
        message(FATAL_ERROR "STURDY_OPENSSL_ROOT=${root} holds OpenSSL ${_major}.${_minor}; Async needs 3.0 or newer.")
    endif()
    # The names a find_package(OpenSSL) would have made, so Async links them the same way. A static OpenSSL on Windows needs these
    # system libraries on top.
    add_library(OpenSSL::Crypto STATIC IMPORTED GLOBAL)
    set_target_properties(OpenSSL::Crypto PROPERTIES
        IMPORTED_LOCATION "${_crypto}"
        INTERFACE_INCLUDE_DIRECTORIES "${_include}"
        INTERFACE_LINK_LIBRARIES "ws2_32;crypt32;advapi32;user32;gdi32;bcrypt")
    add_library(OpenSSL::SSL STATIC IMPORTED GLOBAL)
    set_target_properties(OpenSSL::SSL PROPERTIES
        IMPORTED_LOCATION "${_ssl}"
        INTERFACE_INCLUDE_DIRECTORIES "${_include}"
        INTERFACE_LINK_LIBRARIES OpenSSL::Crypto)
    set(OPENSSL_VERSION "${_major}.${_minor}" CACHE STRING "" FORCE)
    message(STATUS "OpenSSL ${_major}.${_minor} (prebuilt, ${root})")
endfunction()

function(sturdy_fetch_openssl)
    if(STURDY_OS STREQUAL "Windows")
        set(_prebuilt "${STURDY_OPENSSL_ROOT}")
        if(NOT _prebuilt AND DEFINED ENV{STURDY_OPENSSL_ROOT})
            set(_prebuilt "$ENV{STURDY_OPENSSL_ROOT}")
        endif()
        if(_prebuilt)
            sturdy_use_prebuilt_openssl("${_prebuilt}")
            return()
        endif()
        if(NOT CMAKE_HOST_WIN32)
            sturdy_build_openssl_windows_cross(_built _why)
            if(_built)
                sturdy_use_prebuilt_openssl("${_built}")
                return()
            endif()
            message(FATAL_ERROR "OpenSSL for Windows could not be built here (${_why}), and openssl-cmake cannot build it without Visual "
                                "Studio. Install perl, GNU make and llvm-ar and configure again, or set STURDY_OPENSSL_ROOT (CMake variable "
                                "or environment variable) to a folder holding include/openssl/*.h, lib/libssl.lib and lib/libcrypto.lib "
                                "(see .github/workflows/openssl-windows-static.yml for building one on Windows).")
        endif()
    endif()
    # Probe only when a system copy is acceptable: a found system OpenSSL defines imported OpenSSL:: targets, which would clash with
    # the ones openssl-cmake defines if both ran. STURDY_BUNDLE_OPENSSL says it is not (the executable must carry its own).
    if(STURDY_PREFER_SYSTEM_DEPENDENCIES AND NOT STURDY_BUNDLE_OPENSSL)
        find_package(OpenSSL 3.0 QUIET)
        if(OpenSSL_FOUND)
            return()
        endif()
    endif()
    set(OPENSSL_TARGET_VERSION "${STURDY_OPENSSL_VERSION}" CACHE STRING "" FORCE)
    if(STURDY_OS STREQUAL "Windows")
        set(OPENSSL_CONFIGURE_OPTIONS "no-asm;no-tests;no-docs" CACHE STRING "" FORCE)
    endif()
    # OpenSSL's own build system (Configure + make) picks `cc` and `ar` from the environment. Cross compiling (for macOS from another
    # OS, or for another CPU on Linux), that would be the host's compiler, which builds for the host (or does not know -arch): hand it
    # the cross clang with its target and SDK / sysroot, and LLVM's archiver, which can index objects of any target.
    if(CMAKE_CROSSCOMPILING AND NOT STURDY_OS STREQUAL "Windows" AND NOT CMAKE_HOST_APPLE)
        set(_cc "${CMAKE_C_COMPILER}")
        if(CMAKE_C_COMPILER_TARGET)
            string(APPEND _cc " --target=${CMAKE_C_COMPILER_TARGET}")
        endif()
        if(CMAKE_SYSROOT)
            string(APPEND _cc " --sysroot=${CMAKE_SYSROOT}")
        endif()
        if(CMAKE_OSX_SYSROOT)
            string(APPEND _cc " -isysroot ${CMAKE_OSX_SYSROOT}")
        endif()
        if(CMAKE_OSX_DEPLOYMENT_TARGET)
            string(APPEND _cc " -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
        endif()
        set(ENV{CC} "${_cc}")
        find_program(_sturdy_llvm_ar NAMES llvm-ar NO_CMAKE_FIND_ROOT_PATH)
        find_program(_sturdy_llvm_ranlib NAMES llvm-ranlib NO_CMAKE_FIND_ROOT_PATH)
        if(_sturdy_llvm_ar)
            set(ENV{AR} "${_sturdy_llvm_ar}")
        endif()
        if(_sturdy_llvm_ranlib)
            set(ENV{RANLIB} "${_sturdy_llvm_ranlib}")
        endif()
    endif()
    set(OPENSSL_INSTALL OFF CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(openssl-cmake
        GIT_REPOSITORY https://github.com/jimmy-park/openssl-cmake.git
        GIT_TAG ${STURDY_OPENSSL_CMAKE_TAG}
    )
    FetchContent_MakeAvailable(openssl-cmake)
endfunction()

function(sturdy_configure_dependencies)
    # Resource files (version info in FreeType, FLAC, libtiff, ...) include <windows.h>/<winver.h>. A clang-cl cross build gets the SDK headers
    # as /imsvc <dir> on the C/C++ flags, which llvm-rc never sees, so hand the same folders to it.
    if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_C_SIMULATE_ID STREQUAL "MSVC" AND CMAKE_RC_COMPILER)
        string(REGEX MATCHALL "/imsvc +[^ ]+" _sturdy_imsvc "${CMAKE_C_FLAGS}")
        set(_sturdy_rc_includes "")
        foreach(_flag IN LISTS _sturdy_imsvc)
            string(REGEX REPLACE "^/imsvc +" "" _dir "${_flag}")
            string(APPEND _sturdy_rc_includes " /I ${_dir}")
        endforeach()
        if(_sturdy_rc_includes AND NOT CMAKE_RC_FLAGS MATCHES "/I ")
            set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS}${_sturdy_rc_includes}" CACHE STRING "Flags for the resource compiler" FORCE)
        endif()
    endif()
    # Vulkan is the desktop (Windows/MacOS/Linux/FreeBSD) graphics API. Web gets WebGPU only —
    # see sturdy_configure_webgpu() below — so it never finds/links Vulkan at all.
    if(NOT STURDY_OS STREQUAL "Web")
        sturdy_find_vulkan()
    endif()

    if(STURDY_FETCH_DEPENDENCIES)
        if(NOT STURDY_OS STREQUAL "Web")
            sturdy_fetch_boost()
            if(STURDY_SELF_CONTAINED AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
                # OpenSSL, zlib, HTTP/2, HTTP/3, QUIC and io_uring as static libraries, built once into the shared dependency cache
                # (cmake/SturdyNetLibs.cmake) instead of once per build tree.
                sturdy_fetch_net_libs()
            else()
                sturdy_fetch_openssl()
            endif()
            # Client headers for the native PipeWire audio output (the library itself is opened at run time).
            sturdy_fetch_pipewire_headers()
        endif()
        sturdy_fetch_glm()
        sturdy_fetch_vma()
        sturdy_fetch_volk()
        sturdy_fetch_sdl3()
        # SDL3 is the default provider. GLFW is fetched only when a product explicitly asks
        # for the additional desktop provider; Web rejects that option in the root project.
        if(STURDY_BUILD_GLFW_WINDOW_PROVIDER)
            sturdy_fetch_glfw()
        endif()
        sturdy_fetch_fmt()
        sturdy_fetch_spdlog()
        sturdy_fetch_mimalloc()
        sturdy_fetch_freetype()
        sturdy_fetch_harfbuzz()
        sturdy_fetch_sheenbidi()
        sturdy_fetch_libunibreak()
        sturdy_fetch_miniaudio()
        sturdy_fetch_slang()
        sturdy_register_seclay_license()
        sturdy_fetch_msdfgen()
        sturdy_fetch_lunasvg()
        sturdy_fetch_stb_image()
        sturdy_fetch_cgltf()
        sturdy_fetch_nlohmann_json()
        sturdy_fetch_ufbx()
        sturdy_fetch_openxr_headers()
        sturdy_fetch_bc7enc()
        if(STURDY_IMAGE_WEBP)
            sturdy_fetch_webp()
        endif()
        if(STURDY_IMAGE_AVIF)
            sturdy_fetch_libavif()
        endif()
        if(STURDY_IMAGE_JXL)
            sturdy_fetch_libjxl()
        endif()
        if(STURDY_IMAGE_JP2)
            sturdy_fetch_openjpeg()
        endif()
        if(STURDY_IMAGE_TIFF)
            sturdy_fetch_libtiff()
        endif()
        sturdy_fetch_gdeflate()
        if(STURDY_IMAGE_EXR)
            sturdy_fetch_openexr()
        endif()
        sturdy_fetch_audio_codecs()
        if(STURDY_AUDIO_ALAC)
            sturdy_fetch_alac()
        endif()
        if(STURDY_ENABLE_WEBGPU AND NOT STURDY_OS STREQUAL "Web")
            # Web reaches WebGPU through sturdy_configure_webgpu()'s Emscripten port below instead
            # (STURDY_ENABLE_WEBGPU is forced ON for Web in the root CMakeLists.txt purely to gate
            # the STURDY_ENABLE_WEBGPU=1 compile definition -- it was never meant to also pull in a
            # real Dawn FetchContent checkout there, which sturdy_fetch_dawn() would otherwise do).
            sturdy_fetch_dawn()
        endif()

        sturdy_fetch_tracy()

        if(STURDY_OS STREQUAL "Windows")
            sturdy_fetch_directx_headers()
            sturdy_fetch_directstorage()
            sturdy_fetch_d3d12ma()
        endif()
        if(STURDY_OS STREQUAL "MacOS")
            sturdy_fetch_metalcpp()
        endif()
    else()
        find_package(glm CONFIG REQUIRED)
        find_package(VulkanMemoryAllocator CONFIG REQUIRED)
        find_package(volk CONFIG REQUIRED)
        find_package(SDL3 CONFIG REQUIRED)
        if(STURDY_BUILD_GLFW_WINDOW_PROVIDER)
            find_package(glfw3 CONFIG REQUIRED)
        endif()
        find_package(fmt CONFIG REQUIRED)
        find_package(spdlog CONFIG REQUIRED)
        find_package(mimalloc CONFIG REQUIRED)
        find_package(Freetype REQUIRED)
        find_package(harfbuzz CONFIG REQUIRED)
        find_package(SheenBidi CONFIG REQUIRED)
        sturdy_find_libunibreak()
        find_package(miniaudio CONFIG REQUIRED)
        sturdy_find_slang()
        sturdy_register_seclay_license()
        find_package(msdfgen CONFIG REQUIRED)
        find_package(lunasvg CONFIG REQUIRED)
        sturdy_find_stb_image()
        sturdy_find_cgltf()
        sturdy_find_nlohmann_json()
        sturdy_find_ufbx()
        # Headers only, so the same pinned checkout serves both dependency modes (no distro ships a stable header-only package).
        sturdy_fetch_openxr_headers()
        sturdy_find_bc7enc()
        if(STURDY_IMAGE_WEBP)
            sturdy_find_webp()
        endif()
        if(STURDY_IMAGE_AVIF)
            sturdy_find_libavif()
        endif()
        if(STURDY_IMAGE_JXL)
            sturdy_find_libjxl()
        endif()
        if(STURDY_IMAGE_JP2)
            sturdy_find_openjpeg()
        endif()
        if(STURDY_IMAGE_TIFF)
            sturdy_find_libtiff()
        endif()
        if(STURDY_IMAGE_EXR)
            sturdy_find_openexr()
        endif()
        sturdy_find_audio_codecs()
        if(STURDY_AUDIO_ALAC)
            sturdy_fetch_alac()
        endif()
        sturdy_find_gdeflate()
        find_package(Tracy 0.13.1 EXACT CONFIG REQUIRED)

        if(STURDY_OS STREQUAL "Windows")
            sturdy_find_directx()
            sturdy_find_d3d12ma()
        endif()
        if(STURDY_OS STREQUAL "MacOS")
            sturdy_find_metalcpp()
        endif()
    endif()

    if(STURDY_OS STREQUAL "Web")
        sturdy_configure_webgpu()
    endif()

    if(STURDY_FETCH_SAMPLE_ASSETS)
        sturdy_fetch_gltf_sample_assets()
    endif()

    sturdy_normalize_dependency_targets()
    # Before the licenses are finalized: a bundled DXC brings its licenses with it, and an unbundled build must not.
    sturdy_configure_bundled_dxc()
    sturdy_configure_bundled_agility()
    sturdy_finalize_licenses()
endfunction()

function(sturdy_find_vulkan)
    # The loader is reached at runtime through volk, so only the headers are needed. A native build uses the installed
    # SDK when there is one; a cross build never does (the build machine's include directory is its whole
    # /usr/include, and there is no loader for the target anyway), and neither does a machine without an SDK (a
    # minimal build container). Those fetch the matching Khronos headers instead.
    set(_sturdy_vulkan_from_headers OFF)
    if((CMAKE_CROSSCOMPILING OR STURDY_SELF_CONTAINED) AND NOT STURDY_VULKAN_LIBRARY)
        # Self-contained builds never link the Vulkan loader (volk opens it at run time; linking it would add a NEEDED entry
        # whenever the linker is not run with --as-needed).
        set(_sturdy_vulkan_from_headers ON)
    elseif(NOT STURDY_VULKAN_LIBRARY)
        # Probed with find_library rather than find_package(Vulkan): FindVulkan defines Vulkan::Headers even when it
        # then fails, and that would collide with the fetched headers' target of the same name.
        find_library(STURDY_VULKAN_LOADER_PROBE NAMES vulkan vulkan-1 HINTS "$ENV{VULKAN_SDK}/lib" "$ENV{VULKAN_SDK}/Lib")
        if(NOT STURDY_VULKAN_LOADER_PROBE)
            message(STATUS "No Vulkan SDK found; using fetched Vulkan headers (the loader is loaded at run time)")
            set(_sturdy_vulkan_from_headers ON)
        else()
            # An installed SDK older than Vulkan 1.4 cannot be built against; the pinned headers are used instead (the loader found is
            # not linked then, volk opens it at run time) rather than stopping the configure.
            find_path(STURDY_VULKAN_HEADER_PROBE vulkan/vulkan_core.h HINTS "$ENV{VULKAN_SDK}/include" "$ENV{VULKAN_SDK}/Include")
            set(_sturdy_vulkan_has_14 OFF)
            if(STURDY_VULKAN_HEADER_PROBE AND EXISTS "${STURDY_VULKAN_HEADER_PROBE}/vulkan/vulkan_core.h")
                file(STRINGS "${STURDY_VULKAN_HEADER_PROBE}/vulkan/vulkan_core.h" _sturdy_vulkan_14_line REGEX "define VK_API_VERSION_1_4 ")
                if(_sturdy_vulkan_14_line)
                    set(_sturdy_vulkan_has_14 ON)
                endif()
            endif()
            if(NOT _sturdy_vulkan_has_14)
                message(STATUS "The installed Vulkan headers predate Vulkan 1.4; using fetched Vulkan headers (the loader is loaded at run time)")
                set(_sturdy_vulkan_from_headers ON)
            endif()
        endif()
    endif()
    if(_sturdy_vulkan_from_headers)
        # Vulkan-Headers builds a Vulkan-Hpp C++ named module (with a synthesized `import std`) by default whenever the compiler
        # allows it. Nothing here imports it, and it only costs build time (and needs the standard library's module sources).
        set(VULKAN_HEADERS_ENABLE_MODULE OFF CACHE BOOL "" FORCE)
        set(VULKAN_HEADERS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
        set(VULKAN_HEADERS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
        sturdy_fetchcontent_declare(vulkan_headers
            GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
            GIT_TAG ${STURDY_VULKAN_HEADERS_TAG}
        )
        FetchContent_MakeAvailable(vulkan_headers)
        sturdy_register_license(vulkan_headers "${vulkan_headers_SOURCE_DIR}")
        # volk looks for headers itself (FindVulkan first, which would find the build machine's); sturdy_fetch_volk()
        # names these for it. Not VULKAN_HEADERS_INSTALL_DIR itself: Dawn's vulkan-utility-libraries reads that name too
        # and then insists on an installed VulkanHeaders package.
        set(STURDY_CROSS_VULKAN_HEADERS_DIR "${vulkan_headers_SOURCE_DIR}" CACHE INTERNAL "")
        if(NOT TARGET Sturdy::Vulkan)
            add_library(Sturdy::Vulkan INTERFACE IMPORTED GLOBAL)
            target_link_libraries(Sturdy::Vulkan INTERFACE Vulkan::Headers)
        endif()
        set(Vulkan_FOUND TRUE PARENT_SCOPE)
        set(Vulkan_INCLUDE_DIRS "${vulkan_headers_SOURCE_DIR}/include" PARENT_SCOPE)
        return()
    endif()
    find_package(Vulkan 1.4 REQUIRED)

    if(NOT TARGET Sturdy::Vulkan)
        add_library(Sturdy::Vulkan INTERFACE IMPORTED GLOBAL)

        if(STURDY_VULKAN_LIBRARY)
            add_library(SturdyVulkanImported UNKNOWN IMPORTED GLOBAL)
            set_target_properties(SturdyVulkanImported PROPERTIES
                IMPORTED_LOCATION "${STURDY_VULKAN_LIBRARY}"
                INTERFACE_INCLUDE_DIRECTORIES "${Vulkan_INCLUDE_DIRS}"
            )
            target_link_libraries(Sturdy::Vulkan INTERFACE SturdyVulkanImported)
        else()
            target_link_libraries(Sturdy::Vulkan INTERFACE Vulkan::Vulkan)
        endif()
    endif()
endfunction()

# Fetches Microsoft's official, MIT-licensed DirectX-Headers (native C/C++ headers + import-lib
# GUIDs; no NuGet/.NET tooling involved) and links the Windows SDK's own d3d12/dxgi/dxguid import
# libraries against them, so Sturdy::DirectX gets the latest D3D12 declarations rather than
# whatever ships in the installed Windows SDK.
function(sturdy_fetch_directx_headers)
    sturdy_fetchcontent_declare(directx_headers
        GIT_REPOSITORY https://github.com/microsoft/DirectX-Headers.git
        GIT_TAG ${STURDY_DIRECTX_HEADERS_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET NAMES DirectX-Headers directx-headers
    )
    FetchContent_MakeAvailable(directx_headers)
    sturdy_mark_dependency_targets_exclude_from_all(DirectX-Headers DirectX-Guids Microsoft::DirectX-Headers Microsoft::DirectX-Guids)
    sturdy_register_license(directx_headers "${directx_headers_SOURCE_DIR}")

    if(NOT TARGET Sturdy::DirectX)
        add_library(Sturdy::DirectX INTERFACE IMPORTED GLOBAL)
        target_link_libraries(Sturdy::DirectX INTERFACE
            Microsoft::DirectX-Headers
            Microsoft::DirectX-Guids
            d3d12
            dxgi
            dxguid
        )
    endif()
endfunction()

# STURDY_FETCH_DEPENDENCIES=OFF fallback: the Windows SDK already ships d3d12.h/dxgi1_x.h on the
# default include path, just older than Microsoft's open-source DirectX-Headers releases.
function(sturdy_find_directx)
    if(NOT TARGET Sturdy::DirectX)
        add_library(Sturdy::DirectX INTERFACE IMPORTED GLOBAL)
        target_link_libraries(Sturdy::DirectX INTERFACE d3d12 dxgi dxguid)
    endif()
endfunction()

function(sturdy_find_d3d12ma)
    find_package(D3D12MemoryAllocator CONFIG QUIET)
    if(NOT TARGET D3D12MemoryAllocator AND NOT TARGET GPUOpen::D3D12MemoryAllocator AND
       NOT TARGET D3D12MemoryAllocator::D3D12MemoryAllocator)
        find_package(unofficial-d3d12-memory-allocator CONFIG REQUIRED)
    endif()
    # The Sturdy::D3D12MA alias itself is created uniformly by sturdy_normalize_dependency_targets(),
    # same as find_package(VulkanMemoryAllocator ...) above leaves Sturdy::VMA to that function too.
endfunction()

# Microsoft.Direct3D.DirectStorage (MIT) -- ships as a NuGet package (a .nupkg is just a zip), not
# git, so this can't reuse sturdy_fetchcontent_declare()'s git-based helper. Verified directly
# against the real package contents (downloaded and inspected) when this was written, not assumed:
# native/include/dstorage.h (+ dstorageerr.h), native/lib/x64/dstorage.lib, native/bin/x64/
# {dstorage,dstoragecore}.dll -- both DLLs are required at runtime (dstoragecore.dll is
# dstorage.dll's own dependency), so both get copied next to build output, not just dstorage.dll.
# Only x64 is wired (this engine's desktop x86-64 target scope, matching sturdy_fetch_gdeflate's
# same x86-only choice) -- ARM64/x86 exist in the package but aren't consumed.
function(sturdy_fetch_directstorage)
    set(_sturdy_directstorage_cache_dirs)
    if(STURDY_SHARED_DEPS_CACHE)
        set(_sturdy_directstorage_cache_dirs SOURCE_DIR "${STURDY_DEPS_CACHE_DIR}/directstorage-src")
    endif()
    FetchContent_Declare(directstorage
        URL "https://www.nuget.org/api/v2/package/Microsoft.Direct3D.DirectStorage/${STURDY_DIRECTSTORAGE_VERSION}"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        ${_sturdy_directstorage_cache_dirs}
    )
    FetchContent_MakeAvailable(directstorage)
    sturdy_register_license(directstorage "${directstorage_SOURCE_DIR}")

    if(NOT TARGET Sturdy::DirectStorage)
        add_library(Sturdy::DirectStorage INTERFACE IMPORTED GLOBAL)
        target_include_directories(Sturdy::DirectStorage INTERFACE "${directstorage_SOURCE_DIR}/native/include")
        # No import library: Core resolves DStorageGetFactory with LoadLibrary at run time, so an executable does not
        # require dstorage.dll to start (it is not part of Windows). The DLLs to ship match the target architecture.
        if(STURDY_ARCH STREQUAL "Arm64")
            set(_dstorage_arch ARM64)
        else()
            set(_dstorage_arch x64)
        endif()
        set_target_properties(Sturdy::DirectStorage PROPERTIES
            STURDY_DIRECTSTORAGE_DLL "${directstorage_SOURCE_DIR}/native/bin/${_dstorage_arch}/dstorage.dll"
            STURDY_DIRECTSTORAGE_CORE_DLL "${directstorage_SOURCE_DIR}/native/bin/${_dstorage_arch}/dstoragecore.dll"
        )
    endif()
endfunction()

# Apple's official, Apache-2.0-licensed C++ bindings for Metal (apple/metal-cpp). It ships no
# CMakeLists.txt (headers only, same shape as Clay below), so this populates the source directly
# (the non-declarative FetchContent_Populate() form — FetchContent_MakeAvailable() would try to
# add_subdirectory() a tree with no build system) and wires up an include path + the actual
# system frameworks by hand.
# The link item for Apple's Foundation framework. Spelled "-framework Foundation", CMake's link-dependency graph keys the
# entry by the bare name "Foundation" -- which is also this engine's own library target -- so the two merge and the
# engine's static library comes out as "-framework lib/libFoundation.a". The framework's path has no such clash, and CMake
# still emits "-framework Foundation" for it.
function(sturdy_apple_foundation_framework out_var)
    if(CMAKE_OSX_SYSROOT AND EXISTS "${CMAKE_OSX_SYSROOT}/System/Library/Frameworks/Foundation.framework")
        set(${out_var} "${CMAKE_OSX_SYSROOT}/System/Library/Frameworks/Foundation.framework" PARENT_SCOPE)
    else()
        set(${out_var} "-framework Foundation" PARENT_SCOPE)
    endif()
endfunction()

# Rewrites the Foundation framework link items of every target a third-party project created under `source_dir` (its
# CMakeLists is already read by the time this runs) to the framework path. Covers both spellings in use: a plain
# "-framework Foundation" string (Dawn) and the "$<LINK_LIBRARY:FRAMEWORK,Foundation>" feature expression (SDL3).
function(sturdy_unclash_apple_foundation_links source_dir)
    if(NOT APPLE)
        return()
    endif()
    sturdy_apple_foundation_framework(_framework)
    set(_dirs "${source_dir}")
    set(_targets)
    while(_dirs)
        list(POP_FRONT _dirs _dir)
        get_property(_dir_targets DIRECTORY "${_dir}" PROPERTY BUILDSYSTEM_TARGETS)
        list(APPEND _targets ${_dir_targets})
        get_property(_dir_subdirs DIRECTORY "${_dir}" PROPERTY SUBDIRECTORIES)
        list(APPEND _dirs ${_dir_subdirs})
    endwhile()
    foreach(_target IN LISTS _targets)
        foreach(_prop LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(_libs ${_target} ${_prop})
            if(_libs)
                list(TRANSFORM _libs REPLACE "-framework Foundation" "${_framework}")
                list(TRANSFORM _libs REPLACE "\\$<LINK_LIBRARY:FRAMEWORK,Foundation>" "${_framework}")
                set_property(TARGET ${_target} PROPERTY ${_prop} "${_libs}")
            endif()
        endforeach()
    endforeach()
endfunction()

function(sturdy_fetch_metalcpp)
    sturdy_apple_foundation_framework(_sturdy_foundation_framework)
    set(_cache_dirs)
    if(STURDY_SHARED_DEPS_CACHE)
        set(_cache_dirs
            SOURCE_DIR "${STURDY_DEPS_CACHE_DIR}/metalcpp-src"
            SUBBUILD_DIR "${STURDY_DEPS_CACHE_DIR}/metalcpp-subbuild"
        )
    endif()
    FetchContent_Populate(metalcpp
        QUIET
        GIT_REPOSITORY https://github.com/apple/metal-cpp.git
        GIT_TAG ${STURDY_METALCPP_TAG}
        GIT_SHALLOW TRUE
        GIT_PROGRESS FALSE
        ${_cache_dirs}
    )
    sturdy_register_license(metalcpp "${metalcpp_SOURCE_DIR}")

    if(NOT TARGET Sturdy::Metal)
        add_library(SturdyMetalCpp INTERFACE)
        target_include_directories(SturdyMetalCpp SYSTEM INTERFACE "${metalcpp_SOURCE_DIR}")
        sturdy_mark_dependency_targets_exclude_from_all(SturdyMetalCpp)

        add_library(Sturdy::Metal INTERFACE IMPORTED GLOBAL)
        target_link_libraries(Sturdy::Metal INTERFACE SturdyMetalCpp
            "-framework Metal"
            "-framework MetalKit"
            "-framework QuartzCore"
            "${_sturdy_foundation_framework}"
        )
    endif()
endfunction()

function(sturdy_find_metalcpp)
    sturdy_apple_foundation_framework(_sturdy_foundation_framework)
    find_path(STURDY_METALCPP_INCLUDE_DIR NAMES Metal/Metal.hpp)
    if(NOT STURDY_METALCPP_INCLUDE_DIR)
        message(FATAL_ERROR "Could not find metal-cpp (Metal/Metal.hpp). Install apple/metal-cpp or enable STURDY_FETCH_DEPENDENCIES.")
    endif()

    if(NOT TARGET Sturdy::Metal)
        add_library(SturdyMetalCpp INTERFACE)
        target_include_directories(SturdyMetalCpp SYSTEM INTERFACE "${STURDY_METALCPP_INCLUDE_DIR}")

        add_library(Sturdy::Metal INTERFACE IMPORTED GLOBAL)
        target_link_libraries(Sturdy::Metal INTERFACE SturdyMetalCpp
            "-framework Metal"
            "-framework MetalKit"
            "-framework QuartzCore"
            "${_sturdy_foundation_framework}"
        )
    endif()
endfunction()

# Web's only graphics API. Unlike every other dependency in this file, WebGPU is not a FetchContent
# checkout we control: `--use-port=emdawnwebgpu` tells em++ itself to download and build Dawn's
# pinned webgpu.h/webgpu_cpp.h implementation (see
# https://dawn.googlesource.com/dawn/+/HEAD/src/emdawnwebgpu/pkg/README.md), cached inside the
# Emscripten toolchain's own ports cache. That means there is no source directory here for
# sturdy_register_license() to point at — collecting Dawn's license text is left as a follow-up
# once a Web/WebGPU renderer backend actually exists to consume it.
function(sturdy_configure_webgpu)
    if(NOT TARGET Sturdy::WebGPU)
        add_library(Sturdy::WebGPU INTERFACE IMPORTED GLOBAL)
        target_compile_options(Sturdy::WebGPU INTERFACE "--use-port=emdawnwebgpu")
        target_link_options(Sturdy::WebGPU INTERFACE "--use-port=emdawnwebgpu")
        # Core's WebGPU RHI backend (Core/src/Core/WebGPU/RHI/WebGpuAdapter.cpp) turns every async
        # WebGPU entry point (instance/adapter/device request) into the synchronous call the RHI
        # declares by requiring WGPUInstanceFeatureName_TimedWaitAny and blocking on
        # wgpuInstanceWaitAny. The emdawnwebgpu port's JS glue only implements that wait
        # (emwgpuWaitAny in library_webgpu.js) inside an `#if ASYNCIFY` block -- without it, the
        # feature is simply never advertised as supported, so wgpuCreateInstance rejects it as an
        # unsatisfiable *required* feature and every Web WebGPU backend fails to even construct an
        # instance. ASYNCIFY lets the wasm call stack actually suspend while awaiting the
        # corresponding JS Promise, which is what makes this true synchronous-looking wait work.
        target_compile_options(Sturdy::WebGPU INTERFACE "-sASYNCIFY=1")
        target_link_options(Sturdy::WebGPU INTERFACE "-sASYNCIFY=1")
    endif()
endfunction()

function(sturdy_find_slang)
    if(STURDY_SLANG_LIBRARY AND STURDY_SLANG_INCLUDE_DIR)
        add_library(SturdySlangImported UNKNOWN IMPORTED GLOBAL)
        set_target_properties(SturdySlangImported PROPERTIES
            IMPORTED_LOCATION "${STURDY_SLANG_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${STURDY_SLANG_INCLUDE_DIR}"
        )
        set(_sturdy_slang_target SturdySlangImported)
    else()
        find_package(Slang CONFIG QUIET
            HINTS
                "${STURDY_SLANG_ROOT}"
                "$ENV{SLANG_SDK}"
                "$ENV{SLANG_ROOT}"
        )

        if(TARGET Slang::slang)
            set(_sturdy_slang_target Slang::slang)
        elseif(TARGET slang::slang)
            set(_sturdy_slang_target slang::slang)
        elseif(TARGET slang)
            set(_sturdy_slang_target slang)
        else()
            find_path(STURDY_SLANG_INCLUDE_DIR
                NAMES slang.h
                HINTS
                    "${STURDY_SLANG_ROOT}"
                    "$ENV{SLANG_SDK}"
                    "$ENV{SLANG_ROOT}"
                PATH_SUFFIXES include
            )

            find_library(STURDY_SLANG_LIBRARY
                NAMES slang slang-compiler
                HINTS
                    "${STURDY_SLANG_ROOT}"
                    "$ENV{SLANG_SDK}"
                    "$ENV{SLANG_ROOT}"
                PATH_SUFFIXES lib lib64 bin
            )

            if(NOT STURDY_SLANG_INCLUDE_DIR OR NOT STURDY_SLANG_LIBRARY)
                message(FATAL_ERROR
                    "Could not find the Slang SDK. Install Slang or set STURDY_SLANG_ROOT, "
                    "SLANG_SDK, SLANG_ROOT, STURDY_SLANG_LIBRARY, or STURDY_SLANG_INCLUDE_DIR."
                )
            endif()

            add_library(SturdySlangImported UNKNOWN IMPORTED GLOBAL)
            set_target_properties(SturdySlangImported PROPERTIES
                IMPORTED_LOCATION "${STURDY_SLANG_LIBRARY}"
                INTERFACE_INCLUDE_DIRECTORIES "${STURDY_SLANG_INCLUDE_DIR}"
            )
            set(_sturdy_slang_target SturdySlangImported)
        endif()
    endif()

    if(NOT TARGET Sturdy::Slang)
        add_library(Sturdy::Slang INTERFACE IMPORTED GLOBAL)
        target_link_libraries(Sturdy::Slang INTERFACE "${_sturdy_slang_target}")
    endif()
endfunction()

function(sturdy_fetch_slang)
    # Honor manual overrides even in fetch mode.
    if(STURDY_SLANG_LIBRARY AND STURDY_SLANG_INCLUDE_DIR)
        sturdy_find_slang()
        return()
    endif()

    # Slang does NOT respect the global BUILD_SHARED_LIBS=OFF (forced by this repo's own
    # CMakeLists.txt) -- it gates its own compiler library's SHARED/STATIC choice through this
    # separate SLANG_LIB_TYPE option instead (see slang's top-level CMakeLists.txt's enum_option()
    # call), which defaults to SHARED regardless. Left at that default, Slang produces a real
    # slang-compiler.dll (and, on Windows, a slang.dll proxy that forwards to it) that must ship
    # next to any executable calling into the compiler -- forcing STATIC here instead bakes the
    # whole compiler directly into Sturdy::Slang's static archive, so no such DLL exists at all.
    # (slang-glslang.dll is unaffected either way -- it is always a MODULE, a lazily dlopen()'d
    # downstream-compiler plugin Slang probes for at runtime, never a link-time dependency, and
    # this engine does not use it; its absence is a soft, non-fatal miss.)
    set(SLANG_LIB_TYPE STATIC CACHE STRING "" FORCE)
    set(SLANG_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SLANG_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SLANG_ENABLE_REPLAYER OFF CACHE BOOL "" FORCE)
    set(SLANG_ENABLE_SLANGC OFF CACHE BOOL "" FORCE)
    # None of these vendor-specific paths are ever reached by this engine on any platform (no CUDA
    # kernel compilation, no OptiX/NVAPI, no Nsight Aftermath crash dumps, no D3D-on-Vulkan
    # translation), so they are forced off unconditionally rather than left at Slang's own AUTO
    # default. That default is what breaks an Emscripten configure specifically: left on AUTO,
    # Slang's auto_option() calls find_package(CUDAToolkit) unconditionally, and cross-compiling to
    # Emscripten sends CMake's CUDAToolkit module down a path where it reports cudart missing and
    # then crashes inside its own _CUDAToolkit_find_and_add_import_lib helper trying to build an
    # imported target for it anyway (reproduced with CMake 4.4.3) -- a bug in a module this engine
    # has no reason to invoke at all.
    # CUDA/OptiX/NVAPI/Aftermath are declared via Slang's own auto_option() (cmake/AutoOption.cmake),
    # which stores them as CACHE STRING with an AUTO/ON/OFF STRINGS property, not CACHE BOOL --
    # matching that exactly rather than guessing avoids a stale mismatched-type cache entry.
    set(SLANG_ENABLE_CUDA OFF CACHE STRING "" FORCE)
    set(SLANG_ENABLE_OPTIX OFF CACHE STRING "" FORCE)
    set(SLANG_ENABLE_NVAPI OFF CACHE STRING "" FORCE)
    set(SLANG_ENABLE_AFTERMATH OFF CACHE STRING "" FORCE)
    # Declared via advanced_option() -> option(), a plain CACHE BOOL, unlike the four above.
    set(SLANG_ENABLE_DX_ON_VK OFF CACHE BOOL "" FORCE)
    if(STURDY_OS STREQUAL "Web")
        # Slang's own SlangTarget.cmake (slang_add_target()) runs a POST_BUILD objcopy/strip
        # sequence on every EXECUTABLE/SHARED/MODULE target when this is on (its default), to split
        # debug info into a sidecar .dwarf file -- a real, useful feature on a native ELF toolchain,
        # but Emscripten's em++ produces a .js/.wasm pair, and llvm-objcopy rejects the .js file
        # outright ("was not recognized as a valid object file"), failing every such target's link
        # step, including Slang's own build-time code generators (slang-generate, slang-embed, etc.)
        # that this build needs to actually produce Slang's generated sources.
        set(SLANG_ENABLE_SPLIT_DEBUG_INFO OFF CACHE BOOL "" FORCE)
    endif()
    # Build only the target backends the current platform can consume. The renderer still rejects
    # Metal/WebGPU until their RHI module creation paths exist, but keeping Slang capable of emitting
    # their formats lets those backends be integrated without rebuilding the compiler dependency.
    set(SLANG_ENABLE_DXIL OFF CACHE BOOL "" FORCE)
    set(SLANG_ENABLE_METAL OFF CACHE BOOL "" FORCE)
    set(SLANG_ENABLE_WGSL OFF CACHE BOOL "" FORCE)
    if(STURDY_OS STREQUAL "Windows")
        set(SLANG_ENABLE_DXIL ON CACHE BOOL "" FORCE)
    elseif(STURDY_OS STREQUAL "MacOS")
        set(SLANG_ENABLE_METAL ON CACHE BOOL "" FORCE)
    elseif(STURDY_OS STREQUAL "Web")
        set(SLANG_ENABLE_WGSL ON CACHE BOOL "" FORCE)
    endif()
    set(SLANG_ENABLE_GFX OFF CACHE BOOL "" FORCE)
    set(SLANG_ENABLE_SLANGD OFF CACHE BOOL "" FORCE)
    set(SLANG_ENABLE_SPIRV_TOOLS_MIMALLOC OFF CACHE BOOL "" FORCE)
    set(SLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    # slang-rhi is Slang's own example/test graphics-abstraction harness (unrelated to this
    # engine's renderer) and its test target does not configure cleanly when cross-compiling to
    # Emscripten, so it stays off everywhere rather than only on Web.
    set(SLANG_ENABLE_SLANG_RHI OFF CACHE BOOL "" FORCE)
    # On Windows x64 Slang downloads prebuilt webgpu_dawn and slang-tint shared libraries for its own WebGPU tests. The
    # former is an IMPORTED target named exactly like the webgpu_dawn this engine builds from source (configure fails
    # with "an imported target with the same name already exists"), and the engine needs neither. Defined-but-empty
    # URLs skip both fetches.
    set(SLANG_WEBGPU_DAWN_BINARY_URL "" CACHE STRING "" FORCE)
    set(SLANG_SLANG_TINT_BINARY_URL "" CACHE STRING "" FORCE)

    # Slang's copy_slang_headers target is always dirty upstream because it has no declared output.
    # Populate it without adding its subdirectory, patch that target into a stamped custom command,
    # then add the source tree normally so the generated Ninja graph is incrementally correct.
    sturdy_fetchcontent_declare(slang
        GIT_REPOSITORY https://github.com/shader-slang/slang.git
        GIT_TAG ${STURDY_SLANG_TAG}
        SOURCE_SUBDIR "__sturdy_populate_only__"
    )
    FetchContent_MakeAvailable(slang)
    sturdy_patch_slang_header_copy_target("${slang_SOURCE_DIR}")
    # v2026.11 bug: slang-parser.cpp uses INT_MIN without including <climits>.
    # Patch the file after download but before the build compiles it.
    set(_slang_parser "${slang_SOURCE_DIR}/source/slang/slang-parser.cpp")
    if(EXISTS "${_slang_parser}")
        file(READ "${_slang_parser}" _slang_parser_content)
        if(NOT _slang_parser_content MATCHES "#include <climits>")
            string(REPLACE "#include <optional>"
                           "#include <optional>\n#include <climits>"
                           _slang_parser_content "${_slang_parser_content}")
            file(WRITE "${_slang_parser}" "${_slang_parser_content}")
        endif()
    endif()

    # Slang runs some of its own executables during its build to generate sources. A cross build cannot run target
    # binaries, so build those generators for the build machine first and point Slang at them (the route Slang's own
    # docs give for cross compiling). Web is the exception: Emscripten runs them through node instead (see below).
    if(CMAKE_CROSSCOMPILING AND NOT STURDY_OS STREQUAL "Web" AND NOT SLANG_GENERATORS_PATH)
        sturdy_build_host_slang_generators("${slang_SOURCE_DIR}")
    endif()
    if(NOT TARGET slang AND NOT TARGET slang::slang AND NOT TARGET Slang::slang)
        if(STURDY_OS STREQUAL "Web")
            # Slang's own build runs several of its executables *during the build* to generate
            # sources it then compiles (slang-generate/slang-embed/slang-lookup-generator/
            # slang-capability-generator/slang-spirv-embed-generator), invoked automatically through
            # node via Emscripten's CMAKE_CROSSCOMPILING_EMULATOR. Those executables link fine, but
            # without this flag their compiled-in file I/O only sees Emscripten's default virtual
            # MEMFS/NODEFS sandbox, not the real host filesystem: an absolute path like the one CMake
            # passes for the generated-source destination fails to open ("failed to open ... for
            # reading" -- a fopen() for write, misreported), and a relative one silently resolves
            # inside the sandbox and writes nothing anyone can find. -sNODERAWFS=1 makes libc's file
            # calls go straight to Node's real fs module instead, which is exactly what a
            # command-line code-generation tool needs.
            #
            # `sturdy_fetch_slang` is a function(), so this override is naturally scoped to this
            # add_subdirectory call alone and reverts to the caller's value the moment the function
            # returns -- it is meaningless -- Node is not present -- for this engine's own
            # browser-facing executables, and actively wrong for slang-wasm, Slang's own
            # browser-facing WASM module (EXCLUDE_FROM_ALL in its own CMakeLists, so it is never built
            # here, but this still avoids relying on that to stay true upstream).
            # slang-fiddle (Slang's own template/codegen tool, run the same way) processes large
            # template files well past whatever fixed initial heap Emscripten sizes a WASM module's
            # linear memory at by default, and aborts with "Aborted(OOM)" rather than growing it.
            # -sALLOW_MEMORY_GROWTH=1 is Emscripten's flag for exactly that: let the WASM memory
            # object grow on demand instead of failing at a size picked for a typical browser module,
            # which is not the profile of a native-scale command-line tool.
            string(APPEND CMAKE_EXE_LINKER_FLAGS " -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1")
        endif()
        add_subdirectory("${slang_SOURCE_DIR}" "${slang_BINARY_DIR}" EXCLUDE_FROM_ALL SYSTEM)
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(slang slang::slang Slang::slang slang-compiler)
    sturdy_register_license(slang "${slang_SOURCE_DIR}")

    if(TARGET slang::slang)
        set(_target slang::slang)
    elseif(TARGET Slang::slang)
        set(_target Slang::slang)
    elseif(TARGET slang)
        set(_target slang)
    else()
        message(FATAL_ERROR
            "Slang source build completed but no slang target was exported. "
            "Set STURDY_SLANG_LIBRARY and STURDY_SLANG_INCLUDE_DIR to provide a prebuilt library manually."
        )
    endif()

    if(NOT TARGET Sturdy::Slang)
        add_library(Sturdy::Slang INTERFACE IMPORTED GLOBAL)
        target_link_libraries(Sturdy::Slang INTERFACE "${_target}")
    endif()
endfunction()

set(STURDY_HOST_C_COMPILER "clang" CACHE STRING "Build-machine C compiler for tools a cross build has to run (Slang's generators).")
set(STURDY_HOST_CXX_COMPILER "clang++" CACHE STRING "Build-machine C++ compiler for tools a cross build has to run (Slang's generators).")

# Configures and builds Slang's `all-generators` target for the build machine, at configure time, and sets
# SLANG_GENERATORS_PATH to the result. The host build runs without the cross toolchain (its compilers, flags and
# toolchain file are scrubbed from the environment) and is cached in the build tree, so it only costs the first configure.
function(sturdy_build_host_slang_generators slang_source_dir)
    set(_host_build "${CMAKE_BINARY_DIR}/slang-host-generators")
    set(_host_env ${CMAKE_COMMAND} -E env
        --unset=CC --unset=CXX --unset=CFLAGS --unset=CXXFLAGS --unset=LDFLAGS --unset=CMAKE_TOOLCHAIN_FILE)
    if(NOT EXISTS "${_host_build}/CMakeCache.txt")
        message(STATUS "Cross compiling: building Slang's code generators for the build machine (once)")
        execute_process(
            COMMAND ${_host_env} ${CMAKE_COMMAND} -S "${slang_source_dir}" -B "${_host_build}" -G Ninja
                -DCMAKE_BUILD_TYPE=Release
                -DCMAKE_C_COMPILER=${STURDY_HOST_C_COMPILER}
                -DCMAKE_CXX_COMPILER=${STURDY_HOST_CXX_COMPILER}
                -DSLANG_SLANG_LLVM_FLAVOR=DISABLE
                -DSLANG_ENABLE_SLANG_RHI=OFF
                -DSLANG_ENABLE_TESTS=OFF
                -DSLANG_ENABLE_EXAMPLES=OFF
                -DSLANG_ENABLE_GFX=OFF
                -DSLANG_ENABLE_SLANGD=OFF
                -DSLANG_ENABLE_SLANGC=OFF
                -DSLANG_ENABLE_REPLAYER=OFF
                -DSLANG_WEBGPU_DAWN_BINARY_URL=
                -DSLANG_SLANG_TINT_BINARY_URL=
            RESULT_VARIABLE _result)
        if(NOT _result EQUAL 0)
            file(REMOVE "${_host_build}/CMakeCache.txt")
            message(FATAL_ERROR "Configuring Slang's host generators failed (${_result}).")
        endif()
    endif()
    execute_process(
        COMMAND ${_host_env} ${CMAKE_COMMAND} --build "${_host_build}" --target all-generators
        RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "Building Slang's host generators failed (${_result}).")
    endif()
    file(GLOB _generator_dirs LIST_DIRECTORIES TRUE "${_host_build}/generators/*/bin")
    list(GET _generator_dirs 0 _generators)
    if(NOT IS_DIRECTORY "${_generators}")
        message(FATAL_ERROR "Slang's host generators were built but not found under ${_host_build}/generators.")
    endif()
    set(SLANG_GENERATORS_PATH "${_generators}" CACHE PATH "Slang generators built for the build machine." FORCE)
endfunction()

function(sturdy_fetch_glm)
    set(GLM_ENABLE_CXX_20 ON CACHE BOOL "" FORCE)
    set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(glm
        GIT_REPOSITORY https://github.com/g-truc/glm.git
        GIT_TAG ${STURDY_GLM_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(glm)
    sturdy_mark_dependency_targets_exclude_from_all(glm glm::glm)
    sturdy_register_license(glm "${glm_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_vma)
    sturdy_fetchcontent_declare(vma
        GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
        GIT_TAG ${STURDY_VMA_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET NAMES VulkanMemoryAllocator
    )
    FetchContent_MakeAvailable(vma)
    sturdy_mark_dependency_targets_exclude_from_all(VulkanMemoryAllocator GPUOpen::VulkanMemoryAllocator VulkanMemoryAllocator::VulkanMemoryAllocator)
    sturdy_register_license(vma "${vma_SOURCE_DIR}")
endfunction()

# D3D12's suballocator, mirroring the role Sturdy::VMA plays for the Vulkan backend (see
# sturdy_fetch_vma above). Windows-only: guarded at the call site, not here, so this function stays
# consistent with the other per-dependency fetch functions in this file (none of them self-guard).
function(sturdy_fetch_d3d12ma)
    sturdy_fetchcontent_declare(d3d12ma
        GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator.git
        GIT_TAG ${STURDY_D3D12MA_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET NAMES D3D12MemoryAllocator unofficial-d3d12-memory-allocator
    )
    FetchContent_MakeAvailable(d3d12ma)
    if(TARGET D3D12MemoryAllocator)
        # Upstream's own CMakeLists.txt (src/CMakeLists.txt) only exposes include/ via the legacy,
        # directory-scoped include_directories() at its top level -- it never calls
        # target_include_directories() on the D3D12MemoryAllocator target itself, so nothing outside
        # that directory scope (i.e. every consumer here) ever sees D3D12MemAlloc.h on its include
        # path from just linking the target. Fixed up here rather than patching their CMakeLists.txt.
        target_include_directories(D3D12MemoryAllocator PUBLIC "${d3d12ma_SOURCE_DIR}/include")

        # Upstream pins CXX_STANDARD 14 unconditionally. Clang in strict C++14 mode fails to compile
        # D3D12MemAlloc.cpp with "copying member subobject of type std::atomic<UINT> invokes deleted
        # constructor" (several classes hold an atomic member without an explicitly-declared/deleted
        # copy constructor, and C++14's implicit special-member-function rules pick a copy where C++17
        # picks a move); this is a known upstream/Clang interaction, not a real logic bug, and bumping
        # only this fetched target's standard resolves it without touching upstream source.
        set_target_properties(D3D12MemoryAllocator PROPERTIES CXX_STANDARD 17)
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(
        D3D12MemoryAllocator
        GPUOpen::D3D12MemoryAllocator
        D3D12MemoryAllocator::D3D12MemoryAllocator
        unofficial::d3d12-memory-allocator
        unofficial::d3d12-memory-allocator::d3d12-memory-allocator
    )
    sturdy_register_license(d3d12ma "${d3d12ma_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_volk)
    set(VOLK_INSTALL OFF CACHE BOOL "" FORCE)
    set(VOLK_PULL_IN_VULKAN ON CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(volk
        GIT_REPOSITORY https://github.com/zeux/volk.git
        GIT_TAG ${STURDY_VOLK_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    if(STURDY_CROSS_VULKAN_HEADERS_DIR)
        set(VULKAN_HEADERS_INSTALL_DIR "${STURDY_CROSS_VULKAN_HEADERS_DIR}") # function scope: volk's configure only
    endif()
    FetchContent_MakeAvailable(volk)
    if(WIN32 AND TARGET volk)
        # PRIVATE, not the public VOLK_STATIC_DEFINES mechanism: this only needs to affect volk.c's
        # own compilation (so volkLoadDevice() actually populates the Win32-only function pointers —
        # vkImportSemaphoreWin32HandleKHR and friends — that Core/Vulkan/Rhi/VulkanRhiBridgeComposition.cpp
        # declares and links against for the composition-present fallback). Defining
        # VK_USE_PLATFORM_WIN32_KHR PUBLICLY on the volk target would instead force every other Core
        # Vulkan translation unit that plainly #include "volk.h"s (nearly all of them, and none of
        # them include windows.h first) to suddenly need Win32 types they've never had to declare —
        # PRIVATE keeps this isolated to the one .c file that actually needs it.
        #
        # volk.c reaches vulkan_win32.h (via volk.h -> vulkan.h) as its very first line, before its
        # own minimal HINSTANCE/HMODULE/LPCSTR/FARPROC shims further down — those types have to already
        # exist by then, hence force-including windows.h ahead of everything via -include (volk.c's own
        # `#if defined(_MINWINDEF_)` guard around its FARPROC shim shows this exact scenario, windows.h
        # already processed before its shims run, is an anticipated case, not an unsupported one).
        target_compile_definitions(volk PRIVATE VK_USE_PLATFORM_WIN32_KHR NOMINMAX WIN32_LEAN_AND_MEAN)
        if(MSVC)
            target_compile_options(volk PRIVATE "/FIwindows.h") # clang-cl / cl spelling of -include
        else()
            target_compile_options(volk PRIVATE "-include" "windows.h")
        endif()
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(volk volk::volk)
    sturdy_register_license(volk "${volk_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_sdl3)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_PIPEWIRE OFF CACHE BOOL "" FORCE)
    set(SDL_PIPEWIRE_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    set(SDL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
    set(SDL_DISABLE_INSTALL_DOCS ON CACHE BOOL "" FORCE)
    if(WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
        set(LIBC_HAS_ITOA "" CACHE INTERNAL "Have symbol itoa" FORCE)
    endif()
    sturdy_preseed_sdl3_linux_checks()

    sturdy_fetchcontent_declare(SDL3
        GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
        GIT_TAG ${STURDY_SDL3_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(SDL3)
    # SDL3 links Foundation as $<LINK_LIBRARY:FRAMEWORK,Foundation>; see sturdy_apple_foundation_framework.
    sturdy_unclash_apple_foundation_links("${sdl3_SOURCE_DIR}")
    sturdy_mark_dependency_targets_exclude_from_all(SDL3 SDL3::SDL3 SDL3::SDL3-static SDL3-static)
    sturdy_register_license(sdl3 "${sdl3_SOURCE_DIR}")
endfunction()

function(sturdy_preseed_sdl3_linux_checks)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_CROSSCOMPILING)
        return()
    endif()

    set(_sdl_true_checks
        LIBC_IS_GLIBC
        HAVE_ALLOCA_H
        HAVE_LIBM
        HAVE_FDATASYNC
        HAVE_GETAUXVAL
        HAVE_GETHOSTNAME
        HAVE_GETPAGESIZE
        HAVE_GETRESGID
        HAVE_GETRESUID
        HAVE_GMTIME_R
        HAVE_LOCALTIME_R
        HAVE_MEMFD_CREATE
        HAVE_NANOSLEEP
        HAVE_NL_LANGINFO
        HAVE_POSIX_FALLOCATE
        HAVE_POSIX_SPAWN_FILE_ACTIONS_ADDCHDIR_NP
        HAVE_PPOLL
        HAVE_SA_SIGACTION
        HAVE_SETJMP
        HAVE_SIGACTION
        HAVE_SIGTIMEDWAIT
        HAVE_ST_MTIM
        HAVE_SYSCONF
        ICONV_IN_LIBC
        LIBC_HAS_ABS
        LIBC_HAS_ACOS
        LIBC_HAS_ACOSF
        LIBC_HAS_ASIN
        LIBC_HAS_ASINF
        LIBC_HAS_ATAN
        LIBC_HAS_ATAN2
        LIBC_HAS_ATAN2F
        LIBC_HAS_ATANF
        LIBC_HAS_ATOF
        LIBC_HAS_ATOI
        LIBC_HAS_BCOPY
        LIBC_HAS_CEIL
        LIBC_HAS_CEILF
        LIBC_HAS_COPYSIGN
        LIBC_HAS_COPYSIGNF
        LIBC_HAS_COS
        LIBC_HAS_COSF
        LIBC_HAS_EXP
        LIBC_HAS_EXPF
        LIBC_HAS_FABS
        LIBC_HAS_FABSF
        LIBC_HAS_FLOAT_H
        LIBC_HAS_FLOOR
        LIBC_HAS_FLOORF
        LIBC_HAS_FMOD
        LIBC_HAS_FMODF
        LIBC_HAS_FOPEN64
        LIBC_HAS_FSEEKO
        LIBC_HAS_FSEEKO64
        LIBC_HAS_GETENV
        LIBC_HAS_ICONV_H
        LIBC_HAS_INDEX
        LIBC_HAS_INTTYPES_H
        LIBC_HAS_ISINF
        LIBC_HAS_ISINFF
        LIBC_HAS_ISNAN
        LIBC_HAS_ISNANF
        LIBC_HAS_LIMITS_H
        LIBC_HAS_LOG
        LIBC_HAS_LOG10
        LIBC_HAS_LOG10F
        LIBC_HAS_LOGF
        LIBC_HAS_LROUND
        LIBC_HAS_LROUNDF
        LIBC_HAS_MALLOC
        LIBC_HAS_MALLOC_H
        LIBC_HAS_MATH_H
        LIBC_HAS_MEMCMP
        LIBC_HAS_MEMCPY
        LIBC_HAS_MEMMOVE
        LIBC_HAS_MEMORY_H
        LIBC_HAS_MEMSET
        LIBC_HAS_MODF
        LIBC_HAS_MODFF
        LIBC_HAS_POW
        LIBC_HAS_POWF
        LIBC_HAS_PUTENV
        LIBC_HAS_RINDEX
        LIBC_HAS_ROUND
        LIBC_HAS_ROUNDF
        LIBC_HAS_SCALBN
        LIBC_HAS_SCALBNF
        LIBC_HAS_SETENV
        LIBC_HAS_SIGNAL_H
        LIBC_HAS_SIN
        LIBC_HAS_SINF
        LIBC_HAS_SQRT
        LIBC_HAS_SQRTF
        LIBC_HAS_SSCANF
        LIBC_HAS_STDARG_H
        LIBC_HAS_STDBOOL_H
        LIBC_HAS_STDDEF_H
        LIBC_HAS_STDINT_H
        LIBC_HAS_STDIO_H
        LIBC_HAS_STDLIB_H
        LIBC_HAS_STRCASESTR
        LIBC_HAS_STRCHR
        LIBC_HAS_STRCMP
        LIBC_HAS_STRINGS_H
        LIBC_HAS_STRING_H
        LIBC_HAS_STRLCAT
        LIBC_HAS_STRLCPY
        LIBC_HAS_STRLEN
        LIBC_HAS_STRNCMP
        LIBC_HAS_STRNLEN
        LIBC_HAS_STRPBRK
        LIBC_HAS_STRRCHR
        LIBC_HAS_STRSTR
        LIBC_HAS_STRTOD
        LIBC_HAS_STRTOK_R
        LIBC_HAS_STRTOL
        LIBC_HAS_STRTOLL
        LIBC_HAS_STRTOUL
        LIBC_HAS_STRTOULL
        LIBC_HAS_SYS_TYPES_H
        LIBC_HAS_TAN
        LIBC_HAS_TANF
        LIBC_HAS_TIME_H
        LIBC_HAS_TRUNC
        LIBC_HAS_TRUNCF
        LIBC_HAS_UNSETENV
        LIBC_HAS_VSNPRINTF
        LIBC_HAS_VSSCANF
        LIBC_HAS_WCHAR_H
        LIBC_HAS_WCSCMP
        LIBC_HAS_WCSDUP
        LIBC_HAS_WCSLCAT
        LIBC_HAS_WCSLCPY
        LIBC_HAS_WCSLEN
        LIBC_HAS_WCSNCMP
        LIBC_HAS_WCSNLEN
        LIBC_HAS_WCSSTR
        LIBC_HAS_WCSTOL
        LIBC_HAS__EXIT
    )

    set(_sdl_false_checks
        HAVE_ELF_AUX_INFO
        HAVE_POSIX_SPAWN_FILE_ACTIONS_ADDCHDIR
        HAVE_SYSCTLBYNAME
        ICONV_IN_LIBICONV
        LIBC_HAS_ITOA
        LIBC_HAS_SQR
        LIBC_HAS_STRNSTR
        LIBC_HAS__I64TOA
        LIBC_HAS__LTOA
    )

    foreach(_check IN LISTS _sdl_true_checks)
        set(${_check} "1" CACHE INTERNAL "Preseeded SDL3 Linux configure check")
    endforeach()

    foreach(_check IN LISTS _sdl_false_checks)
        set(${_check} "" CACHE INTERNAL "Preseeded SDL3 Linux configure check")
    endforeach()
endfunction()

function(sturdy_fetch_glfw)
    # Upstream's official static binaries when this platform has them (cmake/SturdyPrebuilt.cmake); otherwise the source build below.
    sturdy_prebuilt_glfw(_glfw_prebuilt)
    if(_glfw_prebuilt)
        return()
    endif()

    set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(glfw
        GIT_REPOSITORY https://github.com/glfw/glfw.git
        GIT_TAG ${STURDY_GLFW_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET NAMES glfw3 glfw
    )
    FetchContent_MakeAvailable(glfw)
    sturdy_mark_dependency_targets_exclude_from_all(glfw glfw3 glfw::glfw glfw3::glfw)
    sturdy_register_license(glfw "${glfw_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_fmt)
    set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
    set(FMT_DOC OFF CACHE BOOL "" FORCE)
    set(FMT_TEST OFF CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(fmt
        GIT_REPOSITORY https://github.com/fmtlib/fmt.git
        GIT_TAG ${STURDY_FMT_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(fmt)
    sturdy_mark_dependency_targets_exclude_from_all(fmt fmt::fmt fmt-header-only fmt::fmt-header-only)
    sturdy_register_license(fmt "${fmt_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_spdlog)
    # Share the standalone {fmt} fetched by sturdy_fetch_fmt (which must run first) instead of
    # spdlog's bundled copy. spdlog reuses an existing fmt::fmt target when one is defined
    # (its CMake only find_package(fmt)s when the target is missing), so this just flips the mode.
    set(SPDLOG_FMT_EXTERNAL ON CACHE BOOL "" FORCE)
    set(SPDLOG_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
    set(SPDLOG_BUILD_EXAMPLE_HO OFF CACHE BOOL "" FORCE)
    set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(SPDLOG_BUILD_TESTS_HO OFF CACHE BOOL "" FORCE)
    set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)
    set(SPDLOG_BUILD_WARNINGS OFF CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(spdlog
        GIT_REPOSITORY https://github.com/gabime/spdlog.git
        GIT_TAG ${STURDY_SPDLOG_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(spdlog)
    sturdy_mark_dependency_targets_exclude_from_all(spdlog spdlog::spdlog spdlog::spdlog_header_only)
    sturdy_register_license(spdlog "${spdlog_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_mimalloc)
    set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(MI_BUILD_OBJECT OFF CACHE BOOL "" FORCE)
    # Keep engine C++ new/delete and Foundation::Memory on mimalloc, but do not export
    # malloc/free from the executable. Interposing debug mimalloc into system shared
    # libraries such as SDL3 corrupts allocator ownership during their startup paths.
    set(MI_OVERRIDE OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_BENCH OFF CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(mimalloc
        GIT_REPOSITORY https://github.com/microsoft/mimalloc.git
        GIT_TAG ${STURDY_MIMALLOC_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(mimalloc)
    sturdy_mark_dependency_targets_exclude_from_all(mimalloc mimalloc-static mimalloc::mimalloc-static mimalloc::mimalloc)
    sturdy_register_license(mimalloc "${mimalloc_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_freetype)
    # FreeType gives HarfBuzz's hb-ft backend a real hinting engine (TrueType bytecode interpreter
    # + the CFF/PostScript hinter) — Text's own outline extraction (Text/Outline.cpp, hb-draw) is
    # otherwise FreeType-agnostic and stays that way; this is purely so a Font can optionally be
    # loaded through hb-ft with hinting enabled instead of the plain hb-ot (unhinted) path. Disable
    # everything FreeType can optionally depend on (HarfBuzz itself, PNG/zlib/bzip2 for embedded
    # bitmap strikes/compressed tables this engine's fonts don't use, brotli for WOFF2) to keep
    # this a small, dependency-free static library.
    set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
    # No "CONFIG" restriction (unlike this file's other FIND_PACKAGE_ARGS): FreeType's own distro
    # packages mostly only support CMake's bundled Module-mode FindFreetype.cmake, not an exported
    # Config package. Module-mode discovery matters here specifically because HarfBuzz frequently
    # resolves to a *system* package too (see sturdy_fetch_harfbuzz) — when it does, its hb-ft
    # backend is already linked against the system libfreetype.so, so our own FT_Face-creating code
    # (Font::load_hinted) must link that exact same library, not a separately-built copy, or the
    # two FreeType copies' symbols/struct layouts can clash at runtime.
    sturdy_fetchcontent_declare(freetype
        GIT_REPOSITORY https://github.com/freetype/freetype.git
        GIT_TAG ${STURDY_FREETYPE_TAG}
        FIND_PACKAGE_ARGS QUIET
    )
    FetchContent_MakeAvailable(freetype)
    sturdy_mark_dependency_targets_exclude_from_all(freetype freetype::freetype)
    sturdy_register_license(freetype "${freetype_SOURCE_DIR}")
endfunction()

# Some SDKs put a `bin/` on PATH whose parent prefix carries a *broken* copy of a package config: CUDA's
# /opt/cuda/lib/cmake/harfbuzz/harfbuzz-config.cmake names /opt/cuda/include/harfbuzz, which does not exist, and the
# config reports that with message(FATAL_ERROR), which find_package cannot recover from. CMake derives search
# prefixes from PATH, so a machine with CUDA installed cannot configure at all. Before looking the package up,
# add every such prefix to CMAKE_IGNORE_PREFIX_PATH so the real system package (or the fetched source) is used.
function(sturdy_ignore_prefixes_with_broken_package_config package_lower)
    set(_ignored "")
    string(REPLACE ":" ";" _path_entries "$ENV{PATH}")
    foreach(_entry IN LISTS _path_entries)
        if(_entry STREQUAL "")
            continue()
        endif()
        get_filename_component(_prefix "${_entry}" DIRECTORY)
        set(_config "${_prefix}/lib/cmake/${package_lower}/${package_lower}-config.cmake")
        if(NOT EXISTS "${_config}")
            continue()
        endif()
        # The config derives its prefix textually from the path it was found under (CMAKE_CURRENT_LIST_DIR, not the
        # real path). /opt/cuda/lib/cmake is a symlink into /usr/lib/cmake here, so the very same file is fine when
        # reached as /usr/... and fatal when reached as /opt/cuda/...; judge it by the path CMake would use.
        get_filename_component(_config_dir "${_config}" DIRECTORY)
        get_filename_component(_prefix "${_config_dir}/../../.." ABSOLUTE)
        # Never ignore the roots of the system itself.
        if(_prefix MATCHES "^/*$" OR _prefix MATCHES "^/usr/*$" OR _prefix MATCHES "^/usr/local/*$")
            continue()
        endif()
        file(STRINGS "${_config}" _lines REGEX "^[ \t]*set_and_check\\(")
        foreach(_line IN LISTS _lines)
            # set_and_check(NAME "<path>"), where <path> may start with ${PACKAGE_PREFIX_DIR} (the config's own prefix).
            if(_line MATCHES "set_and_check\\([A-Za-z_]+ +\"([^\"]+)\"\\)")
                string(REPLACE "\${PACKAGE_PREFIX_DIR}" "${_prefix}" _path "${CMAKE_MATCH_1}")
                if(NOT _path MATCHES "\\$" AND NOT EXISTS "${_path}")
                    list(APPEND _ignored "${_prefix}")
                    message(STATUS "Ignoring ${_prefix} for find_package(${package_lower}): its config refers to missing '${_path}'")
                    break()
                endif()
            endif()
        endforeach()
    endforeach()
    if(_ignored)
        list(REMOVE_DUPLICATES _ignored)
        list(APPEND CMAKE_IGNORE_PREFIX_PATH ${_ignored})
        set(CMAKE_IGNORE_PREFIX_PATH "${CMAKE_IGNORE_PREFIX_PATH}" PARENT_SCOPE)
        # A configure that failed on the broken config still cached its location, and find_package trusts the cache
        # (`<pkg>_DIR`) before it searches, so the ignore list would never be consulted again. Forget such an entry.
        if(DEFINED CACHE{${package_lower}_DIR})
            foreach(_prefix IN LISTS _ignored)
                string(FIND "${${package_lower}_DIR}" "${_prefix}/" _at)
                if(_at EQUAL 0)
                    message(STATUS "Dropping cached ${package_lower}_DIR=${${package_lower}_DIR} (inside ignored prefix ${_prefix})")
                    unset(${package_lower}_DIR CACHE)
                    break()
                endif()
            endforeach()
        endif()
    endif()
endfunction()

function(sturdy_fetch_harfbuzz)
    sturdy_ignore_prefixes_with_broken_package_config(harfbuzz)
    set(HB_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(HB_BUILD_SUBSET OFF CACHE BOOL "" FORCE)
    # ON so hb-ft.cc (the FreeType-backed hb_font_t backend) is compiled in — this is what lets
    # Text::Font optionally load through FreeType with hinting active; see Font::load_hinted() and
    # sturdy_fetch_freetype()'s comment. Text's default (unhinted) path is untouched either way.
    set(HB_HAVE_FREETYPE ON CACHE BOOL "" FORCE)
    set(HB_HAVE_GLIB OFF CACHE BOOL "" FORCE)
    set(HB_HAVE_ICU OFF CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(harfbuzz
        GIT_REPOSITORY https://github.com/harfbuzz/harfbuzz.git
        GIT_TAG ${STURDY_HARFBUZZ_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(harfbuzz)
    sturdy_mark_dependency_targets_exclude_from_all(harfbuzz harfbuzz::harfbuzz)
    sturdy_register_license(harfbuzz "${harfbuzz_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_sheenbidi)
    set(SB_CONFIG_EXPERIMENTAL_TEXT_API OFF CACHE BOOL "" FORCE)
    set(SB_CONFIG_UNITY ON CACHE BOOL "" FORCE)
    set(BUILD_GENERATOR OFF CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(SheenBidi
        GIT_REPOSITORY https://github.com/Tehreer/SheenBidi.git
        GIT_TAG ${STURDY_SHEENBIDI_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(SheenBidi)
    sturdy_mark_dependency_targets_exclude_from_all(SheenBidi SheenBidi::SheenBidi)
    sturdy_register_license(sheenbidi "${sheenbidi_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_libunibreak)
    sturdy_fetchcontent_declare(libunibreak
        GIT_REPOSITORY https://github.com/adah1972/libunibreak.git
        GIT_TAG ${STURDY_LIBUNIBREAK_TAG}
    )
    # libunibreak intentionally ships Autotools/Makefiles rather than CMake. MakeAvailable still
    # performs the pinned FetchContent population; we define the small static target ourselves.
    FetchContent_MakeAvailable(libunibreak)
    set(_libunibreak_sources
        "${libunibreak_SOURCE_DIR}/src/unibreakbase.c"
        "${libunibreak_SOURCE_DIR}/src/unibreakdef.c"
        "${libunibreak_SOURCE_DIR}/src/linebreak.c"
        "${libunibreak_SOURCE_DIR}/src/linebreakdata.c"
        "${libunibreak_SOURCE_DIR}/src/linebreakdef.c"
        "${libunibreak_SOURCE_DIR}/src/eastasianwidthdef.c"
        "${libunibreak_SOURCE_DIR}/src/emojidef.c"
        "${libunibreak_SOURCE_DIR}/src/graphemebreak.c"
        "${libunibreak_SOURCE_DIR}/src/wordbreak.c"
    )
    add_library(sturdy_libunibreak STATIC ${_libunibreak_sources})
    target_include_directories(sturdy_libunibreak PUBLIC "${libunibreak_SOURCE_DIR}/src")
    set_target_properties(sturdy_libunibreak PROPERTIES
        EXCLUDE_FROM_ALL TRUE
        FOLDER "${STURDY_DEPS_FOLDER}"
    )
    sturdy_register_license(libunibreak "${libunibreak_SOURCE_DIR}")
endfunction()

function(sturdy_find_libunibreak)
    find_path(STURDY_LIBUNIBREAK_INCLUDE_DIR linebreak.h PATH_SUFFIXES libunibreak)
    find_library(STURDY_LIBUNIBREAK_LIBRARY NAMES unibreak libunibreak)
    if(NOT STURDY_LIBUNIBREAK_INCLUDE_DIR OR NOT STURDY_LIBUNIBREAK_LIBRARY)
        message(FATAL_ERROR "libunibreak was not found; enable STURDY_FETCH_DEPENDENCIES or install libunibreak.")
    endif()
    add_library(sturdy_libunibreak UNKNOWN IMPORTED GLOBAL)
    set_target_properties(sturdy_libunibreak PROPERTIES
        IMPORTED_LOCATION "${STURDY_LIBUNIBREAK_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${STURDY_LIBUNIBREAK_INCLUDE_DIR}"
    )
endfunction()

function(sturdy_fetch_miniaudio)
    # miniaudio is the base audio engine: device output (up to 7.1), capture with low latency,
    # and built-in lossless decoding (FLAC/WAV) via dr_flac. It is public-domain / MIT-0, so it
    # static-links into proprietary software with no copyleft obligation. It honors
    # BUILD_SHARED_LIBS (forced OFF globally), producing a static library. Steam Audio's
    # ray-traced spatialization is layered on top as a DSP node in miniaudio's node graph.
    set(MINIAUDIO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(MINIAUDIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(MINIAUDIO_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    # We do not need OGG/Vorbis/Opus; disabling them keeps miniaudio from pulling the
    # external/ogg, external/vorbis, and external/opus subprojects into the build.
    set(MINIAUDIO_NO_LIBVORBIS ON CACHE BOOL "" FORCE)
    set(MINIAUDIO_NO_LIBOPUS OFF CACHE BOOL "" FORCE)
    # MP3/FLAC decoding follows STURDY_AUDIO_MP3/STURDY_AUDIO_FLAC (cmake/SturdyCodecs.cmake); WAV is always on.
    if(STURDY_AUDIO_MP3)
        set(MINIAUDIO_NO_MP3 OFF CACHE BOOL "" FORCE)
    else()
        set(MINIAUDIO_NO_MP3 ON CACHE BOOL "" FORCE)
    endif()
    if(STURDY_AUDIO_FLAC)
        set(MINIAUDIO_NO_FLAC OFF CACHE BOOL "" FORCE)
    else()
        set(MINIAUDIO_NO_FLAC ON CACHE BOOL "" FORCE)
    endif()
    sturdy_fetchcontent_declare(miniaudio
        GIT_REPOSITORY https://github.com/mackron/miniaudio.git
        GIT_TAG ${STURDY_MINIAUDIO_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(miniaudio)
    sturdy_mark_dependency_targets_exclude_from_all(miniaudio miniaudio::miniaudio)
    sturdy_register_license(miniaudio "${miniaudio_SOURCE_DIR}")
endfunction()


function(sturdy_fetch_audio_codecs)
    # Everything here is built from source and statically linked, only for the codecs STURDY_AUDIO_* left on.
    # Test/program/doc targets are always off; the install rules are moot (subprojects are EXCLUDE_FROM_ALL).
    set(BUILD_TESTING OFF) # function-scope shadow only, see sturdy_fetch_libjxl()
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5) # libvorbis still declares cmake_minimum_required(VERSION 3.1)
    if(STURDY_AUDIO_NEEDS_OGG)
        set(INSTALL_DOCS OFF CACHE BOOL "" FORCE)
        set(INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
        set(INSTALL_CMAKE_PACKAGE_MODULE OFF CACHE BOOL "" FORCE)
        sturdy_fetchcontent_declare(ogg
            GIT_REPOSITORY https://github.com/xiph/ogg.git
            GIT_TAG ${STURDY_LIBOGG_TAG}
        )
        FetchContent_MakeAvailable(ogg)
        sturdy_mark_dependency_targets_exclude_from_all(ogg)
        sturdy_register_license(ogg "${ogg_SOURCE_DIR}")
    endif()
    if(STURDY_AUDIO_ENCODERS AND STURDY_AUDIO_VORBIS)
        # libvorbis insists on find_package(Ogg) through its own FindOgg.cmake, which would not see the target above;
        # that module only needs these two variables to be set, and leaves an existing Ogg::ogg alone.
        set(OGG_INCLUDE_DIR "${ogg_SOURCE_DIR}/include" CACHE PATH "" FORCE)
        set(OGG_LIBRARY ogg CACHE STRING "" FORCE)
        sturdy_fetchcontent_declare(vorbis
            GIT_REPOSITORY https://github.com/xiph/vorbis.git
            GIT_TAG ${STURDY_LIBVORBIS_TAG}
        )
        FetchContent_MakeAvailable(vorbis)
        sturdy_mark_dependency_targets_exclude_from_all(vorbis vorbisenc vorbisfile)
        sturdy_register_license(vorbis "${vorbis_SOURCE_DIR}")
    endif()
    if(STURDY_AUDIO_OPUS)
        set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
        set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
        set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
        set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
        # Opus finds out which SSE levels it may use by testing GNU-style flags (-msse4.1), which clang-cl does not take
        # without a /clang: prefix, so its SSE4.1 sources would be built with no target feature and fail ("_mm_shuffle_epi8
        # requires target feature ssse3"). Leave the SIMD paths out of a clang-cl build; Opus uses its portable C code there.
        if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_C_SIMULATE_ID STREQUAL "MSVC")
            set(OPUS_DISABLE_INTRINSICS ON CACHE BOOL "" FORCE)
        endif()
        sturdy_fetchcontent_declare(opus
            GIT_REPOSITORY https://github.com/xiph/opus.git
            GIT_TAG ${STURDY_LIBOPUS_TAG}
        )
        FetchContent_MakeAvailable(opus)
        sturdy_mark_dependency_targets_exclude_from_all(opus)
        sturdy_register_license(opus "${opus_SOURCE_DIR}")
    endif()
    if(STURDY_AUDIO_ENCODERS AND STURDY_AUDIO_FLAC)
        set(BUILD_CXXLIBS OFF CACHE BOOL "" FORCE)
        set(BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
        set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(BUILD_DOCS OFF CACHE BOOL "" FORCE)
        set(INSTALL_MANPAGES OFF CACHE BOOL "" FORCE)
        set(INSTALL_PKGCONFIG_MODULES OFF CACHE BOOL "" FORCE)
        set(INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
        set(WITH_OGG OFF CACHE BOOL "" FORCE) # FLAC-in-Ogg is rare; native .flac is all that is written
        sturdy_fetchcontent_declare(flac
            GIT_REPOSITORY https://github.com/xiph/flac.git
            GIT_TAG ${STURDY_LIBFLAC_TAG}
        )
        FetchContent_MakeAvailable(flac)
        sturdy_mark_dependency_targets_exclude_from_all(FLAC)
        sturdy_register_license(flac "${flac_SOURCE_DIR}")
    endif()
endfunction()

function(sturdy_fetch_alac)
    # Apple's ALAC decoder/encoder is plain C/C++ with no CMake of its own and no packaged system copy, so this is
    # fetched in both the fetched and system-dependency modes: populated only (no add_subdirectory, see
    # sturdy_fetch_bc7enc()) and built as one small static library that is compiled once per build tree and never
    # touched again (the sources are pinned and only changed by the patch below).
    sturdy_fetchcontent_declare(alac
        GIT_REPOSITORY https://github.com/macosforge/alac.git
        GIT_TAG ${STURDY_ALAC_TAG}
    )
    cmake_policy(PUSH)
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)
    endif()
    FetchContent_GetProperties(alac)
    if(NOT alac_POPULATED)
        FetchContent_Populate(alac)
    endif()
    cmake_policy(POP)

    # Bounds-check hardening, applied to the gitignored checkout. Already-applied is detected with a reverse dry run so
    # reconfiguring never fails or double-patches.
    set(_alac_patch "${CMAKE_SOURCE_DIR}/cmake/patches/alac-bounds-checks.patch")
    find_package(Git REQUIRED)
    execute_process(COMMAND "${GIT_EXECUTABLE}" apply --check --reverse "${_alac_patch}"
        WORKING_DIRECTORY "${alac_SOURCE_DIR}" RESULT_VARIABLE _alac_applied OUTPUT_QUIET ERROR_QUIET)
    if(NOT _alac_applied EQUAL 0)
        execute_process(COMMAND "${GIT_EXECUTABLE}" apply "${_alac_patch}"
            WORKING_DIRECTORY "${alac_SOURCE_DIR}" RESULT_VARIABLE _alac_patch_result ERROR_VARIABLE _alac_patch_error)
        if(NOT _alac_patch_result EQUAL 0)
            message(FATAL_ERROR "Could not apply ${_alac_patch} to ${alac_SOURCE_DIR}: ${_alac_patch_error}")
        endif()
    endif()

    if(NOT TARGET sturdy_alac)
        set(_alac_dir "${alac_SOURCE_DIR}/codec")
        add_library(sturdy_alac STATIC
            "${_alac_dir}/ALACDecoder.cpp" "${_alac_dir}/ALACEncoder.cpp" "${_alac_dir}/ALACBitUtilities.c"
            "${_alac_dir}/EndianPortable.c" "${_alac_dir}/ag_dec.c" "${_alac_dir}/ag_enc.c" "${_alac_dir}/dp_dec.c"
            "${_alac_dir}/dp_enc.c" "${_alac_dir}/matrix_dec.c" "${_alac_dir}/matrix_enc.c")
        target_include_directories(sturdy_alac SYSTEM PUBLIC "${_alac_dir}")
        # -w: pinned upstream code we do not edit beyond the patch; -fwrapv: its predictors rely on wrapping int32 sums.
        target_compile_options(sturdy_alac PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w -fwrapv>)
        set_target_properties(sturdy_alac PROPERTIES POSITION_INDEPENDENT_CODE ON)
        add_library(Sturdy::Alac ALIAS sturdy_alac)
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(sturdy_alac)
    sturdy_register_license(alac "${alac_SOURCE_DIR}")
endfunction()

function(sturdy_find_audio_codecs)
    if(STURDY_AUDIO_NEEDS_OGG)
        find_package(Ogg CONFIG REQUIRED)
    endif()
    if(STURDY_AUDIO_ENCODERS AND STURDY_AUDIO_VORBIS)
        find_package(Vorbis CONFIG REQUIRED)
    endif()
    if(STURDY_AUDIO_OPUS)
        find_package(Opus CONFIG REQUIRED)
    endif()
    if(STURDY_AUDIO_ENCODERS AND STURDY_AUDIO_FLAC)
        find_package(FLAC CONFIG REQUIRED)
    endif()
endfunction()


function(sturdy_register_seclay_license)
    # SEClay (Sturdy Engine Clay) is no longer a dependency: it is the engine's own UI layout library,
    # derived from Clay v0.14, and lives in Renderer/src/Renderer/UI/SEClay/ as ordinary engine source.
    # It is still a derivative of Clay, so Clay's zlib license (with the derivative notice) ships with
    # the collected licenses.
    sturdy_register_license_file(seclay "${CMAKE_SOURCE_DIR}/Renderer/src/Renderer/UI/SEClay/LICENSE.md")
endfunction()

function(sturdy_fetch_msdfgen)
    # msdfgen is Chlumsky's multi-channel signed distance field generator — the reference
    # implementation the Text package's SDF/MSDF glyph rasterizer is built on
    # (plans/text-rendering-sdf-atlas.md). Only msdfgen-core is needed: it turns a vector shape
    # (contours of line/quadratic/cubic segments, exactly what HarfBuzz's hb-draw outline
    # extraction produces) into a distance field with no external dependencies of its own.
    # msdfgen-ext (font loading via FreeType, PNG/Skia support) and the msdfgen-standalone CLI are
    # both unnecessary and disabled — this engine never asks msdfgen to load a font itself.
    set(MSDFGEN_CORE_ONLY ON CACHE BOOL "" FORCE)
    set(MSDFGEN_BUILD_STANDALONE OFF CACHE BOOL "" FORCE)
    set(MSDFGEN_USE_OPENMP OFF CACHE BOOL "" FORCE)
    set(MSDFGEN_USE_VCPKG OFF CACHE BOOL "" FORCE)
    set(MSDFGEN_INSTALL OFF CACHE BOOL "" FORCE)
    # Must match the rest of the project's MSVC runtime library on Windows — msdfgen otherwise
    # self-selects the static CRT (/MT[d]), which fails to link against every other target here
    # built with the dynamic CRT (/MD[d]). The runtime is dynamic by default; a build that asks for
    # the static one (CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded, so the executable needs no Visual C++
    # redistributable) gets msdfgen's own static choice.
    if(CMAKE_MSVC_RUNTIME_LIBRARY AND NOT CMAKE_MSVC_RUNTIME_LIBRARY MATCHES "DLL")
        set(MSDFGEN_DYNAMIC_RUNTIME OFF CACHE BOOL "" FORCE)
    else()
        set(MSDFGEN_DYNAMIC_RUNTIME ON CACHE BOOL "" FORCE)
    endif()

    sturdy_fetchcontent_declare(msdfgen
        GIT_REPOSITORY https://github.com/Chlumsky/msdfgen.git
        GIT_TAG ${STURDY_MSDFGEN_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(msdfgen)
    sturdy_mark_dependency_targets_exclude_from_all(msdfgen msdfgen::msdfgen-core msdfgen-core)
    sturdy_register_license(msdfgen "${msdfgen_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_lunasvg)
    set(LUNASVG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    # Icon-focused SVG content essentially never uses <text>, and system font enumeration
    # (fontconfig on Linux, DirectWrite on Windows, CoreText on macOS) is a disproportionately
    # heavy, platform-specific dependency footprint to pull in just for that rare case — <text>/
    # <tspan> elements render without glyphs as a result, an accepted tradeoff.
    set(LUNASVG_DISABLE_LOAD_SYSTEM_FONTS ON CACHE BOOL "" FORCE)
    # Use the plutovg source bundled in lunasvg's own repo (default already OFF, set explicitly for
    # clarity) rather than requiring a separately-installed system plutovg.
    set(USE_SYSTEM_PLUTOVG OFF CACHE BOOL "" FORCE)

    sturdy_fetchcontent_declare(lunasvg
        GIT_REPOSITORY https://github.com/sammycage/lunasvg.git
        GIT_TAG ${STURDY_LUNASVG_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(lunasvg)
    sturdy_mark_dependency_targets_exclude_from_all(lunasvg::lunasvg lunasvg plutovg::plutovg plutovg)
    sturdy_register_license(lunasvg "${lunasvg_SOURCE_DIR}")
    # plutovg is a genuinely separate upstream project (own LICENSE), just bundled as plain source
    # inside lunasvg's repo rather than fetched independently — register its license too rather
    # than let it ride silently under lunasvg's own attribution.
    if(EXISTS "${lunasvg_SOURCE_DIR}/plutovg")
        sturdy_register_license(plutovg "${lunasvg_SOURCE_DIR}/plutovg")
    endif()
endfunction()

function(sturdy_fetch_stb_image)
    # stb_image.h is a single header with no CMakeLists.txt of its own — wire up the include
    # directory by hand, same shape as the other vendored dependencies.
    sturdy_fetchcontent_declare(stb
        GIT_REPOSITORY https://github.com/nothings/stb.git
        GIT_TAG ${STURDY_STB_TAG}
    )
    FetchContent_MakeAvailable(stb)

    if(NOT TARGET stb_image)
        add_library(stb_image INTERFACE)
        target_include_directories(stb_image INTERFACE "${stb_SOURCE_DIR}")
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(stb_image)
    sturdy_register_license(stb "${stb_SOURCE_DIR}")
endfunction()

function(sturdy_find_stb_image)
    find_path(STURDY_STB_INCLUDE_DIR NAMES stb_image.h)
    if(NOT STURDY_STB_INCLUDE_DIR)
        message(FATAL_ERROR "Could not find stb_image.h. Install stb or enable STURDY_FETCH_DEPENDENCIES.")
    endif()

    if(NOT TARGET stb_image)
        add_library(stb_image INTERFACE)
        target_include_directories(stb_image INTERFACE "${STURDY_STB_INCLUDE_DIR}")
    endif()
endfunction()

function(sturdy_fetch_tracy)
    # TRACY_ENABLE gates whether the zone/frame macros in <tracy/Tracy.hpp> actually record
    # anything or compile down to no-ops. Tied to STURDY_ENABLE_TRACY so a shipping (Dist) build
    # can disable profiling instrumentation without touching any instrumented source file.
    set(TRACY_ENABLE ${STURDY_ENABLE_TRACY} CACHE BOOL "" FORCE)
    # Without on-demand mode, the client starts queuing every zone/message/plot in memory the
    # instant the process starts and keeps all of it forever, unbounded, until a Tracy profiler
    # actually connects and drains it -- if nothing ever connects (the common case for a normal
    # run of an instrumented build), that queue is a slow, steady, unbounded memory leak, and it
    # gets worse the more of the engine is instrumented. On-demand defers recording until a
    # profiler client attaches, so an instrumented-but-unobserved run has effectively zero
    # profiling memory overhead.
    set(TRACY_ON_DEMAND ${STURDY_ENABLE_TRACY} CACHE BOOL "" FORCE)
    sturdy_fetchcontent_declare(tracy
        GIT_REPOSITORY https://github.com/wolfpld/tracy.git
        GIT_TAG ${STURDY_TRACY_TAG}
        CACHE_KEY tracy-0131
        FIND_PACKAGE_ARGS 0.13.1 EXACT CONFIG QUIET
    )
    FetchContent_MakeAvailable(tracy)
    sturdy_mark_dependency_targets_exclude_from_all(TracyClient Tracy::TracyClient)
    sturdy_register_license(tracy "${tracy_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_cgltf)
    # cgltf.h is a single header with no CMakeLists.txt of its own — wire up the include directory
    # by hand, same shape as sturdy_fetch_stb_image().
    sturdy_fetchcontent_declare(cgltf
        GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
        GIT_TAG ${STURDY_CGLTF_TAG}
    )
    FetchContent_MakeAvailable(cgltf)

    if(NOT TARGET cgltf)
        add_library(cgltf INTERFACE)
        target_include_directories(cgltf INTERFACE "${cgltf_SOURCE_DIR}")
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(cgltf)
    sturdy_register_license(cgltf "${cgltf_SOURCE_DIR}")
endfunction()

function(sturdy_find_cgltf)
    find_path(STURDY_CGLTF_INCLUDE_DIR NAMES cgltf.h)
    if(NOT STURDY_CGLTF_INCLUDE_DIR)
        message(FATAL_ERROR "Could not find cgltf.h. Install cgltf or enable STURDY_FETCH_DEPENDENCIES.")
    endif()

    if(NOT TARGET cgltf)
        add_library(cgltf INTERFACE)
        target_include_directories(cgltf INTERFACE "${STURDY_CGLTF_INCLUDE_DIR}")
    endif()
endfunction()

function(sturdy_fetch_nlohmann_json)
    set(JSON_BuildTests OFF CACHE INTERNAL "")
    set(JSON_Install OFF CACHE INTERNAL "")
    sturdy_fetchcontent_declare(nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG ${STURDY_NLOHMANN_JSON_TAG}
        FIND_PACKAGE_ARGS CONFIG QUIET
    )
    FetchContent_MakeAvailable(nlohmann_json)
    sturdy_mark_dependency_targets_exclude_from_all(nlohmann_json)
    sturdy_register_license(nlohmann_json "${nlohmann_json_SOURCE_DIR}")
endfunction()

function(sturdy_find_nlohmann_json)
    find_package(nlohmann_json CONFIG REQUIRED)
endfunction()

function(sturdy_fetch_openxr_headers)
    # Only the type and function-pointer declarations of the OpenXR API are build inputs: the engine loads the loader library at run time
    # (XR/OpenXrLoader), so nothing links against OpenXR and the SDK's own CMake project (loader, layers, tests) is never configured.
    sturdy_fetchcontent_declare(openxr
        GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
        GIT_TAG ${STURDY_OPENXR_SDK_TAG}
    )
    cmake_policy(PUSH)
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)
    endif()
    FetchContent_GetProperties(openxr)
    if(NOT openxr_POPULATED)
        FetchContent_Populate(openxr)
    endif()
    cmake_policy(POP)

    if(NOT TARGET sturdy_openxr_headers)
        add_library(sturdy_openxr_headers INTERFACE)
        target_include_directories(sturdy_openxr_headers SYSTEM INTERFACE "${openxr_SOURCE_DIR}/include")
        add_library(Sturdy::OpenXrHeaders ALIAS sturdy_openxr_headers)
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(sturdy_openxr_headers)
    # Not sturdy_register_license(): its first match is COPYING.adoc (Khronos's own explainer, tagged CC-BY-4.0), which would list the headers under
    # the documentation's license. The headers are Apache-2.0 OR MIT; LICENSE is the Apache-2.0 text.
    sturdy_register_license_file(openxr "${openxr_SOURCE_DIR}/LICENSE")
endfunction()

function(sturdy_fetch_ufbx)
    # ufbx is ufbx.c + ufbx.h with no CMakeLists.txt of its own: build the one source file by hand.
    sturdy_fetchcontent_declare(ufbx
        GIT_REPOSITORY https://github.com/ufbx/ufbx.git
        GIT_TAG ${STURDY_UFBX_TAG}
    )
    FetchContent_MakeAvailable(ufbx)
    if(NOT TARGET ufbx)
        add_library(ufbx STATIC "${ufbx_SOURCE_DIR}/ufbx.c")
        target_include_directories(ufbx PUBLIC "${ufbx_SOURCE_DIR}")
        set_target_properties(ufbx PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(ufbx)
    sturdy_register_license(ufbx "${ufbx_SOURCE_DIR}")
endfunction()

function(sturdy_find_ufbx)
    find_path(STURDY_UFBX_INCLUDE_DIR NAMES ufbx.h)
    find_file(STURDY_UFBX_SOURCE NAMES ufbx.c HINTS "${STURDY_UFBX_INCLUDE_DIR}")
    if(NOT STURDY_UFBX_INCLUDE_DIR OR NOT STURDY_UFBX_SOURCE)
        message(FATAL_ERROR "Could not find ufbx.h/ufbx.c. Install ufbx or enable STURDY_FETCH_DEPENDENCIES.")
    endif()
    if(NOT TARGET ufbx)
        add_library(ufbx STATIC "${STURDY_UFBX_SOURCE}")
        target_include_directories(ufbx PUBLIC "${STURDY_UFBX_INCLUDE_DIR}")
        set_target_properties(ufbx PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
    endif()
endfunction()

function(sturdy_fetch_bc7enc)
    # bc7enc.c/.h is the actual BC7 encoder, and bc7decomp.cpp its decoder (for .dds/.ktx2 files); everything else in the
    # upstream repo (rgbcx.h/rgbcx_table4.h for BC1/3/4/5, lodepng.cpp/test.cpp for its own
    # CLI tool) is unused by this engine and deliberately not built — see STURDY_BC7ENC_TAG's own
    # comment for why add_subdirectory isn't used here. STATIC (not INTERFACE, unlike stb_image/
    # cgltf) because bc7enc.c is real source that needs compiling, not a header-only library.
    sturdy_fetchcontent_declare(bc7enc
        GIT_REPOSITORY https://github.com/richgel999/bc7enc.git
        GIT_TAG ${STURDY_BC7ENC_TAG}
    )
    # Deliberately FetchContent_Populate(), not FetchContent_MakeAvailable(): the upstream repo has
    # its own CMakeLists.txt (builds an unrelated CLI test tool and mutates CMAKE_C_FLAGS/
    # CMAKE_CXX_FLAGS globally), so add_subdirectory-ing it would both pull in code we don't want
    # and pollute this build's compiler flags. Populate() fetches the source without doing either.
    # CMP0169=OLD scoped to just this call: newer CMake deprecated the two-call
    # GetProperties+Populate form in favor of MakeAvailable, but MakeAvailable has no equivalent
    # for "populate only, never add_subdirectory" — this is still the documented way to get that,
    # so the deprecation warning is expected noise here, not a sign something's wrong.
    cmake_policy(PUSH)
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)
    endif()
    FetchContent_GetProperties(bc7enc)
    if(NOT bc7enc_POPULATED)
        FetchContent_Populate(bc7enc)
    endif()
    cmake_policy(POP)

    if(NOT TARGET bc7enc)
        # bc7decomp.cpp is the matching BC7 decoder, used to read .dds/.ktx2 textures.
        add_library(bc7enc STATIC "${bc7enc_SOURCE_DIR}/bc7enc.c" "${bc7enc_SOURCE_DIR}/bc7decomp.cpp")
        target_include_directories(bc7enc PUBLIC "${bc7enc_SOURCE_DIR}")
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(bc7enc)
    sturdy_register_license(bc7enc "${bc7enc_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_dawn)
    # Google's official static release binaries when this platform has them (cmake/SturdyPrebuilt.cmake): Dawn is by far the most expensive thing
    # this project would otherwise compile. Otherwise the source build below, with the engine's patches.
    sturdy_prebuilt_dawn(_dawn_prebuilt)
    if(_dawn_prebuilt)
        return()
    endif()

    # Dawn is Chromium's WebGPU implementation: a native library that speaks the webgpu.h C API and
    # translates it onto a real driver. It is used here rather than wgpu-native because this is a
    # C++/CMake project and Dawn builds with CMake and no Rust toolchain.
    #
    # Backends are restricted to Vulkan, Metal, and D3D12 -- the three modern explicit APIs. Dawn
    # can also target D3D11, desktop GL, and GLES, and every one of those is deliberately off:
    # they cannot express things the rest of this engine's RHI assumes (timeline semaphores,
    # explicit barriers, bindless-ish descriptor updates), so a WebGPU device backed by one would
    # silently be a much weaker device wearing the same interface. Off is also the only way to keep
    # the dependency from dragging in an entire GL loader on Linux.
    set(DAWN_ENABLE_D3D11 OFF CACHE BOOL "" FORCE)
    set(DAWN_ENABLE_DESKTOP_GL OFF CACHE BOOL "" FORCE)
    set(DAWN_ENABLE_OPENGLES OFF CACHE BOOL "" FORCE)
    set(DAWN_ENABLE_NULL OFF CACHE BOOL "" FORCE)
    if(STURDY_OS STREQUAL "Windows")
        set(DAWN_ENABLE_D3D12 ON CACHE BOOL "" FORCE)
        set(DAWN_ENABLE_VULKAN ON CACHE BOOL "" FORCE)
        set(DAWN_ENABLE_METAL OFF CACHE BOOL "" FORCE)
        if(NOT CMAKE_HOST_WIN32)
            # Dawn copies d3dcompiler_47.dll out of the Windows SDK's registry-located folder next to the program. A build made on
            # another OS has no such folder; let it load the DLL from the system folder at run time instead (every Windows 10+
            # install has it).
            set(DAWN_FORCE_SYSTEM_COMPONENT_LOAD ON CACHE BOOL "" FORCE)
        endif()
    elseif(STURDY_OS STREQUAL "MacOS")
        set(DAWN_ENABLE_METAL ON CACHE BOOL "" FORCE)
        set(DAWN_ENABLE_D3D12 OFF CACHE BOOL "" FORCE)
        # MoltenVK only, on macOS -- not worth carrying a second translation layer under a
        # translation layer when Metal is native here.
        set(DAWN_ENABLE_VULKAN OFF CACHE BOOL "" FORCE)
    else()
        set(DAWN_ENABLE_VULKAN ON CACHE BOOL "" FORCE)
        set(DAWN_ENABLE_D3D12 OFF CACHE BOOL "" FORCE)
        set(DAWN_ENABLE_METAL OFF CACHE BOOL "" FORCE)
    endif()

    # Everything below just trims the build down to the library itself.
    set(DAWN_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
    set(DAWN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(DAWN_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(DAWN_BUILD_NODE_BINDINGS OFF CACHE BOOL "" FORCE)
    set(DAWN_USE_GLFW OFF CACHE BOOL "" FORCE)
    # X11 and Wayland must stay ON on Linux: despite the "USE_" naming these are not about Dawn's
    # own sample windowing, they gate whether the corresponding *surface source* is compiled into
    # the library at all. With both off, wgpuInstanceCreateSurface rejects every Linux surface
    # descriptor with "Unsupported sType (SType::SurfaceSourceWaylandSurface)" and the swapchain
    # can never be configured.
    if(STURDY_OS STREQUAL "Linux" OR STURDY_OS STREQUAL "FreeBSD")
        set(DAWN_USE_X11 ON CACHE BOOL "" FORCE)
        set(DAWN_USE_WAYLAND ON CACHE BOOL "" FORCE)
    else()
        set(DAWN_USE_X11 OFF CACHE BOOL "" FORCE)
        set(DAWN_USE_WAYLAND OFF CACHE BOOL "" FORCE)
    endif()
    set(TINT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(TINT_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(TINT_BUILD_CMD_TOOLS OFF CACHE BOOL "" FORCE)
    # Tint's readers/writers are what actually decide which shading languages Dawn can accept and
    # emit. WGSL in (this engine compiles Slang -> WGSL) and SPIR-V/MSL/HLSL out, matching the
    # three enabled backends.
    set(TINT_BUILD_WGSL_READER ON CACHE BOOL "" FORCE)
    set(TINT_BUILD_WGSL_WRITER ON CACHE BOOL "" FORCE)
    set(TINT_BUILD_SPV_READER OFF CACHE BOOL "" FORCE)
    # Protobuf only backs Tint's IR binary format (fuzzers / tooling), which the engine never uses. It also cannot be
    # cross compiled without a host protoc, so leaving it on would break every cross build.
    set(DAWN_BUILD_PROTOBUF OFF CACHE BOOL "" FORCE)
    set(TINT_BUILD_IR_BINARY OFF CACHE BOOL "" FORCE)

    # Dawn also builds a C++20 module interface (dawncpp_module) when the compiler can scan modules. The engine never imports it, and it
    # `import std`s from the host's libc++ sources, which a cross build against a different libc++ (zig's, for macOS) cannot parse. A
    # preset result makes Dawn's check_cxx_source_compiles() skip the probe.
    set(DAWN_SUPPORTS_CXX_MODULES OFF CACHE INTERNAL "")
    # Same for the Vulkan-Hpp module of the Vulkan-Headers Dawn pulls in (CXX_MODULE_STD ON, so it needs the std module too).
    set(VULKAN_HEADERS_ENABLE_MODULE OFF CACHE BOOL "" FORCE)

    # Dawn vendors its dependencies through a Chromium DEPS file rather than git submodules, so it
    # ships a Python script to fetch them and a CMake option to run it. Without this the configure
    # fails on missing third_party/ directories.
    set(DAWN_FETCH_DEPENDENCIES ON CACHE BOOL "" FORCE)

    # Bypasses sturdy_fetchcontent_declare() to pass GIT_SUBMODULES "" and GIT_SHALLOW, neither of
    # which that helper forwards. Both are load-bearing here:
    #
    #   GIT_SUBMODULES "" -- Dawn's checked-in git submodules are NOT how a CMake build of Dawn is
    #   meant to get its dependencies (DAWN_FETCH_DEPENDENCIES above is), and FetchContent
    #   otherwise clones them all *recursively*. That path pulls in ANGLE, which pulls in
    #   Chromium's depot_tools and catapult, and its own second copy of Dawn -- measured at 13 GB
    #   and still climbing before it was cut off. The empty string disables submodules entirely.
    #
    #   GIT_SHALLOW -- Dawn has a decade of Chromium history behind it; a full clone is ~7 GB of
    #   .git for a tree that is a few hundred MB checked out. Shallow needs a ref rather than a raw
    #   commit, which is why STURDY_DAWN_BRANCH exists alongside the pinned commit below.
    # Honors the same shared source cache sturdy_fetchcontent_declare() uses, so a Dawn checkout is
    # not re-fetched per build directory.
    set(_dawn_cache_dirs)
    if(STURDY_SHARED_DEPS_CACHE)
        set(_dawn_cache_dirs
            SOURCE_DIR "${STURDY_DEPS_CACHE_DIR}/dawn-src"
            SUBBUILD_DIR "${STURDY_DEPS_CACHE_DIR}/dawn-subbuild")
    endif()

    FetchContent_Declare(dawn
        GIT_REPOSITORY https://dawn.googlesource.com/dawn
        GIT_TAG ${STURDY_DAWN_BRANCH}
        GIT_SUBMODULES ""
        GIT_SHALLOW TRUE
        GIT_PROGRESS TRUE
        ${_dawn_cache_dirs}
    )
    FetchContent_MakeAvailable(dawn)

    # Dawn links "-framework Foundation" as a plain string from several of its targets (dawn_common, dawn_native_objects,
    # ...), which collides with this engine's Foundation library target (see sturdy_apple_foundation_framework).
    sturdy_unclash_apple_foundation_links("${dawn_SOURCE_DIR}")

    # Dawn's Vulkan swapchain hard-codes VK_COMPOSITE_ALPHA_OPAQUE (see its "TODO(dawn:286): investigate composite alpha
    # for WebGPU native"), so a surface configured with a Premultiplied/Unpremultiplied alphaMode still presents opaque
    # and a translucent window shows no desktop through it. Honor the configuration's alpha mode when the surface
    # supports it. Idempotent (marker-guarded), so it applies to a fresh fetch and to an already cached checkout alike.
    set(_dawn_swapchain_vk "${dawn_SOURCE_DIR}/src/dawn/native/vulkan/SwapChainVk.cpp")
    if(EXISTS "${_dawn_swapchain_vk}")
        file(READ "${_dawn_swapchain_vk}" _dawn_swapchain_src)
        if(NOT _dawn_swapchain_src MATCHES "STURDY_PATCH_COMPOSITE_ALPHA")
            set(_dawn_anchor "    // Choose the number of images for the swapchain= and clamp it to the min and max from the")
            string(FIND "${_dawn_swapchain_src}" "${_dawn_anchor}" _dawn_anchor_at)
            if(_dawn_anchor_at GREATER -1)
                set(_dawn_patch "    // STURDY_PATCH_COMPOSITE_ALPHA: honor the surface configuration's alpha mode (see SturdyDependencies.cmake).\n    {\n        VkCompositeAlphaFlagBitsKHR wanted = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;\n        switch (GetAlphaMode()) {\n            case wgpu::CompositeAlphaMode::Premultiplied:\n                wanted = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;\n                break;\n            case wgpu::CompositeAlphaMode::Unpremultiplied:\n                wanted = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;\n                break;\n            case wgpu::CompositeAlphaMode::Inherit:\n                wanted = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;\n                break;\n            default:\n                break;\n        }\n        if (wanted != VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR &&\n            (surfaceInfo.capabilities.supportedCompositeAlpha & wanted) != 0) {\n            config.alphaMode = wanted;\n        }\n    }\n\n")
                string(REPLACE "${_dawn_anchor}" "${_dawn_patch}${_dawn_anchor}" _dawn_swapchain_src "${_dawn_swapchain_src}")
                file(WRITE "${_dawn_swapchain_vk}" "${_dawn_swapchain_src}")
                message(STATUS "Patched Dawn's Vulkan swapchain to honor the composite alpha mode.")
            else()
                message(WARNING "Dawn's Vulkan swapchain no longer matches the composite-alpha patch anchor; translucent windows will be opaque on WebGPU.")
            endif()
        endif()
    endif()

    # Presented under the same target name the Emscripten path already uses
    # (sturdy_configure_webgpu below), so Core/src/Core/WebGPU compiles against <webgpu/webgpu.h>
    # unchanged whether it is talking to native Dawn or to the browser's WebGPU through
    # emdawnwebgpu. The two are the same API by construction -- emdawnwebgpu *is* Dawn's own
    # Emscripten port.
    # An ALIAS of Dawn's own target rather than an IMPORTED INTERFACE wrapper: Dawn's include
    # directories include a "gen/include" that its build produces, and CMake rejects an IMPORTED
    # target whose INTERFACE_INCLUDE_DIRECTORIES names a path that does not exist yet at configure
    # time. Aliasing a real target sidesteps that check entirely and keeps the dependency edge.
    if(NOT TARGET Sturdy::WebGPU)
        add_library(Sturdy::WebGPU ALIAS webgpu_dawn)
    endif()

    # Dawn's pinned vulkan-utility-libraries references Vulkan structures that only exist in a newer
    # header revision than the system's (VkCooperativeMatrixProperties2EXT and friends, added after
    # VK_HEADER_VERSION 357). Dawn ships the matching headers in third_party/vulkan-headers, but
    # only adds them "if (NOT TARGET Vulkan::Headers)" -- and sturdy_find_vulkan() has already
    # created that target from the system headers by the time this runs.
    #
    # Dawn cannot simply be fetched first to win that race: it also vendors SPIRV-Tools, and going
    # first would make *its* copy define the targets that Slang's copy then collides with. So the
    # ordering stays, and the header set is corrected here instead by prepending Dawn's bundled
    # headers to the include path Vulkan::Headers carries. Prepending rather than replacing means
    # the system headers still satisfy anything Dawn's copy lacks, and a newer Vulkan header
    # revision is a superset of an older one, so this is safe for the engine's own Vulkan code too
    # (which loads entry points through volk and declares none of them itself).
    set(_dawn_vulkan_headers "${dawn_SOURCE_DIR}/third_party/vulkan-headers/src/include")
    if(TARGET Vulkan::Headers AND EXISTS "${_dawn_vulkan_headers}")
        # A fetched Vulkan-Headers (cross builds) makes Vulkan::Headers an ALIAS, whose properties live on the real target.
        get_target_property(_vulkan_headers_target Vulkan::Headers ALIASED_TARGET)
        if(NOT _vulkan_headers_target)
            set(_vulkan_headers_target Vulkan::Headers)
        endif()
        get_target_property(_existing_vulkan_includes ${_vulkan_headers_target} INTERFACE_INCLUDE_DIRECTORIES)
        if(NOT _existing_vulkan_includes)
            set(_existing_vulkan_includes "")
        endif()
        set_target_properties(${_vulkan_headers_target} PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES "${_dawn_vulkan_headers};${_existing_vulkan_includes}")
        message(STATUS "Dawn: prepending bundled Vulkan headers at ${_dawn_vulkan_headers}")
    endif()

    sturdy_register_license(dawn "${dawn_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_webp)
    # Upstream's official static binaries when this platform has them (cmake/SturdyPrebuilt.cmake); otherwise the source build below.
    sturdy_prebuilt_webp(_webp_prebuilt)
    if(_webp_prebuilt)
        return()
    endif()

    # Unlike bc7enc above, libwebp's own CMakeLists.txt is well-behaved (no global flag mutation,
    # every option needed to trim it down to just the libraries this engine links), so this uses
    # the normal FetchContent_MakeAvailable + add_subdirectory path. Only decode is needed: the
    # simple API (webp) plus the demux API (webpdemux) for extended-format (VP8X) single-frame
    # files the simple API alone rejects. Every option below just turns off a command-line tool
    # this engine has no use for building.
    set(WEBP_BUILD_ANIM_UTILS OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_CWEBP OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_DWEBP OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_GIF2WEBP OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_IMG2WEBP OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_VWEBP OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_WEBPINFO OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_WEBPMUX OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_WEBP_JS OFF CACHE BOOL "" FORCE)
    set(WEBP_BUILD_FUZZTEST OFF CACHE BOOL "" FORCE)

    # Populated without adding it, so the SIMD flag fix below lands before libwebp's configure reads the file.
    sturdy_fetchcontent_declare(webp
        GIT_REPOSITORY https://github.com/webmproject/libwebp.git
        GIT_TAG ${STURDY_WEBP_TAG}
        SOURCE_SUBDIR "__sturdy_populate_only__"
    )
    FetchContent_MakeAvailable(webp)

    # libwebp's SIMD detection: under clang-cl (MSVC true, compiler Clang) a SIMD level the compiler already has by
    # default still takes its enable flag from the GCC list, whose NEON entry is the 32-bit ARM `-mfpu=neon` -- an error
    # on 64-bit ARM, where NEON is always on. Leave that slot empty there. Marker-guarded and arch-checked at configure
    # time, so the shared source checkout stays correct for every target.
    set(_webp_cpu "${webp_SOURCE_DIR}/cmake/cpu.cmake")
    if(EXISTS "${_webp_cpu}")
        file(READ "${_webp_cpu}" _webp_cpu_src)
        set(_webp_anchor [[  set(SIMD_ENABLE_FLAGS "-mavx2;-msse4.1;-msse2;-mips32;-mdspr2;-mfpu=neon;-mmsa")]])
        if(NOT _webp_cpu_src MATCHES "STURDY_PATCH_WEBP_NEON" AND _webp_cpu_src MATCHES "-mfpu=neon;-mmsa")
            set(_webp_patch [[  # STURDY_PATCH_WEBP_NEON: NEON needs no flag (and -mfpu does not exist) on 64-bit ARM.
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    set(SIMD_ENABLE_FLAGS "-mavx2;-msse4.1;-msse2;-mips32;-mdspr2; ;-mmsa")
  else()
    set(SIMD_ENABLE_FLAGS "-mavx2;-msse4.1;-msse2;-mips32;-mdspr2;-mfpu=neon;-mmsa")
  endif()]])
            string(REPLACE "${_webp_anchor}" "${_webp_patch}" _webp_cpu_src "${_webp_cpu_src}")
            file(WRITE "${_webp_cpu}" "${_webp_cpu_src}")
        endif()
    endif()
    add_subdirectory("${webp_SOURCE_DIR}" "${webp_BINARY_DIR}")

    sturdy_mark_dependency_targets_exclude_from_all(webp webpdecoder webpdemux sharpyuv libwebpmux)
    sturdy_register_license(webp "${webp_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_libgav1)
    # =1 removes libgav1's own Abseil dependency from its core library (it only affects
    # ThreadPool's mutex implementation) -- this project has no other reason to bring in Abseil.
    set(LIBGAV1_THREADPOOL_USE_STD_MUTEX 1 CACHE BOOL "" FORCE)
    set(LIBGAV1_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(LIBGAV1_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    if(STURDY_OS STREQUAL "Web")
        # libgav1's own CMakeLists detects x86 purely from CMAKE_SYSTEM_PROCESSOR and enables real
        # x86 SSE4.1/AVX2 intrinsic source files unconditionally on that basis -- it has no idea the
        # actual compiler is Emscripten's em++ targeting wasm32. STURDY_ARCH stays "x86-64" for Web
        # only as a preset-naming convention (see its own comment in cmake/SturdyMatrix.cmake), not
        # because the target CPU really is x86, so those intrinsics do not apply and em++ rejects
        # the raw -msse4.1/-mavx2 flags outright ("also requires passing -msimd128"). WASM has its
        # own portable SIMD ISA instead of x86's, which libgav1's build does not offer a dispatch
        # path for, so this is a real (if narrow) loss of libgav1's hand-optimized decode paths on
        # Web specifically -- it falls back to its plain C implementation there.
        set(LIBGAV1_ENABLE_AVX2 OFF CACHE BOOL "" FORCE)
        set(LIBGAV1_ENABLE_SSE4_1 OFF CACHE BOOL "" FORCE)
    endif()
    if(STURDY_OS STREQUAL "Windows" AND STURDY_ARCH STREQUAL "Arm64")
        # libgav1's NEON film-grain code relies on the GCC/Clang vector-extension spellings of the NEON types, which
        # the MSVC ABI's arm_neon.h does not provide (int16x8_t is not assignable lane-wise there); its plain C paths
        # are used on Windows on ARM.
        set(LIBGAV1_ENABLE_NEON OFF CACHE BOOL "" FORCE)
    endif()

    sturdy_fetchcontent_declare(libgav1
        GIT_REPOSITORY https://chromium.googlesource.com/codecs/libgav1
        GIT_TAG ${STURDY_LIBGAV1_TAG}
    )
    FetchContent_MakeAvailable(libgav1)

    # libavif's own check_avif_option() macro (CMakeLists.txt) looks for a target literally named
    # libgav1::libgav1 before it ever calls find_package() -- providing that alias here is what
    # lets sturdy_fetch_libavif() below use this fetched copy with AVIF_CODEC_LIBGAV1=SYSTEM,
    # entirely without a real installed libgav1 package. Real target name verified empirically
    # (libgav1's own CMakeLists.txt does not export any namespaced alias itself): libgav1_static.
    if(NOT TARGET libgav1::libgav1)
        add_library(libgav1::libgav1 ALIAS libgav1_static)
    endif()

    sturdy_mark_dependency_targets_exclude_from_all(libgav1_static libgav1_dsp libgav1_decoder libgav1_utils)
    sturdy_register_license(libgav1 "${libgav1_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_libavif)
    # Decode-only: every encoder codec is off, and so are the CLI apps/tests that would otherwise
    # need libavif's own PNG/JPEG/libyuv helper dependencies (see the AVIF_BUILD_APPS/AVIF_BUILD_TESTS
    # guard around those in libavif's own CMakeLists.txt -- with both off, AVIF_ZLIBPNG/AVIF_JPEG can
    # safely be OFF too, and AVIF_LIBYUV is a YUV->RGB conversion speed optimization the core decode
    # path falls back from cleanly, not a hard requirement).
    set(AVIF_CODEC_AOM OFF CACHE STRING "" FORCE)
    set(AVIF_CODEC_DAV1D OFF CACHE STRING "" FORCE)
    set(AVIF_CODEC_LIBGAV1 SYSTEM CACHE STRING "" FORCE)
    set(AVIF_CODEC_RAV1E OFF CACHE STRING "" FORCE)
    set(AVIF_CODEC_SVT OFF CACHE STRING "" FORCE)
    set(AVIF_ZLIBPNG OFF CACHE STRING "" FORCE)
    set(AVIF_JPEG OFF CACHE STRING "" FORCE)
    set(AVIF_LIBYUV OFF CACHE STRING "" FORCE)
    set(AVIF_LIBSHARPYUV OFF CACHE STRING "" FORCE)
    set(AVIF_LIBXML2 OFF CACHE STRING "" FORCE)
    set(AVIF_BUILD_APPS OFF CACHE BOOL "" FORCE)
    set(AVIF_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(AVIF_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS_SAVE_FOR_AVIF ${BUILD_SHARED_LIBS})
    set(BUILD_SHARED_LIBS OFF) # libavif defaults BUILD_SHARED_LIBS ON; this engine wants it static.

    sturdy_fetch_libgav1() # must exist before add_subdirectory below: see its own comment.

    sturdy_fetchcontent_declare(libavif
        GIT_REPOSITORY https://github.com/AOMediaCodec/libavif.git
        GIT_TAG ${STURDY_LIBAVIF_TAG}
    )
    FetchContent_MakeAvailable(libavif)
    set(BUILD_SHARED_LIBS ${BUILD_SHARED_LIBS_SAVE_FOR_AVIF})

    sturdy_mark_dependency_targets_exclude_from_all(avif avif_obj)
    sturdy_register_license(libavif "${libavif_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_libjxl)
    # CLI tools, examples, docs, tests, JNI, and encoder-only helpers (sjpeg) all off: this engine
    # only ever decodes JPEG XL. Disabling JPEGXL_ENABLE_TRANSCODE_JPEG (JXL's "recompressed JPEG"
    # reconstruction feature, which needs libjpeg-turbo) is safe too -- it only affects recovering
    # the *original JPEG bytes* from a JXL that recompressed one, not decoding to pixels.
    set(JPEGXL_ENABLE_FUZZERS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_DEVTOOLS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_TOOLS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_DOXYGEN OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_MANPAGES OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_BENCHMARK OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_JNI OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_SJPEG OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_OPENEXR OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_VIEWERS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_PLUGINS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_TRANSCODE_JPEG OFF CACHE BOOL "" FORCE)

    # Deliberately NOT `CACHE ... FORCE`, unlike every JPEGXL_* option above: BUILD_TESTING is a
    # project-wide CMake/CTest convention this engine's own tests already depend on, not something
    # namespaced to libjxl. A CACHE FORCE here would permanently disable every Sturdy test target
    # project-wide the moment this function first runs (verified empirically -- it did exactly
    # that). A plain set() shadows the cached value only for reads inside this function's own
    # scope (functions get their own variable scope in CMake, unlike macros), which is exactly
    # enough to keep libjxl's own lib/jxl_tests.cmake (gated on the bare global BUILD_TESTING,
    # not a JPEGXL_-prefixed option) from requiring PNG/ZLIB/JPEG this engine never fetches.
    set(BUILD_TESTING OFF)

    # Bypasses sturdy_fetchcontent_declare(): unlike every other dependency in this file, libjxl
    # vendors highway/brotli/skcms (or lcms2) as git submodules rather than something a consumer
    # can pre-fetch and swap in (contrast sturdy_fetch_libavif()'s AVIF_CODEC_LIBGAV1=SYSTEM
    # trick above), so GIT_SUBMODULES_RECURSE is required and GIT_SHALLOW is left off (shallow +
    # submodules is its own source of flaky clones).
    FetchContent_Declare(libjxl
        GIT_REPOSITORY https://github.com/libjxl/libjxl.git
        GIT_TAG ${STURDY_LIBJXL_TAG}
        GIT_SUBMODULES_RECURSE TRUE
        GIT_PROGRESS FALSE
        EXCLUDE_FROM_ALL
        SYSTEM
    )
    FetchContent_MakeAvailable(libjxl)

    sturdy_mark_dependency_targets_exclude_from_all(jxl jxl_dec jxl-static jxl_threads jxl_cms hwy brotlidec brotlienc brotlicommon skcms)
    sturdy_register_license(libjxl "${libjxl_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_openjpeg)
    # Upstream's official static binaries when this platform has them (cmake/SturdyPrebuilt.cmake); otherwise the source build below.
    sturdy_prebuilt_openjpeg(_openjpeg_prebuilt)
    if(_openjpeg_prebuilt)
        return()
    endif()

    # Decode-only: no CLI tools (BUILD_CODEC also gates a thirdparty/ subdirectory this engine has
    # no use for), no JPIP streaming extension, no docs/tests. BUILD_SHARED_LIBS/BUILD_TESTING are
    # plain (non-CACHE) sets rather than CACHE FORCE deliberately: both are project-wide CMake/CTest
    # conventions, not names namespaced to openjpeg, and a function's own variables (including a
    # shadowed same-named one) never escape its scope -- CACHE FORCE would instead permanently
    # overwrite them for the whole build the moment this function first runs, which is exactly the
    # mistake sturdy_fetch_libjxl() above made with BUILD_TESTING (see its own comment).
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)
    set(BUILD_CODEC OFF CACHE BOOL "" FORCE)
    set(BUILD_JPIP OFF CACHE BOOL "" FORCE)
    set(BUILD_VIEWER OFF CACHE BOOL "" FORCE)
    set(BUILD_JAVA OFF CACHE BOOL "" FORCE)
    set(BUILD_DOC OFF CACHE BOOL "" FORCE)
    set(BUILD_PKGCONFIG_FILES OFF CACHE BOOL "" FORCE)

    sturdy_fetchcontent_declare(openjpeg
        GIT_REPOSITORY https://github.com/uclouvain/openjpeg.git
        GIT_TAG ${STURDY_OPENJPEG_TAG}
    )
    if(MSVC AND NOT CMAKE_HOST_WIN32)
        # openjpeg's CPack setup includes InstallRequiredSystemLibraries, which for an MSVC toolset queries the host for
        # Visual Studio installations -- a query that only exists on Windows hosts, so a cross build fails to configure.
        # Hiding the toolset version (function scope only) makes that module find no runtime to package.
        set(MSVC_TOOLSET_VERSION "")
    endif()
    FetchContent_MakeAvailable(openjpeg)

    if(TARGET openjp2)
        # Upstream's own CMakeLists.txt (src/lib/openjp2/CMakeLists.txt) only exposes openjpeg.h
        # via $<INSTALL_INTERFACE:...> on the openjp2 target, and reaches opj_config.h (generated
        # into the *build* tree) via the legacy directory-scoped include_directories() -- neither
        # propagates to a consumer that links the target without a real install step, the same
        # situation sturdy_fetch_d3d12ma() already works around above. Fixed up here rather than
        # patching upstream's CMakeLists.txt.
        target_include_directories(openjp2 PUBLIC
            "$<BUILD_INTERFACE:${openjpeg_SOURCE_DIR}/src/lib/openjp2>"
            "$<BUILD_INTERFACE:${openjpeg_BINARY_DIR}/src/lib/openjp2>"
        )
    endif()

    sturdy_mark_dependency_targets_exclude_from_all(openjp2)
    sturdy_register_license(openjpeg "${openjpeg_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_libtiff)
    # Decode-only: no CLI tools/tests/contrib/docs. Deliberately no zlib/libjpeg/JBIG/LERC/LZMA/
    # ZSTD/WebP wiring -- see STURDY_LIBTIFF_TAG's own comment on why Deflate specifically was
    # skipped; the other optional codecs are rarer still and all degrade the same clean way
    # (find_package fails to find them, libtiff disables that codec, decoding a file that needs it
    # returns a decode error instead of crashing).
    set(BUILD_TESTING OFF)
    set(tiff-tools OFF CACHE BOOL "" FORCE)
    set(tiff-tests OFF CACHE BOOL "" FORCE)
    set(tiff-contrib OFF CACHE BOOL "" FORCE)
    set(tiff-docs OFF CACHE BOOL "" FORCE)
    set(tiff-install OFF CACHE BOOL "" FORCE)
    # libtiff's optional codecs default to ON whenever find_package() finds the library, so a machine with zlib/libjpeg/JBIG-KIT/
    # liblzma/zstd/libdeflate/libwebp/LERC installed silently made the engine's executables depend on them at run time. The
    # engine decodes the built-in codecs only (see STURDY_LIBTIFF_TAG's comment); pin the rest off so the result is the same
    # on every machine.
    foreach(_tiff_codec zlib libdeflate pixarlog jpeg old-jpeg jpeg12 jbig lerc lzma zstd webp)
        set(${_tiff_codec} OFF CACHE BOOL "" FORCE)
    endforeach()

    # libtiff's own cmake/LinkerChecks.cmake probes for GNU-ld-style --version-script support via
    # check_c_source_compiles(), which on this Clang+LLD-on-Windows toolchain fails outright --
    # CMake's try_compile() rejects "-Wl,--version-script=<path>" as an unrecognized warning
    # category rather than passing it through to the linker, aborting the whole configure (verified
    # empirically; this is a real upstream portability gap on this platform, not something within
    # this engine's control). check_c_source_compiles() skips re-running its probe when the result
    # variable is already cached (the standard CMake Check* idiom), so pre-seeding it here to a
    # fixed FALSE bypasses the broken check entirely -- this engine doesn't need a linker version
    # script either way (that only controls default symbol visibility for a shared libtiff build,
    # and this fetch is static).
    set(HAVE_LD_VERSION_SCRIPT FALSE CACHE BOOL "" FORCE)

    sturdy_fetchcontent_declare(libtiff
        GIT_REPOSITORY https://gitlab.com/libtiff/libtiff.git
        GIT_TAG ${STURDY_LIBTIFF_TAG}
    )
    FetchContent_MakeAvailable(libtiff)

    sturdy_mark_dependency_targets_exclude_from_all(tiff)
    sturdy_register_license(libtiff "${libtiff_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_openexr)
    # Decode-only: no CLI tools/examples/python bindings/tests. BUILD_TESTING is a plain
    # (non-CACHE) set for the same reason as sturdy_fetch_libjxl()/sturdy_fetch_libtiff() above --
    # it is a project-wide CMake/CTest convention, not a name namespaced to openexr, and a
    # function's own variables never escape its scope.
    set(BUILD_TESTING OFF)
    set(BUILD_SHARED_LIBS OFF)
    set(OPENEXR_INSTALL OFF CACHE BOOL "" FORCE)
    set(OPENEXR_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    set(OPENEXR_INSTALL_TOOLS OFF CACHE BOOL "" FORCE)
    set(OPENEXR_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(OPENEXR_BUILD_PYTHON OFF CACHE BOOL "" FORCE)
    set(OPENEXR_TEST_LIBRARIES OFF CACHE BOOL "" FORCE)
    set(OPENEXR_TEST_TOOLS OFF CACHE BOOL "" FORCE)
    set(OPENEXR_TEST_PYTHON OFF CACHE BOOL "" FORCE)
    set(OPENEXR_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
    set(BUILD_WEBSITE OFF CACHE BOOL "" FORCE)

    # OpenEXRCore vendors its own copy of libdeflate's sources (compiled directly into
    # compression.c) whenever OpenEXRSetup.cmake's find_package(libdeflate CONFIG) can't find an
    # installed package -- which it never can here, since sturdy_fetch_gdeflate()'s libdeflate_static
    # target isn't an installed/exported package. That vendored copy's C symbols (libdeflate_alloc_
    # compressor, etc.) are global and un-namespaced, so any executable linking both OpenEXRCore and
    # our own libdeflate_static (e.g. anything pulling in GDeflate) fails with duplicate-symbol
    # errors at link time. Forcing OPENEXR_FORCE_INTERNAL_DEFLATE skips that find_package search
    # entirely, and pre-setting EXR_DEFLATE_LIB to our own already-fetched target (see
    # sturdy_fetch_gdeflate(), called just above) makes OpenEXRCore link against it directly instead
    # of compiling its own copy -- one real libdeflate in the whole build, matching the "don't
    # duplicate logic" convention used elsewhere for shared dependencies.
    set(OPENEXR_FORCE_INTERNAL_DEFLATE ON CACHE BOOL "" FORCE)
    # Same reason as the libtiff codecs: OpenEXR otherwise links an installed OpenJPH / Imath when it finds one.
    # OpenEXR still uses std::wstring_convert / <codecvt>, which libc++ removes from C++26 (the engine's own standard). Build the
    # library, and the Imath/OpenJPH it brings, as C++17 (its own default); this function's variables never leak to the engine.
    set(OPENEXR_CXX_STANDARD 17 CACHE STRING "" FORCE)
    set(CMAKE_CXX_STANDARD 17)
    set(OPENEXR_FORCE_INTERNAL_OPENJPH ON CACHE BOOL "" FORCE)
    set(OPENEXR_FORCE_INTERNAL_IMATH ON CACHE BOOL "" FORCE)
    set(EXR_DEFLATE_LIB libdeflate_static)

    # OpenJPH (bundled in OpenEXR for HTJ2K) builds one source file per SIMD level and gives the AVX/AVX2/AVX-512 ones /arch:AVX..
    # under MSVC, but nothing at all to the SSSE3 one (real MSVC never enforces target features on intrinsics). Clang-cl does enforce
    # them, so that file fails to build ("_mm_shuffle_epi8 requires target feature ssse3"). Leave the SSSE3 variant out of a clang-cl
    # build: OpenJPH picks its decoder at run time, so it just uses the portable one on that tier.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
        set(OJPH_DISABLE_SSSE3 ON CACHE BOOL "" FORCE)
    endif()

    sturdy_fetchcontent_declare(openexr
        GIT_REPOSITORY https://github.com/AcademySoftwareFoundation/openexr.git
        GIT_TAG ${STURDY_OPENEXR_TAG}
    )
    FetchContent_MakeAvailable(openexr)

    sturdy_mark_dependency_targets_exclude_from_all(
        OpenEXR OpenEXRCore OpenEXRUtil IlmThread Iex Imath
    )

    # OpenEXRCore's internal_zip.c gates its SSE4.1 fast path on `_MSC_VER >= 1300 && _M_X64`,
    # assuming (correctly for real MSVC, which never enforces target-feature attributes on
    # intrinsics) that x64 always has SSE4.1 available. Clang-cl also defines _MSC_VER/_M_X64 but,
    # unlike real MSVC, DOES enforce target features on intrinsics, so it fails to compile
    # _mm_shuffle_epi8/_mm_extract_epi8 without an explicit -mssse3/-msse4.1 on that one
    # translation unit. Scoped to just this file so the rest of the engine keeps its baseline
    # (non-SSE4.1-assuming) compile flags.
    # (set_source_files_properties() would not reach here: source-file properties are scoped to the
    # directory that adds the source to a target, and that's OpenEXRCore's own subdirectory, not
    # ours -- target_compile_options() has no such restriction.)
    # Emscripten's em++/emcc also report CMAKE_<LANG>_COMPILER_ID as "Clang" (they are clang-based),
    # so both checks below need to exclude Web explicitly: wasm32 has no real x86 SSE, and em++
    # rejects a bare -mssse3/-msse4.1 outright without -msimd128 alongside it ("also requires
    # passing -msimd128"). The workaround is not even needed there regardless -- Emscripten's clang
    # defines neither _MSC_VER nor _M_X64, so internal_zip.c's clang-cl-specific code path (the
    # whole reason this exists) is not reachable on Web in the first place.
    # x86 only, too: these are x86 flags, which an ARM64 compiler rejects outright.
    if(TARGET OpenEXRCore AND CMAKE_C_COMPILER_ID MATCHES "Clang" AND STURDY_ARCH STREQUAL "x86-64" AND NOT STURDY_OS STREQUAL "Web")
        target_compile_options(OpenEXRCore PRIVATE -mssse3 -msse4.1)
    endif()
    if(TARGET OpenEXR AND CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND STURDY_ARCH STREQUAL "x86-64" AND NOT STURDY_OS STREQUAL "Web")
        target_compile_options(OpenEXR PRIVATE -mssse3 -msse4.1)
    endif()

    # OpenEXR's ImfMisc.cpp still uses std::wstring_convert/std::codecvt_utf8 (deprecated since
    # C++17, formally removed from the standard in C++26 -- two separate classes needing their own
    # escape hatches, in <locale> and <codecvt> respectively). Native Linux/Windows builds do not
    # notice at this engine's own -std=c++26 because their system libstdc++ still ships them
    # regardless of -std; Emscripten's bundled libc++ enforces the removal exactly at the standard
    # boundary, gated behind these macros (__locale_dir/wstring_convert.h, <codecvt>) for exactly
    # this "old code, new standard" situation. Scoped to Web because both are libc++-specific escape
    # hatches with no effect (and no need) elsewhere.
    if(TARGET OpenEXR AND STURDY_OS STREQUAL "Web")
        target_compile_definitions(OpenEXR PRIVATE
            _LIBCPP_ENABLE_CXX26_REMOVED_WSTRING_CONVERT
            _LIBCPP_ENABLE_CXX26_REMOVED_CODECVT
        )
    endif()

    sturdy_register_license(openexr "${openexr_SOURCE_DIR}")
endfunction()

function(sturdy_fetch_gdeflate)
    # microsoft/DirectStorage's repo is mostly the DirectStorage SDK itself (NuGet packaging,
    # samples, docs) -- this engine gets the real DirectStorage binaries from NuGet directly (see
    # sturdy_fetch_directstorage()), so only this repo's GDeflate/ reference CPU decoder subfolder
    # (plus the libdeflate git submodule it depends on, under GDeflate/3rdparty/libdeflate/) is
    # actually wanted here. Deliberately FetchContent_Populate(), not MakeAvailable() -- same
    # reasoning as sturdy_fetch_bc7enc() above: no add_subdirectory-ing a repo whose own build
    # system builds unrelated things (a demo app, a test harness, vcpkg port manifests) this engine
    # doesn't want. The exact source-file list and include layout below were verified directly
    # against GDeflate/GDeflate/CMakeLists.txt and GDeflate/3rdparty/libdeflate.cmake in the fetched
    # tree (not just assumed from the public API docs) -- those two upstream files are the ground
    # truth if this ever needs re-verifying against a newer tag.
    sturdy_fetchcontent_declare(gdeflate
        GIT_REPOSITORY https://github.com/microsoft/DirectStorage.git
        GIT_TAG ${STURDY_GDEFLATE_TAG}
    )
    cmake_policy(PUSH)
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)
    endif()
    FetchContent_GetProperties(gdeflate)
    if(NOT gdeflate_POPULATED)
        FetchContent_Populate(gdeflate)
    endif()
    cmake_policy(POP)

    if(NOT TARGET gdeflate)
        set(_sturdy_libdeflate_dir "${gdeflate_SOURCE_DIR}/GDeflate/3rdparty/libdeflate")
        set(_sturdy_gdeflate_dir "${gdeflate_SOURCE_DIR}/GDeflate/GDeflate")
        if(NOT EXISTS "${_sturdy_gdeflate_dir}/GDeflate.h")
            message(FATAL_ERROR
                "sturdy_fetch_gdeflate: expected '${_sturdy_gdeflate_dir}/GDeflate.h' to exist -- "
                "the microsoft/DirectStorage tree layout may have changed. Inspect "
                "${gdeflate_SOURCE_DIR} directly and update sturdy_fetch_gdeflate() to match.")
        endif()

        # libdeflate_static: the actual GDeflate/DEFLATE/zlib/gzip codec (a C library, this repo's
        # own libdeflate.h is its public header). x86-only cpu_features.c for now, matching this
        # engine's current desktop x86-64 target scope -- an ARM build would need
        # lib/arm/cpu_features.c added here too, deliberately not done speculatively.
        add_library(libdeflate_static STATIC
            "${_sturdy_libdeflate_dir}/lib/adler32.c"
            "${_sturdy_libdeflate_dir}/lib/crc32.c"
            "${_sturdy_libdeflate_dir}/lib/deflate_compress.c"
            "${_sturdy_libdeflate_dir}/lib/deflate_decompress.c"
            "${_sturdy_libdeflate_dir}/lib/gdeflate_compress.c"
            "${_sturdy_libdeflate_dir}/lib/gdeflate_decompress.c"
            "${_sturdy_libdeflate_dir}/lib/gzip_compress.c"
            "${_sturdy_libdeflate_dir}/lib/gzip_decompress.c"
            "${_sturdy_libdeflate_dir}/lib/utils.c"
            "${_sturdy_libdeflate_dir}/lib/zlib_compress.c"
            "${_sturdy_libdeflate_dir}/lib/zlib_decompress.c"
            "${_sturdy_libdeflate_dir}/lib/x86/cpu_features.c"
        )
        target_include_directories(libdeflate_static PUBLIC "${_sturdy_libdeflate_dir}")
        # Upstream's own libdeflate.cmake disables these same warnings (see its own comment) to
        # compile libdeflate without modifying the vendored source -- scoped to just this target via
        # target_compile_options, not the global add_compile_options() upstream uses, so it can't
        # leak into any other target in this build.
        if(MSVC)
            target_compile_options(libdeflate_static PRIVATE /wd4244 /wd4127 /wd4267 /wd4100 /wd4245 /wd4456 /wd4018 /wd4146 /wd4310)
        else()
            target_compile_options(libdeflate_static PRIVATE -Wno-conversion -Wno-unused-parameter -Wno-shadow)
        endif()
        sturdy_mark_dependency_targets_exclude_from_all(libdeflate_static)

        # gdeflate: the thin C++ Compress()/Decompress() wrapper Core::decompress_gdeflate calls.
        add_library(gdeflate STATIC
            "${_sturdy_gdeflate_dir}/GDeflateCompress.cpp"
            "${_sturdy_gdeflate_dir}/GDeflateDecompress.cpp"
        )
        target_include_directories(gdeflate PUBLIC "${_sturdy_gdeflate_dir}")
        target_link_libraries(gdeflate PUBLIC libdeflate_static)
        if(WIN32)
            # GDeflateDecompress.cpp's multi-threaded decompress path uses the WinRT thread pool on
            # Windows (matching upstream's own PRIVATE runtimeobject.lib link) -- not needed/available
            # on Linux, where Core::decompress_gdeflate always requests numWorkerThreads=1 anyway.
            target_link_libraries(gdeflate PRIVATE runtimeobject.lib)
        endif()
    endif()
    sturdy_mark_dependency_targets_exclude_from_all(gdeflate)
    sturdy_register_license(gdeflate "${gdeflate_SOURCE_DIR}")
endfunction()

function(sturdy_find_bc7enc)
    # No CMake config package or vcpkg port exists for this library — best-effort fallback mirrors
    # sturdy_find_stb_image/sturdy_find_cgltf's raw-header search, but bc7enc also needs its .c
    # implementation compiled (it's not header-only), so both files must sit side by side wherever
    # a manually-vendored copy is installed.
    find_path(STURDY_BC7ENC_INCLUDE_DIR NAMES bc7enc.h)
    if(NOT STURDY_BC7ENC_INCLUDE_DIR)
        message(FATAL_ERROR "Could not find bc7enc.h. Install bc7enc (bc7enc.h + bc7enc.c side by "
                            "side on the include path) or enable STURDY_FETCH_DEPENDENCIES.")
    endif()
    if(NOT EXISTS "${STURDY_BC7ENC_INCLUDE_DIR}/bc7enc.c")
        message(FATAL_ERROR "Found bc7enc.h at ${STURDY_BC7ENC_INCLUDE_DIR} but no adjacent "
                            "bc7enc.c. Install bc7enc's source (not just its header) or enable "
                            "STURDY_FETCH_DEPENDENCIES.")
    endif()

    if(NOT TARGET bc7enc)
        add_library(bc7enc STATIC "${STURDY_BC7ENC_INCLUDE_DIR}/bc7enc.c" "${STURDY_BC7ENC_INCLUDE_DIR}/bc7decomp.cpp")
        target_include_directories(bc7enc PUBLIC "${STURDY_BC7ENC_INCLUDE_DIR}")
    endif()
endfunction()

function(sturdy_find_webp)
    find_package(WebP CONFIG REQUIRED)
endfunction()

function(sturdy_find_libavif)
    # Assumes whatever provides the libavif package config has already baked in a decode-capable
    # AV1 codec (e.g. vcpkg's libavif port with a codec feature enabled) -- there is no portable
    # way to force that choice from the consuming side of find_package().
    find_package(libavif CONFIG REQUIRED)
endfunction()

function(sturdy_find_libjxl)
    find_package(libjxl CONFIG REQUIRED)
endfunction()

function(sturdy_find_openjpeg)
    find_package(OpenJPEG CONFIG REQUIRED)
endfunction()

function(sturdy_find_libtiff)
    find_package(TIFF REQUIRED)
endfunction()

function(sturdy_find_openexr)
    find_package(OpenEXR CONFIG REQUIRED)
endfunction()

function(sturdy_find_gdeflate)
    # No CMake config package exists upstream (same situation as bc7enc) -- best-effort raw-source
    # search. A manually-vendored copy must place the GDeflate reference decoder's .h/.cpp files
    # together on the include path.
    find_path(STURDY_GDEFLATE_INCLUDE_DIR NAMES GDeflate.h)
    if(NOT STURDY_GDEFLATE_INCLUDE_DIR)
        message(FATAL_ERROR "Could not find GDeflate.h. Install the microsoft/DirectStorage "
                            "GDeflate/ reference decoder or enable STURDY_FETCH_DEPENDENCIES.")
    endif()
    if(NOT TARGET gdeflate)
        file(GLOB _sturdy_gdeflate_sources "${STURDY_GDEFLATE_INCLUDE_DIR}/*.cpp" "${STURDY_GDEFLATE_INCLUDE_DIR}/*.c")
        add_library(gdeflate STATIC ${_sturdy_gdeflate_sources})
        target_include_directories(gdeflate PUBLIC "${STURDY_GDEFLATE_INCLUDE_DIR}")
    endif()
endfunction()

function(sturdy_fetch_gltf_sample_assets)
    # Asset-only checkout, no CMakeLists.txt/build target of its own — same shape as the stb/cgltf
    # header fetches, minus the INTERFACE library since there is no code to expose, only a source
    # directory path for Runtime's glTF demo hook to find sample .gltf/.glb models under.
    sturdy_fetchcontent_declare(gltf_sample_assets
        GIT_REPOSITORY https://github.com/KhronosGroup/glTF-Sample-Assets.git
        GIT_TAG ${STURDY_GLTF_SAMPLE_ASSETS_TAG}
    )
    FetchContent_MakeAvailable(gltf_sample_assets)
    set(STURDY_GLTF_SAMPLE_ASSETS_DIR "${gltf_sample_assets_SOURCE_DIR}" CACHE PATH
        "Local checkout of KhronosGroup/glTF-Sample-Assets, populated by STURDY_FETCH_SAMPLE_ASSETS." FORCE)
    sturdy_register_license(gltf_sample_assets "${gltf_sample_assets_SOURCE_DIR}")
endfunction()

function(sturdy_normalize_dependency_targets)
    sturdy_alias_existing_target(Sturdy::GLM
        glm::glm
        glm
    )

    # Swizzle operators (v.xy, v.bgra, v.xyz = ...) instead of rebuilding vectors component by
    # component. This is carried on the alias so every consumer of Sturdy::GLM sees it: the flag
    # changes glm::vec's definition to an anonymous union, so a TU that missed it would disagree
    # with the rest of the engine about the type (ODR). glm silences the nameless-struct warning
    # (C4201/-Wpedantic) itself unless GLM_FORCE_WARNINGS is set, so /W4 /WX stays clean.
    #
    # Caveat for the non-SIMD targets (riscv, web): glm only gives the *operator* form when the
    # compiler advertises MS extensions or the arch has the SIMD bit (glm/detail/setup.hpp's
    # GLM_LANG_EXT). Everywhere else the same flag silently selects the *function* form, where the
    # spelling is v.xy() rather than v.xy — so a bare v.xy compiles on x86-64/arm64 and then fails
    # only on those targets. Keep swizzles out of headers shared with them, or spell the fallback.
    set_property(TARGET Sturdy::GLM APPEND PROPERTY
        INTERFACE_COMPILE_DEFINITIONS GLM_FORCE_SWIZZLE
    )

    sturdy_alias_existing_target(Sturdy::VMA
        GPUOpen::VulkanMemoryAllocator
        VulkanMemoryAllocator
        VulkanMemoryAllocator::VulkanMemoryAllocator
    )

    sturdy_alias_existing_target(Sturdy::Volk
        volk::volk
        volk
    )

    sturdy_alias_existing_target(Sturdy::SDL3
        SDL3::SDL3-static
        SDL3::SDL3
        SDL3-static
        SDL3
    )

    # No GLFW on Web — see the STURDY_OS STREQUAL "Web" guards in sturdy_configure_dependencies().
    if(STURDY_BUILD_GLFW_WINDOW_PROVIDER)
        sturdy_alias_existing_target(Sturdy::GLFW
            glfw
            glfw3
            glfw::glfw
            glfw3::glfw
        )
    endif()

    sturdy_alias_existing_target(Sturdy::fmt
        fmt::fmt
        fmt
    )

    sturdy_alias_existing_target(Sturdy::spdlog
        spdlog::spdlog
        spdlog
        spdlog::spdlog_header_only
    )

    sturdy_alias_existing_target(Sturdy::mimalloc
        mimalloc-static
        mimalloc
        mimalloc::mimalloc-static
        mimalloc::mimalloc
    )

    sturdy_alias_existing_target(Sturdy::HarfBuzz
        harfbuzz::harfbuzz
        harfbuzz
    )

    sturdy_alias_existing_target(Sturdy::SheenBidi
        SheenBidi::SheenBidi
        SheenBidi
    )

    sturdy_alias_existing_target(Sturdy::UniBreak
        sturdy_libunibreak
        unibreak
    )

    sturdy_alias_existing_target(Sturdy::FreeType
        freetype::freetype
        freetype
        Freetype::Freetype
    )

    sturdy_alias_existing_target(Sturdy::miniaudio
        miniaudio::miniaudio
        miniaudio
    )

    sturdy_alias_existing_target(Sturdy::MsdfGen
        msdfgen::msdfgen-core
        msdfgen-core
        msdfgen::msdfgen
        msdfgen
    )

    sturdy_alias_existing_target(Sturdy::LunaSvg
        lunasvg::lunasvg
        lunasvg
    )

    sturdy_alias_existing_target(Sturdy::StbImage
        stb_image
    )

    sturdy_alias_existing_target(Sturdy::cgltf
        cgltf
    )

    sturdy_alias_existing_target(Sturdy::Json
        nlohmann_json::nlohmann_json
    )

    sturdy_alias_existing_target(Sturdy::ufbx
        ufbx
    )

    sturdy_alias_existing_target(Sturdy::bc7enc
        bc7enc
    )

    if(STURDY_IMAGE_WEBP)
        sturdy_alias_existing_target(Sturdy::WebP
            WebP::webp
            webp
        )
    endif()

    if(STURDY_IMAGE_WEBP)
        sturdy_alias_existing_target(Sturdy::WebPDemux
            WebP::webpdemux
            webpdemux
        )
    endif()

    if(STURDY_IMAGE_AVIF)
        sturdy_alias_existing_target(Sturdy::libavif
            avif
        )
    endif()

    if(STURDY_IMAGE_JXL)
        # The engine only decodes JPEG XL: link libjxl's decoder library, which leaves the encoder (about half of libjxl's compile time and
        # all of brotli's encoder) out. Sturdy::libjxl_full is the whole library, for the one test that encodes files itself.
        sturdy_alias_existing_target(Sturdy::libjxl
            jxl_dec
            jxl
        )
        sturdy_alias_existing_target(Sturdy::libjxl_full
            jxl
        )
    endif()

    if(STURDY_IMAGE_JP2)
        sturdy_alias_existing_target(Sturdy::openjpeg
            openjp2
        )
    endif()

    if(STURDY_IMAGE_TIFF)
        sturdy_alias_existing_target(Sturdy::libtiff
            TIFF::tiff
            tiff
        )
    endif()

    if(STURDY_IMAGE_EXR)
        sturdy_alias_existing_target(Sturdy::OpenEXR
            OpenEXR::OpenEXR
            OpenEXR
        )
    endif()

    if(STURDY_AUDIO_NEEDS_OGG)
        sturdy_alias_existing_target(Sturdy::Ogg
            Ogg::ogg
            ogg
        )
    endif()
    if(STURDY_AUDIO_ENCODERS AND STURDY_AUDIO_VORBIS)
        sturdy_alias_existing_target(Sturdy::VorbisEnc
            Vorbis::vorbisenc
            vorbisenc
        )
        sturdy_alias_existing_target(Sturdy::Vorbis
            Vorbis::vorbis
            vorbis
        )
    endif()
    if(STURDY_AUDIO_OPUS)
        sturdy_alias_existing_target(Sturdy::Opus
            Opus::opus
            opus
        )
    endif()
    if(STURDY_AUDIO_ENCODERS AND STURDY_AUDIO_FLAC)
        sturdy_alias_existing_target(Sturdy::Flac
            FLAC::FLAC
            FLAC
        )
    endif()

    sturdy_alias_existing_target(Sturdy::gdeflate
        gdeflate
    )

    sturdy_alias_existing_target(Sturdy::Tracy
        Tracy::TracyClient
        TracyClient
    )

    # Only fetched/found on Windows (see the STURDY_OS STREQUAL "Windows" guards around
    # sturdy_fetch_d3d12ma()/sturdy_find_d3d12ma()); sturdy_alias_existing_target would hard-FATAL_ERROR
    # here on other platforms since none of its candidate targets would exist.
    if(STURDY_OS STREQUAL "Windows")
        sturdy_alias_existing_target(Sturdy::D3D12MA
            GPUOpen::D3D12MemoryAllocator
            D3D12MemoryAllocator::D3D12MemoryAllocator
            D3D12MemoryAllocator
            unofficial::d3d12-memory-allocator::d3d12-memory-allocator
            unofficial::d3d12-memory-allocator
        )
    endif()
endfunction()

function(sturdy_alias_existing_target alias_name)
    if(TARGET "${alias_name}")
        return()
    endif()

    foreach(candidate IN LISTS ARGN)
        if(TARGET "${candidate}")
            add_library("${alias_name}" INTERFACE IMPORTED GLOBAL)
            target_link_libraries("${alias_name}" INTERFACE "${candidate}")
            return()
        endif()
    endforeach()

    message(FATAL_ERROR "None of these targets exist for ${alias_name}: ${ARGN}")
endfunction()
