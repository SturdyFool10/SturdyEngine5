#pragma once

#include <Foundation/Foundation.hpp>

#include <cstddef>
#include <vector>

namespace SFT::UI::Svg {

    /// Gives every fully transparent texel the color of the nearest covered texel (up to eight texels deep), so the edge of a shape is
    /// anti-aliased by alpha alone. The rasterizer leaves transparent texels black; bilinear and mip filtering blend those into the edge
    /// and darken (or fringe) it, which reads as a jagged, dirty outline. `pixels` is `width * height` RGBA8; alpha is not changed.
    ///
    /// Each texel takes the mean color of the covered texels among its eight neighbours as they stood at the start of its ring, so the
    /// result does not depend on scan order. Only the ring being filled is visited, not the whole image.
    void bleed_color_into_transparent(std::vector<std::byte> &pixels, u32 width, u32 height);

} // namespace SFT::UI::Svg
