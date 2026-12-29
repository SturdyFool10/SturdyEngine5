// CPU-side checks of the 3D text path: the SDF/MSDF choice, projection, and layout. No device needed.

#include <Renderer/Text3D.hpp>

#include <cmath>

#include <glm/gtc/matrix_transform.hpp>

namespace {

    using namespace SFT;
    using namespace SFT::Renderer;

    int failures = 0;

#define CHECK(condition)                                                                                           \
    do {                                                                                                           \
        if (!(condition)) {                                                                                        \
            ++failures;                                                                                            \
            Foundation::log_error("Text3dTest check failed: {} ({}:{})", #condition, __FILE__, __LINE__);          \
        }                                                                                                          \
    } while (false)

    void field_choice() {
        using Text::RasterFormat;
        using Text::RasterPreference;
        // Small glyphs read from the single-channel field, big ones from the multi-channel one.
        CHECK(select_text3d_format(12.0f, RasterFormat::SDF, RasterPreference::Auto) == RasterFormat::SDF);
        CHECK(select_text3d_format(200.0f, RasterFormat::SDF, RasterPreference::Auto) == RasterFormat::MSDF);
        // Hysteresis: between the down-shift and up-shift thresholds the previous choice stays, so a glyph on the border does not flicker.
        CHECK(select_text3d_format(30.0f, RasterFormat::SDF, RasterPreference::Auto) == RasterFormat::SDF);
        CHECK(select_text3d_format(30.0f, RasterFormat::MSDF, RasterPreference::Auto) == RasterFormat::MSDF);
        CHECK(select_text3d_format(10.0f, RasterFormat::MSDF, RasterPreference::Auto) == RasterFormat::SDF);
        // A forced preference wins.
        CHECK(select_text3d_format(200.0f, RasterFormat::MSDF, RasterPreference::Sdf) == RasterFormat::SDF);
        CHECK(select_text3d_format(4.0f, RasterFormat::SDF, RasterPreference::Msdf) == RasterFormat::MSDF);

        CHECK(text3d_raster_ppem(5.0f) == 16.0f);
        CHECK(text3d_raster_ppem(17.0f) == 32.0f);
        CHECK(text3d_raster_ppem(64.0f) == 64.0f);
        CHECK(text3d_raster_ppem(5000.0f) == 256.0f);
    }

    void projection() {
        const glm::vec2 viewport{1280.0f, 720.0f};
        const glm::mat4 projection = glm::perspective(glm::radians(60.0f), viewport.x / viewport.y, 0.1f, 100.0f);
        const glm::mat4 view = glm::lookAt(glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 0.0f, -1.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
        const glm::mat4 view_projection = projection * view;
        const glm::vec3 ex{1.0f, 0.0f, 0.0f};
        const glm::vec3 ey{0.0f, 1.0f, 0.0f};

        const f32 near_px = projected_em_px(view_projection, viewport, glm::vec3{0.0f, 0.0f, -2.0f}, ex, ey, 0.1f);
        const f32 far_px = projected_em_px(view_projection, viewport, glm::vec3{0.0f, 0.0f, -20.0f}, ex, ey, 0.1f);
        CHECK(near_px > 0.0f && far_px > 0.0f);
        // Ten times as far is about ten times smaller on screen.
        CHECK(std::abs(near_px / far_px - 10.0f) < 0.5f);
        // The same em is the same number of pixels whichever way the text faces only when it faces the camera: edge-on it shrinks on one axis,
        // but the longer projected axis is what counts, so a tilted sign never drops below its tilted height.
        const f32 tilted = projected_em_px(view_projection, viewport, glm::vec3{0.0f, 0.0f, -2.0f}, glm::vec3{0.0f, 0.0f, -1.0f}, ey, 0.1f);
        CHECK(tilted > 0.0f && tilted < near_px * 1.5f);
        // Behind the camera: nothing.
        CHECK(projected_em_px(view_projection, viewport, glm::vec3{0.0f, 0.0f, 2.0f}, ex, ey, 0.1f) == 0.0f);

        // A 0.25 m tall letter at 1 m on a 60 degree, 720-pixel-tall view is about 0.25 / (2 tan 30) * 720 = 156 px: MSDF territory. At 40 m, 4 px.
        const f32 close = projected_em_px(view_projection, viewport, glm::vec3{0.0f, 0.0f, -1.0f}, ex * 0.25f, ey * 0.25f, 0.1f);
        const f32 distant = projected_em_px(view_projection, viewport, glm::vec3{0.0f, 0.0f, -40.0f}, ex * 0.25f, ey * 0.25f, 0.1f);
        CHECK(std::abs(close - 156.0f) < 6.0f);
        CHECK(select_text3d_format(close, Text::RasterFormat::SDF, Text::RasterPreference::Auto) == Text::RasterFormat::MSDF);
        CHECK(select_text3d_format(distant, Text::RasterFormat::MSDF, Text::RasterPreference::Auto) == Text::RasterFormat::SDF);
    }

    void layout() {
        auto stack = Text::FontManager::global().default_ui_stack();
        CHECK(stack != nullptr);
        if (stack == nullptr) {
            return;
        }
        const auto hello = make_text3d_layout(stack, "Hello"_ustr);
        CHECK(hello != nullptr);
        if (hello == nullptr) {
            return;
        }
        CHECK(hello->glyphs.size() == 5);
        CHECK(hello->size.x > 2.0f && hello->size.y > 0.5f);
        for (const Text3dGlyph &glyph : hello->glyphs) {
            CHECK(glyph.font != nullptr && glyph.outline != nullptr);
            // Glyph keys carry the stack's serial so two stacks never share atlas entries.
            CHECK((glyph.font_id >> 8) == stack->serial());
        }
        // Left to right along the baseline, which is y = 0 for a baseline anchor.
        CHECK(hello->glyphs[1].origin.x > hello->glyphs[0].origin.x && hello->glyphs[0].origin.y == 0.0f);

        // Anchors move the whole block.
        const auto middle = make_text3d_layout(stack, "Hello"_ustr, Text3dLayoutOptions{.alignment = Text::TextAlignment::Center,
                                                                                         .anchor = Text3dAnchor::Middle});
        CHECK(middle != nullptr && middle->glyphs.size() == 5);
        if (middle != nullptr && middle->glyphs.size() == 5) {
            CHECK(middle->glyphs[0].origin.x < 0.0f && middle->glyphs[4].origin.x > 0.0f); // centered on the anchor
            CHECK(middle->glyphs[0].origin.y < 0.0f);                                       // the baseline is below the middle
        }

        // Two lines go downwards; the second starts below the first.
        const auto two = make_text3d_layout(stack, "ab\ncd"_ustr);
        CHECK(two != nullptr && two->glyphs.size() == 4);
        if (two != nullptr && two->glyphs.size() == 4) {
            CHECK(two->glyphs[2].origin.y < two->glyphs[0].origin.y);
        }

        // Features reach the shaping: a stack with the ligature-ish feature switched off still lays out the same glyph count here, and a
        // language request is carried through without failing.
        Text::StackRequest request;
        request.features = {"-calt"};
        request.language = "en";
        const auto featured = make_text3d_layout(Text::FontManager::global().build_stack(request), "->"_ustr);
        CHECK(featured != nullptr && !featured->glyphs.empty());

        // Emoji and CJK make it through the stack's fallbacks.
        const auto mixed = make_text3d_layout(stack, "A中😀"_ustr);
        CHECK(mixed != nullptr && mixed->glyphs.size() == 3);
    }

} // namespace

int main() {
    field_choice();
    projection();
    layout();
    if (failures != 0) {
        Foundation::log_error("Text3dTest: {} check(s) failed", failures);
        return 1;
    }
    Foundation::log_info("Text3dTest passed");
    return 0;
}
