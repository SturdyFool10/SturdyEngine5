#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <Async/ParIter.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <expected>
#include <glm/vec2.hpp>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>
#pragma endregion

#include <Renderer/TextAtlas.hpp>
#include <Renderer/TextureUploadPacking.hpp>
#include <RHI/RHI.hpp>
#include <Core/Core.hpp>
#include <Renderer/Text/Text.hpp>

#include <tracy/Tracy.hpp>

using std::array;
using std::span;
using std::string;
using std::unexpected;
using std::vector;

namespace SFT::Renderer {

    namespace {

        /// Performs the bytes per texel operation for `Renderer` using the supplied arguments.
        ///
        /// @param format Format used for the resource, render target, or conversion.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u32 bytes_per_texel(RHI::Format format) noexcept {
            switch (format) {
                case RHI::Format::R8Unorm: return 1;
                case RHI::Format::RGBA8Unorm: return 4;
                default: return 0;
            }
        }

        constexpr f32 color_padding_px = 2.0f;

        struct RasterPlan {
            u32 width = 1;
            u32 height = 1;
            u32 reference_ppem = 1;
        };

        /// Computes the format index required by the supplied values.
        ///
        /// @param format Format used for the resource, render target, or conversion.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr usize format_index(Text::RasterFormat format) noexcept {
            switch (format) {
                case Text::RasterFormat::SDF: return 0;
                case Text::RasterFormat::MSDF: return 1;
                case Text::RasterFormat::Color: return 2;
            }
            return 0;
        }

        /// Performs the atlas texture label operation for `Renderer` using the supplied arguments.
        ///
        /// @param format Format used for the resource, render target, or conversion.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr const char *atlas_texture_label(Text::RasterFormat format) noexcept {
            switch (format) {
                case Text::RasterFormat::SDF: return "text SDF atlas image";
                case Text::RasterFormat::MSDF: return "text MSDF atlas image";
                case Text::RasterFormat::Color: return "text color atlas image";
            }
            return "text atlas image";
        }

        /// Performs the atlas view label operation for `Renderer` using the supplied arguments.
        ///
        /// @param format Format used for the resource, render target, or conversion.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr const char *atlas_view_label(Text::RasterFormat format) noexcept {
            switch (format) {
                case Text::RasterFormat::SDF: return "text SDF atlas image view";
                case Text::RasterFormat::MSDF: return "text MSDF atlas image view";
                case Text::RasterFormat::Color: return "text color atlas image view";
            }
            return "text atlas image view";
        }


        /// Resolves the raster plan associated with the supplied key, handle, or resource.
        ///
        /// @param request `request` value used by the operation.
        /// @param distance_padding_px `distance_padding_px` value used by the operation.
        /// @param max_raster_extent `max_raster_extent` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RasterPlan raster_plan_for(const GlyphRequest &request, f32 distance_padding_px,
                                                 u32 max_raster_extent) noexcept {
            const f32 padding = request.format == Text::RasterFormat::Color ? color_padding_px : distance_padding_px;
            const f32 units_per_em = static_cast<f32>(std::max(request.units_per_em, 1u));
            f32 width_units = 0.0f;
            f32 height_units = 0.0f;

            if (request.format == Text::RasterFormat::Color) {
                hb_glyph_extents_t extents{};
                if (request.font != nullptr &&
                    hb_font_get_glyph_extents(request.font->handle(), request.glyph_id, &extents)) {
                    width_units = std::abs(static_cast<f32>(extents.width));
                    height_units = std::abs(static_cast<f32>(extents.height));
                }
                if (!(width_units > 0.0f) || !(height_units > 0.0f)) {
                    width_units = units_per_em;
                    height_units = units_per_em;
                }
            } else if (request.outline != nullptr) {
                const Text::GlyphBounds bounds = Text::glyph_bounds(*request.outline);
                if (!bounds.empty) {
                    width_units = std::max(bounds.width(), 0.0f);
                    height_units = std::max(bounds.height(), 0.0f);
                }
            }

            const double rounded_ppem = std::round(static_cast<double>(std::max(request.pixel_size, 1.0f)));
            const u32 requested_ppem = rounded_ppem >= static_cast<double>(std::numeric_limits<u32>::max())
                                           ? std::numeric_limits<u32>::max()
                                           : std::max(1u, static_cast<u32>(rounded_ppem));
            u32 reference_ppem = requested_ppem;
            const f32 usable = std::max(1.0f, static_cast<f32>(max_raster_extent) - 2.0f * padding);
            if (width_units > 0.0f || height_units > 0.0f) {
                const f32 max_x = width_units > 0.0f ? usable * units_per_em / width_units
                                                     : std::numeric_limits<f32>::max();
                const f32 max_y = height_units > 0.0f ? usable * units_per_em / height_units
                                                      : std::numeric_limits<f32>::max();
                const u32 fitting_ppem = std::max(1u, static_cast<u32>(std::floor(std::min(max_x, max_y))));
                reference_ppem = std::min(reference_ppem, fitting_ppem);
            }

            const f32 scale = static_cast<f32>(reference_ppem) / units_per_em;
            const u32 width = width_units > 0.0f
                                  ? static_cast<u32>(std::ceil(width_units * scale + 2.0f * padding))
                                  : 1u;
            const u32 height = height_units > 0.0f
                                   ? static_cast<u32>(std::ceil(height_units * scale + 2.0f * padding))
                                   : 1u;
            return RasterPlan{
                .width = std::clamp(width, 1u, max_raster_extent),
                .height = std::clamp(height, 1u, max_raster_extent),
                .reference_ppem = reference_ppem,
            };
        }


        /// Performs the expand RGB to rgba operation for `Renderer` using the supplied arguments.
        ///
        /// @param rgb `rgb` value used by the operation.
        /// @param out `out` value used by the operation.
        /// @param write_offset Offset from the beginning of the relevant range or buffer.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void expand_rgb_to_rgba(span<const u8> rgb, vector<std::byte> &out, usize write_offset) {
            const usize pixel_count = rgb.size() / 3;
            for (usize i = 0; i < pixel_count; ++i) {
                const usize src = i * 3;
                const usize dst = write_offset + i * 4;
                out[dst + 0] = static_cast<std::byte>(rgb[src + 0]);
                out[dst + 1] = static_cast<std::byte>(rgb[src + 1]);
                out[dst + 2] = static_cast<std::byte>(rgb[src + 2]);
                out[dst + 3] = std::byte{0xFF};
            }
        }

    } // namespace

    /// Invokes the callable behavior provided by `Renderer`.
    ///
    /// @param key Key used to identify the requested entry.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    usize GlyphKeyHash::operator()(const GlyphKey &key) const noexcept {
        ZoneScopedN("GlyphKeyHash::operator");
        u64 hashed = key.font_id;
        hashed ^= static_cast<u64>(key.glyph_id) + 0x9e3779b97f4a7c15ULL + (hashed << 6) + (hashed >> 2);
        hashed ^= static_cast<u64>(key.reference_ppem) + 0x9e3779b97f4a7c15ULL + (hashed << 6) + (hashed >> 2);
        hashed ^= static_cast<u64>(key.format) + 0x9e3779b97f4a7c15ULL + (hashed << 6) + (hashed >> 2);
        return static_cast<usize>(hashed);
    }

    /// Performs the slot from rect operation for `Renderer` using the supplied arguments.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    /// @param rect `rect` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    GlyphSlot TextAtlas::slot_from_rect(Text::RasterFormat format, RectLocation rect) const noexcept {
        ZoneScopedN("TextAtlas::slot_from_rect");
        const f32 raster_width = static_cast<f32>(rect.raster_width);
        const f32 raster_height = static_cast<f32>(rect.raster_height);
        const FormatAtlas &atlas = format_atlas(format);
        const f32 tile_size = rect.tile_index < atlas.tiles.size()
                                  ? static_cast<f32>(atlas.tiles[rect.tile_index].size)
                                  : static_cast<f32>(max_tile_size_);


        const f32 half_texel = 0.5f / tile_size;
        const f32 u0 = static_cast<f32>(rect.x) / tile_size + half_texel;
        const f32 v0 = static_cast<f32>(rect.y) / tile_size + half_texel;
        const f32 u1 = static_cast<f32>(rect.x + rect.raster_width) / tile_size - half_texel;
        const f32 v1 = static_cast<f32>(rect.y + rect.raster_height) / tile_size - half_texel;
        return GlyphSlot{
            .tile_index = rect.tile_index,
            .uv_min = glm::vec2{u0, v0},
            .uv_max = glm::vec2{u1, v1},
            .raster_size_px = glm::vec2{raster_width, raster_height},
            .reference_ppem = rect.reference_ppem,
            .format = format,
            .bearing_x = rect.bearing_x,
            .bearing_top = rect.bearing_top,
        };
    }

    /// Creates a `Renderer` resource or value from the supplied parameters.
    ///
    /// @param device Device used or affected by the operation.
    /// @param config Configuration values controlling the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererExpected<TextAtlas> TextAtlas::create(RHI::RhiDevice &device, const Config &config) {
        ZoneScopedN("TextAtlas::create");
        TextAtlas atlas;
        atlas.config_ = config;
        atlas.max_tile_size_ = clamp_tile_size(config.maximum_image_size, device.limits());
        atlas.initial_tile_size_ = std::min(config.initial_image_size, atlas.max_tile_size_);
        if (atlas.initial_tile_size_ == 0 || atlas.max_tile_size_ == 0) {
            return unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                          "Text atlas image sizes must be non-zero."});
        }
        if (!std::isfinite(config.pixel_range) || !std::isfinite(config.padding_px) ||
            config.pixel_range <= 0.0f || config.padding_px < config.pixel_range ||
            static_cast<f32>(atlas.initial_tile_size_) < 2.0f * std::max(config.padding_px, color_padding_px) + 1.0f) {
            return unexpected(Core::GraphicsBackendError{
                Core::GraphicsBackendErrorCode::OperationFailed,
                "Text atlas distance range/padding must be finite, padding must cover the distance range, "
                "and the initial image must leave at least one texel inside its padding."});
        }
        return atlas;
    }

    /// Creates a tile from the supplied parameters.
    ///
    /// @param device Device used or affected by the operation.
    /// @param format Format used for the resource, render target, or conversion.
    /// @param size Requested or available size for the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererExpected<TextAtlas::Tile> TextAtlas::create_tile(RHI::RhiDevice &device,
                                                                   Text::RasterFormat format, u32 size) {
        ZoneScopedN("TextAtlas::create_tile");
        if (size == 0 || size > max_tile_size_) {
            return unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                          "Text atlas growth requested an invalid image size."});
        }
        auto texture = device.create_texture(RHI::TextureDesc{
            .dimension = RHI::TextureDimension::Dim2D,
            .format = texture_format(format),
            .extent = RHI::Extent3D{.width = size, .height = size, .depth_or_layers = 1},
            .mip_levels = 1,
            .samples = RHI::SampleCount::X1,


            .usage = RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferSrc | RHI::TextureUsage::TransferDst,
            .label = atlas_texture_label(format),
        });
        if (!texture) {
            return unexpected(graphics_error_from_rhi(texture.error(), "create text atlas image"));
        }
        auto view = device.create_texture_view(RHI::TextureViewDesc{
            .texture = *texture,
            .view_type = RHI::TextureViewType::View2D,
            .label = atlas_view_label(format),
        });
        if (!view) {
            device.destroy_texture(*texture);
            return unexpected(graphics_error_from_rhi(view.error(), "create text atlas image view"));
        }
        Tile tile{
            .texture = *texture,
            .view = *view,
            .current_layout = RHI::TextureLayout::Undefined,
            .size = size,
        };
        tile.free_rects.push_back(AtlasRect{.width = size, .height = size});
        return tile;
    }

    /// Appends the supplied value or range to the current contents.
    ///
    /// @param device Device used or affected by the operation.
    /// @param format Format used for the resource, render target, or conversion.
    /// @param size Requested or available size for the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult TextAtlas::append_tile(RHI::RhiDevice &device, Text::RasterFormat format, u32 size) {
        ZoneScopedN("TextAtlas::append_tile");
        FormatAtlas &atlas = format_atlas(format);
        if (!atlas.tiles.empty()) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Text atlas format already owns its grow-only image.");
        }
        auto tile = create_tile(device, format, size);
        if (!tile) {
            return unexpected(tile.error());
        }
        atlas.tiles.push_back(std::move(*tile));
        return {};
    }

    /// Grows tile using the supplied arguments and current state.
    ///
    /// @param device Device used or affected by the operation.
    /// @param encoder `encoder` value used by the operation.
    /// @param format Format used for the resource, render target, or conversion.
    /// @param new_size Requested or available size for the operation.
    /// @param out_retired_resources `out_retired_resources` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult TextAtlas::grow_tile(RHI::RhiDevice &device, RHI::CommandEncoder &encoder,
                                               Text::RasterFormat format, u32 new_size,
                                               TextAtlasRetiredResources &out_retired_resources) {
        ZoneScopedN("TextAtlas::grow_tile");
        FormatAtlas &atlas = format_atlas(format);
        if (atlas.tiles.size() != 1 || new_size <= atlas.tiles.front().size || new_size > max_tile_size_) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Text atlas requested an invalid grow-only image replacement.");
        }

        auto replacement_result = create_tile(device, format, new_size);
        if (!replacement_result) {
            return unexpected(replacement_result.error());
        }
        Tile replacement = std::move(*replacement_result);
        Tile previous = std::move(atlas.tiles.front());


        replacement.free_rects = previous.free_rects;
        const u32 added = new_size - previous.size;
        replacement.free_rects.push_back(AtlasRect{
            .x = previous.size,
            .y = 0,
            .width = added,
            .height = new_size,
        });
        replacement.free_rects.push_back(AtlasRect{
            .x = 0,
            .y = previous.size,
            .width = previous.size,
            .height = added,
        });

        if (previous.current_layout != RHI::TextureLayout::Undefined) {
            const array barriers{
                RHI::TextureBarrier{
                    .texture = previous.texture,
                    .src_stage = RHI::PipelineStage::FragmentShader,
                    .src_access = RHI::AccessFlags::ShaderRead,
                    .dst_stage = RHI::PipelineStage::Transfer,
                    .dst_access = RHI::AccessFlags::TransferRead,
                    .old_layout = previous.current_layout,
                    .new_layout = RHI::TextureLayout::TransferSrc,
                },
                RHI::TextureBarrier{
                    .texture = replacement.texture,
                    .src_stage = RHI::PipelineStage::None,
                    .src_access = RHI::AccessFlags::None,
                    .dst_stage = RHI::PipelineStage::Transfer,
                    .dst_access = RHI::AccessFlags::TransferWrite,
                    .old_layout = RHI::TextureLayout::Undefined,
                    .new_layout = RHI::TextureLayout::TransferDst,
                },
            };
            encoder.barrier({}, {}, span<const RHI::TextureBarrier>{barriers.data(), barriers.size()});
            encoder.copy_texture_to_texture(previous.texture, replacement.texture, RHI::TextureCopy{
                .extent = RHI::Extent3D{.width = previous.size, .height = previous.size, .depth_or_layers = 1},
            });
            const RHI::TextureBarrier to_sampled{
                .texture = replacement.texture,
                .src_stage = RHI::PipelineStage::Transfer,
                .src_access = RHI::AccessFlags::TransferWrite,
                .dst_stage = RHI::PipelineStage::FragmentShader,
                .dst_access = RHI::AccessFlags::ShaderRead,
                .old_layout = RHI::TextureLayout::TransferDst,
                .new_layout = RHI::TextureLayout::ShaderReadOnly,
            };
            encoder.barrier({}, {}, span<const RHI::TextureBarrier>{&to_sampled, 1});
            replacement.current_layout = RHI::TextureLayout::ShaderReadOnly;
        }

        atlas.tiles.front() = std::move(replacement);
        out_retired_resources.texture_views.push_back(previous.view);
        out_retired_resources.textures.push_back(previous.texture);
        return {};
    }

    /// Allocates rect.
    ///
    /// @param device Device used or affected by the operation.
    /// @param encoder `encoder` value used by the operation.
    /// @param format Format used for the resource, render target, or conversion.
    /// @param width Width of the target extent.
    /// @param height Height of the target extent.
    /// @param protected_keys `protected_keys` value used by the operation.
    /// @param out_retired_resources `out_retired_resources` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererExpected<TextAtlas::RectLocation>
    TextAtlas::allocate_rect(RHI::RhiDevice &device, RHI::CommandEncoder &encoder, Text::RasterFormat format,
                             u32 width, u32 height, span<const GlyphKey> protected_keys,
                             TextAtlasRetiredResources &out_retired_resources) {
        ZoneScopedN("TextAtlas::allocate_rect");
        if (width == 0 || height == 0 || width > max_tile_size_ || height > max_tile_size_) {
            return unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                          "Text atlas glyph rectangle does not fit in a tile."});
        }
        FormatAtlas &atlas = format_atlas(format);
        // Built on the first eviction only: most allocations find room without evicting, and eviction asks about many candidates.
        std::unordered_set<GlyphKey, GlyphKeyHash> pinned;
        bool pinned_built = false;

        for (;;) {
            usize best_tile = 0;
            usize best_free = 0;
            u64 best_waste = std::numeric_limits<u64>::max();
            u32 best_short_side = std::numeric_limits<u32>::max();
            bool found = false;
            for (usize tile_index = 0; tile_index < atlas.tiles.size(); ++tile_index) {
                const vector<AtlasRect> &free_rects = atlas.tiles[tile_index].free_rects;
                for (usize free_index = 0; free_index < free_rects.size(); ++free_index) {
                    const AtlasRect &free = free_rects[free_index];
                    if (width > free.width || height > free.height) {
                        continue;
                    }
                    const u64 waste = static_cast<u64>(free.width) * free.height - static_cast<u64>(width) * height;
                    const u32 short_side = std::min(free.width - width, free.height - height);
                    if (!found || waste < best_waste || (waste == best_waste && short_side < best_short_side)) {
                        found = true;
                        best_tile = tile_index;
                        best_free = free_index;
                        best_waste = waste;
                        best_short_side = short_side;
                    }
                }
            }

            if (found) {
                Tile &tile = atlas.tiles[best_tile];
                const AtlasRect free = tile.free_rects[best_free];
                tile.free_rects[best_free] = tile.free_rects.back();
                tile.free_rects.pop_back();

                const u32 remaining_width = free.width - width;
                const u32 remaining_height = free.height - height;
                auto keep = [&](AtlasRect rect) {
                    if (rect.width > 0 && rect.height > 0) {
                        tile.free_rects.push_back(rect);
                    }
                };


                if (remaining_width > remaining_height) {
                    keep(AtlasRect{.x = free.x + width, .y = free.y,
                                   .width = remaining_width, .height = free.height});
                    keep(AtlasRect{.x = free.x, .y = free.y + height,
                                   .width = width, .height = remaining_height});
                } else {
                    keep(AtlasRect{.x = free.x + width, .y = free.y,
                                   .width = remaining_width, .height = height});
                    keep(AtlasRect{.x = free.x, .y = free.y + height,
                                   .width = free.width, .height = remaining_height});
                }

                return RectLocation{
                    .tile_index = static_cast<u32>(best_tile),
                    .x = free.x,
                    .y = free.y,
                    .raster_width = width,
                    .raster_height = height,
                };
            }

            if (atlas.tiles.empty()) {
                const u32 required_size = std::max(width, height);
                u32 next_size = initial_tile_size_;
                while (next_size < required_size && next_size < max_tile_size_) {
                    next_size = next_size > max_tile_size_ / 2u ? max_tile_size_ : next_size * 2u;
                }
                if (Core::RendererResult added = append_tile(device, format, next_size); !added) {
                    return unexpected(added.error());
                }
                continue;
            }

            if (atlas.tiles.front().size < max_tile_size_) {
                const u32 old_size = atlas.tiles.front().size;
                const u32 new_size = old_size > max_tile_size_ / 2u ? max_tile_size_ : old_size * 2u;
                if (Core::RendererResult grown = grow_tile(device, encoder, format, new_size, out_retired_resources);
                    !grown) {
                    return unexpected(grown.error());
                }
                continue;
            }

            std::optional<GlyphKey> evicted = format_lru(format).evict_one_if([&](const GlyphKey &candidate) {
                if (!pinned_built) {
                    pinned.insert(protected_keys.begin(), protected_keys.end());
                    pinned_built = true;
                }
                return !pinned.contains(candidate);
            });
            if (!evicted) {
                return unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                              "Text atlas is full and every remaining glyph is pinned by this batch."});
            }
            auto it = resident_.find(*evicted);
            if (it == resident_.end()) {
                continue;
            }
            const RectLocation reclaimed = it->second;
            resident_.erase(it);
            release_rect(format, reclaimed);
        }
    }

    /// Releases rect using the supplied arguments and current state.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    /// @param rect `rect` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void TextAtlas::release_rect(Text::RasterFormat format, RectLocation rect) noexcept {
        ZoneScopedN("TextAtlas::release_rect");
        FormatAtlas &atlas = format_atlas(format);
        if (rect.tile_index >= atlas.tiles.size() || rect.raster_width == 0 || rect.raster_height == 0) {
            return;
        }
        vector<AtlasRect> &free_rects = atlas.tiles[rect.tile_index].free_rects;
        free_rects.push_back(AtlasRect{
            .x = rect.x,
            .y = rect.y,
            .width = rect.raster_width,
            .height = rect.raster_height,
        });


        bool merged = true;
        while (merged) {
            merged = false;
            for (usize i = 0; i < free_rects.size() && !merged; ++i) {
                for (usize j = i + 1; j < free_rects.size(); ++j) {
                    AtlasRect combined{};
                    const AtlasRect &a = free_rects[i];
                    const AtlasRect &b = free_rects[j];
                    if (a.y == b.y && a.height == b.height &&
                        (a.x + a.width == b.x || b.x + b.width == a.x)) {
                        combined = AtlasRect{
                            .x = std::min(a.x, b.x),
                            .y = a.y,
                            .width = a.width + b.width,
                            .height = a.height,
                        };
                    } else if (a.x == b.x && a.width == b.width &&
                               (a.y + a.height == b.y || b.y + b.height == a.y)) {
                        combined = AtlasRect{
                            .x = a.x,
                            .y = std::min(a.y, b.y),
                            .width = a.width,
                            .height = a.height + b.height,
                        };
                    } else {
                        continue;
                    }
                    free_rects[i] = combined;
                    free_rects[j] = free_rects.back();
                    free_rects.pop_back();
                    merged = true;
                    break;
                }
            }
        }
    }

    /// Finds or creates the resident required by the operation.
    ///
    /// @param device Device used or affected by the operation.
    /// @param encoder `encoder` value used by the operation.
    /// @param requests `requests` value used by the operation.
    /// @param out_slots `out_slots` value used by the operation.
    /// @param out_transient_buffers Buffer used or affected by the operation.
    /// @param out_retired_resources `out_retired_resources` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult TextAtlas::ensure_resident(RHI::RhiDevice &device, RHI::CommandEncoder &encoder,
                                                     span<const GlyphRequest> requests, vector<GlyphSlot> &out_slots,
                                                     vector<RHI::BufferHandle> &out_transient_buffers,
                                                     TextAtlasRetiredResources &out_retired_resources) {
        ZoneScopedN("TextAtlas::ensure_resident");
        // Every slot is written before a successful return (hits below, misses by the final pass), so there is no zero-fill of a frame's
        // worth of slots; an error return leaves the contents unspecified.
        out_slots.resize(requests.size());
        vector<PendingUpload> misses;


        struct Resolved {
            GlyphKey key{};
            bool hit = false;
            RectLocation resident_rect{};
            RasterPlan raster_plan{};
        };

        // A frame asks for the same glyph over and over (a few hundred requests, a few dozen distinct glyphs), so each distinct request is
        // resolved once and its repeats copy the answer. `representative[i]` is the first request with request i's signature.
        thread_local vector<Resolved> resolved;
        thread_local vector<u32> representative;
        thread_local vector<u32> signature_table;
        // The distinct requests in first-seen order, and the index each one was last seen at (for the LRU touch order below).
        thread_local vector<u32> distinct;
        thread_local vector<u32> last_seen;
        thread_local usize distinct_hint = 0;
        resolved.resize(requests.size());
        representative.resize(requests.size());
        last_seen.resize(requests.size());
        distinct.clear();
        // The table is sized by how many distinct glyphs a frame has (remembered from the last one), not by how many requests it makes:
        // a page of text is tens of thousands of requests for a few dozen glyphs, and a table of twice the requests is a half-megabyte
        // clear and cache-cold probe every frame. It doubles if a frame turns out to have more.
        usize table_size = 256;
        while (table_size < distinct_hint * 2) {
            table_size <<= 1;
        }
        signature_table.assign(table_size, 0u); // slot holds representative index + 1; 0 is empty
        const auto same_signature = [](const GlyphRequest &a, const GlyphRequest &b) noexcept {
            return a.font_id == b.font_id && a.glyph_id == b.glyph_id && a.format == b.format && a.units_per_em == b.units_per_em &&
                   std::bit_cast<u32>(a.pixel_size) == std::bit_cast<u32>(b.pixel_size);
        };
        const auto signature_hash = [](const GlyphRequest &r) noexcept {
            u64 h = r.font_id * 0x9e3779b97f4a7c15ULL;
            h ^= (static_cast<u64>(r.glyph_id) << 32 | std::bit_cast<u32>(r.pixel_size)) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            h ^= (static_cast<u64>(r.units_per_em) << 8 | static_cast<u64>(r.format)) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            return static_cast<usize>(h ^ (h >> 29));
        };

        bool any_miss = false;
        for (usize i = 0; i < requests.size(); ++i) {
            const GlyphRequest &request = requests[i];
            // Checked here, in the same pass, so a batch with any invalid request still fails whole.
            if (!std::isfinite(request.pixel_size) || !(request.pixel_size > 0.0f) || request.units_per_em == 0) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Text atlas request has an invalid pixel size or units-per-em.");
            }
            if (request.format == Text::RasterFormat::Color) {
                if (request.font == nullptr) {
                    return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "Text atlas color glyph cache miss with no font to rasterize.");
                }
            } else if (request.outline == nullptr) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Text atlas cache miss with no outline to rasterize.");
            }

            usize slot = signature_hash(request) & (table_size - 1);
            bool repeated = false;
            while (signature_table[slot] != 0u) {
                const u32 candidate = signature_table[slot] - 1u;
                if (same_signature(requests[candidate], request)) {
                    representative[i] = candidate;
                    last_seen[candidate] = static_cast<u32>(i);
                    repeated = true;
                    break;
                }
                slot = (slot + 1) & (table_size - 1);
            }
            if (repeated) {
                continue;
            }
            signature_table[slot] = static_cast<u32>(i) + 1u;
            representative[i] = static_cast<u32>(i);
            last_seen[i] = static_cast<u32>(i);
            distinct.push_back(static_cast<u32>(i));
            if (distinct.size() * 2 > table_size) {
                table_size <<= 1;
                signature_table.assign(table_size, 0u);
                for (const u32 rep : distinct) {
                    usize at = signature_hash(requests[rep]) & (table_size - 1);
                    while (signature_table[at] != 0u) {
                        at = (at + 1) & (table_size - 1);
                    }
                    signature_table[at] = rep + 1u;
                }
            }

            const double rounded_ppem = std::round(static_cast<double>(std::max(request.pixel_size, 1.0f)));
            const u32 requested_ppem = rounded_ppem >= static_cast<double>(std::numeric_limits<u32>::max())
                                           ? std::numeric_limits<u32>::max()
                                           : std::max(1u, static_cast<u32>(rounded_ppem));
            GlyphKey key{
                .font_id = request.font_id,
                .glyph_id = request.glyph_id,
                .reference_ppem = requested_ppem,
                .format = request.format,
            };

            auto it = resident_.find(key);
            RasterPlan raster_plan{};
            bool have_raster_plan = false;
            if (it == resident_.end()) {
                raster_plan = raster_plan_for(request, config_.padding_px, max_tile_size_);
                have_raster_plan = true;
                if (raster_plan.reference_ppem != key.reference_ppem) {
                    key.reference_ppem = raster_plan.reference_ppem;
                    it = resident_.find(key);
                }
            }

            if (it != resident_.end()) {
                resolved[i] = Resolved{.key = key, .hit = true, .resident_rect = it->second};
                continue;
            }
            if (!have_raster_plan) {
                raster_plan = raster_plan_for(request, config_.padding_px, max_tile_size_);
            }
            resolved[i] = Resolved{.key = key, .hit = false, .raster_plan = raster_plan};
            any_miss = true;
        }
        distinct_hint = distinct.size();

        // The distinct keys of the batch, and the raster area the missing ones need: only a frame with misses has any use for them (they
        // bound what one batch may ask for and name the glyphs eviction must leave alone), so a frame of pure hits never builds them.
        // Walks the distinct requests (first-seen order, which is the order of first occurrence), not every request.
        array<vector<GlyphKey>, 3> unique_batch_keys;
        array<std::unordered_set<GlyphKey, GlyphKeyHash>, 3> unique_batch_key_set;
        array<u64, 3> unique_miss_area{};
        if (any_miss) {
            for (const u32 rep : distinct) {
                const Resolved &r = resolved[rep];
                const usize index = format_index(requests[rep].format);
                vector<GlyphKey> &keys = unique_batch_keys[index];
                if (!unique_batch_key_set[index].insert(r.key).second) {
                    continue;
                }
                keys.push_back(r.key);
                if (!r.hit) {
                    unique_miss_area[index] += static_cast<u64>(r.raster_plan.width) * r.raster_plan.height;
                }
            }
            for (usize i = 0; i < unique_miss_area.size(); ++i) {
                const u64 capacity = static_cast<u64>(max_tile_size_) * max_tile_size_;
                if (unique_miss_area[i] > capacity) {
                    return Core::graphics_backend_error(
                        Core::GraphicsBackendErrorCode::OperationFailed,
                        "One text batch has more glyph raster area than its atlas format can retain.");
                }
            }
        }

        auto rollback_misses = [&]() noexcept {
            for (const PendingUpload &miss : misses) {
                if (!miss.allocated) {
                    continue;
                }
                resident_.erase(miss.key);
                const Text::RasterFormat format = requests[miss.request_index].format;
                format_lru(format).erase(miss.key);
                release_rect(format, miss.rect);
            }
        };


        // Hits: touch the LRU and fill the slots. Touching in order of each distinct request's last occurrence leaves the LRU exactly as
        // touching at every occurrence would, with one touch per distinct request instead of one per request.
        // Touch order is the order of last occurrence, oldest first; `last_seen` was recorded while resolving, so this sorts the handful of
        // distinct requests instead of scanning every request backwards.
        thread_local vector<u32> touch_order;
        touch_order.clear();
        for (const u32 rep : distinct) {
            if (resolved[rep].hit) {
                touch_order.push_back(rep);
            }
        }
        std::ranges::sort(touch_order, [&](u32 a, u32 b) { return last_seen[a] < last_seen[b]; });
        for (const u32 rep : touch_order) {
            format_lru(requests[rep].format).touch(resolved[rep].key);
        }

        // Each distinct request's slot is built once; its repeats copy it. A distinct request is always seen before its repeats.
        for (usize i = 0; i < requests.size(); ++i) {
            const u32 rep = representative[i];
            const Resolved &r = resolved[rep];
            if (!r.hit) {
                continue;
            }
            out_slots[i] = rep == i ? slot_from_rect(requests[i].format, r.resident_rect) : out_slots[rep];
        }
        // The misses, one per distinct key, in the order their first requests appear.
        std::unordered_set<GlyphKey, GlyphKeyHash> pending_keys;
        for (const u32 rep : distinct) {
            const Resolved &r = resolved[rep];
            if (r.hit) {
                continue;
            }
            if (pending_keys.insert(r.key).second) {
                misses.push_back(PendingUpload{
                    .request_index = rep,
                    .key = r.key,
                    .rect = RectLocation{
                        .raster_width = r.raster_plan.width,
                        .raster_height = r.raster_plan.height,
                        .reference_ppem = static_cast<f32>(r.raster_plan.reference_ppem),
                    },
                });
            }
        }

        if (misses.empty()) {
            return {};
        }


        std::ranges::sort(misses, [](const PendingUpload &a, const PendingUpload &b) {
            if (a.rect.raster_height != b.rect.raster_height) {
                return a.rect.raster_height > b.rect.raster_height;
            }
            if (a.rect.raster_width != b.rect.raster_width) {
                return a.rect.raster_width > b.rect.raster_width;
            }
            return static_cast<u64>(a.rect.raster_width) * a.rect.raster_height >
                   static_cast<u64>(b.rect.raster_width) * b.rect.raster_height;
        });

        for (PendingUpload &miss : misses) {
            const Text::RasterFormat format = requests[miss.request_index].format;
            const span<const GlyphKey> protected_keys{unique_batch_keys[format_index(format)]};
            auto allocated = allocate_rect(device, encoder, format, miss.rect.raster_width, miss.rect.raster_height,
                                           protected_keys, out_retired_resources);
            if (!allocated) {
                rollback_misses();
                return unexpected(allocated.error());
            }
            allocated->reference_ppem = miss.rect.reference_ppem;
            miss.rect = *allocated;
            miss.allocated = true;
            resident_[miss.key] = miss.rect;
            format_lru(format).touch(miss.key);
        }

        if (Core::RendererResult uploaded =
                upload_misses(device, encoder, requests, misses, out_slots, out_transient_buffers);
            !uploaded) {
            rollback_misses();
            return uploaded;
        }


        // Hits already have their slots; look each missing distinct request up once and let its repeats copy the result.
        for (const u32 rep : distinct) {
            const Resolved &r = resolved[rep];
            if (r.hit) {
                continue;
            }
            const auto resident = resident_.find(r.key);
            if (resident == resident_.end()) {
                rollback_misses();
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Text atlas lost a glyph immediately after uploading it.");
            }
            out_slots[rep] = slot_from_rect(requests[rep].format, resident->second);
        }
        for (usize i = 0; i < requests.size(); ++i) {
            const u32 rep = representative[i];
            if (rep != i && !resolved[rep].hit) {
                out_slots[i] = out_slots[rep];
            }
        }
        return {};
    }

    /// Uploads misses using the supplied arguments and current state.
    ///
    /// @param device Device used or affected by the operation.
    /// @param encoder `encoder` value used by the operation.
    /// @param requests `requests` value used by the operation.
    /// @param misses `misses` value used by the operation.
    /// @param out_slots `out_slots` value used by the operation.
    /// @param out_transient_buffers Buffer used or affected by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult TextAtlas::upload_misses(RHI::RhiDevice &device, RHI::CommandEncoder &encoder,
                                                  span<const GlyphRequest> requests, const vector<PendingUpload> &misses,
                                                  vector<GlyphSlot> &out_slots, vector<RHI::BufferHandle> &out_transient_buffers) {
        ZoneScopedN("TextAtlas::upload_misses");


        vector<Text::TextExpected<Text::RasterizedGlyph>> rasterized(misses.size());
        Async::par_iter(std::views::iota(usize{0}, misses.size())).for_each([&](usize i) {
            const GlyphRequest &request = requests[misses[i].request_index];
            const RectLocation &rect = misses[i].rect;
            if (request.format == Text::RasterFormat::Color) {
                const Text::ColorRasterParams params{
                    .width = rect.raster_width,
                    .height = rect.raster_height,
                    .pixel_size = rect.reference_ppem,
                    .padding_px = color_padding_px,
                };
                rasterized[i] = Text::rasterize_color_glyph(*request.font, request.glyph_id, params);
                return;
            }
            const f32 scale = rect.reference_ppem / static_cast<f32>(request.units_per_em);
            const Text::RasterParams params{
                .width = rect.raster_width,
                .height = rect.raster_height,
                .scale = scale,
                .pixel_range = config_.pixel_range,
                .padding_px = config_.padding_px,
                .translation = std::nullopt,
            };
            rasterized[i] = Text::rasterize_glyph(*request.outline, request.format, params);
        });

        for (usize i = 0; i < misses.size(); ++i) {
            if (!rasterized[i]) {
                return Core::graphics_backend_error(
                    Core::GraphicsBackendErrorCode::OperationFailed,
                    "Text atlas glyph rasterization failed: " + rasterized[i].error().message.cpp_string());
            }


            RectLocation rect = misses[i].rect;
            rect.bearing_x = rasterized[i]->bearing_x;
            rect.bearing_top = rasterized[i]->bearing_top;
            resident_[misses[i].key] = rect;
            out_slots[misses[i].request_index] = slot_from_rect(requests[misses[i].request_index].format, rect);
        }


        const bool padded_rows = backend_requires_padded_texture_rows(device.backend_type());
        usize total_bytes = 0;
        vector<usize> byte_offsets(misses.size());
        vector<usize> row_pitches(misses.size());
        for (usize i = 0; i < misses.size(); ++i) {
            const Text::RasterFormat format = requests[misses[i].request_index].format;
            const usize texel_bytes = bytes_per_texel(texture_format(format));
            const usize row_bytes = static_cast<usize>(misses[i].rect.raster_width) * texel_bytes;


            total_bytes = (total_bytes + 511u) & ~usize{511u};
            byte_offsets[i] = total_bytes;
            // Only D3D12 and WebGPU need each row to start on 256 bytes; elsewhere the rows are tight (most glyphs are narrower than that, so the staging
            // buffer, and the copy into it, shrink by several times).
            row_pitches[i] = padded_rows ? (row_bytes + 255u) & ~usize{255u} : row_bytes;
            total_bytes += row_pitches[i] * misses[i].rect.raster_height;
        }

        vector<std::byte> staging_bytes(total_bytes);
        for (usize i = 0; i < misses.size(); ++i) {
            const Text::RasterFormat format = requests[misses[i].request_index].format;
            const Text::RasterizedGlyph &glyph = *rasterized[i];
            const usize texel_bytes = bytes_per_texel(texture_format(format));
            const usize row_bytes = static_cast<usize>(misses[i].rect.raster_width) * texel_bytes;
            vector<std::byte> packed_pixels;
            span<const std::byte> source;
            if (format == Text::RasterFormat::MSDF) {
                packed_pixels.resize(row_bytes * misses[i].rect.raster_height);
                expand_rgb_to_rgba(glyph.pixels, packed_pixels, 0);
                source = packed_pixels;
            } else {
                source = span<const std::byte>{reinterpret_cast<const std::byte *>(glyph.pixels.data()),
                                               glyph.pixels.size()};
            }
            for (u32 row = 0; row < misses[i].rect.raster_height; ++row) {
                std::memcpy(staging_bytes.data() + byte_offsets[i] + static_cast<usize>(row) * row_pitches[i],
                            source.data() + static_cast<usize>(row) * row_bytes,
                            row_bytes);
            }
        }

        auto staging = device.create_buffer(RHI::BufferDesc{
            .size = static_cast<u64>(total_bytes),
            .usage = RHI::BufferUsage::TransferSrc,
            .memory = RHI::MemoryLocation::HostUpload,
            .label = "text atlas staging",
        });
        if (!staging) {
            return unexpected(graphics_error_from_rhi(staging.error(), "create text atlas staging buffer"));
        }
        if (auto written = device.write_buffer(*staging, 0, span<const std::byte>{staging_bytes}); !written) {
            device.destroy_buffer(*staging);
            return unexpected(graphics_error_from_rhi(written.error(), "write text atlas staging buffer"));
        }


        vector<std::pair<Text::RasterFormat, u32>> touched_tiles;
        auto mark_touched = [&](Text::RasterFormat format, u32 tile_index) {
            for (const auto &[existing_format, existing_index] : touched_tiles) {
                if (existing_format == format && existing_index == tile_index) {
                    return;
                }
            }
            touched_tiles.emplace_back(format, tile_index);
        };
        for (const PendingUpload &miss : misses) {
            mark_touched(requests[miss.request_index].format, miss.rect.tile_index);
        }

        for (const auto &[format, tile_index] : touched_tiles) {
            Tile &tile = format_atlas(format).tiles[tile_index];
            const RHI::TextureBarrier to_transfer{
                .texture = tile.texture,
                .src_stage = tile.current_layout == RHI::TextureLayout::Undefined ? RHI::PipelineStage::None : RHI::PipelineStage::FragmentShader,
                .src_access = tile.current_layout == RHI::TextureLayout::Undefined ? RHI::AccessFlags::None : RHI::AccessFlags::ShaderRead,
                .dst_stage = RHI::PipelineStage::Transfer,
                .dst_access = RHI::AccessFlags::TransferWrite,
                .old_layout = tile.current_layout,
                .new_layout = RHI::TextureLayout::TransferDst,
            };
            encoder.barrier({}, {}, span<const RHI::TextureBarrier>{&to_transfer, 1});
            tile.current_layout = RHI::TextureLayout::TransferDst;
        }

        for (usize i = 0; i < misses.size(); ++i) {
            const Text::RasterFormat format = requests[misses[i].request_index].format;
            const Tile &tile = format_atlas(format).tiles[misses[i].rect.tile_index];
            const RHI::BufferTextureCopy copy{
                .buffer_offset = byte_offsets[i],
                .buffer_row_length = static_cast<u32>(row_pitches[i] / bytes_per_texel(texture_format(format))),
                .buffer_image_height = misses[i].rect.raster_height,
                .mip_level = 0,
                .base_array_layer = 0,
                .array_layer_count = 1,
                .texture_offset = RHI::Offset3D{
                    static_cast<i32>(misses[i].rect.x),
                    static_cast<i32>(misses[i].rect.y),
                    0,
                },
                .texture_extent = RHI::Extent3D{
                    .width = misses[i].rect.raster_width,
                    .height = misses[i].rect.raster_height,
                    .depth_or_layers = 1,
                },
            };
            encoder.copy_buffer_to_texture(*staging, tile.texture, copy);
        }

        for (const auto &[format, tile_index] : touched_tiles) {
            Tile &tile = format_atlas(format).tiles[tile_index];
            const RHI::TextureBarrier to_sampled{
                .texture = tile.texture,
                .src_stage = RHI::PipelineStage::Transfer,
                .src_access = RHI::AccessFlags::TransferWrite,
                .dst_stage = RHI::PipelineStage::FragmentShader,
                .dst_access = RHI::AccessFlags::ShaderRead,
                .old_layout = RHI::TextureLayout::TransferDst,
                .new_layout = RHI::TextureLayout::ShaderReadOnly,
            };
            encoder.barrier({}, {}, span<const RHI::TextureBarrier>{&to_sampled, 1});
            tile.current_layout = RHI::TextureLayout::ShaderReadOnly;
        }


        out_transient_buffers.push_back(*staging);
        return {};
    }

    /// Performs the tile view operation for `Renderer` using the supplied arguments.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    /// @param tile_index Zero-based index of the target element or entry.
    ///
    /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
    /// @note This function does not throw exceptions.
    RHI::TextureViewHandle TextAtlas::tile_view(Text::RasterFormat format, u32 tile_index) const noexcept {
        ZoneScopedN("TextAtlas::tile_view");
        const FormatAtlas &atlas = format_atlas(format);
        if (tile_index >= atlas.tiles.size()) {
            return {};
        }
        return atlas.tiles[tile_index].view;
    }

    /// Returns the tile count for this `Renderer`.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    ///
    /// @return Returns the requested count or size.
    /// @note This function does not throw exceptions.
    u32 TextAtlas::tile_count(Text::RasterFormat format) const noexcept {
        ZoneScopedN("TextAtlas::tile_count");
        return static_cast<u32>(format_atlas(format).tiles.size());
    }

    /// Destroys or releases the `Renderer` resource represented by the supplied parameters.
    ///
    /// @param device Device used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void TextAtlas::destroy(RHI::RhiDevice &device) noexcept {
        ZoneScopedN("TextAtlas::destroy");
        for (FormatAtlas *atlas : {&sdf_, &msdf_, &color_}) {
            for (Tile &tile : atlas->tiles) {
                if (tile.view) {
                    device.destroy_texture_view(tile.view);
                }
                if (tile.texture) {
                    device.destroy_texture(tile.texture);
                }
            }
            atlas->tiles.clear();
        }
        resident_.clear();
        sdf_lru_ = {};
        msdf_lru_ = {};
        color_lru_ = {};
    }

} // namespace SFT::Renderer
