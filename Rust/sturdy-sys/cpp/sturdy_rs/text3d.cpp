#include "sturdy_rs/text3d.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <Engine/Engine.hpp>
#include <Engine/Text3d.hpp>

#include "sturdy_rs/bridge.h"
#include "sturdy_rs/text3d_bridge.h"
#include "sturdy_rs/ui.hpp"
#include "sturdy_rs/ui_bridge.h"

namespace sturdy_rs::text3d {

    namespace {

        namespace R = SFT::Renderer;

        [[nodiscard]] glm::vec4 vec4(const std::array<float, 4> &v) noexcept { return {v[0], v[1], v[2], v[3]}; }
        [[nodiscard]] glm::mat4 mat4(const std::array<float, 16> &m) noexcept {
            glm::mat4 out;
            std::memcpy(&out, m.data(), sizeof(out));
            return out;
        }
        [[nodiscard]] std::array<float, 16> to_array(const glm::mat4 &m) noexcept {
            std::array<float, 16> out;
            std::memcpy(out.data(), &m, sizeof(out));
            return out;
        }
        template <std::size_t N>
        [[nodiscard]] bool finite(const std::array<float, N> &values) noexcept {
            return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
        }

        [[nodiscard]] R::Text3dLayoutOptions to_layout(const Text3dOptions &options) noexcept {
            R::Text3dLayoutOptions out;
            if (options.has_max_width && std::isfinite(options.max_width_em) && options.max_width_em > 0.0f) {
                out.max_width_em = options.max_width_em;
            }
            out.alignment = static_cast<SFT::Text::TextAlignment>(std::min<std::uint8_t>(options.alignment, 2));
            out.anchor = static_cast<R::Text3dAnchor>(std::min<std::uint8_t>(options.anchor, 3));
            out.line_spacing = std::isfinite(options.line_spacing) ? options.line_spacing : 0.0f;
            return out;
        }

        [[nodiscard]] Text3dOptions from_layout(const R::Text3dLayoutOptions &options) noexcept {
            Text3dOptions out{};
            out.has_max_width = options.max_width_em.has_value();
            out.max_width_em = options.max_width_em.value_or(0.0f);
            out.alignment = static_cast<std::uint8_t>(options.alignment);
            out.anchor = static_cast<std::uint8_t>(options.anchor);
            out.line_spacing = options.line_spacing;
            return out;
        }

        [[nodiscard]] std::optional<SFT::UString> make_text(rust::Str text, rust::String &error) {
            std::optional<SFT::UString> out = SFT::UString::try_from_utf8(std::string_view{text.data(), text.size()});
            if (!out) {
                error = rust::String("text must not contain NUL bytes");
            }
            return out;
        }

    } // namespace

    std::uint32_t text3d_add(EngineView &engine, rust::Str text, const FontSpecDesc &font, const Text3dOptions &options, std::array<float, 16> transform,
                             float size, std::array<float, 4> color, bool billboard, rust::String &error) {
        try {
            if (!finite(transform) || !finite(color) || !std::isfinite(size)) {
                error = rust::String("transform, size and color must be finite");
                return 0;
            }
            std::optional<SFT::UString> content = make_text(text, error);
            if (!content) {
                return 0;
            }
            std::string message;
            std::optional<SFT::Text::StackRequest> request = ui::ui_stack_request(font, message);
            if (!request) {
                error = rust::String(message);
                return 0;
            }
            SFT::Engine::Text3d::Desc desc;
            desc.text = std::move(*content);
            desc.font = std::move(*request);
            desc.layout = to_layout(options);
            desc.transform = mat4(transform);
            desc.size = size;
            desc.color = vec4(color);
            desc.billboard = billboard;
            const SFT::Engine::Text3d::Handle handle = engine.text_3d().add(desc);
            if (handle == 0) {
                error = rust::String("the text's font or layout could not be made");
            }
            return handle;
        } catch (const std::exception &e) {
            error = rust::String::lossy(e.what());
            return 0;
        }
    }

    void text3d_remove(EngineView &engine, std::uint32_t handle) { engine.text_3d().remove(handle); }
    void text3d_clear(EngineView &engine) { engine.text_3d().clear(); }
    std::size_t text3d_count(const EngineView &engine) { return engine.text_3d().count(); }

    Text3dInfo text3d_get(const EngineView &engine, std::uint32_t handle) {
        Text3dInfo out{};
        const std::optional<SFT::Engine::Text3d::Desc> desc = engine.text_3d().get(handle);
        if (!desc) {
            return out;
        }
        out.found = true;
        out.text = rust::String::lossy(desc->text.cpp_string());
        out.options = from_layout(desc->layout);
        const std::array<float, 16> transform = to_array(desc->transform);
        std::copy(transform.begin(), transform.end(), out.transform.begin());
        out.size = desc->size;
        out.color = {desc->color.r, desc->color.g, desc->color.b, desc->color.a};
        out.billboard = desc->billboard;
        if (const auto layout = engine.text_3d().layout_of(handle)) {
            out.width_em = layout->size.x;
            out.height_em = layout->size.y;
        }
        return out;
    }

    bool text3d_set_transform(EngineView &engine, std::uint32_t handle, std::array<float, 16> transform) {
        return finite(transform) && engine.text_3d().set_transform(handle, mat4(transform));
    }
    bool text3d_set_color(EngineView &engine, std::uint32_t handle, std::array<float, 4> color) {
        return finite(color) && engine.text_3d().set_color(handle, vec4(color));
    }
    bool text3d_set_size(EngineView &engine, std::uint32_t handle, float size) {
        return std::isfinite(size) && engine.text_3d().set_size(handle, size);
    }
    bool text3d_set_billboard(EngineView &engine, std::uint32_t handle, bool billboard) {
        return engine.text_3d().set_billboard(handle, billboard);
    }

    bool text3d_set_text(EngineView &engine, std::uint32_t handle, rust::Str text, rust::String &error) {
        std::optional<SFT::UString> content = make_text(text, error);
        return content && engine.text_3d().set_text(handle, *content);
    }

    bool text3d_set_font(EngineView &engine, std::uint32_t handle, const FontSpecDesc &font, rust::String &error) {
        std::string message;
        const std::optional<SFT::Text::StackRequest> request = ui::ui_stack_request(font, message);
        if (!request) {
            error = rust::String(message);
            return false;
        }
        return engine.text_3d().set_font(handle, *request);
    }

    bool text3d_set_layout(EngineView &engine, std::uint32_t handle, const Text3dOptions &options) {
        return engine.text_3d().set_layout(handle, to_layout(options));
    }

    bool text3d_enabled(const EngineView &engine) { return engine.text_3d().enabled(); }
    void text3d_set_enabled(EngineView &engine, bool enabled) { engine.text_3d().set_enabled(enabled); }

    Text3dSettings text3d_settings(const EngineView &engine) {
        const R::Text3dSettings settings = engine.text_3d().settings();
        return Text3dSettings{settings.depth_test, settings.max_glyphs, static_cast<std::uint8_t>(settings.raster), settings.min_em_px};
    }

    void text3d_set_settings(EngineView &engine, const Text3dSettings &settings) {
        R::Text3dSettings out;
        out.depth_test = settings.depth_test;
        out.max_glyphs = settings.max_glyphs;
        out.raster = static_cast<SFT::Text::RasterPreference>(std::min<std::uint8_t>(settings.raster, 2));
        out.min_em_px = std::isfinite(settings.min_em_px) ? settings.min_em_px : 0.75f;
        engine.text_3d().set_settings(out);
    }

} // namespace sturdy_rs::text3d
