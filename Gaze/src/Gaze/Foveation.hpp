#pragma once

// Gaze-driven foveated rendering, as data: for each tile of a render target, how coarsely it may be shaded given where the user looks. The output is
// backend-neutral (a log2 fragment size per tile); the renderer encodes it into the shading-rate image of its API (`RenderPassDesc::shading_rate_attachment`
// on D3D12 / Vulkan, a rasterization rate map on Metal, a fragment density map or an extension's foveation profile on headsets that want one).
//
// Everything is conservative about gaze error: rings grow by the tracker's own error and by how far the eye can travel during the pipeline's latency, so a
// fast eye does not run ahead of the sharp region.

#include <Gaze/Optics.hpp>
#include <Gaze/Types.hpp>

#include <array>
#include <span>
#include <vector>

namespace SFT::Gaze {

    /// One ring of the profile: out to `radius_deg` from the gaze, fragments are `1 << log2_width` by `1 << log2_height` pixels.
    struct FoveationRing {
        f32 radius_deg = 0.0f;
        u8 log2_width = 0;
        u8 log2_height = 0;
    };

    struct FoveationConfig {
        /// From the inside out; each ring should be at least as coarse as the one before. A tile beyond the last ring uses `periphery`.
        std::array<FoveationRing, 3> rings{{{6.0f, 0, 0}, {18.0f, 1, 1}, {35.0f, 2, 1}}};
        FoveationRing periphery{0.0f, 2, 2};
        /// The coarsest fragment the hardware supports along each axis (2 for 4x4, 1 for 2x2, 0 disables foveation).
        u8 max_log2 = 2;
        /// Added to every radius: the tracker's accuracy.
        f32 tracking_error_deg = 1.5f;
        /// Time between the gaze sample and the frame reaching the display; the eye may move `velocity * latency` meanwhile.
        f32 latency_ms = 25.0f;
        /// Radii grow by this factor during a saccade, when the landing point is unknown.
        f32 saccade_scale = 1.4f;
        /// With no usable gaze, a fixed profile centred on the view with radii scaled by this factor (lens-centred foveation).
        f32 fallback_scale = 1.6f;
    };

    /// Shading rates per tile.
    struct RateMap {
        u32 tiles_x = 0;
        u32 tiles_y = 0;
        u32 tile_width_px = 1;
        u32 tile_height_px = 1;
        /// Row-major, top row first: `(log2_width << 2) | log2_height`, the packing both D3D12's and Vulkan's attachment formats use for the sizes in
        /// `RHI::ShadingRate` (a backend that packs differently re-encodes from `log2_width`/`log2_height`).
        std::vector<u8> texels;

        /// The packed rate of tile (`tile_x`, `tile_y`); decode with `log2_width_of` / `log2_height_of`. No bounds check: keep both below `tiles_x` / `tiles_y`.
        [[nodiscard]] u8 texel(u32 tile_x, u32 tile_y) const noexcept { return texels[static_cast<usize>(tile_y) * tiles_x + tile_x]; }
        /// Packs a shading rate as `(log2_width << 2) | log2_height`, each 0..2 (1, 2 or 4 pixels per shaded sample).
        [[nodiscard]] static u8 pack(u8 log2_width, u8 log2_height) noexcept { return static_cast<u8>((log2_width << 2) | log2_height); }
        /// The horizontal log2 rate (0 = full rate, 1 = 2 px, 2 = 4 px) of a packed texel.
        [[nodiscard]] static u8 log2_width_of(u8 texel) noexcept { return static_cast<u8>((texel >> 2) & 3); }
        /// The vertical log2 rate of a packed texel; see `log2_width_of`.
        [[nodiscard]] static u8 log2_height_of(u8 texel) noexcept { return static_cast<u8>(texel & 3); }
    };

    /// What the eyes were doing (from the `Service`), used to shape the profile.
    struct FoveationInput {
        /// The gaze direction in the view's own space (see `gaze_direction_in_view`). Ignored unless `gaze_valid`.
        glm::vec3 gaze_direction{0.0f, 0.0f, -1.0f};
        bool gaze_valid = false;
        EyeState eye_state = EyeState::Fixation;
        f32 angular_velocity_dps = 0.0f;
    };

    /// Builds the tile rate map for a view.
    ///
    /// @param optics The view and its resolution.
    /// @param tile_width_px Shading-rate tile size; the device's `variable_rate_shading` tile range says what is allowed.
    /// @param tile_height_px Tile height.
    /// @param input Gaze and eye state.
    /// @param config Rings and error margins.
    ///
    /// @return One rate per tile. With `max_log2 == 0` every tile is 1x1.
    [[nodiscard]] RateMap build_rate_map(const ViewOptics &optics, u32 tile_width_px, u32 tile_height_px, const FoveationInput &input, const FoveationConfig &config);

