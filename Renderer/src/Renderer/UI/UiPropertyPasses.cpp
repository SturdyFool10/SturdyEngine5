// Element properties (UI/UiProperties.hpp): the mask each property's elements are drawn into, the handlers that turn a mask into something laid over the frame, and glow, the
// standard property, whose handler is the engine's own bloom (Renderer/Bloom.hpp) run once on all the frame's glowing elements.

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <limits>
#include <map>
#include <mutex>
#include <tuple>

#include <Renderer/Bloom.hpp>
#include <Renderer/UI/UiPropertyHandler.hpp>
#include <Renderer/UI/UiRenderer.hpp>

namespace SFT::UI {

    namespace {

        constexpr RHI::Format kPropertyFormat = RHI::Format::RGBA16Float;

        Core::RendererResult glow_handler(PropertyPassContext &context);

        /// How far a glow spreads: the pyramid's coarsest level is 2^-levels of the size and its kernel reaches a few of its own texels.
        f32 glow_reach(const UiProperty &property) {
            const u32 levels = std::clamp(static_cast<u32>(std::max(property.values[1], 1.0f)), 1u, Properties::kGlowMaxLevels);
            return std::ldexp(1.0f, static_cast<int>(levels) + 2);
        }

        struct HandlerTable {
            struct Entry {
                UiPropertyHandler handler;
                UiPropertyReach reach;
            };
            std::mutex mutex;
            std::map<u32, Entry> handlers;
            HandlerTable() { handlers.emplace(kPropertyGlow, Entry{glow_handler, glow_reach}); }
        };

        /// Glow: the engine's bloom, with no threshold, of everything the glowing elements drew, added as light over the frame. The mask already holds each element at its own weight.
        Core::RendererResult glow_handler(PropertyPassContext &context) {
            const f32 scatter = std::clamp(context.first.values[0], 0.0f, 1.0f);
            const u32 levels = std::clamp(static_cast<u32>(std::max(context.first.values[1], 1.0f)), 1u, Properties::kGlowMaxLevels);
            auto halo = context.output(0, context.mask.format, context.mask.extent);
            if (!halo) {
                return std::unexpected(halo.error());
            }
            Renderer::RenderGraphSettings settings{};
            settings.frame.bloom.intensity = 1.0f;
            settings.frame.bloom.scatter = scatter;
            settings.frame.bloom.threshold = std::max(context.first.values[2], 0.0f);
            settings.frame.bloom.soft_knee = std::clamp(context.first.values[3], 0.0f, 1.0f);
            const Renderer::BloomDescription description{
                .source = context.mask.texture,
                .source_extent = context.mask.extent,
                .level_format = context.mask.format,
                .max_levels = levels,
                .downsample_ratio = 2.0f,
                .minimum_level_axis = 1,
                .output = halo->texture,
                .output_format = context.mask.format,
                .additive_composite = true,
                .halo_only = true,
                .label_prefix = "ui glow",
            };
            auto added = Renderer::add_bloom_passes(context.renderer, context.graph, context.transient_bind_groups, description, settings);
            if (!added) {
                return std::unexpected(added.error());
            }
            context.composite(*halo, UiQuadBlend::Additive);
            return {};
        }

        HandlerTable &table() {
            static HandlerTable instance;
            return instance;
        }

        /// The draws of one property's scopes: which paint orders they cover, and at what weight (the innermost scope's, when they nest).
        struct Ranges {
            struct Range {
                u32 first = 0;
                u32 last = 0;
                f32 weight = 1.0f;
                i32 parent = -1;
            };
            std::vector<Range> list;
            UiProperty first_property;
            /// The boxes of the scopes (surface pixels, before any reach is added): left, top, right, bottom.
            glm::vec4 bounds{std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(), std::numeric_limits<f32>::lowest(), std::numeric_limits<f32>::lowest()};

            /// The weight of the innermost scope that holds a draw with this paint order, if one does.
            [[nodiscard]] std::optional<f32> weight_at(u32 order) const {
                auto it = std::upper_bound(list.begin(), list.end(), order, [](u32 value, const Range &range) { return value < range.first; });
                i32 index = it == list.begin() ? -1 : static_cast<i32>(it - list.begin()) - 1;
                while (index >= 0) {
                    const Range &range = list[static_cast<usize>(index)];
                    if (order > range.first && order < range.last) {
                        return range.weight;
                    }
                    index = range.parent;
                }
                return std::nullopt;
            }
        };

    } // namespace

