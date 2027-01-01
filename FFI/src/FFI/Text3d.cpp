/// C ABI for `Engine::Text3d`: text that lives in the 3D scene, drawn from the shared glyph atlas so it stays sharp at any distance.
///
/// Every function resolves the engine and forwards one call. Matrices are 16 column-major floats, colours RGBA floats.

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <Engine/Engine.hpp>
#include <Engine/Text3d.hpp>

#include <FFI/AbiSupport.hpp>
#include <FFI/FontRequest.hpp>

namespace {

    namespace E = SFT::Engine;
    using SFT::Ffi::guarded;
    using SFT::Ffi::resolve_engine;
    using SFT::Ffi::set_error;

    [[nodiscard]] glm::vec4 to_glm(const SturdyVec4 &v) noexcept { return {v.x, v.y, v.z, v.w}; }
    [[nodiscard]] glm::mat4 to_glm(const SturdyMat4 &m) noexcept {
        glm::mat4 out;
        std::memcpy(&out, m.m, sizeof(out));
        return out;
    }
    [[nodiscard]] bool finite(const SturdyVec4 &v) noexcept { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w); }
    [[nodiscard]] bool finite(const SturdyMat4 &m) noexcept {
        return std::ranges::all_of(m.m, [](float value) { return std::isfinite(value); });
    }

    /// Resolves the engine and runs `body(text_3d)`.
    template <class Body>
    [[nodiscard]] SturdyResult with_text(SturdyEngine engine, Body &&body) noexcept {
        return guarded([&]() -> SturdyResult {
            E::Engine *resolved = nullptr;
            const SturdyResult result = resolve_engine(engine, &resolved);
            if (result != STURDY_OK) {
                return result;
            }
            return body(resolved->text_3d());
        });
    }

    [[nodiscard]] SturdyResult invalid(const char *what) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, what); }

    [[nodiscard]] SturdyResult to_layout(const SturdyText3dLayout &layout, SFT::Renderer::Text3dLayoutOptions &out) {
        if (layout.alignment > STURDY_TEXT3D_ALIGN_END || layout.anchor > STURDY_TEXT3D_ANCHOR_BOTTOM || !std::isfinite(layout.max_width_em) ||
            !std::isfinite(layout.line_spacing)) {
            return invalid("text layout out of range or not finite");
        }
        out = SFT::Renderer::Text3dLayoutOptions{};
        if (layout.has_max_width != STURDY_FALSE && layout.max_width_em > 0.0f) {
            out.max_width_em = layout.max_width_em;
        }
        out.alignment = static_cast<SFT::Text::TextAlignment>(layout.alignment);
        out.anchor = static_cast<SFT::Renderer::Text3dAnchor>(layout.anchor);
        out.line_spacing = layout.line_spacing;
        return STURDY_OK;
    }

    [[nodiscard]] SturdyResult to_text(const char *utf8, SFT::UString &out) {
        if (utf8 == nullptr) {
            return invalid("text must not be null");
        }
        std::optional<SFT::UString> text = SFT::UString::try_from_utf8(std::string_view{utf8});
        if (!text) {
            return invalid("text must be UTF-8 without NUL bytes");
        }
        out = std::move(*text);
        return STURDY_OK;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_text3d_desc_init(SturdyText3dDesc *desc) {
    return guarded([&]() -> SturdyResult {
        if (desc == nullptr) {
            return invalid("desc must not be null");
        }
        *desc = SturdyText3dDesc{};
        desc->struct_size = sizeof(SturdyText3dDesc);
        desc->text = "";
        for (int i = 0; i < 4; ++i) {
            desc->transform.m[i * 4 + i] = 1.0f;
        }
        desc->size = 1.0f;
        desc->color = SturdyVec4{1.0f, 1.0f, 1.0f, 1.0f};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_add(SturdyEngine engine, const SturdyText3dDesc *desc, SturdyText3d *out_text) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        if (desc == nullptr || out_text == nullptr) {
            return invalid("desc and out_text must not be null");
        }
        if (desc->struct_size != sizeof(SturdyText3dDesc)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyText3dDesc::struct_size does not match this header");
        }
        if (!finite(desc->transform) || !finite(desc->color) || !std::isfinite(desc->size)) {
            return invalid("transform, size and color must be finite");
        }
        E::Text3d::Desc out;
        if (const SturdyResult result = to_text(desc->text, out.text); result != STURDY_OK) {
            return result;
        }
        if (const SturdyResult result = SFT::Ffi::to_stack_request(desc->font, out.font); result != STURDY_OK) {
            return result;
        }
        if (const SturdyResult result = to_layout(desc->layout, out.layout); result != STURDY_OK) {
            return result;
        }
        out.transform = to_glm(desc->transform);
        out.size = desc->size;
        out.color = to_glm(desc->color);
        out.billboard = desc->billboard != STURDY_FALSE;
        const E::Text3d::Handle handle = texts.add(out);
        if (handle == 0) {
            return invalid("the text's font or layout could not be made");
        }
        out_text->value = handle;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_remove(SturdyEngine engine, SturdyText3d text) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        texts.remove(text.value);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_clear(SturdyEngine engine) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        texts.clear();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_count(SturdyEngine engine, uint64_t *out_count) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        if (out_count == nullptr) {
            return invalid("out_count must not be null");
        }
        *out_count = texts.count();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_set_transform(SturdyEngine engine, SturdyText3d text, SturdyMat4 transform) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        return finite(transform) && texts.set_transform(text.value, to_glm(transform)) ? STURDY_OK : invalid("no such text, or the transform is not finite");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_set_color(SturdyEngine engine, SturdyText3d text, SturdyVec4 color) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        return finite(color) && texts.set_color(text.value, to_glm(color)) ? STURDY_OK : invalid("no such text, or the color is not finite");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_set_size(SturdyEngine engine, SturdyText3d text, float size) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        return std::isfinite(size) && texts.set_size(text.value, size) ? STURDY_OK : invalid("no such text, or the size is not finite");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_set_billboard(SturdyEngine engine, SturdyText3d text, SturdyBool billboard) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        return texts.set_billboard(text.value, billboard != STURDY_FALSE) ? STURDY_OK : invalid("no such text");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_set_text(SturdyEngine engine, SturdyText3d text, const char *utf8) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        SFT::UString content;
        if (const SturdyResult result = to_text(utf8, content); result != STURDY_OK) {
            return result;
        }
        return texts.set_text(text.value, content) ? STURDY_OK : invalid("no such text, or it could not be laid out");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_set_font(SturdyEngine engine, SturdyText3d text, const SturdyFontRequest *font) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        SFT::Text::StackRequest request;
        if (const SturdyResult result = SFT::Ffi::to_stack_request(font, request); result != STURDY_OK) {
            return result;
        }
        return texts.set_font(text.value, request) ? STURDY_OK : invalid("no such text, or the font could not be made");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_set_layout(SturdyEngine engine, SturdyText3d text, const SturdyText3dLayout *layout) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        if (layout == nullptr) {
            return invalid("layout must not be null");
        }
        SFT::Renderer::Text3dLayoutOptions options;
        if (const SturdyResult result = to_layout(*layout, options); result != STURDY_OK) {
            return result;
        }
        return texts.set_layout(text.value, options) ? STURDY_OK : invalid("no such text, or it could not be laid out");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_block_size(SturdyEngine engine, SturdyText3d text, float *out_width_em, float *out_height_em) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        const auto layout = texts.layout_of(text.value);
        if (!layout) {
            return invalid("no such text");
        }
        if (out_width_em != nullptr) {
            *out_width_em = layout->size.x;
        }
        if (out_height_em != nullptr) {
            *out_height_em = layout->size.y;
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_set_enabled(SturdyEngine engine, SturdyBool enabled) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        texts.set_enabled(enabled != STURDY_FALSE);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_enabled(SturdyEngine engine, SturdyBool *out_enabled) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        if (out_enabled == nullptr) {
            return invalid("out_enabled must not be null");
        }
        *out_enabled = texts.enabled() ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_settings_init(SturdyText3dSettings *settings) {
    return guarded([&]() -> SturdyResult {
        if (settings == nullptr) {
            return invalid("settings must not be null");
        }
        const SFT::Renderer::Text3dSettings defaults;
        *settings = SturdyText3dSettings{sizeof(SturdyText3dSettings), defaults.depth_test ? STURDY_TRUE : STURDY_FALSE, defaults.max_glyphs,
                                         static_cast<uint32_t>(defaults.raster), defaults.min_em_px};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_set_settings(SturdyEngine engine, const SturdyText3dSettings *settings) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        if (settings == nullptr) {
            return invalid("settings must not be null");
        }
        if (settings->struct_size != sizeof(SturdyText3dSettings)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyText3dSettings::struct_size does not match this header");
        }
        if (settings->raster > STURDY_TEXT3D_RASTER_MSDF || !std::isfinite(settings->min_em_px)) {
            return invalid("raster preference out of range, or min_em_px not finite");
        }
        SFT::Renderer::Text3dSettings out;
        out.depth_test = settings->depth_test != STURDY_FALSE;
        out.max_glyphs = settings->max_glyphs;
        out.raster = static_cast<SFT::Text::RasterPreference>(settings->raster);
        out.min_em_px = settings->min_em_px;
        texts.set_settings(out);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_text3d_settings(SturdyEngine engine, SturdyText3dSettings *out_settings) {
    return with_text(engine, [&](E::Text3d &texts) -> SturdyResult {
        if (out_settings == nullptr) {
            return invalid("out_settings must not be null");
        }
        const SFT::Renderer::Text3dSettings settings = texts.settings();
        *out_settings = SturdyText3dSettings{sizeof(SturdyText3dSettings), settings.depth_test ? STURDY_TRUE : STURDY_FALSE, settings.max_glyphs,
                                             static_cast<uint32_t>(settings.raster), settings.min_em_px};
        return STURDY_OK;
    });
}

} // extern "C"
