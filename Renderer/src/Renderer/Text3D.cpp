#include <Renderer/Text3D.hpp>

#pragma region Imports
#include <algorithm>
#include <cmath>
#include <numeric>
#pragma endregion

#include <glm/geometric.hpp>

#include <Renderer/FrameUpload.hpp>
#include <Renderer/ReflectionBinding.hpp>
#include <Renderer/RendererModule.hpp>
#include <Renderer/ShaderTarget.hpp>
#include <Renderer/TextInstance.hpp>

namespace SFT::Renderer {

    namespace {
        namespace slang = Core::Slang;

        // Must match `Glyph3dInstance` in Shaders/text_3d.slang.
        struct Glyph3dGpu {
            glm::vec3 origin;
            f32 distance_pixel_range;
            glm::vec3 right;
            f32 format_kind;
            glm::vec3 up;
            f32 stem_darkening_px;
            glm::vec4 uv_rect;
            glm::vec4 color;
            glm::vec3 shear;
            f32 padding;
        };
        static_assert(sizeof(Glyph3dGpu) == 96);

        // Must match `Text3dConstants` in Shaders/text_3d.slang (push-constant / std430 layout).
        struct Text3dConstants {
            glm::mat4 view_projection{1.0f};
            glm::vec2 viewport_size{0.0f};
            u32 instance_index_base = 0;
            u32 padding = 0;
        };
        static_assert(sizeof(Text3dConstants) == 80);

        [[nodiscard]] Core::GraphicsBackendError text3d_error(UString message) {
            return Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed, std::move(message)};
        }

        [[nodiscard]] const Text::Font *font_for_id(const Text::FontStack &fonts, u64 font_id) noexcept {
            if (font_id == fonts.primary_font_id) {
                return fonts.primary;
            }
            if (font_id == fonts.emoji_font_id && fonts.emoji != nullptr) {
                return fonts.emoji;
            }
            for (const Text::FallbackFont &fallback : fonts.fallbacks) {
                if (fallback.font_id == font_id) {
                    return fallback.font;
                }
            }
            return fonts.primary;
        }