    void register_ui_property(u32 id, UiPropertyHandler handler, UiPropertyReach reach) {
        HandlerTable &handlers = table();
        const std::scoped_lock lock{handlers.mutex};
        handlers.handlers[id] = HandlerTable::Entry{std::move(handler), std::move(reach)};
    }

    UiPropertyHandler find_ui_property_handler(u32 id) {
        HandlerTable &handlers = table();
        const std::scoped_lock lock{handlers.mutex};
        const auto found = handlers.handlers.find(id);
        return found == handlers.handlers.end() ? UiPropertyHandler{} : found->second.handler;
    }

    f32 ui_property_reach(const UiProperty &property) {
        UiPropertyReach reach;
        {
            HandlerTable &handlers = table();
            const std::scoped_lock lock{handlers.mutex};
            if (const auto found = handlers.handlers.find(property.id); found != handlers.handlers.end()) {
                reach = found->second.reach;
            }
        }
        return reach ? reach(property) : -1.0f;
    }

    Core::RendererResult UiRenderer::build_property_passes(
        RHI::RhiDevice &device, RHI::CommandEncoder &encoder, Renderer::RenderGraph &render_graph, const FrameSnapshot &input,
        Renderer::Renderer *texture_resolver, Core::RenderSurfaceHandle surface, u32 frame_resource_index, FrameResources &frame_resources,
        vector<RHI::BufferHandle> &out_transient_buffers, Renderer::TextAtlasRetiredResources &out_retired_atlas_resources,
        vector<RHI::BindGroupHandle> &out_transient_bind_groups, vector<Renderer::RenderGraphTextureHandle> &out_glow_bloom_outputs,
        FrameSnapshot &out_effective) {
        const Core::Extent2D viewport = input.viewport_extent();
        if (viewport.x == 0 || viewport.y == 0) {
            return {};
        }
        const glm::vec2 viewport_f{viewport};
        // For each setting of each property the frame has (and has a handler for), on each floating layer (`PaintKey::z`) its elements are on: the paint orders of the scopes that have it.
        // Scopes of one property with different values, or on different layers, are served by separate handler calls: what a handler makes is laid over its layer, so a popover or a menu
        // (a higher layer) is drawn over the glow of what is under it and not under it. The scopes come outermost first, so the nesting is a stack.
        using Key = std::tuple<u32, std::array<f32, 6>, i32>;
        std::map<Key, Ranges> by_property;
        std::map<Key, vector<i32>> stacks;
        for (const PropertyScopeDraw &scope : input.property_scopes_) {
            if (scope.properties == nullptr) {
                continue;
            }
            for (const UiProperty &property : scope.properties->list) {
                const Key key{property.id, property.values, scope.paint.z};
                Ranges &ranges = by_property[key];
                vector<i32> &stack = stacks[key];
                while (!stack.empty() && ranges.list[static_cast<usize>(stack.back())].last <= scope.paint.order) {
                    stack.pop_back();
                }
                if (ranges.list.empty()) {
                    ranges.first_property = property;
                }
                ranges.list.push_back(Ranges::Range{.first = scope.paint.order, .last = scope.last_order, .weight = property.weight, .parent = stack.empty() ? -1 : stack.back()});
                stack.push_back(static_cast<i32>(ranges.list.size()) - 1);
                ranges.bounds = glm::vec4{std::min(ranges.bounds.x, scope.position.x), std::min(ranges.bounds.y, scope.position.y),
                                          std::max(ranges.bounds.z, scope.position.x + scope.size.x), std::max(ranges.bounds.w, scope.position.y + scope.size.y)};
            }
        }
        std::erase_if(by_property, [](const auto &entry) { return !static_cast<bool>(find_ui_property_handler(std::get<0>(entry.first))); });
        if (by_property.empty()) {
            return {};
        }

        // The frame as it was, to which the handlers' results are added.
        out_effective.full_viewport_scissor_ = input.full_viewport_scissor_;
        out_effective.quads_ = input.quads_;
        out_effective.strokes_ = input.strokes_;
        out_effective.fills_ = input.fills_;
        out_effective.sectors_ = input.sectors_;
        out_effective.custom_draws_ = input.custom_draws_;
        out_effective.custom_strokes_ = input.custom_strokes_;
        out_effective.glyphs_ = input.glyphs_;
        out_effective.glyph_scissors_ = input.glyph_scissors_;
        out_effective.glyph_paint_ = input.glyph_paint_;
        out_effective.effect_groups_ = input.effect_groups_;
        u32 composites = 0;

        ++frame_resources.effect_frame;
        const auto ensure_target = [&](u64 key, RHI::Format format, Core::Extent2D extent, const char *label) -> Core::RendererExpected<FrameResources::EffectTarget *> {
            FrameResources::EffectTarget &target = frame_resources.effect_targets[key];
            if (!target.texture || target.format != format || target.extent.x != extent.x || target.extent.y != extent.y) {
                destroy_effect_target(device, target);
                auto texture = device.create_texture(RHI::TextureDesc{
                    .dimension = RHI::TextureDimension::Dim2D,
                    .format = format,
                    .extent = RHI::Extent3D{.width = extent.x, .height = extent.y, .depth_or_layers = 1},
                    .mip_levels = 1,
                    .samples = RHI::SampleCount::X1,
                    .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled,
                    .label = label,
                });
                if (!texture) {
                    return unexpected(Renderer::graphics_error_from_rhi(texture.error(), "create a UI property target texture"));
                }
                target.texture = *texture;
                auto view = device.create_texture_view(RHI::TextureViewDesc{.texture = target.texture, .view_type = RHI::TextureViewType::View2D, .format = format, .label = label});
                if (!view) {
                    destroy_effect_target(device, target);
                    return unexpected(Renderer::graphics_error_from_rhi(view.error(), "create a UI property target texture view"));
                }
                target.view = *view;
                target.format = format;
                target.extent = extent;
                target.mip_levels = 1;
                target.revision = next_effect_revision_++;
            }
            target.last_used_frame = frame_resources.effect_frame;
            return &target;
        };
        const auto import_target = [&](const FrameResources::EffectTarget &target, const char *label) {
            return render_graph.import_texture(Renderer::RenderGraphImportedTextureDesc{
                .texture = target.texture,
                .default_view = target.view,
                .format = target.format,
                .extent = RHI::Extent3D{.width = target.extent.x, .height = target.extent.y, .depth_or_layers = 1},
                .mip_levels = 1,
                .samples = RHI::SampleCount::X1,
                .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled,
                .initial_layout = RHI::TextureLayout::Undefined,
                .initial_stage = RHI::PipelineStage::None,
                .initial_access = RHI::AccessFlags::None,
                .label = label,
            });
        };
        const auto as_property_target = [&](const FrameResources::EffectTarget &target, const char *label) {
            return PropertyTarget{.texture = import_target(target, label), .view = target.view, .revision = target.revision, .extent = target.extent, .format = target.format};
        };
        const auto scale_rgb = [](glm::vec4 &color, f32 weight) {
            color.r *= weight;
            color.g *= weight;
            color.b *= weight;
        };
        const auto scale_color = [](Color &color, f32 weight) {
            color.r *= weight;
            color.g *= weight;
            color.b *= weight;
        };

        usize index = 0;
        for (const auto &[key, ranges] : by_property) {
            const u32 id = std::get<0>(key);
            const i32 layer = std::get<2>(key);
            const UiPropertyHandler handler = find_ui_property_handler(id);

            // 1. The part of the interface this setting's elements and their reach cover (the whole of it when the property says so).
            const f32 reach = ui_property_reach(ranges.first_property) * input.property_scopes_.front().pixel_scale;
            glm::vec2 region_lo{0.0f};
            glm::vec2 region_hi = viewport_f;
            if (reach >= 0.0f) {
                region_lo = glm::clamp(glm::vec2{ranges.bounds.x, ranges.bounds.y} - glm::vec2{reach}, glm::vec2{0.0f}, viewport_f);
                region_hi = glm::clamp(glm::vec2{ranges.bounds.z, ranges.bounds.w} + glm::vec2{reach}, glm::vec2{0.0f}, viewport_f);
            }
            // Rounded outward to a grid, so the images keep their size while the elements move a little (a name scrolling, a gradient running) instead of being made again.
            constexpr i32 kGrid = 64;
            const auto down = [](f32 v) { return static_cast<i32>(std::floor(v / kGrid)) * kGrid; };
            const auto up = [](f32 v) { return static_cast<i32>(std::ceil(v / kGrid)) * kGrid; };
            const i32 region_x0 = std::max(down(region_lo.x), 0);
            const i32 region_y0 = std::max(down(region_lo.y), 0);
            const i32 region_x1 = std::min(up(region_hi.x), static_cast<i32>(viewport.x));
            const i32 region_y1 = std::min(up(region_hi.y), static_cast<i32>(viewport.y));
            if (region_x1 <= region_x0 || region_y1 <= region_y0) {
                continue;
            }
            const Core::Extent2D region{static_cast<u32>(region_x1 - region_x0), static_cast<u32>(region_y1 - region_y0)};
            const glm::vec2 region_f{region};
            const glm::vec2 region_origin{static_cast<f32>(region_x0), static_cast<f32>(region_y0)};

            // 2. The mask: the draws inside this setting's scopes, exactly as drawn (their own clips and all), each at its scope's weight, moved into the region's own coordinates.
            FrameSnapshot mask;
            mask.full_viewport_scissor_ = RHI::Rect2D{.x = 0, .y = 0, .width = region.x, .height = region.y};
            const auto shift_scissor = [&](RHI::Rect2D rect) {
                const i32 x0 = std::max<i32>(rect.x - region_x0, 0);
                const i32 y0 = std::max<i32>(rect.y - region_y0, 0);
                const i32 x1 = std::min<i32>(rect.x - region_x0 + static_cast<i32>(rect.width), static_cast<i32>(region.x));
                const i32 y1 = std::min<i32>(rect.y - region_y0 + static_cast<i32>(rect.height), static_cast<i32>(region.y));
                return RHI::Rect2D{.x = x0, .y = y0, .width = static_cast<u32>(std::max(x1 - x0, 0)), .height = static_cast<u32>(std::max(y1 - y0, 0))};
            };
            for (QuadDraw draw : out_effective.quads_) {
                if (const auto weight = ranges.weight_at(draw.paint.order)) {
                    scale_rgb(draw.instance.fill_color, *weight);
                    scale_rgb(draw.instance.border_color, *weight);
                    draw.instance.position -= region_origin;
                    draw.scissor = shift_scissor(draw.scissor);
                    mask.quads_.push_back(draw);
                }
            }
            for (StrokeDraw draw : out_effective.strokes_) {
                if (const auto weight = ranges.weight_at(draw.paint.order)) {
                    for (StrokePath &path : draw.paths) {
                        scale_color(path.style.color, *weight);
                        for (StrokeGradientStop &stop : path.style.gradient.stops) {
                            scale_rgb(stop.color, *weight);
                        }
                        for (glm::vec2 &point : path.points) point -= region_origin;
                    }
                    draw.scissor = shift_scissor(draw.scissor);
                    mask.strokes_.push_back(std::move(draw));
                }
            }
            for (FillQuadDraw draw : out_effective.fills_) {
                if (const auto weight = ranges.weight_at(draw.paint.order)) {
                    for (FillQuad &quad : draw.quads) {
                        scale_color(quad.color, *weight);
                        quad.position -= region_origin;
                    }
                    draw.scissor = shift_scissor(draw.scissor);
                    mask.fills_.push_back(std::move(draw));
                }
            }
            for (SectorDraw draw : out_effective.sectors_) {
                if (const auto weight = ranges.weight_at(draw.paint.order)) {
                    for (Sector &sector : draw.sectors) {
                        scale_color(sector.style.color, *weight);
                        sector.center -= region_origin;
                    }
                    draw.scissor = shift_scissor(draw.scissor);
                    mask.sectors_.push_back(std::move(draw));
                }
            }
            // A custom shader draws as it is: it is the application's own, and has no color of the engine's to scale.
            for (CustomDraw draw : out_effective.custom_draws_) {
                if (ranges.weight_at(draw.paint.order)) {
                    draw.position -= region_origin;
                    draw.scissor = shift_scissor(draw.scissor);
                    mask.custom_draws_.push_back(draw);
                }
            }
            for (CustomStrokeDraw draw : out_effective.custom_strokes_) {
                if (ranges.weight_at(draw.paint.order)) {
                    for (glm::vec2 &point : draw.points) point -= region_origin;
                    draw.scissor = shift_scissor(draw.scissor);
                    mask.custom_strokes_.push_back(std::move(draw));
                }
            }
            for (usize i = 0; i < out_effective.glyphs_.size(); ++i) {
                if (const auto weight = ranges.weight_at(out_effective.glyph_paint_[i].order)) {
                    Renderer::GlyphPlacement glyph = out_effective.glyphs_[i];
                    scale_rgb(glyph.color, *weight);
                    glyph.position -= region_origin;
                    mask.glyphs_.push_back(glyph);
                    mask.glyph_scissors_.push_back(shift_scissor(out_effective.glyph_scissors_[i]));
                    mask.glyph_paint_.push_back(out_effective.glyph_paint_[i]);
                }
            }
            const bool empty = mask.quads_.empty() && mask.strokes_.empty() && mask.fills_.empty() && mask.sectors_.empty() && mask.custom_draws_.empty() &&
                               mask.custom_strokes_.empty() && mask.glyphs_.empty();
            if (empty) {
                continue;
            }

            // 3. A child renderer draws it into an image of the region's size.
            if (property_children_.size() <= index) {
                property_children_.resize(index + 1);
            }
            if (!property_children_[index]) {
                auto child = UiRenderer::create(device, kPropertyFormat, enable_shader_disk_cache_);
                if (!child) {
                    return unexpected(child.error());
                }
                property_children_[index] = std::make_unique<UiRenderer>(std::move(*child));
            }
            UiRenderer *child = property_children_[index].get();
            if (Core::RendererResult prepared = child->prepare(device, encoder, render_graph, mask, texture_resolver, surface, frame_resource_index, out_transient_buffers,
                                                               out_retired_atlas_resources, out_transient_bind_groups, out_glow_bloom_outputs);
                !prepared) {
                return unexpected(Core::GraphicsBackendError{prepared.error().code, "property " + std::to_string(id) + " mask: " + prepared.error().message});
            }
            auto mask_target = ensure_target(effect_target_key(0xFFF0u + index, 0), kPropertyFormat, region, "ui property mask");
            if (!mask_target) {
                return unexpected(mask_target.error());
            }
            const PropertyTarget mask_image = as_property_target(**mask_target, "ui property mask");
            const UString mask_label{"ui property mask " + std::to_string(id)};
            render_graph.add_render_pass(mask_label)
                .add_color_attachment(Renderer::RenderGraphColorAttachmentDesc{
                    .texture = mask_image.texture,
                    .load_op = RHI::LoadOp::Clear,
                    .store_op = RHI::StoreOp::Store,
                    .clear_color = RHI::ClearColor{0.0f, 0.0f, 0.0f, 0.0f},
                })
                .set_render_area(RHI::Rect2D{.x = 0, .y = 0, .width = region.x, .height = region.y})
                .set_execute([child, region_f, surface, frame_resource_index](Renderer::RenderGraphContext &context) -> Core::RendererResult {
                    RHI::RenderPassEncoder &pass = context.render_pass();
                    pass.set_viewport(RHI::Viewport{.width = region_f.x, .height = region_f.y, .min_depth = 0.0f, .max_depth = 1.0f});
                    return child->draw(pass, region_f, surface, frame_resource_index);
                });

            // 4. The handler: passes over the mask, and what to lay over the frame.
            PropertyPassContext context{
                .renderer = *texture_resolver,
                .graph = render_graph,
                .transient_bind_groups = out_transient_bind_groups,
                .mask = mask_image,
                .origin = region_origin,
                .first = ranges.first_property,
                .output = [&, index](u32 slot, RHI::Format format, Core::Extent2D extent) -> Core::RendererExpected<PropertyTarget> {
                    auto target = ensure_target(effect_target_key(0xFFF0u + index, 1u + slot), format, extent, "ui property output");
                    if (!target) {
                        return unexpected(target.error());
                    }
                    return as_property_target(**target, "ui property output");
                },
                .composite = [&, region_origin, region_f, region, layer](const PropertyTarget &target, UiQuadBlend blend) {
                    // The pass that draws the frame samples this image, so the graph has to know it must be written first, and in what layout it is read.
                    out_glow_bloom_outputs.push_back(target.texture);
                    // After everything its layer drew (and under every higher layer): the last place in paint order, in the order the handlers made them.
                    out_effective.quads_.push_back(QuadDraw{
                        .instance = UiQuadInstance{
                            .position = region_origin,
                            .size = region_f,
                            .fill_color = {1.0f, 1.0f, 1.0f, 1.0f},
                            .uv_min = {0.0f, 0.0f},
                            .uv_max = {1.0f, 1.0f},
                            .kind = static_cast<f32>(blend == UiQuadBlend::Additive || blend == UiQuadBlend::Multiply ? UiQuadKind::ImagePremultipliedOut : UiQuadKind::ImagePremultiplied),
                        },
                        .image_ref = nullptr,
                        .scissor = RHI::Rect2D{.x = region_x0, .y = region_y0, .width = region.x, .height = region.y},
                        .paint = PaintKey{layer, 0xFFFF0000u + composites++},
                        .view_override = target.view,
                        .view_revision = target.revision,
                        .blend = blend,
                    });
                },
            };
            if (Core::RendererResult handled = handler(context); !handled) {
                return unexpected(Core::GraphicsBackendError{handled.error().code, "property " + std::to_string(id) + ": " + handled.error().message});
            }
            ++index;
        }
        return {};
    }

} // namespace SFT::UI
