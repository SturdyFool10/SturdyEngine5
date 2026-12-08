// glyph_ink_bounds must contain every pixel the text shader can give coverage to, for every glyph of a real font at fractional sizes and
// positions, slanted either way, with synthetic bold; and it must be tight enough to be worth having.
//
// The reference is the shader's own arithmetic (Shaders/text_sdf.slang) over the real rasterizer's output: each glyph is rasterized the way
// TextAtlas does (raster planned from the outline's exact box, padded), the SDF is sampled bilinearly on a fine grid across the quad
// `make_glyph_instance` places, and coverage is `clamp(range * k * (sd - 0.5) + 0.5 + stem_darkening)` with the shader's `max(0.5, .)` floor.

#include <Renderer/Text/EmbeddedFont.hpp>
#include <Renderer/Text/Font.hpp>
#include <Renderer/Text/Outline.hpp>
#include <Renderer/Text/Raster.hpp>
#include <Renderer/TextInstance.hpp>
#include <Renderer/UI/UiGlyphBounds.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
    using namespace SFT;

    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    /// Bilinear sample of a one-channel raster at continuous texel coordinates (texel centres at +0.5), clamped at the edges like the GPU's
    /// clamp-to-edge sampler.
    f32 sample(const Text::RasterizedGlyph &raster, f32 x, f32 y) {
        const f32 fx = x - 0.5f;
        const f32 fy = y - 0.5f;
        const i32 x0 = static_cast<i32>(std::floor(fx));
        const i32 y0 = static_cast<i32>(std::floor(fy));
        const f32 tx = fx - static_cast<f32>(x0);
        const f32 ty = fy - static_cast<f32>(y0);
        const auto texel = [&](i32 tx_i, i32 ty_i) {
            const i32 cx = std::clamp(tx_i, 0, static_cast<i32>(raster.width) - 1);
            const i32 cy = std::clamp(ty_i, 0, static_cast<i32>(raster.height) - 1);
            return static_cast<f32>(raster.pixels[static_cast<usize>(cy) * raster.width + static_cast<usize>(cx)]) / 255.0f;
        };
        const f32 top = texel(x0, y0) * (1.0f - tx) + texel(x0 + 1, y0) * tx;
        const f32 bottom = texel(x0, y0 + 1) * (1.0f - tx) + texel(x0 + 1, y0 + 1) * tx;
        return top * (1.0f - ty) + bottom * ty;
    }
} // namespace

