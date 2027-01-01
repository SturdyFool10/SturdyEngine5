// Rust <-> SturdyEngine 5 shim for SFT::Engine::Text3d. See src/text3d.rs.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include <rust/cxx.h>

#include "sturdy_rs/shim.hpp"

namespace sturdy_rs::ui {
    struct FontSpecDesc;
}

namespace sturdy_rs::text3d {

    using EngineView = ::sturdy_rs::EngineView;
    using FontSpecDesc = ::sturdy_rs::ui::FontSpecDesc;

    struct Text3dOptions;
    struct Text3dSettings;
    struct Text3dInfo;

    std::uint32_t text3d_add(EngineView &engine, rust::Str text, const FontSpecDesc &font, const Text3dOptions &options, std::array<float, 16> transform,
                             float size, std::array<float, 4> color, bool billboard, rust::String &error);
    void text3d_remove(EngineView &engine, std::uint32_t handle);
    void text3d_clear(EngineView &engine);
    std::size_t text3d_count(const EngineView &engine);
    Text3dInfo text3d_get(const EngineView &engine, std::uint32_t handle);

    bool text3d_set_transform(EngineView &engine, std::uint32_t handle, std::array<float, 16> transform);
    bool text3d_set_color(EngineView &engine, std::uint32_t handle, std::array<float, 4> color);
    bool text3d_set_size(EngineView &engine, std::uint32_t handle, float size);
    bool text3d_set_billboard(EngineView &engine, std::uint32_t handle, bool billboard);
    bool text3d_set_text(EngineView &engine, std::uint32_t handle, rust::Str text, rust::String &error);
    bool text3d_set_font(EngineView &engine, std::uint32_t handle, const FontSpecDesc &font, rust::String &error);
    bool text3d_set_layout(EngineView &engine, std::uint32_t handle, const Text3dOptions &options);

    bool text3d_enabled(const EngineView &engine);
    void text3d_set_enabled(EngineView &engine, bool enabled);
    Text3dSettings text3d_settings(const EngineView &engine);
    void text3d_set_settings(EngineView &engine, const Text3dSettings &settings);

} // namespace sturdy_rs::text3d
