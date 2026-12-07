// Cost of turning an SVG into the RGBA texels the UI uploads: LunaSVG's rasterization, and the colour-bleed pass over its result.
// Not a pass/fail test: it logs time per call for a few icon-like documents at the sizes a UI asks for.

#include <Foundation/Foundation.hpp>
#include <Renderer/UI/Svg/SvgBleed.hpp>
#include <Renderer/UI/Svg/SvgIcon.hpp>

#include <chrono>
#include <string>
#include <vector>

namespace {
    using namespace SFT;

    // A 24 x 24 outline icon: strokes with round joins and a filled circle.
    constexpr const char *kIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#e8eaf0" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">
<path d="M3 12 L12 3 L21 12"/><path d="M5 10 V20 H19 V10"/><circle cx="12" cy="15" r="2.5" fill="#e8eaf0"/><path d="M8 20 V16 M16 20 V16"/></svg>)svg";

    // A filled glyph with curves and a gradient, the kind of logo or illustration a UI shows larger.
    constexpr const char *kLogo = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100"><defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#4f8cff"/><stop offset="1" stop-color="#b04fff"/></linearGradient></defs>
<circle cx="50" cy="50" r="44" fill="url(#g)"/><path d="M30 55 C 30 30, 70 30, 70 55 S 50 80, 30 55 Z" fill="#ffffff" fill-opacity="0.9"/><path d="M20 20 Q 50 5 80 20" stroke="#ffffff" stroke-width="3" fill="none"/></svg>)svg";

    // A near-opaque rectangle: almost nothing to bleed (the cheap case).
    constexpr const char *kSolid = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><rect width="10" height="10" rx="1" fill="#33aa66"/></svg>)svg";

    template <typename Fn>
    double time_us(Fn &&fn, int reps) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < reps; ++i) fn();
        return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / reps;
    }
} // namespace

int main() {
    struct Doc { const char *name; const char *svg; };
    const Doc docs[] = {{"icon", kIcon}, {"logo", kLogo}, {"solid", kSolid}};
    for (const Doc &doc : docs) {
        for (const u32 px : {24u, 48u, 128u, 512u}) {
            const auto first = UI::Svg::rasterize_svg_data(doc.svg, static_cast<f32>(px));
            if (!first) {
                Foundation::log_error("SvgRasterBench: {} did not rasterize", doc.name);
                return 1;
            }
            const int reps = px >= 512 ? 20 : px >= 128 ? 100 : 1000;
            const double total = time_us([&] { (void)UI::Svg::rasterize_svg_data(doc.svg, static_cast<f32>(px)); }, reps);
            std::vector<std::byte> scratch = first->rgba;
            const double bleed = time_us(
                [&] {
                    scratch = first->rgba;
                    UI::Svg::bleed_color_into_transparent(scratch, first->width, first->height);
                },
                reps);
            const double copy = time_us([&] { scratch = first->rgba; }, reps);
            Foundation::log_warn("SvgRasterBench {} {}px: total {:.1f} us, bleed {:.1f} us ({:.0f}%)", doc.name, px, total, bleed - copy,
                                 100.0 * (bleed - copy) / total);
        }
    }
    return 0;
}