        struct Candidate {
            u32 item = 0;
            u32 glyph = 0;
            u64 memory_key = 0;
            f32 em_px = 0.0f;
            Text::RasterFormat format = Text::RasterFormat::SDF;
            glm::vec3 axis_x{0.0f};
            glm::vec3 axis_y{0.0f};
            glm::vec3 origin{0.0f};
        };
    } // namespace

    // -- Layout ------------------------------------------------------------------------------------------------------------------------

    std::shared_ptr<const Text3dLayout> make_text3d_layout(std::shared_ptr<const Text::ResolvedFontStack> stack, const ustr &text,
                                                           const Text3dLayoutOptions &options) {
        if (stack == nullptr) {
            return nullptr;
        }
        Text::TextLayoutOptions layout_options;
        layout_options.max_width_em = options.max_width_em;
        layout_options.alignment = options.alignment;
        // The stack's own OpenType features and language shape the text, exactly as they do in the UI.
        if (!stack->features().empty()) {
            const UString features{stack->features()};
            if (auto parsed = Text::parse_feature_settings(features.as_ustr())) {
                layout_options.shape.features.custom = std::move(*parsed);
            }
        }
        layout_options.shape.language = UString{stack->language()};

        auto laid_out = Text::layout_text(stack->stack(), text, layout_options);
        if (!laid_out) {
            return nullptr;
        }

        auto result = std::make_shared<Text3dLayout>();
        result->stack = stack;
        result->synthetic_bold = stack->synthetic_bold();
        result->synthetic_italic = stack->synthetic_italic();

        const f32 step = laid_out->line_height_em * (1.0f + std::max(options.line_spacing, -0.9f));
        const f32 line_count = static_cast<f32>(std::max<usize>(laid_out->lines.size(), 1));
        const f32 ascender = laid_out->ascender_em;
        const f32 bottom = -(line_count - 1.0f) * step + laid_out->descender_em;
        const f32 block_width = options.max_width_em.value_or(laid_out->width_em);
        result->size = glm::vec2{laid_out->width_em, ascender - bottom};

        // Anchor: the point of the block that lands on the item's transform origin.
        f32 anchor_x = 0.0f;
        switch (options.alignment) {
        case Text::TextAlignment::Start: anchor_x = 0.0f; break;
        case Text::TextAlignment::Center: anchor_x = block_width * 0.5f; break;
        case Text::TextAlignment::End: anchor_x = block_width; break;
        }
        f32 anchor_y = 0.0f;
        switch (options.anchor) {
        case Text3dAnchor::Baseline: anchor_y = 0.0f; break;
        case Text3dAnchor::Top: anchor_y = ascender; break;
        case Text3dAnchor::Middle: anchor_y = (ascender + bottom) * 0.5f; break;
        case Text3dAnchor::Bottom: anchor_y = bottom; break;
        }

        const u64 stack_tag = stack->serial() << 8;
        const Text::FontStack &fonts = stack->stack();
        for (usize line_index = 0; line_index < laid_out->lines.size(); ++line_index) {
            const Text::LaidOutLine &line = laid_out->lines[line_index];
            const f32 baseline = -static_cast<f32>(line_index) * step;
            for (const Text::ShapedRun &run : line.shaped.runs) {
                const Text::Font *font = font_for_id(fonts, run.font_id);
                const f32 units = static_cast<f32>(std::max(run.units_per_em, 1u));
                f32 pen = line.offset_em + run.pen_origin_em;
                f32 pen_y = 0.0f;
                for (const Text::PositionedGlyph &shaped : run.glyphs) {
                    Text3dGlyph glyph;
                    glyph.font_id = stack_tag | (run.font_id & 0xFFu);
                    glyph.glyph_id = shaped.glyph_id;
                    glyph.units_per_em = run.units_per_em;
                    glyph.origin = glm::vec2{pen + shaped.x_offset / units - anchor_x, baseline + pen_y + shaped.y_offset / units - anchor_y};
                    glyph.is_color = shaped.is_color || run.is_color;
                    glyph.font = font;
                    pen += shaped.x_advance / units;
                    pen_y += shaped.y_advance / units;

                    if (!glyph.is_color && font != nullptr && *font) {
                        const u64 key = (glyph.font_id << 32) ^ glyph.glyph_id;
                        auto cached = result->outlines.find(key);
                        if (cached == result->outlines.end()) {
                            auto outline = Text::glyph_outline(*font, glyph.glyph_id);
                            cached = result->outlines.emplace(key, outline ? std::move(*outline) : Text::GlyphOutline{}).first;
                        }
                        glyph.outline = &cached->second;
                    }
                    result->glyphs.push_back(glyph);
                }
            }
        }
        return result;
    }

    // -- Choosing the field --------------------------------------------------------------------------------------------------------------

    Text::RasterFormat select_text3d_format(f32 em_px, Text::RasterFormat previous, Text::RasterPreference preference) noexcept {
        switch (preference) {
        case Text::RasterPreference::Sdf: return Text::RasterFormat::SDF;
        case Text::RasterPreference::Msdf: return Text::RasterFormat::MSDF;
        case Text::RasterPreference::Auto: break;
        }
        return Text::select_raster_format(em_px, previous == Text::RasterFormat::Color ? Text::RasterFormat::SDF : previous);
    }

    f32 text3d_raster_ppem(f32 em_px) noexcept {
        f32 ppem = 16.0f;
        while (ppem < em_px && ppem < 256.0f) {
            ppem *= 2.0f;
        }
        return ppem;
    }

    f32 projected_em_px(const glm::mat4 &view_projection, const glm::vec2 &viewport_px, const glm::vec3 &world_point, const glm::vec3 &axis_x,
                        const glm::vec3 &axis_y, f32 near_w) noexcept {
        const glm::vec4 c0 = view_projection * glm::vec4{world_point, 1.0f};
        const glm::vec4 c1 = view_projection * glm::vec4{world_point + axis_x, 1.0f};
        const glm::vec4 c2 = view_projection * glm::vec4{world_point + axis_y, 1.0f};
        if (c0.w < near_w || c1.w < near_w || c2.w < near_w) {
            return 0.0f;
        }
        const auto to_px = [&](const glm::vec4 &c) { return glm::vec2{c.x / c.w, c.y / c.w} * 0.5f * viewport_px; };
        const glm::vec2 p0 = to_px(c0);
        const f32 length = std::max(glm::length(to_px(c1) - p0), glm::length(to_px(c2) - p0));
        return std::isfinite(length) ? length : 0.0f;
    }

    // -- Rendering ---------------------------------------------------------------------------------------------------------------------

    struct Text3dRenderer::Pipeline {
        RHI::ShaderModuleHandle vertex_module{};
        RHI::ShaderModuleHandle fragment_module{};
        RHI::BindGroupLayoutHandle bind_group_layout{};
        u32 bind_group_set = 0;
        u32 glyphs_binding = 0;
        u32 atlas_binding = 0;
        u32 sampler_binding = 0;
        u32 depth_binding = 0;
        bool has_depth_binding = false;
        RHI::PipelineLayoutHandle pipeline_layout{};
        RHI::RenderPipelineHandle pipeline{};
        RHI::SamplerHandle sampler{};
    };

    struct Text3dRenderer::FrameState {
        std::shared_ptr<const std::vector<Text3dItem>> items;
        glm::mat4 view_projection{1.0f};
        glm::vec3 camera_right{1.0f, 0.0f, 0.0f};
        glm::vec3 camera_up{0.0f, 1.0f, 0.0f};
        f32 near_plane = 0.01f;
        Text3dSettings settings{};
        RHI::RhiDevice *device = nullptr;
        std::vector<RHI::BindGroupHandle> *transient_bind_groups = nullptr;
        RHI::BufferHandle buffer{};
        struct Batch {
            Text::RasterFormat format = Text::RasterFormat::SDF;
            u32 tile = 0;
            u32 first = 0;
            u32 count = 0;
            RHI::TextureViewHandle view{};
        };
        std::vector<Batch> batches;
        RenderGraphTextureHandle depth{};
    };

    Text3dRenderer::Text3dRenderer() = default;
    Text3dRenderer::~Text3dRenderer() = default;

    Core::RendererExpected<const Text3dRenderer::Pipeline *> Text3dRenderer::pipeline_for(RHI::RhiDevice &device, RHI::Format format,
                                                                                         bool with_depth) {
        const u64 key = (static_cast<u64>(format) << 1) | (with_depth ? 1u : 0u);
        auto pipelines = pipelines_.lock();
        if (const auto found = pipelines->find(key); found != pipelines->end()) {
            return found->second.get();
        }

        const auto shader_target = shader_target_for_device(device);
        if (!shader_target) {
            return std::unexpected(shader_target.error());
        }
        const slang::ShaderCompileOptions options{
            .targets = shader_compile_targets_for_device(device),
            .entry_points = {
                slang::ShaderEntryPointRequest{.name = "vertexMain", .stage = slang::ShaderStage::Vertex},
                slang::ShaderEntryPointRequest{.name = "fragmentMain", .stage = slang::ShaderStage::Fragment},
            },
            .macros = {slang::ShaderMacro{.name = "SFT_TEXT3D_DEPTH", .value = with_depth ? "1" : "0"}},
        };
        slang::ShaderVariantCache shader_cache{slang::ShaderSource::from_file("Shaders/text_3d.slang", "text_3d"), options,
                                               slang::ShaderCompiler{}, true};
        auto shader = shader_cache.get_or_compile_base();
        if (!shader) {
            return std::unexpected(text3d_error("compile text_3d shader failed: " + shader.error().message + "\n" + shader.error().diagnostics));
        }

        auto built = std::make_unique<Pipeline>();
        Pipeline &pipeline = *built;
        const auto destroy = [&device](Pipeline &p) {
            if (p.pipeline) device.destroy_render_pipeline(p.pipeline);
            if (p.pipeline_layout) device.destroy_pipeline_layout(p.pipeline_layout);
            if (p.bind_group_layout) device.destroy_bind_group_layout(p.bind_group_layout);
            if (p.sampler) device.destroy_sampler(p.sampler);
            if (p.fragment_module) device.destroy_shader_module(p.fragment_module);
            if (p.vertex_module) device.destroy_shader_module(p.vertex_module);
            p = Pipeline{};
        };
        const auto fail = [&](Core::GraphicsBackendError error) -> Core::RendererExpected<const Pipeline *> {
            destroy(pipeline);
            return std::unexpected(std::move(error));
        };

        auto vertex_module = create_entry_point_module(device, *shader, *shader_target, "vertexMain", "text 3d vertex module");
        if (!vertex_module) {
            return fail(vertex_module.error());
        }
        pipeline.vertex_module = *vertex_module;
        auto fragment_module = create_entry_point_module(device, *shader, *shader_target, "fragmentMain", "text 3d fragment module");
        if (!fragment_module) {
            return fail(fragment_module.error());
        }
        pipeline.fragment_module = *fragment_module;

        const slang::ShaderReflection &reflection = shader->reflection();
        const RHI::ShaderStage stage_mask = reflected_stage_mask(reflection);
        const std::vector<GeneratedBindGroupLayout> generated = generate_bind_group_layouts(reflection, stage_mask);
        if (generated.size() != 1) {
            return fail(text3d_error("text_3d is expected to declare all of its resources in one bind group."));
        }
        auto layout = device.create_bind_group_layout(RHI::BindGroupLayoutDesc{
            .entries = std::span<const RHI::BindGroupLayoutEntry>{generated.front().entries.data(), generated.front().entries.size()},
            .label = "text 3d bind group layout",
        });
        if (!layout) {
            return fail(graphics_error_from_rhi(layout.error(), "create text 3d bind group layout"));
        }
        pipeline.bind_group_layout = *layout;
        pipeline.bind_group_set = generated.front().set;

        bool found_glyphs = false;
        bool found_atlas = false;
        bool found_sampler = false;
        for (const ReflectedResource &resource : collect_resource_bindings(reflection)) {
            if (resource.set != pipeline.bind_group_set) {
                continue;
            }
            if (resource.name == "glyphs") {
                pipeline.glyphs_binding = resource.binding;
                found_glyphs = true;
            } else if (resource.name == "atlasTexture") {
                pipeline.atlas_binding = resource.binding;
                found_atlas = true;
            } else if (resource.name == "atlasSampler") {
                pipeline.sampler_binding = resource.binding;
                found_sampler = true;
            } else if (resource.name == "sceneDepth") {
                pipeline.depth_binding = resource.binding;
                pipeline.has_depth_binding = true;
            }
        }
        if (!found_glyphs || !found_atlas || !found_sampler || pipeline.has_depth_binding != with_depth) {
            return fail(text3d_error("text_3d shader reflection did not produce the expected bindings."));
        }

        const std::vector<RHI::PushConstantRange> push_ranges =
            generate_push_constant_ranges(reflection, RHI::ShaderStage::Vertex | RHI::ShaderStage::Fragment);
        if (push_ranges.empty()) {
            return fail(text3d_error("text_3d shader reflection did not produce its push-constant range."));
        }
        auto pipeline_layout = device.create_pipeline_layout(RHI::PipelineLayoutDesc{
            .bind_group_layouts = std::span<const RHI::BindGroupLayoutHandle>{&pipeline.bind_group_layout, 1},
            .push_constant_ranges = std::span<const RHI::PushConstantRange>{push_ranges.data(), push_ranges.size()},
            .label = "text 3d pipeline layout",
        });
        if (!pipeline_layout) {
            return fail(graphics_error_from_rhi(pipeline_layout.error(), "create text 3d pipeline layout"));
        }
        pipeline.pipeline_layout = *pipeline_layout;

        auto sampler = device.create_sampler(RHI::SamplerDesc{
            .min_filter = RHI::Filter::Linear,
            .mag_filter = RHI::Filter::Linear,
            .mipmap_mode = RHI::MipmapMode::Nearest,
            .address_u = RHI::AddressMode::ClampToEdge,
            .address_v = RHI::AddressMode::ClampToEdge,
            .address_w = RHI::AddressMode::ClampToEdge,
            .max_lod = 0.0f,
            .label = "text 3d atlas sampler",
        });
        if (!sampler) {
            return fail(graphics_error_from_rhi(sampler.error(), "create text 3d atlas sampler"));
        }
        pipeline.sampler = *sampler;

        const RHI::ColorTargetState color_target{
            .format = format,
            .blend_enable = true,
            .color = RHI::BlendComponent{.src_factor = RHI::BlendFactor::SrcAlpha, .dst_factor = RHI::BlendFactor::OneMinusSrcAlpha,
                                         .op = RHI::BlendOp::Add},
            .alpha = RHI::BlendComponent{.src_factor = RHI::BlendFactor::One, .dst_factor = RHI::BlendFactor::OneMinusSrcAlpha,
                                         .op = RHI::BlendOp::Add},
            .write_mask = RHI::ColorWriteMask::All,
        };
        auto rhi_pipeline = device.create_render_pipeline(RHI::RenderPipelineDesc{
            .layout = pipeline.pipeline_layout,
            .vertex = RHI::ShaderEntry{.module = pipeline.vertex_module, .entry_point = "vertexMain", .stage = RHI::ShaderStage::Vertex},
            .fragment = RHI::ShaderEntry{.module = pipeline.fragment_module, .entry_point = "fragmentMain",
                                         .stage = RHI::ShaderStage::Fragment},
            .vertex_buffers = {},
            .topology = RHI::PrimitiveTopology::TriangleList,
            // Text is seen from either side (a sign read from behind is mirrored, as with any sign).
            .rasterization = RHI::RasterizationState{.cull_mode = RHI::CullMode::None},
            .depth_stencil = RHI::DepthStencilState{},
            .color_targets = std::span<const RHI::ColorTargetState>{&color_target, 1},
            .label = "text 3d pipeline",
        });
        if (!rhi_pipeline) {
            return fail(graphics_error_from_rhi(rhi_pipeline.error(), "create text 3d pipeline"));
        }
        pipeline.pipeline = *rhi_pipeline;

        device_ = &device;
        const Pipeline *result = built.get();
        pipelines->emplace(key, std::move(built));
        return result;
    }

    void Text3dRenderer::release() noexcept {
        {
            auto atlas = atlas_.lock();
            if (*atlas != nullptr && device_ != nullptr) {
                (*atlas)->destroy(*device_);
            }
            atlas->reset();
        }
        {
            auto pipelines = pipelines_.lock();
            if (device_ != nullptr) {
                for (auto &entry : *pipelines) {
                    Pipeline &p = *entry.second;
                    if (p.pipeline) device_->destroy_render_pipeline(p.pipeline);
                    if (p.pipeline_layout) device_->destroy_pipeline_layout(p.pipeline_layout);
                    if (p.bind_group_layout) device_->destroy_bind_group_layout(p.bind_group_layout);
                    if (p.sampler) device_->destroy_sampler(p.sampler);
                    if (p.fragment_module) device_->destroy_shader_module(p.fragment_module);
                    if (p.vertex_module) device_->destroy_shader_module(p.vertex_module);
                }
            }
            pipelines->clear();
        }
        format_memory_.lock()->clear();
        device_ = nullptr;
    }

    OverlayPass Text3dRenderer::make_overlay(std::shared_ptr<const std::vector<Text3dItem>> items, const glm::mat4 &view_projection,
                                             const glm::vec3 &camera_right, const glm::vec3 &camera_up, f32 near_plane,
                                             const Text3dSettings &settings) {
        auto state = std::make_shared<FrameState>();
        state->items = std::move(items);
        state->view_projection = view_projection;
        state->camera_right = camera_right;
        state->camera_up = camera_up;
        state->near_plane = near_plane;
        state->settings = settings;

        OverlayPass overlay;
        overlay.name = "text 3d";
        overlay.prepare = [this, state](OverlayPrepareContext &context) -> Core::RendererResult {
            if (state->items == nullptr || state->items->empty()) {
                return {};
            }
            {
                // A different device invalidated everything built for the old one; forget the handles rather than destroy them through it.
                auto pipelines = pipelines_.lock();
                auto atlas = atlas_.lock();
                if (device_ != nullptr && device_ != &context.device) {
                    pipelines->clear();
                    atlas->reset();
                }
                device_ = &context.device;
            }
            state->device = &context.device;
            state->transient_bind_groups = &context.transient_bind_groups;

            const f32 near_w = std::max(state->near_plane, 1.0e-4f);
            const glm::vec2 viewport = context.viewport;

            // 1. Which glyphs are on screen, how big, and so in which field.
            std::vector<Candidate> candidates;
            std::unordered_map<u64, Text::RasterFormat> next_memory;
            {
                auto memory = format_memory_.lock();
                for (u32 item_index = 0; item_index < state->items->size(); ++item_index) {
                    const Text3dItem &item = (*state->items)[item_index];
                    if (item.layout == nullptr || item.color.a <= 0.0f) {
                        continue;
                    }
                    const glm::vec3 base_x{item.transform[0]};
                    const glm::vec3 base_y{item.transform[1]};
                    const glm::vec3 origin{item.transform[3]};
                    const glm::vec3 axis_x = item.billboard ? state->camera_right * glm::length(base_x) * item.size : base_x * item.size;
                    const glm::vec3 axis_y = item.billboard ? state->camera_up * glm::length(base_y) * item.size : base_y * item.size;
                    for (u32 glyph_index = 0; glyph_index < item.layout->glyphs.size(); ++glyph_index) {
                        if (candidates.size() >= state->settings.max_glyphs) {
                            break;
                        }
                        const Text3dGlyph &glyph = item.layout->glyphs[glyph_index];
                        const glm::vec3 position = origin + axis_x * glyph.origin.x + axis_y * glyph.origin.y;
                        const f32 em_px = projected_em_px(state->view_projection, viewport, position, axis_x, axis_y, near_w);
                        if (em_px < state->settings.min_em_px) {
                            continue;
                        }
                        const u64 memory_key = (static_cast<u64>(item.id) << 32) | glyph_index;
                        Text::RasterFormat format = Text::RasterFormat::Color;
                        if (!glyph.is_color) {
                            const auto previous = memory->find(memory_key);
                            format = select_text3d_format(em_px, previous != memory->end() ? previous->second : Text::RasterFormat::SDF,
                                                          state->settings.raster);
                            next_memory.emplace(memory_key, format);
                        }
                        candidates.push_back(Candidate{.item = item_index, .glyph = glyph_index, .memory_key = memory_key, .em_px = em_px,
                                                       .format = format, .axis_x = axis_x, .axis_y = axis_y, .origin = position});
                    }
                }
                *memory = std::move(next_memory);
            }
            if (candidates.empty()) {
                return {};
            }

            // 2. Make them resident in the atlas.
            std::vector<GlyphRequest> requests;
            requests.reserve(candidates.size());
            for (const Candidate &candidate : candidates) {
                const Text3dItem &item = (*state->items)[candidate.item];
                const Text3dGlyph &glyph = item.layout->glyphs[candidate.glyph];
                requests.push_back(GlyphRequest{
                    .font_id = glyph.font_id,
                    .glyph_id = glyph.glyph_id,
                    .units_per_em = glyph.units_per_em,
                    .pixel_size = text3d_raster_ppem(candidate.em_px),
                    .format = candidate.format,
                    .outline = glyph.outline,
                    .font = glyph.font,
                });
            }
            std::vector<GlyphSlot> slots;
            f32 pixel_range = 4.0f;
            TextAtlas *atlas = nullptr;
            {
                auto atlas_guard = atlas_.lock();
                if (*atlas_guard == nullptr) {
                    auto created = TextAtlas::create(context.device, TextAtlas::Config{});
                    if (!created) {
                        return std::unexpected(created.error());
                    }
                    *atlas_guard = std::make_unique<TextAtlas>(std::move(*created));
                }
                atlas = atlas_guard->get();
                if (auto resident = atlas->ensure_resident(context.device, context.encoder, requests, slots, context.transient_buffers,
                                                           context.retired_text_atlas_resources);
                    !resident) {
                    return std::unexpected(resident.error());
                }
                pixel_range = atlas->pixel_range();
            }

            // 3. One instance per glyph, grouped by (field, atlas tile) so each group is one draw.
            struct Placed {
                Glyph3dGpu gpu;
                Text::RasterFormat format;
                u32 tile;
            };
            std::vector<Placed> placed;
            placed.reserve(candidates.size());
            for (usize i = 0; i < candidates.size(); ++i) {
                const Candidate &candidate = candidates[i];
                const GlyphSlot &slot = slots[i];
                const Text3dItem &item = (*state->items)[candidate.item];
                const Text3dLayout &layout = *item.layout;
                if (slot.reference_ppem <= 0.0f || slot.raster_size_px.x <= 0.0f || slot.raster_size_px.y <= 0.0f) {
                    continue; // a glyph with no ink (a space)
                }
                const f32 inverse_ppem = 1.0f / slot.reference_ppem;
                const f32 width = slot.raster_size_px.x * inverse_ppem;
                const f32 height = slot.raster_size_px.y * inverse_ppem;
                const f32 left = slot.bearing_x * inverse_ppem;
                const f32 top = slot.bearing_top * inverse_ppem;
                const f32 oblique = layout.synthetic_italic ? 0.21f : 0.0f;
                // The synthetic lean shears the quad about its vertical middle; the quad is moved back so the baseline stays put.
                const f32 baseline_from_bottom = (height - top) / std::max(height, 1.0e-6f);
                const glm::vec3 shear = candidate.axis_x * (oblique * height);
                const glm::vec3 shear_shift = shear * (baseline_from_bottom - 0.5f);

                Glyph3dGpu gpu{};
                gpu.origin = candidate.origin + candidate.axis_x * left + candidate.axis_y * (top - height) - shear_shift;
                gpu.right = candidate.axis_x * width;
                gpu.up = candidate.axis_y * height;
                gpu.shear = shear;
                gpu.uv_rect = glm::vec4{slot.uv_min.x, slot.uv_min.y, slot.uv_max.x, slot.uv_max.y};
                gpu.color = item.color;
                gpu.format_kind = static_cast<f32>(format_kind_value(slot.format));
                gpu.distance_pixel_range = pixel_range;
                // Small text is thickened a little so it keeps its weight; synthesized bold adds a fixed fraction of the em.
                gpu.stem_darkening_px = slot.format == Text::RasterFormat::Color
                                            ? 0.0f
                                            : resolved_stem_darkening_px(candidate.em_px) + (layout.synthetic_bold ? candidate.em_px * 0.035f : 0.0f);
                placed.push_back(Placed{gpu, slot.format, slot.tile_index});
            }
            if (placed.empty()) {
                return {};
            }
            std::ranges::stable_sort(placed, [](const Placed &a, const Placed &b) {
                if (a.format != b.format) {
                    return static_cast<u8>(a.format) < static_cast<u8>(b.format);
                }
                return a.tile < b.tile;
            });
            std::vector<Glyph3dGpu> gpu_instances;
            gpu_instances.reserve(placed.size());
            for (usize i = 0; i < placed.size(); ++i) {
                if (state->batches.empty() || state->batches.back().format != placed[i].format || state->batches.back().tile != placed[i].tile) {
                    state->batches.push_back(FrameState::Batch{.format = placed[i].format, .tile = placed[i].tile,
                                                               .first = static_cast<u32>(i), .count = 0,
                                                               .view = atlas->tile_view(placed[i].format, placed[i].tile)});
                }
                ++state->batches.back().count;
                gpu_instances.push_back(placed[i].gpu);
            }

            auto buffer = upload_transient_buffer(context.device, context.transient_buffers, RHI::BufferUsage::Storage,
                                                  std::as_bytes(std::span<const Glyph3dGpu>{gpu_instances.data(), gpu_instances.size()}), "text 3d glyphs");
            if (!buffer) {
                return std::unexpected(buffer.error());
            }
            state->buffer = *buffer;

            if (state->settings.depth_test) {
                const RenderGraphTextureHandle depth = context.resources.texture<RenderGraphSemantics::ResolvedSceneDepth>();
                if (depth) {
                    state->depth = depth;
                    context.sampled_textures.push_back(depth);
                }
            }
            return {};
        };
        overlay.draw = [this, state](OverlayPassContext &context) -> Core::RendererResult {
            if (state->batches.empty() || state->device == nullptr) {
                return {};
            }
            const bool with_depth = static_cast<bool>(state->depth);
            auto pipeline = pipeline_for(*state->device, context.format, with_depth);
            if (!pipeline) {
                return std::unexpected(pipeline.error());
            }
            const Pipeline &p = **pipeline;
            context.pass.set_pipeline(p.pipeline);

            for (const FrameState::Batch &batch : state->batches) {
                std::vector<RHI::BindGroupEntry> entries;
                entries.push_back(RHI::BindGroupEntry{.binding = p.glyphs_binding, .buffer = state->buffer, .offset = 0, .size = 0,
                                                      .structure_stride = sizeof(Glyph3dGpu)});
                entries.push_back(RHI::BindGroupEntry{.binding = p.atlas_binding, .texture_view = batch.view});
                entries.push_back(RHI::BindGroupEntry{.binding = p.sampler_binding, .sampler = p.sampler});
                if (with_depth) {
                    entries.push_back(RHI::BindGroupEntry{.binding = p.depth_binding,
                                                          .texture_view = context.graph.texture(state->depth).default_view});
                }
                auto bind_group = state->device->create_bind_group(RHI::BindGroupDesc{
                    .layout = p.bind_group_layout,
                    .entries = std::span<const RHI::BindGroupEntry>{entries.data(), entries.size()},
                    .lifetime = RHI::BindGroupLifetime::FrameTransient,
                    .label = "text 3d bind group",
                });
                if (!bind_group) {
                    return std::unexpected(graphics_error_from_rhi(bind_group.error(), "create text 3d bind group"));
                }
                if (state->transient_bind_groups != nullptr) {
                    state->transient_bind_groups->push_back(*bind_group);
                }
                const Text3dConstants constants{
                    .view_projection = state->view_projection,
                    .viewport_size = glm::vec2{static_cast<f32>(context.extent.x), static_cast<f32>(context.extent.y)},
                    .instance_index_base = batch.first,
                };
                context.pass.set_bind_group(p.bind_group_set, *bind_group);
                context.pass.set_push_constants(RHI::ShaderStage::Vertex | RHI::ShaderStage::Fragment, 0,
                                                std::as_bytes(std::span<const Text3dConstants>{&constants, 1}));
                context.pass.draw(RHI::DrawArgs{.vertex_count = 6, .instance_count = batch.count, .first_vertex = 0, .first_instance = 0});
            }
            return {};
        };
        return overlay;
    }

} // namespace SFT::Renderer