int main() {
    auto font = Text::Font::load(Text::embedded_default_font_bytes());
    if (!font) {
        std::fprintf(stderr, "FAILED: could not load the embedded font\n");
        return 1;
    }
    const u32 units_per_em = font->units_per_em();
    constexpr f32 kPadding = 4.0f;
    constexpr f32 kRange = 4.0f;

    u64 placements = 0;
    u64 samples_with_ink = 0;
    u64 escaped = 0;
    f32 worst_escape = 0.0f;
    f64 ratio_sum = 0.0;
    u64 ratio_count = 0;

    for (u32 glyph_id = 0; glyph_id < 300; ++glyph_id) {
        auto extracted = Text::glyph_outline(*font, glyph_id);
        if (!extracted) {
            continue;
        }
        const Text::GlyphOutline &outline = *extracted;
        check(outline.hull_valid, "an extracted outline has a hull");
        const Text::GlyphBounds exact = Text::glyph_bounds(outline);
        if (!exact.empty) {
            check(outline.hull.x <= exact.left + 1e-3f && outline.hull.y <= exact.bottom + 1e-3f && outline.hull.z >= exact.right - 1e-3f &&
                      outline.hull.w >= exact.top - 1e-3f,
                  "the hull contains the exact box");
        }
        for (const f32 pixel_size : {9.4f, 13.0f, 24.0f, 48.7f}) {
            const u32 ppem = std::max(1u, static_cast<u32>(std::lround(pixel_size)));
            const f32 scale = static_cast<f32>(ppem) / static_cast<f32>(units_per_em);
            const u32 width = exact.empty ? 1u : static_cast<u32>(std::ceil(std::max(exact.width(), 0.0f) * scale + 2.0f * kPadding));
            const u32 height = exact.empty ? 1u : static_cast<u32>(std::ceil(std::max(exact.height(), 0.0f) * scale + 2.0f * kPadding));
            const Text::RasterParams params{.width = width, .height = height, .scale = scale, .pixel_range = kRange, .padding_px = kPadding,
                                            .translation = std::nullopt};
            auto raster = Text::rasterize_glyph(outline, Text::RasterFormat::SDF, params);
            if (!raster) {
                continue;
            }
            Renderer::GlyphSlot slot;
            slot.reference_ppem = static_cast<f32>(ppem);
            slot.raster_size_px = {static_cast<f32>(width), static_cast<f32>(height)};
            slot.bearing_x = raster->bearing_x;
            slot.bearing_top = raster->bearing_top;
            const f32 k = pixel_size / static_cast<f32>(ppem); // surface pixels per raster pixel

            for (const f32 oblique : {0.0f, 0.2f, -0.2f}) {
                for (const f32 embolden : {0.0f, 0.6f}) {
                    for (const glm::vec2 origin : {glm::vec2{10.0f, 40.0f}, glm::vec2{103.37f, 211.82f}}) {
                        Renderer::GlyphPlacement placement;
                        placement.position = origin;
                        placement.size = {pixel_size, pixel_size};
                        placement.glyph_id = glyph_id;
                        placement.units_per_em = units_per_em;
                        placement.pixel_size = pixel_size;
                        placement.format = Text::RasterFormat::SDF;
                        placement.outline = &outline;
                        placement.oblique = oblique;
                        placement.embolden_px = embolden;

                        glm::vec2 lo, hi;
                        const bool known = UI::glyph_ink_bounds(placement, lo, hi);
                        check(known, "an ordinary glyph has a known bound");
                        if (!known) {
                            continue;
                        }
                        ++placements;

                        // The quad as drawn unslanted; the lean is applied to each sample about the baseline, in the direction the sign of
                        // `oblique` says (the bound is symmetric in it, so both are checked).
                        Renderer::GlyphPlacement upright = placement;
                        upright.oblique = 0.0f;
                        const Renderer::GlyphInstance quad = Renderer::make_glyph_instance(origin, upright, slot, kRange);
                        const f32 stem = Renderer::resolved_stem_darkening_px(pixel_size) + embolden;
                        const f32 range_scale = std::max(0.5f, kRange * k);

                        glm::vec2 ink_lo{1e9f}, ink_hi{-1e9f};
                        constexpr f32 kStep = 0.25f;
                        for (f32 py = quad.position.y + kStep * 0.5f; py < quad.position.y + quad.size.y; py += kStep) {
                            for (f32 px = quad.position.x + kStep * 0.5f; px < quad.position.x + quad.size.x; px += kStep) {
                                const f32 u = (px - quad.position.x) / quad.size.x * static_cast<f32>(width);
                                const f32 v = (py - quad.position.y) / quad.size.y * static_cast<f32>(height);
                                const f32 coverage = std::clamp(range_scale * (sample(*raster, u, v) - 0.5f) + 0.5f + stem, 0.0f, 1.0f);
                                if (coverage <= 0.002f) {
                                    continue;
                                }
                                ++samples_with_ink;
                                const f32 lean = oblique * (origin.y - py); // a row `d` above the baseline moves by oblique * d
                                const f32 sx = px + lean;
                                ink_lo = glm::min(ink_lo, glm::vec2{sx, py});
                                ink_hi = glm::max(ink_hi, glm::vec2{sx, py});
                                const f32 escape = std::max({lo.x - sx, lo.y - py, sx - hi.x, py - hi.y});
                                if (escape > 1e-3f) {
                                    ++escaped;
                                    worst_escape = std::max(worst_escape, escape);
                                }
                            }
                        }
                        if (ink_hi.x > ink_lo.x && ink_hi.y > ink_lo.y && oblique == 0.0f && embolden == 0.0f) {
                            ratio_sum += static_cast<f64>((hi.x - lo.x) * (hi.y - lo.y)) /
                                         static_cast<f64>((ink_hi.x - ink_lo.x) * (ink_hi.y - ink_lo.y));
                            ++ratio_count;
                        }
                    }
                }
            }
        }
    }

    const f64 mean_ratio = ratio_count != 0 ? ratio_sum / static_cast<f64>(ratio_count) : 0.0;
    std::printf("%llu placements, %llu inked samples, %llu outside the bound (worst %.4f px); bound area / true ink area %.2f\n",
                static_cast<unsigned long long>(placements), static_cast<unsigned long long>(samples_with_ink),
                static_cast<unsigned long long>(escaped), static_cast<double>(worst_escape), mean_ratio);
    check(placements > 5000, "enough glyph placements were checked");
    check(samples_with_ink > 100000, "enough inked samples were checked");
    check(escaped == 0, "no inked pixel is outside its bound");
    check(mean_ratio > 1.0 && mean_ratio < 2.2, "the bound is tight (under about twice the true ink box on average)");

    // Cases that must report no bound, so the caller uses the loose rectangle.
    {
        Text::GlyphOutline by_hand; // no hull
        Renderer::GlyphPlacement p;
        p.units_per_em = 1000;
        p.outline = &by_hand;
        glm::vec2 lo, hi;
        check(!UI::glyph_ink_bounds(p, lo, hi), "an outline without a hull has no bound");
        auto real = Text::glyph_outline(*font, 40);
        if (real) {
            p.outline = &*real;
            p.units_per_em = units_per_em;
            check(UI::glyph_ink_bounds(p, lo, hi), "control: a hulled outline has a bound");
            p.rotation = 0.3f;
            check(!UI::glyph_ink_bounds(p, lo, hi), "a rotated glyph has no bound");
            p.rotation = 0.0f;
            p.format = Text::RasterFormat::Color;
            check(!UI::glyph_ink_bounds(p, lo, hi), "a colour glyph has no bound");
            p.format = Text::RasterFormat::SDF;
            p.pixel_size = 2000.0f;
            check(!UI::glyph_ink_bounds(p, lo, hi), "a huge glyph has no bound");
        }
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("GlyphBoundsTest passed");
    return 0;
}