    /// `build_rate_map` into an existing map, reusing its storage: the per-frame form, so a frame allocates nothing once the buffer has grown to the view's tile count.
    ///
    /// @param out Receives the map; its texel buffer keeps its capacity between calls.
    /// @param optics The view and its resolution.
    /// @param tile_width_px Shading-rate tile size.
    /// @param tile_height_px Tile height.
    /// @param input Gaze and eye state.
    /// @param config Rings and error margins.
    void build_rate_map_into(RateMap &out, const ViewOptics &optics, u32 tile_width_px, u32 tile_height_px, const FoveationInput &input, const FoveationConfig &config);

    /// The relative shading cost of a map: the mean over tiles of 1 / (fragment width * height), where 1.0 is full resolution everywhere.
    ///
    /// @param map The rate map.
    ///
    /// @return 0 to 1 (1 for an empty map).
    [[nodiscard]] f32 relative_shading_cost(const RateMap &map) noexcept;

    /// A combined gaze sample's direction in the space of one view: the point the eyes converge on, seen from that view.
    ///
    /// @param sample A sample in `Head`, `Tracking` or `World` space with a valid combined ray.
    /// @param space_to_view Takes the sample's space to the view's space (for a `Tracking` sample and an eye: the eye's view matrix; for a `Head` sample and
    ///        an eye: the inverse of the eye's pose relative to the head).
    /// @param fallback_distance_m Distance to the fixation point when the sample reports none; matters only for views not at the gaze origin (the eyes). Zero or
    ///        less means "unknown, treat the fixation as infinitely far": only the direction is rotated into the view, which is what a runtime's eye-gaze pose
    ///        (a direction from the point between the eyes, with no depth) supports honestly.
    ///
    /// @return The unit direction, or -Z when the sample has no ray.
    /// @note This function does not throw exceptions.
    [[nodiscard]] glm::vec3 gaze_direction_in_view(const GazeSample &sample, const glm::mat4 &space_to_view, f32 fallback_distance_m = 2.0f) noexcept;

    /// One display (an eye of a headset, or one panel) a foveation map is wanted for.
    struct ViewFoveationTarget {
        /// The display's optics: its field of view edges and render-target size.
        ViewOptics optics;
        /// Takes the gaze sample's space to this view's space (an eye's view matrix for a `Tracking` sample).
        glm::mat4 space_to_view{1.0f};
    };

    /// What the shading-rate hardware and the swapchain allow.
    struct RatePlanOptions {
        u32 tile_width_px = 16;
        u32 tile_height_px = 16;
        /// The device can use a different rate image layer per array layer of a multiview target (`VkPhysicalDeviceFragmentShadingRatePropertiesKHR::
        /// layeredShadingRateAttachments`). When false, a multiview pass has one rate image for both eyes and the maps are merged.
        bool layered_rate_images = true;
        /// Fixation distance to assume when the sample has none; zero or less uses the direction alone (see `gaze_direction_in_view`).
        f32 fallback_distance_m = 0.0f;
    };

    /// The rate maps for a set of displays.
    struct RatePlan {
        /// One map per target (`merged == false`), or a single map valid for every target (`merged == true`).
        std::vector<RateMap> maps;
        bool merged = false;
        /// The gaze direction used for each target, in that target's space (for diagnostics and a debug overlay); empty when there was no usable gaze.
        std::vector<glm::vec3> gaze_directions;
    };

    /// The finest coverage of several maps of the same size: each tile takes the rate of the map that wants it shaded most finely, so everything any eye
    /// resolves sharply stays sharp.
    ///
    /// @param maps Maps with equal tile counts.
    ///
    /// @return The merged map; an empty map if the sizes differ or none were given.
    [[nodiscard]] RateMap merge_finest(std::span<const RateMap> maps);

    /// Builds the foveation maps for every display of a headset from one gaze. The gaze is projected into each display separately, through that display's own
    /// optics, so an eye whose field of view is clipped on the nose side centres its fine region where the gaze actually lands in its image. Where the hardware
    /// cannot take one rate image per eye, the maps are merged (finest wins) instead of averaging the gaze, which would leave both eyes blurred at the
    /// fixation point whenever they differ.
    ///
    /// @param targets The displays, in view order.
    /// @param sample The combined gaze sample (headset space).
    /// @param eye_state From the service; shapes the profile.
    /// @param angular_velocity_dps From the service.
    /// @param config Rings and error margins.
    /// @param options Tile size and what the device supports.
    ///
    /// @return The plan.
    [[nodiscard]] RatePlan plan_view_rate_maps(std::span<const ViewFoveationTarget> targets, const GazeSample &sample, EyeState eye_state, f32 angular_velocity_dps,
                                               const FoveationConfig &config, const RatePlanOptions &options);

} // namespace SFT::Gaze
