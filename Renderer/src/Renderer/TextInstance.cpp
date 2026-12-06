#include <Renderer/TextInstance.hpp>

#include <cmath>


namespace SFT::Renderer {

    /// Creates a glyph instance value from the supplied arguments.
    ///
    /// @param position `position` value used by the operation.
    /// @param placement `placement` value used by the operation.
    /// @param slot Binding or storage slot addressed by the operation.
    /// @param atlas_pixel_range Range of values to process.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    GlyphInstance make_glyph_instance(glm::vec2 position, const GlyphPlacement &placement,
                                                            const GlyphSlot &slot, f32 atlas_pixel_range) noexcept {
        const glm::vec2 instance_scale = slot.reference_ppem > 0.0f
                                             ? placement.size / glm::vec2{slot.reference_ppem}
                                             : glm::vec2{1.0f};


        const glm::vec2 bearing_offset = glm::vec2{slot.bearing_x, -slot.bearing_top} * instance_scale;
        // Nearly every glyph is upright. cos(+0) = 1 and sin(+0) = +0 exactly, so skipping the two library calls changes nothing; they were the
        // largest single cost of building a glyph instance. (A negative zero takes the general path: its sine is -0.)
        const bool upright = placement.rotation == 0.0f && !std::signbit(placement.rotation);
        const f32 cosine = upright ? 1.0f : std::cos(placement.rotation);
        const f32 sine = upright ? 0.0f : std::sin(placement.rotation);
        const glm::vec2 rotated_bearing{
            bearing_offset.x * cosine - bearing_offset.y * sine,
            bearing_offset.x * sine + bearing_offset.y * cosine,
        };
        const glm::vec2 raster_size = slot.raster_size_px * instance_scale;
        // A slanted glyph leans about its baseline. The shader shears the quad about its vertical middle, so the quad is moved along its
        // own right axis by how far the baseline lies below that middle.
        const f32 baseline_below_middle = slot.bearing_top * instance_scale.y - raster_size.y * 0.5f;
        const glm::vec2 slant_shift = glm::vec2{cosine, sine} * (placement.oblique * baseline_below_middle);
        return GlyphInstance{
            .position = position + rotated_bearing + slant_shift,
            .size = raster_size,
            .uv_min = slot.uv_min,
            .uv_max = slot.uv_max,
            .color = placement.color,
            .rotation = placement.rotation,
            .format_and_slant = pack_format_and_slant(slot.format, placement.oblique),
            .distance_pixel_range = atlas_pixel_range,
            .stem_darkening_px = (placement.stem_darkening ? resolved_stem_darkening_px(placement.pixel_size) : 0.0f) + placement.embolden_px,
        };
    }

} // namespace SFT::Renderer

