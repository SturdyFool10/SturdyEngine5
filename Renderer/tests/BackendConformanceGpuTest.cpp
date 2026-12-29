// Backend conformance: the same probes on every graphics backend this build can start, each judged against a result computed on the CPU, never
// against another backend. A backend that deviates from the RHI's contract -- screen-space orientation, depth range, winding, sampling, integer and float
// semantics, dispatch ids, texture origin -- fails here by name, so a difference between Vulkan, D3D12, Metal and WebGPU cannot hide as "close enough".
//
// The contract being checked (see RHI::Viewport): +Y-up clip space, depth 0..1 with out-of-range clipped, framebuffer and texture origin top-left, pixel
// centers at +0.5, derivatives taken in framebuffer space (y down), front face judged as seen. Backends are tried in turn (Vulkan, D3D12, Metal, WebGPU);
// one that cannot start here is SKIPped, not failed. Set STURDY_CONFORMANCE_BACKENDS (e.g. "Metal" or "Vulkan,WebGpu") to restrict the run.

#include <Core/Core.hpp>
#include <Core/Renderer.hpp>
#include <Core/Slang/Shader.hpp>
#include <Renderer/ReflectionBinding.hpp>
#include <Renderer/RenderGraph.hpp>
#include <Renderer/RendererModule.hpp>
#include <Renderer/ShaderTarget.hpp>
#include <RHI/RHI.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace {
    using namespace SFT;
    namespace slang = SFT::Core::Slang;
    namespace rhi = SFT::RHI;

    constexpr u32 kSize = 16; // render targets are kSize x kSize

    struct Harness {
        rhi::RhiDevice &device;
        Renderer::RendererShaderTarget target;
    };

    struct Failure {
        std::string message;
    };

    // ---- Shader and pipeline plumbing -------------------------------------------------------------------------------------------------

    struct Program {
        std::optional<slang::Shader> shader;
        std::vector<rhi::ShaderModuleHandle> modules;
    };

    struct EntrySpec {
        const char *name;
        slang::ShaderStage stage;
        rhi::ShaderStage rhi_stage;
    };

    std::optional<Program> build_program(Harness &h, const std::string &source, std::vector<EntrySpec> entries, std::string &error) {
        slang::ShaderCompileOptions options{};
        options.targets = {h.target.slang_target};
        for (const EntrySpec &entry : entries) {
            options.entry_points.push_back(slang::ShaderEntryPointRequest{.name = entry.name, .stage = entry.stage});
        }
        slang::ShaderCompiler compiler;
        auto shader = compiler.compile(slang::ShaderSource::from_source("conformance_probe", source), options);
        if (!shader) {
            error = "compile: " + shader.error().message + "\n" + shader.error().diagnostics;
            return std::nullopt;
        }
        Program program;
        for (const EntrySpec &entry : entries) {
            auto code = shader->entry_point_code(std::string_view{entry.name}, h.target.slang_target.format);
            if (!code) {
                error = std::string{"bytecode for "} + entry.name + ": " + code.error().message;
                return std::nullopt;
            }
            auto module = h.device.create_shader_module(rhi::ShaderModuleDesc{
                .language = h.target.module_language, .code = std::span<const std::byte>{code->bytes.data(), code->bytes.size()}, .label = entry.name});
            if (!module) {
                error = std::string{"module for "} + entry.name + ": " + module.error().message;
                return std::nullopt;
            }
            program.modules.push_back(*module);
        }
        program.shader = std::move(*shader);
        return program;
    }

    bool submit_and_wait(Harness &h, rhi::CommandEncoder &encoder, std::string &error) {
        auto command_buffer = encoder.finish();
        auto fence = h.device.create_fence(rhi::FenceDesc{.label = "conformance"});
        if (!command_buffer || !fence) {
            error = "finish/fence: " + (!command_buffer ? command_buffer.error().message : fence.error().message);
            return false;
        }
        const rhi::CommandBufferHandle buffers[1] = {*command_buffer};
        auto submitted = h.device.submit(rhi::SubmitDesc{.command_buffers = std::span<const rhi::CommandBufferHandle>{buffers, 1}, .fence = *fence,
                                                         .flags = rhi::SubmitFlags::OneShot, .label = "conformance"});
        bool ok = submitted.has_value();
        if (!ok) {
            error = "submit: " + submitted.error().message;
        } else {
            auto waited = h.device.wait_fences(std::span<const rhi::FenceHandle>{&*fence, 1}, true);
            ok = waited && *waited;
            if (!ok) error = "the GPU work did not finish";
        }
        h.device.destroy_fence(*fence);
        h.device.destroy_command_buffer(*command_buffer);
        return ok;
    }

    std::vector<u8> read_buffer(Harness &h, rhi::BufferHandle source, u64 size, std::string &error) {
        auto readback = h.device.create_buffer(rhi::BufferDesc{.size = size, .usage = rhi::BufferUsage::TransferDst,
                                                                .memory = rhi::MemoryLocation::HostReadback, .label = "conformance readback"});
        auto encoder = h.device.create_command_encoder(rhi::CommandEncoderDesc{.label = "conformance readback"});
        if (!readback || !encoder) {
            error = "readback buffer/encoder";
            return {};
        }
        (*encoder)->copy_buffer_to_buffer(source, *readback, rhi::BufferCopy{.src_offset = 0, .dst_offset = 0, .size = size});
        std::vector<u8> bytes;
        if (submit_and_wait(h, **encoder, error)) {
            if (auto mapped = h.device.map_buffer(*readback)) {
                bytes.assign(reinterpret_cast<const u8 *>(mapped->data()), reinterpret_cast<const u8 *>(mapped->data()) + size);
                h.device.unmap_buffer(*readback);
            } else {
                error = "map the readback buffer";
            }
        }
        h.device.destroy_buffer(*readback);
        return bytes;
    }

    // ---- Render probes ----------------------------------------------------------------------------------------------------------------

    struct RenderCase {
        std::string source;
        const char *vertex = "vs";
        const char *fragment = "fs";
        rhi::Format format = rhi::Format::RGBA8Unorm;
        bool depth = false;
        rhi::DepthStencilState depth_state{};
        rhi::RasterizationState raster{.cull_mode = rhi::CullMode::None};
        bool blend = false;
        rhi::ClearColor clear{0.0f, 0.0f, 0.0f, 1.0f};
        u32 instances = 1;
        std::optional<rhi::Viewport> viewport;
        std::optional<rhi::Rect2D> scissor;
        /// Draw into a 4x multisampled target and resolve it into the texture that is read back.
        bool msaa = false;
        /// Record the draw into a render bundle and execute that, instead of drawing in the pass.
        bool bundle = false;
        /// Build the pipeline with `cull_state_dynamic` and set this cull state after binding it (needs Feature::ExtendedDynamicState).
        std::optional<std::pair<rhi::CullMode, rhi::FrontFace>> dynamic_cull;
        /// Render into an array texture of this many layers (the result holds every layer, layer 0 first) ...
        u32 layers = 1;
        /// ... with this multiview mask (bit i = view i, drawn into layer i; needs Feature::Multiview). 0 is an ordinary pass.
        u32 view_mask = 0;
    };

    /// Renders the case into a kSize x kSize target and returns its bytes (4 per pixel, row 0 = top).
    std::vector<u8> render(Harness &h, const RenderCase &c, std::string &error) {
        auto program = build_program(h, c.source,
                                     {{c.vertex, slang::ShaderStage::Vertex, rhi::ShaderStage::Vertex},
                                      {c.fragment, slang::ShaderStage::Fragment, rhi::ShaderStage::Fragment}},
                                     error);
        if (!program) return {};
        auto layout = h.device.create_pipeline_layout(rhi::PipelineLayoutDesc{.label = "conformance layout"});
        if (!layout) {
            error = "pipeline layout: " + layout.error().message;
            return {};
        }
        const rhi::ColorTargetState color_target{.format = c.format, .blend_enable = c.blend,
                                                 .color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add},
                                                 .alpha = {rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendOp::Add}};
        rhi::RenderPipelineDesc pipeline_desc{};
        pipeline_desc.layout = *layout;
        pipeline_desc.vertex = rhi::ShaderEntry{.module = program->modules[0], .entry_point = c.vertex, .stage = rhi::ShaderStage::Vertex};
        pipeline_desc.fragment = rhi::ShaderEntry{.module = program->modules[1], .entry_point = c.fragment, .stage = rhi::ShaderStage::Fragment};
        pipeline_desc.topology = rhi::PrimitiveTopology::TriangleList;
        pipeline_desc.rasterization = c.raster;
        // A dynamic pipeline starts at the default state and is moved to the case's by set_cull_state, like the renderer does.
        pipeline_desc.rasterization.cull_state_dynamic = c.dynamic_cull.has_value();
        pipeline_desc.depth_stencil = c.depth_state;
        pipeline_desc.color_targets = std::span<const rhi::ColorTargetState>{&color_target, 1};
        pipeline_desc.multisample.samples = c.msaa ? rhi::SampleCount::X4 : rhi::SampleCount::X1;
        pipeline_desc.view_mask = c.view_mask;
        auto pipeline = h.device.create_render_pipeline(pipeline_desc);
        if (!pipeline) {
            error = "pipeline: " + pipeline.error().message;
            return {};
        }

        auto color = h.device.create_texture(rhi::TextureDesc{.format = c.format, .extent = {kSize, kSize, c.layers},
                                                              .usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc,
                                                              .label = "conformance color"});
        if (!color) {
            error = "color target: " + color.error().message;
            return {};
        }
        // A multiview pass renders through a 2D-array view of every layer it writes; an ordinary pass through a plain 2D view.
        auto color_view = h.device.create_texture_view(rhi::TextureViewDesc{.texture = *color, .view_type = c.layers > 1 ? rhi::TextureViewType::View2DArray : rhi::TextureViewType::View2D,
                                                                            .format = c.format, .mip_level_count = 1, .array_layer_count = c.layers});
        // With msaa the pass draws into this and resolves into `color`, which is what gets read back.
        std::optional<rhi::TextureHandle> msaa_texture;
        rhi::TextureViewHandle msaa_view{};
        if (c.msaa) {
            auto ms = h.device.create_texture(rhi::TextureDesc{.format = c.format, .extent = {kSize, kSize, 1}, .samples = rhi::SampleCount::X4,
                                                               .usage = rhi::TextureUsage::ColorAttachment, .label = "conformance msaa color"});
            if (!ms) {
                error = "multisampled target: " + ms.error().message;
                return {};
            }
            msaa_texture = *ms;
            auto view = h.device.create_texture_view(rhi::TextureViewDesc{.texture = *ms, .format = c.format, .mip_level_count = 1, .array_layer_count = 1});
            if (!view) {
                error = "multisampled view";
                return {};
            }
            msaa_view = *view;
        }
        std::optional<rhi::TextureHandle> depth_texture;
        rhi::TextureViewHandle depth_view{};
        if (c.depth) {
            auto depth_tex = h.device.create_texture(rhi::TextureDesc{.format = rhi::Format::D32Float, .extent = {kSize, kSize, 1},
                                                                      .usage = rhi::TextureUsage::DepthStencilAttachment, .label = "conformance depth"});
            if (!depth_tex) {
                error = "depth target: " + depth_tex.error().message;
                return {};
            }
            depth_texture = *depth_tex;
            auto view = h.device.create_texture_view(rhi::TextureViewDesc{.texture = *depth_tex, .format = rhi::Format::D32Float, .mip_level_count = 1,
                                                                          .array_layer_count = 1});
            if (!view) {
                error = "depth view";
                return {};
            }
            depth_view = *view;
        }
        const u64 bytes = static_cast<u64>(kSize) * kSize * 4 * c.layers;
        auto readback = h.device.create_buffer(rhi::BufferDesc{.size = bytes, .usage = rhi::BufferUsage::TransferDst,
                                                                .memory = rhi::MemoryLocation::HostReadback, .label = "conformance pixels"});
        auto encoder = h.device.create_command_encoder(rhi::CommandEncoderDesc{.label = "conformance render"});
        if (!color_view || !readback || !encoder) {
            error = "render resources";
            return {};
        }

        std::vector<rhi::TextureBarrier> to_attach{{.texture = *color, .src_stage = rhi::PipelineStage::None, .src_access = rhi::AccessFlags::None,
                                                     .dst_stage = rhi::PipelineStage::ColorAttachmentOutput, .dst_access = rhi::AccessFlags::ColorAttachmentWrite,
                                                     .old_layout = rhi::TextureLayout::Undefined, .new_layout = rhi::TextureLayout::ColorAttachment}};
        if (msaa_texture) {
            to_attach.push_back({.texture = *msaa_texture, .src_stage = rhi::PipelineStage::None, .src_access = rhi::AccessFlags::None,
                                 .dst_stage = rhi::PipelineStage::ColorAttachmentOutput, .dst_access = rhi::AccessFlags::ColorAttachmentWrite,
                                 .old_layout = rhi::TextureLayout::Undefined, .new_layout = rhi::TextureLayout::ColorAttachment});
        }
        if (depth_texture) {
            to_attach.push_back({.texture = *depth_texture, .src_stage = rhi::PipelineStage::None, .src_access = rhi::AccessFlags::None,
                                 .dst_stage = rhi::PipelineStage::EarlyFragmentTests | rhi::PipelineStage::LateFragmentTests,
                                 .dst_access = rhi::AccessFlags::DepthStencilAttachmentRead | rhi::AccessFlags::DepthStencilAttachmentWrite,
                                 .old_layout = rhi::TextureLayout::Undefined, .new_layout = rhi::TextureLayout::DepthStencilAttachment});
        }
        (*encoder)->barrier({}, {}, to_attach);

        rhi::ColorAttachment attachment{.view = c.msaa ? msaa_view : *color_view, .resolve_view = c.msaa ? *color_view : rhi::TextureViewHandle{},
                                        .load_op = rhi::LoadOp::Clear, .store_op = c.msaa ? rhi::StoreOp::DontCare : rhi::StoreOp::Store,
                                        .clear_color = c.clear};
        rhi::RenderPassDesc pass_desc{};
        pass_desc.color_attachments = std::span<const rhi::ColorAttachment>{&attachment, 1};
        pass_desc.render_area = rhi::Rect2D{0, 0, kSize, kSize};
        pass_desc.view_mask = c.view_mask;
        if (c.depth) {
            pass_desc.depth_stencil = rhi::DepthStencilAttachment{.view = depth_view, .depth_load_op = rhi::LoadOp::Clear,
                                                                  .depth_store_op = rhi::StoreOp::DontCare, .clear_value = {.depth = 1.0f, .stencil = 0}};
        }
        const rhi::Viewport viewport = c.viewport.value_or(rhi::Viewport{.x = 0.0f, .y = 0.0f, .width = static_cast<f32>(kSize), .height = static_cast<f32>(kSize),
                                                                          .min_depth = 0.0f, .max_depth = 1.0f});
        const rhi::Rect2D scissor = c.scissor.value_or(rhi::Rect2D{0, 0, kSize, kSize});
        const rhi::DrawArgs draw{.vertex_count = 3, .instance_count = c.instances, .first_vertex = 0, .first_instance = 0};
        rhi::RenderBundleHandle bundle{};
        if (c.bundle) {
            const rhi::Format bundle_format = c.format;
            auto recorder = h.device.create_render_bundle_encoder(rhi::RenderBundleDesc{.color_formats = std::span<const rhi::Format>{&bundle_format, 1},
                                                                                        .samples = c.msaa ? rhi::SampleCount::X4 : rhi::SampleCount::X1, .view_mask = c.view_mask});
            if (!recorder) {
                error = "render bundle encoder: " + recorder.error().message;
                return {};
            }
            (*recorder)->set_pipeline(*pipeline);
            if (c.dynamic_cull) (*recorder)->set_cull_state(c.dynamic_cull->first, c.dynamic_cull->second);
            (*recorder)->set_viewport(viewport);
            (*recorder)->set_scissor(scissor);
            (*recorder)->draw(draw);
            auto finished = (*recorder)->finish();
            if (!finished) {
                error = "render bundle finish: " + finished.error().message;
                return {};
            }
            bundle = *finished;
            pass_desc.allow_bundles = true;
        }
        auto pass = (*encoder)->begin_render_pass(pass_desc);
        if (!pass) {
            error = "render pass: " + pass.error().message;
            return {};
        }
        if (c.bundle) {
            (*pass)->execute_bundles(std::span<const rhi::RenderBundleHandle>{&bundle, 1});
        } else {
            (*pass)->set_pipeline(*pipeline);
            if (c.dynamic_cull) (*pass)->set_cull_state(c.dynamic_cull->first, c.dynamic_cull->second);
            (*pass)->set_viewport(viewport);
            (*pass)->set_scissor(scissor);
            (*pass)->draw(draw);
        }
        (*pass)->end();

        const rhi::TextureBarrier to_copy{.texture = *color, .src_stage = rhi::PipelineStage::ColorAttachmentOutput,
                                          .src_access = rhi::AccessFlags::ColorAttachmentWrite, .dst_stage = rhi::PipelineStage::Transfer,
                                          .dst_access = rhi::AccessFlags::TransferRead, .old_layout = rhi::TextureLayout::ColorAttachment,
                                          .new_layout = rhi::TextureLayout::TransferSrc};
        (*encoder)->barrier({}, {}, std::span<const rhi::TextureBarrier>{&to_copy, 1});
        (*encoder)->copy_texture_to_buffer(*color, *readback, rhi::BufferTextureCopy{.array_layer_count = c.layers, .texture_extent = {kSize, kSize, 1}});

        std::vector<u8> pixels;
        if (submit_and_wait(h, **encoder, error)) {
            if (auto mapped = h.device.map_buffer(*readback)) {
                pixels.assign(reinterpret_cast<const u8 *>(mapped->data()), reinterpret_cast<const u8 *>(mapped->data()) + bytes);
                h.device.unmap_buffer(*readback);
            } else {
                error = "map the pixel readback";
            }
        }
        h.device.destroy_buffer(*readback);
        if (c.bundle) {
            h.device.destroy_render_bundle(bundle);
        }
        return pixels;
    }

    struct Pixel {
        int r, g, b, a;
    };
    Pixel at(const std::vector<u8> &pixels, u32 x, u32 y, u32 layer = 0) {
        const usize i = ((static_cast<usize>(layer) * kSize + y) * kSize + x) * 4;
        return {pixels[i], pixels[i + 1], pixels[i + 2], pixels[i + 3]};
    }
    bool near(int a, int b, int tolerance) { return std::abs(a - b) <= tolerance; }
    /// NDC of a pixel center: x right, y up.
    glm::vec2 pixel_ndc(u32 x, u32 y) {
        return {(static_cast<f32>(x) + 0.5f) / kSize * 2.0f - 1.0f, 1.0f - (static_cast<f32>(y) + 0.5f) / kSize * 2.0f};
    }
    float edge(glm::vec2 a, glm::vec2 b, glm::vec2 p) { return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x); }

    /// Compares a rendered red-on-black image with a CPU coverage predicate. `inside` returns +1 inside, -1 outside and 0 for pixels too near an edge to judge.
    template <class Inside>
    std::optional<Failure> expect_red_mask(const std::vector<u8> &pixels, Inside inside, const char *what) {
        for (u32 y = 0; y < kSize; ++y) {
            for (u32 x = 0; x < kSize; ++x) {
                const int expected = inside(x, y);
                if (expected == 0) continue;
                const Pixel p = at(pixels, x, y);
                const bool red = p.r > 200 && p.g < 50 && p.b < 50;
                const bool black = p.r < 50 && p.g < 50 && p.b < 50;
                if ((expected > 0 && !red) || (expected < 0 && !black)) {
                    return Failure{std::string{what} + ": pixel (" + std::to_string(x) + "," + std::to_string(y) + ") is rgb(" + std::to_string(p.r) + "," +
                                   std::to_string(p.g) + "," + std::to_string(p.b) + "), expected " + (expected > 0 ? "red" : "black")};
                }
            }
        }
        return std::nullopt;
    }

    const char *kCommon = R"(
        struct VOut { float4 pos : SV_Position; float3 color : COLOR0; float2 uv : TEXCOORD0; };
        float2 fullscreen(uint id) { return float2(float((id << 1) & 2), float(id & 2)); }
        [shader("fragment")] float4 fs(VOut i) : SV_Target { return float4(i.color, 1.0); }
    )";

    std::optional<Failure> probe_clip_orientation(Harness &h) {
        // A triangle with corners at NDC (-1,1), (-1,-1), (1,1): it covers the upper-left half of the screen if +Y is up and the origin is top-left.
        RenderCase c;
        c.source = std::string{kCommon} + R"(
            [shader("vertex")] VOut vs(uint id : SV_VertexID) {
                float2 p = id == 0 ? float2(-1.0, 1.0) : (id == 1 ? float2(-1.0, -1.0) : float2(1.0, 1.0));
                VOut o; o.pos = float4(p, 0.5, 1.0); o.color = float3(1.0, 0.0, 0.0); o.uv = p; return o;
            })";
        std::string error;
        const auto pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        return expect_red_mask(pixels, [](u32 x, u32 y) {
            const glm::vec2 p = pixel_ndc(x, y);
            const float margin = p.y - p.x;
            return std::abs(margin) < 0.2f ? 0 : (margin > 0.0f ? 1 : -1);
        }, "clip space +Y must be up with the origin top-left");
    }

    const char *kHalfScreenTriangle = R"(
            [shader("vertex")] VOut vs(uint id : SV_VertexID) {
                float2 p = id == 0 ? float2(-1.0, 1.0) : (id == 1 ? float2(-1.0, -1.0) : float2(1.0, 1.0));
                VOut o; o.pos = float4(p, 0.5, 1.0); o.color = float3(1.0, 0.0, 0.0); o.uv = p; return o;
            })";

    std::optional<Failure> probe_msaa_resolve(Harness &h) {
        // The half-screen triangle drawn into a 4x multisampled target and resolved: pixels well inside are fully red, pixels well outside black, and
        // pixels on the diagonal edge are a blend, which only a real resolve of several samples produces.
        RenderCase c;
        c.msaa = true;
        c.source = std::string{kCommon} + kHalfScreenTriangle;
        std::string error;
        const auto pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        if (auto failure = expect_red_mask(pixels, [](u32 x, u32 y) {
                const glm::vec2 p = pixel_ndc(x, y);
                const float margin = p.y - p.x;
                return std::abs(margin) < 0.2f ? 0 : (margin > 0.0f ? 1 : -1);
            }, "multisample resolve")) {
            return failure;
        }
        bool blended = false;
        for (u32 y = 0; y < kSize && !blended; ++y) {
            for (u32 x = 0; x < kSize && !blended; ++x) {
                const Pixel p = at(pixels, x, y);
                blended = p.r > 40 && p.r < 215 && p.g < 50 && p.b < 50;
            }
        }
        if (!blended) return Failure{"multisample resolve: no edge pixel is a blend of samples, so the target was not resolved from several samples"};
        return std::nullopt;
    }

    std::optional<Failure> probe_dynamic_cull_state(Harness &h) {
        // One pipeline whose cull mode and front face are set per draw must draw exactly what a pipeline with the same state baked in draws,
        // for every combination, plain and recorded into a render bundle. Back and front culling of the same triangle must differ, or the
        // comparison would pass for a backend that ignores the call.
        if (!h.device.is_enabled(rhi::Feature::ExtendedDynamicState)) {
            std::cout << "    (no extended dynamic state on this backend: cull state is baked into pipelines)\n";
            return std::nullopt;
        }
        std::vector<u8> culled_back, culled_front;
        for (const bool bundle : {false, true}) {
            for (const rhi::CullMode cull : {rhi::CullMode::Back, rhi::CullMode::Front, rhi::CullMode::None}) {
                for (const rhi::FrontFace front : {rhi::FrontFace::CounterClockwise, rhi::FrontFace::Clockwise}) {
                    RenderCase baked;
                    baked.bundle = bundle;
                    baked.raster = rhi::RasterizationState{.cull_mode = cull, .front_face = front};
                    baked.source = std::string{kCommon} + kHalfScreenTriangle;
                    RenderCase dynamic = baked;
                    dynamic.raster = rhi::RasterizationState{};
                    dynamic.dynamic_cull = std::pair{cull, front};
                    std::string error;
                    const auto expected = render(h, baked, error);
                    if (expected.empty()) return Failure{error};
                    const auto actual = render(h, dynamic, error);
                    if (actual.empty()) return Failure{error};
                    if (actual != expected) {
                        return Failure{std::string{"a dynamic cull state draws differently from the same state baked in (cull mode "} +
                                       std::to_string(static_cast<int>(cull)) + ", front face " + std::to_string(static_cast<int>(front)) +
                                       (bundle ? ", in a bundle)" : ")")};
                    }
                    if (!bundle && front == rhi::FrontFace::CounterClockwise) {
                        if (cull == rhi::CullMode::Back) culled_back = actual;
                        if (cull == rhi::CullMode::Front) culled_front = actual;
                    }
                }
            }
        }
        if (culled_back.empty() || culled_back == culled_front) {
            return Failure{"back and front culling of the same triangle drew the same image, so the cull state is not doing anything"};
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_render_bundle(Harness &h) {
        // The same triangle recorded once into a render bundle and executed inside a pass, plain and multisampled.
        for (const bool msaa : {false, true}) {
            RenderCase c;
            c.bundle = true;
            c.msaa = msaa;
            c.source = std::string{kCommon} + kHalfScreenTriangle;
            std::string error;
            const auto pixels = render(h, c, error);
            if (pixels.empty()) return Failure{error};
            if (auto failure = expect_red_mask(pixels, [](u32 x, u32 y) {
                    const glm::vec2 p = pixel_ndc(x, y);
                    const float margin = p.y - p.x;
                    return std::abs(margin) < 0.2f ? 0 : (margin > 0.0f ? 1 : -1);
                }, msaa ? "render bundle (multisampled)" : "render bundle")) {
                return failure;
            }
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_depth_range(Harness &h) {
        // Instance 0 at z=-0.5 and instance 2 at z=1.5 lie outside 0..1 and must be clipped; only instance 1 (z=0.5, green) may appear. A -1..1 clip
        // range would keep instance 0. This also checks SV_InstanceID counts 0,1,2 from a zero first instance.
        RenderCase c;
        c.instances = 3;
        c.source = std::string{kCommon} + R"(
            [shader("vertex")] VOut vs(uint id : SV_VertexID, uint inst : SV_InstanceID) {
                float2 p = fullscreen(id) * 2.0 - 1.0;
                float z = inst == 0 ? -0.5 : (inst == 1 ? 0.5 : 1.5);
                VOut o; o.pos = float4(p, z, 1.0);
                o.color = inst == 1 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0); o.uv = p; return o;
            })";
        std::string error;
        const auto pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        for (const auto &xy : {std::pair{1u, 1u}, std::pair{8u, 8u}, std::pair{14u, 3u}}) {
            const Pixel p = at(pixels, xy.first, xy.second);
            if (!(p.g > 200 && p.r < 50)) {
                return Failure{"depth must be 0..1 with out-of-range clipped (or SV_InstanceID is not 0,1,2): pixel (" + std::to_string(xy.first) + "," +
                               std::to_string(xy.second) + ") is rgb(" + std::to_string(p.r) + "," + std::to_string(p.g) + "," + std::to_string(p.b) + ")"};
            }
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_depth_test_order(Harness &h) {
        // Cleared depth is 1 (far); with a Less test the nearest of z = 0.75, 0.25, 0.5 (drawn in that order) must win: the z=0.25 green one.
        RenderCase c;
        c.instances = 3;
        c.depth = true;
        c.depth_state = rhi::DepthStencilState{.format = rhi::Format::D32Float, .depth_test_enable = true, .depth_write_enable = true,
                                               .depth_compare = rhi::CompareOp::Less};
        c.source = std::string{kCommon} + R"(
            [shader("vertex")] VOut vs(uint id : SV_VertexID, uint inst : SV_InstanceID) {
                float2 p = fullscreen(id) * 2.0 - 1.0;
                float z = inst == 0 ? 0.75 : (inst == 1 ? 0.25 : 0.5);
                VOut o; o.pos = float4(p, z, 1.0);
                o.color = inst == 0 ? float3(1.0, 0.0, 0.0) : (inst == 1 ? float3(0.0, 1.0, 0.0) : float3(0.0, 0.0, 1.0)); o.uv = p; return o;
            })";
        std::string error;
        const auto pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        const Pixel p = at(pixels, 8, 8);
        if (!(p.g > 200 && p.r < 50 && p.b < 50)) {
            return Failure{"depth test (Less, cleared to 1) kept rgb(" + std::to_string(p.r) + "," + std::to_string(p.g) + "," + std::to_string(p.b) +
                           "), expected the z=0.25 green draw"};
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_winding(Harness &h) {
        // Instance 0 is wound counter-clockwise as seen, on the left half; instance 1 clockwise, on the right half. Culling and FrontFace must agree with that.
        const std::string source = std::string{kCommon} + R"(
            [shader("vertex")] VOut vs(uint id : SV_VertexID, uint inst : SV_InstanceID) {
                float2 a = float2(-0.9, -0.8), b = float2(-0.1, -0.8), t = float2(-0.5, 0.8);   // left, counter-clockwise: a, b, t
                float2 p;
                if (inst == 0) { p = id == 0 ? a : (id == 1 ? b : t); }
                else { float2 s = float2(1.0, 1.0);                                              // right, clockwise: a', t', b'
                       float2 a2 = float2(0.1, -0.8), b2 = float2(0.9, -0.8), t2 = float2(0.5, 0.8);
                       p = id == 0 ? a2 : (id == 1 ? t2 : b2); }
                VOut o; o.pos = float4(p, 0.5, 1.0); o.color = float3(1.0, 0.0, 0.0); o.uv = p; return o;
            })";
        const auto left = [](u32 x, u32 y) {
            const glm::vec2 p = pixel_ndc(x, y), a{-0.9f, -0.8f}, b{-0.1f, -0.8f}, t{-0.5f, 0.8f};
            const float e0 = edge(a, b, p), e1 = edge(b, t, p), e2 = edge(t, a, p);
            const float m = std::min({e0, e1, e2});
            return m > 0.12f ? 1 : (m < -0.12f ? -1 : 0);
        };
        const auto right = [](u32 x, u32 y) {
            const glm::vec2 p = pixel_ndc(x, y), a{0.1f, -0.8f}, b{0.9f, -0.8f}, t{0.5f, 0.8f};
            const float e0 = edge(a, b, p), e1 = edge(b, t, p), e2 = edge(t, a, p);
            const float m = std::min({e0, e1, e2});
            return m > 0.12f ? 1 : (m < -0.12f ? -1 : 0);
        };
        struct Variant {
            rhi::CullMode cull;
            rhi::FrontFace front;
            bool left_visible;
            bool right_visible;
            const char *name;
        };
        const Variant variants[] = {
            {rhi::CullMode::Back, rhi::FrontFace::CounterClockwise, true, false, "cull Back, front face CCW"},
            {rhi::CullMode::Back, rhi::FrontFace::Clockwise, false, true, "cull Back, front face CW"},
            {rhi::CullMode::Front, rhi::FrontFace::CounterClockwise, false, true, "cull Front, front face CCW"},
            {rhi::CullMode::None, rhi::FrontFace::CounterClockwise, true, true, "no culling"},
        };
        for (const Variant &variant : variants) {
            RenderCase c;
            c.instances = 2;
            c.source = source;
            c.raster = rhi::RasterizationState{.cull_mode = variant.cull, .front_face = variant.front};
            std::string error;
            const auto pixels = render(h, c, error);
            if (pixels.empty()) return Failure{error};
            const auto failure = expect_red_mask(pixels, [&](u32 x, u32 y) {
                const int l = left(x, y), r = right(x, y);
                if (l > 0) return variant.left_visible ? 1 : -1;
                if (r > 0) return variant.right_visible ? 1 : -1;
                return (l < 0 && r < 0) ? -1 : 0;
            }, variant.name);
            if (failure) return failure;
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_viewport_scissor(Harness &h) {
        RenderCase c;
        c.source = std::string{kCommon} + R"(
            [shader("vertex")] VOut vs(uint id : SV_VertexID) {
                float2 p = fullscreen(id) * 2.0 - 1.0;
                VOut o; o.pos = float4(p, 0.5, 1.0); o.color = float3(1.0, 0.0, 0.0); o.uv = p; return o;
            })";
        std::string error;
        c.viewport = rhi::Viewport{.x = 4.0f, .y = 2.0f, .width = 8.0f, .height = 8.0f, .min_depth = 0.0f, .max_depth = 1.0f};
        auto pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        if (auto failure = expect_red_mask(pixels, [](u32 x, u32 y) { return (x >= 4 && x < 12 && y >= 2 && y < 10) ? 1 : -1; },
                                           "viewport (x=4,y=2,w=8,h=8) must cover pixels x 4..11, y 2..9 measured from the top-left")) {
            return failure;
        }
        c.viewport.reset();
        c.scissor = rhi::Rect2D{6, 3, 4, 5};
        pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        return expect_red_mask(pixels, [](u32 x, u32 y) { return (x >= 6 && x < 10 && y >= 3 && y < 8) ? 1 : -1; },
                               "scissor (x=6,y=3,w=4,h=5) must keep pixels x 6..9, y 3..7 measured from the top-left");
    }

    std::optional<Failure> probe_fragment_position_and_derivatives(Harness &h) {
        // Red/green carry SV_Position.xy / 16 (origin top-left, +0.5 centers); blue carries ddx(uv.x) and alpha-free green is replaced in a second image.
        RenderCase c;
        c.source = R"(
            struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
            [shader("vertex")] VOut vs(uint id : SV_VertexID) {
                float2 p = float2(float((id << 1) & 2), float(id & 2)) * 2.0 - 1.0;
                VOut o; o.pos = float4(p, 0.5, 1.0); o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5); return o;   // uv.y grows downwards
            }
            [shader("fragment")] float4 fsPos(VOut i) : SV_Target { return float4(i.pos.x / 16.0, i.pos.y / 16.0, 0.0, 1.0); }
            [shader("fragment")] float4 fsDeriv(VOut i) : SV_Target {
                return float4(saturate(ddx(i.uv.x) * 8.0), saturate(ddy(i.uv.y) * 8.0), saturate(-ddy(i.uv.y) * 8.0), 1.0);
            })";
        c.fragment = "fsPos";
        std::string error;
        auto pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        for (u32 y = 0; y < kSize; ++y) {
            for (u32 x = 0; x < kSize; ++x) {
                const Pixel p = at(pixels, x, y);
                const int er = static_cast<int>(std::lround((static_cast<f32>(x) + 0.5f) / 16.0f * 255.0f));
                const int eg = static_cast<int>(std::lround((static_cast<f32>(y) + 0.5f) / 16.0f * 255.0f));
                if (!near(p.r, er, 2) || !near(p.g, eg, 2)) {
                    return Failure{"SV_Position must be the pixel center with the origin top-left: pixel (" + std::to_string(x) + "," + std::to_string(y) +
                                   ") reads (" + std::to_string(p.r) + "," + std::to_string(p.g) + "), expected (" + std::to_string(er) + "," + std::to_string(eg) + ")"};
                }
            }
        }
        c.fragment = "fsDeriv";
        pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        const Pixel p = at(pixels, 7, 7);
        // uv grows 1/16 per pixel to the right and downwards, so both derivatives are +1/16 and 8/16 = 0.5 -> 128 (red, green), blue 0.
        if (!near(p.r, 128, 3) || !near(p.g, 128, 3) || p.b > 3) {
            return Failure{"derivatives must be taken in framebuffer space with +y downwards: ddx=" + std::to_string(p.r) + "/128, ddy=" + std::to_string(p.g) +
                           "/128 (negative ddy shows in blue=" + std::to_string(p.b) + ")"};
        }
        return std::nullopt;
    }

    uint32_t reverse_bits(uint32_t v) {
        uint32_t r = 0;
        for (int i = 0; i < 32; ++i) r |= ((v >> i) & 1u) << (31 - i);
        return r;
    }

    float srgb_encode(float c) { return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

    std::optional<Failure> probe_srgb_target(Harness &h) {
        RenderCase c;
        c.format = rhi::Format::RGBA8UnormSrgb;
        c.source = R"(
            struct VOut { float4 pos : SV_Position; };
            [shader("vertex")] VOut vs(uint id : SV_VertexID) { VOut o; o.pos = float4(float2(float((id << 1) & 2), float(id & 2)) * 2.0 - 1.0, 0.5, 1.0); return o; }
            [shader("fragment")] float4 fs(VOut i) : SV_Target { return float4(0.5, 0.25, 1.0, 1.0); })";
        std::string error;
        const auto pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        const Pixel p = at(pixels, 8, 8);
        const int er = static_cast<int>(std::lround(srgb_encode(0.5f) * 255.0f)), eg = static_cast<int>(std::lround(srgb_encode(0.25f) * 255.0f));
        if (!near(p.r, er, 1) || !near(p.g, eg, 1) || !near(p.b, 255, 0)) {
            return Failure{"an sRGB target must encode on write: got (" + std::to_string(p.r) + "," + std::to_string(p.g) + "," + std::to_string(p.b) +
                           "), expected (" + std::to_string(er) + "," + std::to_string(eg) + ",255)"};
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_alpha_blend(Harness &h) {
        RenderCase c;
        c.blend = true;
        c.clear = rhi::ClearColor{0.0f, 0.0f, 1.0f, 1.0f};
        c.source = R"(
            struct VOut { float4 pos : SV_Position; };
            [shader("vertex")] VOut vs(uint id : SV_VertexID) { VOut o; o.pos = float4(float2(float((id << 1) & 2), float(id & 2)) * 2.0 - 1.0, 0.5, 1.0); return o; }
            [shader("fragment")] float4 fs(VOut i) : SV_Target { return float4(1.0, 0.0, 0.0, 0.25); })";
        std::string error;
        const auto pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        const Pixel p = at(pixels, 8, 8);
        if (!near(p.r, 64, 2) || !near(p.g, 0, 1) || !near(p.b, 191, 2)) {
            return Failure{"SrcAlpha/OneMinusSrcAlpha blending: got (" + std::to_string(p.r) + "," + std::to_string(p.g) + "," + std::to_string(p.b) +
                           "), expected about (64,0,191)"};
        }
        return std::nullopt;
    }

    // ---- Compute probes ---------------------------------------------------------------------------------------------------------------

    struct Binding {
        std::string name;
        std::vector<u8> data;           // initial contents (uploaded)
        u64 size = 0;                   // bytes; defaults to data.size()
        rhi::TextureViewHandle view{};  // for a texture binding
        rhi::SamplerHandle sampler{};
    };

    struct ComputeResult {
        std::map<std::string, std::vector<u8>> buffers;
    };

    std::optional<ComputeResult> run_compute(Harness &h, const std::string &source, const char *entry, std::vector<Binding> bindings,
                                             std::span<const std::byte> push, u32 gx, u32 gy, u32 gz, std::string &error,
                                             std::function<void(rhi::CommandEncoder &)> before = {}) {
        auto program = build_program(h, source, {{entry, slang::ShaderStage::Compute, rhi::ShaderStage::Compute}}, error);
        if (!program) return std::nullopt;
        const slang::ShaderReflection &reflection = program->shader->reflection();
        const auto generated = Renderer::generate_bind_group_layouts(reflection, rhi::ShaderStage::Compute);
        const auto resources = Renderer::collect_resource_bindings(reflection);
        const auto push_ranges = Renderer::generate_push_constant_ranges(reflection, rhi::ShaderStage::Compute);
        std::vector<rhi::BindGroupLayoutHandle> layouts;
        rhi::BindGroupLayoutHandle bgl{};
        if (!generated.empty()) {
            auto made = h.device.create_bind_group_layout(rhi::BindGroupLayoutDesc{
                .entries = std::span<const rhi::BindGroupLayoutEntry>{generated.front().entries}, .label = "conformance bgl"});
            if (!made) {
                error = "bind group layout: " + made.error().message;
                return std::nullopt;
            }
            bgl = *made;
            layouts.push_back(bgl);
        }
        auto layout = h.device.create_pipeline_layout(rhi::PipelineLayoutDesc{.bind_group_layouts = layouts, .push_constant_ranges = push_ranges,
                                                                               .label = "conformance compute layout"});
        if (!layout) {
            error = "pipeline layout: " + layout.error().message;
            return std::nullopt;
        }
        auto pipeline = h.device.create_compute_pipeline(rhi::ComputePipelineDesc{
            .layout = *layout, .compute = rhi::ShaderEntry{.module = program->modules[0], .entry_point = entry, .stage = rhi::ShaderStage::Compute},
            .label = "conformance compute"});
        if (!pipeline) {
            error = "compute pipeline: " + pipeline.error().message;
            return std::nullopt;
        }

        std::map<std::string, rhi::BufferHandle> buffers;
        std::vector<rhi::BindGroupEntry> entries;
        if (!generated.empty()) {
            for (const rhi::BindGroupLayoutEntry &layout_entry : generated.front().entries) {
                std::string name;
                for (const auto &resource : resources) {
                    if (resource.binding == layout_entry.binding) name = resource.name;
                }
                rhi::BindGroupEntry bound{.binding = layout_entry.binding};
                const auto found = std::ranges::find(bindings, name, &Binding::name);
                if (found == bindings.end()) {
                    error = "no data for the shader resource '" + name + "'";
                    return std::nullopt;
                }
                if (found->view.is_valid() || found->sampler.is_valid()) {
                    bound.texture_view = found->view;
                    bound.sampler = found->sampler;
                } else {
                    const u64 size = found->size != 0 ? found->size : found->data.size();
                    auto buffer = h.device.create_buffer(rhi::BufferDesc{
                        .size = size, .usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Uniform | rhi::BufferUsage::TransferSrc | rhi::BufferUsage::TransferDst,
                        .memory = rhi::MemoryLocation::DeviceLocal, .label = "conformance buffer"});
                    if (!buffer) {
                        error = "buffer '" + name + "': " + buffer.error().message;
                        return std::nullopt;
                    }
                    std::vector<u8> initial = found->data;
                    initial.resize(size, 0);
                    if (!h.device.write_buffer(*buffer, 0, std::as_bytes(std::span{initial}))) {
                        error = "upload '" + name + "'";
                        return std::nullopt;
                    }
                    buffers[name] = *buffer;
                    bound.buffer = *buffer;
                    bound.size = size;
                    bound.structure_stride = 4;
                }
                entries.push_back(bound);
            }
        }
        rhi::BindGroupHandle group{};
        if (bgl.is_valid()) {
            auto made = h.device.create_bind_group(rhi::BindGroupDesc{.layout = bgl, .entries = entries, .lifetime = rhi::BindGroupLifetime::Persistent,
                                                                      .label = "conformance group"});
            if (!made) {
                error = "bind group: " + made.error().message;
                return std::nullopt;
            }
            group = *made;
        }

        auto encoder = h.device.create_command_encoder(rhi::CommandEncoderDesc{.label = "conformance compute"});
        if (!encoder) {
            error = "encoder";
            return std::nullopt;
        }
        if (before) before(**encoder);
        auto pass = (*encoder)->begin_compute_pass(rhi::ComputePassDesc{.label = "conformance compute"});
        if (!pass) {
            error = "compute pass";
            return std::nullopt;
        }
        (*pass)->set_pipeline(*pipeline);
        if (group.is_valid()) (*pass)->set_bind_group(0, group);
        if (!push.empty()) (*pass)->set_push_constants(rhi::ShaderStage::Compute, 0, push);
        (*pass)->dispatch(gx, gy, gz);
        (*pass)->end();
        if (!submit_and_wait(h, **encoder, error)) return std::nullopt;

        ComputeResult result;
        for (const auto &[name, buffer] : buffers) {
            const auto found = std::ranges::find(bindings, name, &Binding::name);
            const u64 size = found->size != 0 ? found->size : found->data.size();
            result.buffers[name] = read_buffer(h, buffer, size, error);
            if (result.buffers[name].empty()) return std::nullopt;
        }
        return result;
    }

    template <class T>
    std::vector<u8> bytes_of(const std::vector<T> &values) {
        std::vector<u8> out(values.size() * sizeof(T));
        std::memcpy(out.data(), values.data(), out.size());
        return out;
    }
    template <class T>
    std::vector<T> values_of(const std::vector<u8> &bytes) {
        std::vector<T> out(bytes.size() / sizeof(T));
        std::memcpy(out.data(), bytes.data(), out.size() * sizeof(T));
        return out;
    }

    std::optional<Failure> probe_integer_semantics(Harness &h) {
        const std::string source = R"(
            StructuredBuffer<int> inI;
            RWStructuredBuffer<int> outI;
            [shader("compute")] [numthreads(1, 1, 1)] void main() {
                int a = inI[0], b = inI[1], c = inI[2];
                uint u = (uint)inI[3], v = (uint)inI[4];
                outI[0] = a / b;                       // truncates toward zero
                outI[1] = a % b;                       // sign follows the dividend
                outI[2] = a >> 1;                      // arithmetic shift of a negative value
                outI[3] = c / b;
                outI[4] = (int)countbits(u);
                outI[5] = firstbithigh(u);
                outI[6] = (int)(u - v);                // unsigned wrap
                outI[7] = (int)(u << 4);
                outI[8] = (int)(u >> 3);
                outI[9] = (int)reversebits(u);
                outI[10] = min(a, c);
                outI[11] = abs(a);
                outI[12] = (int)(uint)(a);             // reinterpret
                outI[13] = (int)floor((float)a / (float)b);
                outI[14] = (int)((float)c / (float)b);  // float to int truncates toward zero
            })";
        const std::vector<int> input{-7, 2, -8, static_cast<int>(0xF0F0u), 0x100};
        const int a = input[0], b = input[1], c = input[2];
        const uint32_t u = 0xF0F0u, v = 0x100u;
        const std::vector<int> expected{a / b, a % b, a >> 1, c / b, std::popcount(u), 15, static_cast<int>(u - v), static_cast<int>(u << 4),
                                        static_cast<int>(u >> 3), static_cast<int>(reverse_bits(u)), std::min(a, c), std::abs(a),
                                        static_cast<int>(static_cast<uint32_t>(a)), static_cast<int>(std::floor(static_cast<float>(a) / static_cast<float>(b))),
                                        static_cast<int>(static_cast<float>(c) / static_cast<float>(b))};
        std::string error;
        auto result = run_compute(h, source, "main", {{.name = "inI", .data = bytes_of(input)}, {.name = "outI", .size = 64}}, {}, 1, 1, 1, error);
        if (!result) return Failure{error};
        const auto got = values_of<int>(result->buffers["outI"]);
        static const char *names[] = {"a/b", "a%b", "a>>1", "c/b", "countbits", "firstbithigh", "u-v", "u<<4", "u>>3", "reversebits", "min", "abs", "reinterpret", "floor(a/b)", "int(c/b)"};
        for (usize i = 0; i < expected.size(); ++i) {
            if (got[i] != expected[i]) {
                return Failure{std::string{"integer semantics: "} + names[i] + " = " + std::to_string(got[i]) + ", expected " + std::to_string(expected[i])};
            }
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_float_semantics(Harness &h) {
        const std::string source = R"(
            StructuredBuffer<uint> inU;
            RWStructuredBuffer<float> outF;
            RWStructuredBuffer<uint> outU;
            [shader("compute")] [numthreads(1, 1, 1)] void main() {
                float nan = asfloat(inU[0]), inf = asfloat(inU[1]), zero = asfloat(inU[2]), one = asfloat(inU[3]);
                outU[0] = isnan(nan) ? 1u : 0u;
                outU[1] = isinf(inf) ? 1u : 0u;
                outU[2] = isnan(one) ? 1u : 0u;
                outU[3] = asuint(one / zero);          // +infinity
                outU[4] = isinf(one / zero) ? 1u : 0u;
                outU[5] = (nan == nan) ? 1u : 0u;       // a NaN compares unequal to itself
                outU[6] = saturate(nan) == 0.0 ? 1u : 0u;
                outF[0] = round(0.5 + zero);           // ties to even: 0
                outF[1] = round(1.5 + zero);           // 2
                outF[2] = round(2.5 + zero);           // 2
                outF[3] = round(-2.5 + zero);          // -2
                outF[4] = fmod(-5.5 + zero, 2.0);      // -1.5 (sign of the dividend)
                outF[5] = frac(-0.25 + zero);          // 0.75
                outF[6] = floor(-0.5 + zero);          // -1
                outF[7] = ceil(-0.5 + zero);           // -0
                outF[8] = rsqrt(4.0 + zero);           // 0.5
                outF[9] = sqrt(2.0 + zero);
                outF[10] = sign(-3.0 + zero);          // -1
                outF[11] = step(1.0, 1.0 + zero);      // 1
                outF[12] = (float)(int)(3.99 + zero);  // 3: float to int truncates
                outF[13] = (float)(int)(-3.99 + zero); // -3
                outF[14] = lerp(10.0, 20.0, 0.25 + zero);
                outF[15] = exp2(3.0 + zero);
                outF[16] = log2(8.0 + zero);
                outF[17] = pow(2.0 + zero, 10.0);
            })";
        const std::vector<uint32_t> input{0x7FC00000u, 0x7F800000u, 0u, std::bit_cast<uint32_t>(1.0f)};
        std::string error;
        auto result = run_compute(h, source, "main",
                                  {{.name = "inU", .data = bytes_of(input)}, {.name = "outF", .size = 18 * 4}, {.name = "outU", .size = 16 * 4}}, {}, 1, 1, 1, error);
        if (!result) return Failure{error};
        const auto u = values_of<uint32_t>(result->buffers["outU"]);
        const auto f = values_of<float>(result->buffers["outF"]);
        const uint32_t expected_u[] = {1, 1, 0, 0x7F800000u, 1, 0, 1};
        static const char *u_names[] = {"isnan(NaN)", "isinf(inf)", "isnan(1)", "1/0 bits", "isinf(1/0)", "NaN==NaN", "saturate(NaN)==0"};
        for (usize i = 0; i < 7; ++i) {
            if (u[i] != expected_u[i]) {
                return Failure{std::string{"float semantics: "} + u_names[i] + " = " + std::to_string(u[i]) + ", expected " + std::to_string(expected_u[i]) +
                               " (fast-math or a different NaN rule)"};
            }
        }
        const float expected_f[] = {0.0f, 2.0f, 2.0f, -2.0f, -1.5f, 0.75f, -1.0f, -0.0f, 0.5f, std::sqrt(2.0f), -1.0f, 1.0f, 3.0f, -3.0f, 12.5f, 8.0f, 3.0f, 1024.0f};
        static const char *f_names[] = {"round(0.5)", "round(1.5)", "round(2.5)", "round(-2.5)", "fmod(-5.5,2)", "frac(-0.25)", "floor(-0.5)", "ceil(-0.5)",
                                        "rsqrt(4)", "sqrt(2)", "sign(-3)", "step(1,1)", "int(3.99)", "int(-3.99)", "lerp", "exp2(3)", "log2(8)", "pow(2,10)"};
        for (usize i = 0; i < 18; ++i) {
            if (!(std::abs(f[i] - expected_f[i]) <= 1e-4f * std::max(1.0f, std::abs(expected_f[i])))) {
                return Failure{std::string{"float semantics: "} + f_names[i] + " = " + std::to_string(f[i]) + ", expected " + std::to_string(expected_f[i])};
            }
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_dispatch_ids_and_atomics(Harness &h) {
        const std::string source = R"(
            RWStructuredBuffer<uint> ids;       // packed dispatch thread id
            RWStructuredBuffer<uint> local;     // SV_GroupIndex
            RWStructuredBuffer<uint> groups;    // packed group id
            RWStructuredBuffer<uint> counter;   // [0] atomic adds, [1] atomic max, [2..] per-group shared-memory sums
            groupshared uint shared_values[16];
            [shader("compute")] [numthreads(4, 2, 2)] void main(uint3 dtid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
                uint idx = dtid.x + 8u * (dtid.y + 6u * dtid.z);
                ids[idx] = dtid.x | (dtid.y << 8) | (dtid.z << 16);
                local[idx] = gi;
                groups[idx] = gid.x | (gid.y << 8) | (gid.z << 16);
                InterlockedAdd(counter[0], 1u);
                InterlockedMax(counter[1], dtid.x + dtid.y + dtid.z);
                shared_values[gi] = gi + 1u;
                GroupMemoryBarrierWithGroupSync();
                if (gi == 0u) {
                    uint sum = 0u;
                    for (uint k = 0u; k < 16u; ++k) sum += shared_values[k];
                    counter[2u + gid.x + 2u * (gid.y + 3u * gid.z)] = sum;
                }
            })";
        constexpr u32 X = 8, Y = 6, Z = 4;
        std::string error;
        auto result = run_compute(h, source, "main",
                                  {{.name = "ids", .size = X * Y * Z * 4}, {.name = "local", .size = X * Y * Z * 4}, {.name = "groups", .size = X * Y * Z * 4},
                                   {.name = "counter", .size = 64 * 4}},
                                  {}, 2, 3, 2, error);
        if (!result) return Failure{error};
        const auto ids = values_of<u32>(result->buffers["ids"]), local = values_of<u32>(result->buffers["local"]), groups = values_of<u32>(result->buffers["groups"]),
                   counter = values_of<u32>(result->buffers["counter"]);
        for (u32 z = 0; z < Z; ++z) {
            for (u32 y = 0; y < Y; ++y) {
                for (u32 x = 0; x < X; ++x) {
                    const u32 idx = x + X * (y + Y * z);
                    const u32 expected_id = x | (y << 8) | (z << 16);
                    const u32 tx = x % 4, ty = y % 2, tz = z % 2;
                    const u32 expected_local = tx + 4 * (ty + 2 * tz);
                    const u32 expected_group = (x / 4) | ((y / 2) << 8) | ((z / 2) << 16);
                    if (ids[idx] != expected_id) return Failure{"SV_DispatchThreadID at (" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + ") reads " + std::to_string(ids[idx])};
                    if (local[idx] != expected_local) return Failure{"SV_GroupIndex must run x fastest then y then z: at (" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + ") reads " + std::to_string(local[idx]) + ", expected " + std::to_string(expected_local)};
                    if (groups[idx] != expected_group) return Failure{"SV_GroupID at (" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + ") reads " + std::to_string(groups[idx])};
                }
            }
        }
        if (counter[0] != X * Y * Z) return Failure{"InterlockedAdd lost updates: " + std::to_string(counter[0]) + " of " + std::to_string(X * Y * Z)};
        if (counter[1] != 7 + 5 + 3) return Failure{"InterlockedMax: " + std::to_string(counter[1])};
        for (u32 group = 0; group < 12; ++group) {
            if (counter[2 + group] != 136) return Failure{"groupshared reduction after GroupMemoryBarrierWithGroupSync: group " + std::to_string(group) + " summed " + std::to_string(counter[2 + group]) + ", expected 136"};
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_push_and_uniform(Harness &h) {
        const std::string source = R"(
            struct Push { uint a; uint b; float c; uint d; };
            [[vk::push_constant]] ConstantBuffer<Push> push;
            struct Params { uint x; uint y; uint z; uint w; };
            ConstantBuffer<Params> params;
            RWStructuredBuffer<uint> outU;
            [shader("compute")] [numthreads(1, 1, 1)] void main() {
                outU[0] = push.a; outU[1] = push.b; outU[2] = asuint(push.c); outU[3] = push.d;
                outU[4] = params.x; outU[5] = params.y; outU[6] = params.z; outU[7] = params.w;
            })";
        struct Push { u32 a, b; f32 c; u32 d; } push{0xA5A5A5A5u, 7u, 1.5f, 0xDEADBEEFu};
        const std::vector<u32> params{11, 22, 33, 44};
        std::string error;
        auto result = run_compute(h, source, "main", {{.name = "params", .data = bytes_of(params)}, {.name = "outU", .size = 32}},
                                  std::as_bytes(std::span{&push, 1}), 1, 1, 1, error);
        if (!result) return Failure{error};
        const auto got = values_of<u32>(result->buffers["outU"]);
        const u32 expected[] = {push.a, push.b, std::bit_cast<u32>(push.c), push.d, 11, 22, 33, 44};
        for (usize i = 0; i < 8; ++i) {
            if (got[i] != expected[i]) return Failure{"push constant / uniform buffer word " + std::to_string(i) + " reads " + std::to_string(got[i]) + ", expected " + std::to_string(expected[i])};
        }
        return std::nullopt;
    }

    std::optional<Failure> probe_texture_upload_and_sampling(Harness &h) {
        // A 2x2 RGBA8 texture, texel (x,y) holding value 10*(1+x+2*y) in red: (0,0)=10 (1,0)=20 (0,1)=30 (1,1)=40, uploaded row 0 first. Row 0 must be
        // the TOP row: v=0.25 reads row 0. Loads, nearest and linear sampling, and the three address modes are all judged against CPU arithmetic.
        std::vector<u8> texels;
        for (u32 y = 0; y < 2; ++y) {
            for (u32 x = 0; x < 2; ++x) {
                texels.insert(texels.end(), {static_cast<u8>(10 * (1 + x + 2 * y)), 0, 0, 255});
            }
        }
        auto texture = h.device.create_texture(rhi::TextureDesc{.format = rhi::Format::RGBA8Unorm, .extent = {2, 2, 1},
                                                                .usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst, .label = "conformance texels"});
        auto view = texture ? h.device.create_texture_view(rhi::TextureViewDesc{.texture = *texture, .format = rhi::Format::RGBA8Unorm, .mip_level_count = 1,
                                                                                 .array_layer_count = 1})
                            : rhi::RhiExpected<rhi::TextureViewHandle>{std::unexpected(rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "no texture"))};
        auto staging = h.device.create_buffer(rhi::BufferDesc{.size = texels.size(), .usage = rhi::BufferUsage::TransferSrc,
                                                               .memory = rhi::MemoryLocation::HostUpload, .label = "conformance staging"});
        if (!texture || !view || !staging) return Failure{"could not create the texture or staging buffer"};
        if (!h.device.write_buffer(*staging, 0, std::as_bytes(std::span{texels}))) return Failure{"upload the staging buffer"};

        const std::string source = R"(
            Texture2D<float4> tex;
            SamplerState smp;
            StructuredBuffer<float> uvs;       // pairs
            RWStructuredBuffer<float> outF;
            [shader("compute")] [numthreads(1, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
                uint i = id.x;
                outF[i] = tex.SampleLevel(smp, float2(uvs[2 * i], uvs[2 * i + 1]), 0).r * 255.0;
            }
            )";
        const std::string load_source = R"(
            Texture2D<float4> tex;
            SamplerState smp;
            RWStructuredBuffer<float> outF;
            [shader("compute")] [numthreads(1, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
                outF[id.x] = tex.Load(int3(int(id.x % 2u), int(id.x / 2u), 0)).r * 255.0;
            })";
        struct Case { float u, v; float expected; const char *name; };
        const auto run_with = [&](rhi::SamplerDesc sampler_desc, const std::vector<Case> &cases, const std::string &shader_source = {}) -> std::optional<Failure> {
            auto sampler = h.device.create_sampler(sampler_desc);
            if (!sampler) return Failure{("sampler: " + sampler.error().message).cpp_string()};
            std::vector<float> uvs;
            for (const Case &c : cases) { uvs.push_back(c.u); uvs.push_back(c.v); }
            std::string error;
            auto result = run_compute(h, shader_source.empty() ? source : shader_source, "main",
                                      {{.name = "tex", .view = *view}, {.name = "smp", .sampler = *sampler}, {.name = "uvs", .data = bytes_of(uvs)},
                                       {.name = "outF", .size = cases.size() * 4}},
                                      {}, static_cast<u32>(cases.size()), 1, 1, error, [&](rhi::CommandEncoder &encoder) {
                                          const rhi::TextureBarrier to_dst{.texture = *texture, .src_stage = rhi::PipelineStage::None, .src_access = rhi::AccessFlags::None,
                                                                           .dst_stage = rhi::PipelineStage::Transfer, .dst_access = rhi::AccessFlags::TransferWrite,
                                                                           .old_layout = rhi::TextureLayout::Undefined, .new_layout = rhi::TextureLayout::TransferDst};
                                          encoder.barrier({}, {}, std::span<const rhi::TextureBarrier>{&to_dst, 1});
                                          encoder.copy_buffer_to_texture(*staging, *texture, rhi::BufferTextureCopy{.texture_extent = {2, 2, 1}});
                                          const rhi::TextureBarrier to_read{.texture = *texture, .src_stage = rhi::PipelineStage::Transfer, .src_access = rhi::AccessFlags::TransferWrite,
                                                                            .dst_stage = rhi::PipelineStage::ComputeShader, .dst_access = rhi::AccessFlags::ShaderRead,
                                                                            .old_layout = rhi::TextureLayout::TransferDst, .new_layout = rhi::TextureLayout::ShaderReadOnly};
                                          encoder.barrier({}, {}, std::span<const rhi::TextureBarrier>{&to_read, 1});
                                      });
            if (!result) return Failure{error};
            const auto got = values_of<float>(result->buffers["outF"]);
            for (usize i = 0; i < cases.size(); ++i) {
                if (std::abs(got[i] - cases[i].expected) > 0.6f) {
                    return Failure{std::string{"sampling "} + cases[i].name + " at uv (" + std::to_string(cases[i].u) + "," + std::to_string(cases[i].v) + ") = " +
                                   std::to_string(got[i]) + ", expected " + std::to_string(cases[i].expected)};
                }
            }
            return std::nullopt;
        };
        rhi::SamplerDesc nearest{.min_filter = rhi::Filter::Nearest, .mag_filter = rhi::Filter::Nearest, .mipmap_mode = rhi::MipmapMode::Nearest,
                                 .address_u = rhi::AddressMode::ClampToEdge, .address_v = rhi::AddressMode::ClampToEdge, .address_w = rhi::AddressMode::ClampToEdge,
                                 .max_lod = 0.0f};
        // Load by integer texel coordinate: id.x -> (x = id.x % 2, y = id.x / 2), so texel (x,y) = 10 * (1 + x + 2y) = 10 * (1 + id.x).
        if (auto f = run_with(nearest, {{0.0f, 0.0f, 10, "Load texel (0,0)"}, {0.0f, 0.0f, 20, "Load texel (1,0)"}, {0.0f, 0.0f, 30, "Load texel (0,1): y counts down from the top"},
                                        {0.0f, 0.0f, 40, "Load texel (1,1)"}}, load_source)) return f;
        if (auto f = run_with(nearest, {{0.25f, 0.25f, 10, "nearest texel (0,0)"}, {0.75f, 0.25f, 20, "nearest texel (1,0): u grows to the right"},
                                        {0.25f, 0.75f, 30, "nearest texel (0,1): v grows downwards, row 0 uploaded first"}, {0.75f, 0.75f, 40, "nearest texel (1,1)"},
                                        {0.49f, 0.25f, 10, "nearest below the texel boundary"}, {0.51f, 0.25f, 20, "nearest above the texel boundary"},
                                        {-3.0f, 0.25f, 10, "clamp u<0"}, {5.0f, 0.75f, 40, "clamp u>1"}})) return f;
        rhi::SamplerDesc linear = nearest;
        linear.min_filter = rhi::Filter::Linear;
        linear.mag_filter = rhi::Filter::Linear;
        if (auto f = run_with(linear, {{0.25f, 0.25f, 10, "linear at a texel center"}, {0.5f, 0.25f, 15, "linear halfway across u"}, {0.25f, 0.5f, 20, "linear halfway down v"},
                                       {0.5f, 0.5f, 25, "linear at the corner of four texels"}, {0.0f, 0.0f, 10, "linear at the corner clamps"}})) return f;
        rhi::SamplerDesc repeat = nearest;
        repeat.address_u = rhi::AddressMode::Repeat;
        repeat.address_v = rhi::AddressMode::Repeat;
        if (auto f = run_with(repeat, {{1.25f, 0.25f, 10, "repeat u=1.25"}, {1.75f, 0.25f, 20, "repeat u=1.75"}, {-0.25f, 0.25f, 20, "repeat u=-0.25"},
                                       {0.25f, 1.75f, 30, "repeat v=1.75"}})) return f;
        rhi::SamplerDesc mirror = nearest;
        mirror.address_u = rhi::AddressMode::MirroredRepeat;
        mirror.address_v = rhi::AddressMode::MirroredRepeat;
        if (auto f = run_with(mirror, {{-0.25f, 0.25f, 10, "mirror u=-0.25"}, {1.25f, 0.25f, 20, "mirror u=1.25"}, {1.75f, 0.25f, 10, "mirror u=1.75"},
                                       {0.25f, 1.25f, 30, "mirror v=1.25"}})) return f;
        return std::nullopt;
    }

    std::optional<Failure> probe_multiview(Harness &h) {
        if (!h.device.is_enabled(rhi::Feature::Multiview)) return Failure{"SKIP: this backend/device does not enable multiview"};
        if (h.device.limits().max_multiview_view_count < 2) return Failure{"multiview is enabled but the device reports fewer than 2 views"};
        // One draw, view mask 0b11: the vertex stage sees SV_ViewID 0 and 1 and the same triangle lands in layer 0 and layer 1. View 0 draws the upper-left half red; view 1
        // mirrors it horizontally (the way two eyes see the same scene from two places) and draws the upper-right half green.
        RenderCase c;
        c.source = R"(
            struct MVOut { float4 pos : SV_Position; nointerpolation uint view : VIEWID; };
            [shader("vertex")] MVOut vs(uint id : SV_VertexID, uint view : SV_ViewID) {
                float2 p = id == 0 ? float2(-1.0, 1.0) : (id == 1 ? float2(-1.0, -1.0) : float2(1.0, 1.0));
                if (view == 1) p.x = -p.x;
                MVOut o; o.pos = float4(p, 0.5, 1.0); o.view = view; return o;
            }
            [shader("fragment")] float4 fs(MVOut i) : SV_Target { return i.view == 0 ? float4(1.0, 0.0, 0.0, 1.0) : float4(0.0, 1.0, 0.0, 1.0); })";
        c.layers = 2;
        c.view_mask = 0b11;
        std::string error;
        const auto pixels = render(h, c, error);
        if (pixels.empty()) return Failure{error};
        if (pixels.size() != static_cast<usize>(kSize) * kSize * 4 * 2) return Failure{"the readback is not two layers"};
        for (u32 layer = 0; layer < 2; ++layer) {
            for (u32 y = 0; y < kSize; ++y) {
                for (u32 x = 0; x < kSize; ++x) {
                    const glm::vec2 p = pixel_ndc(x, y);
                    const float margin = layer == 0 ? p.y - p.x : p.y + p.x;
                    if (std::abs(margin) < 0.2f) continue;
                    const Pixel px = at(pixels, x, y, layer);
                    const bool want_color = margin > 0.0f;
                    const bool red = px.r > 200 && px.g < 50 && px.b < 50;
                    const bool green = px.g > 200 && px.r < 50 && px.b < 50;
                    const bool black = px.r < 50 && px.g < 50 && px.b < 50;
                    const bool ok = want_color ? (layer == 0 ? red : green) : black;
                    if (!ok) {
                        return Failure{"multiview layer " + std::to_string(layer) + ": pixel (" + std::to_string(x) + "," + std::to_string(y) + ") is rgb(" + std::to_string(px.r) + "," +
                                       std::to_string(px.g) + "," + std::to_string(px.b) + "), expected " + (want_color ? (layer == 0 ? "red" : "green") : "black") +
                                       " (view 0 draws the upper-left half red, view 1 the mirrored half green)"};
                    }
                }
            }
        }
        return std::nullopt;
    }

    /// A plain (non-array) render pipeline for the graph probe: one colour target, no blending, cull none.
    std::optional<rhi::RenderPipelineHandle> graph_pipeline(Harness &h, const std::string &source, const char *vs, const char *fs, u32 view_mask, std::string &error) {
        auto program = build_program(h, source, {{vs, slang::ShaderStage::Vertex, rhi::ShaderStage::Vertex}, {fs, slang::ShaderStage::Fragment, rhi::ShaderStage::Fragment}}, error);
        if (!program) return std::nullopt;
        auto layout = h.device.create_pipeline_layout(rhi::PipelineLayoutDesc{.label = "graph probe layout"});
        if (!layout) {
            error = "pipeline layout: " + layout.error().message;
            return std::nullopt;
        }
        const rhi::ColorTargetState color_target{.format = rhi::Format::RGBA8Unorm};
        rhi::RenderPipelineDesc desc{};
        desc.layout = *layout;
        desc.vertex = rhi::ShaderEntry{.module = program->modules[0], .entry_point = vs, .stage = rhi::ShaderStage::Vertex};
        desc.fragment = rhi::ShaderEntry{.module = program->modules[1], .entry_point = fs, .stage = rhi::ShaderStage::Fragment};
        desc.topology = rhi::PrimitiveTopology::TriangleList;
        desc.rasterization = rhi::RasterizationState{.cull_mode = rhi::CullMode::None};
        desc.color_targets = std::span<const rhi::ColorTargetState>{&color_target, 1};
        desc.view_mask = view_mask;
        auto pipeline = h.device.create_render_pipeline(desc);
        if (!pipeline) {
            error = "pipeline: " + pipeline.error().message;
            return std::nullopt;
        }
        return *pipeline;
    }

    /// The render graph's view modes on a real device: a Multiview pass draws both eyes in one go, then a PerView pass runs once per view and, with no change to its
    /// own code, lands in the layer of that view (the graph swaps its default-view attachment for the layer view and the pass reads `view_index()`).
    std::optional<Failure> probe_render_graph_views(Harness &h) {
        if (!h.device.is_enabled(rhi::Feature::Multiview)) return Failure{"SKIP: this backend/device does not enable multiview"};
        std::string error;
        const std::string multiview_source = R"(
            struct MVOut { float4 pos : SV_Position; nointerpolation uint view : VIEWID; };
            [shader("vertex")] MVOut vs(uint id : SV_VertexID, uint view : SV_ViewID) {
                float2 p = id == 0 ? float2(-1.0, 1.0) : (id == 1 ? float2(-1.0, -1.0) : float2(1.0, 1.0));
                if (view == 1) p.x = -p.x;
                MVOut o; o.pos = float4(p, 0.5, 1.0); o.view = view; return o;
            }
            [shader("fragment")] float4 fs(MVOut i) : SV_Target { return i.view == 0 ? float4(1.0, 0.0, 0.0, 1.0) : float4(0.0, 1.0, 0.0, 1.0); })";
        const std::string band_source = R"(
            [shader("vertex")] float4 vs(uint id : SV_VertexID) : SV_Position { return float4(float((id << 1) & 2) * 2.0 - 1.0, float(id & 2) * 2.0 - 1.0, 0.5, 1.0); }
            [shader("fragment")] float4 fs() : SV_Target { return float4(0.0, 0.0, 1.0, 1.0); })";
        const auto multiview_pipeline = graph_pipeline(h, multiview_source, "vs", "fs", 0b11, error);
        if (!multiview_pipeline) return Failure{error};
        const auto band_pipeline = graph_pipeline(h, band_source, "vs", "fs", 0, error);
        if (!band_pipeline) return Failure{error};

        auto texture = h.device.create_texture(rhi::TextureDesc{.format = rhi::Format::RGBA8Unorm, .extent = {kSize, kSize, 2},
                                                                .usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc | rhi::TextureUsage::Sampled,
                                                                .label = "graph views probe"});
        if (!texture) return Failure{("array texture: " + texture.error().message).cpp_string()};
        auto array_view = h.device.create_texture_view(rhi::TextureViewDesc{.texture = *texture, .view_type = rhi::TextureViewType::View2DArray, .format = rhi::Format::RGBA8Unorm,
                                                                            .mip_level_count = 1, .array_layer_count = 2});
        std::vector<rhi::TextureViewHandle> layer_views;
        for (u32 layer = 0; layer < 2; ++layer) {
            auto view = h.device.create_texture_view(rhi::TextureViewDesc{.texture = *texture, .view_type = rhi::TextureViewType::View2D, .format = rhi::Format::RGBA8Unorm,
                                                                          .mip_level_count = 1, .base_array_layer = layer, .array_layer_count = 1});
            if (!view) return Failure{"layer view"};
            layer_views.push_back(*view);
        }
        if (!array_view) return Failure{"array view"};

        Renderer::RenderGraph graph;
        graph.set_view_count(2);
        const auto target = graph.import_texture(Renderer::RenderGraphImportedTextureDesc{
            .texture = *texture, .default_view = *array_view, .layer_views = layer_views, .format = rhi::Format::RGBA8Unorm, .extent = {kSize, kSize, 2},
            .usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc | rhi::TextureUsage::Sampled,
            .final_layout = rhi::TextureLayout::TransferSrc, .final_stage = rhi::PipelineStage::Transfer, .final_access = rhi::AccessFlags::TransferRead,
            .label = "graph views probe"});
        const rhi::Viewport viewport{.x = 0.0f, .y = 0.0f, .width = static_cast<f32>(kSize), .height = static_cast<f32>(kSize), .min_depth = 0.0f, .max_depth = 1.0f};
        std::vector<u32> seen_views;
        graph.add_render_pass("multiview triangle")
            .add_color_attachment(Renderer::RenderGraphColorAttachmentDesc{.texture = target, .load_op = rhi::LoadOp::Clear, .store_op = rhi::StoreOp::Store})
            .set_render_area(rhi::Rect2D{0, 0, kSize, kSize})
            .set_view_mode(Renderer::RenderGraphViewMode::Multiview)
            .set_execute([&](Renderer::RenderGraphContext &context) -> Core::RendererResult {
                context.render_pass().set_pipeline(*multiview_pipeline);
                context.render_pass().set_viewport(viewport);
                context.render_pass().set_scissor(rhi::Rect2D{0, 0, kSize, kSize});
                context.render_pass().draw(rhi::DrawArgs{.vertex_count = 3, .instance_count = 1, .first_vertex = 0, .first_instance = 0});
                return {};
            });
        graph.add_render_pass("per-view band")
            .add_color_attachment(Renderer::RenderGraphColorAttachmentDesc{.texture = target, .load_op = rhi::LoadOp::Load, .store_op = rhi::StoreOp::Store})
            .set_render_area(rhi::Rect2D{0, 0, kSize, kSize})
            .set_view_mode(Renderer::RenderGraphViewMode::PerView)
            .set_execute([&](Renderer::RenderGraphContext &context) -> Core::RendererResult {
                const u32 view = context.view_index();
                seen_views.push_back(view);
                // The pass's own work depends on its view only through view_index(): view 0 fills the lower-left quadrant, view 1 the lower-right.
                context.render_pass().set_pipeline(*band_pipeline);
                context.render_pass().set_viewport(viewport);
                context.render_pass().set_scissor(rhi::Rect2D{static_cast<i32>(view * kSize / 2), static_cast<i32>(kSize / 2), kSize / 2, kSize / 2});
                context.render_pass().draw(rhi::DrawArgs{.vertex_count = 3, .instance_count = 1, .first_vertex = 0, .first_instance = 0});
                return {};
            });
        graph.mark_output(target);

        const u64 bytes = static_cast<u64>(kSize) * kSize * 4 * 2;
        auto readback = h.device.create_buffer(rhi::BufferDesc{.size = bytes, .usage = rhi::BufferUsage::TransferDst, .memory = rhi::MemoryLocation::HostReadback, .label = "graph views pixels"});
        auto encoder = h.device.create_command_encoder(rhi::CommandEncoderDesc{.label = "graph views"});
        if (!readback || !encoder) return Failure{"readback buffer or encoder"};
        if (auto executed = graph.execute(h.device, **encoder, rhi::QuerySetHandle{}, nullptr, nullptr); !executed) return Failure{"graph execute: " + std::string{std::string_view{executed.error().message}}};
        (*encoder)->copy_texture_to_buffer(*texture, *readback, rhi::BufferTextureCopy{.array_layer_count = 2, .texture_extent = {kSize, kSize, 1}});
        std::vector<u8> pixels;
        if (!submit_and_wait(h, **encoder, error)) return Failure{error};
        if (auto mapped = h.device.map_buffer(*readback)) {
            pixels.assign(reinterpret_cast<const u8 *>(mapped->data()), reinterpret_cast<const u8 *>(mapped->data()) + bytes);
            h.device.unmap_buffer(*readback);
        } else {
            return Failure{"map the pixel readback"};
        }
        h.device.destroy_buffer(*readback);

        if (seen_views != std::vector<u32>{0u, 1u}) return Failure{"the per-view pass must run once for view 0 and once for view 1"};
        const auto expect = [&](u32 layer, u32 x, u32 y, int r, int g, int b, const char *what) -> std::optional<Failure> {
            const Pixel p = at(pixels, x, y, layer);
            if (near(p.r, r, 40) && near(p.g, g, 40) && near(p.b, b, 40)) return std::nullopt;
            return Failure{std::string{what} + ": layer " + std::to_string(layer) + " pixel (" + std::to_string(x) + "," + std::to_string(y) + ") is rgb(" + std::to_string(p.r) + "," +
                           std::to_string(p.g) + "," + std::to_string(p.b) + "), expected rgb(" + std::to_string(r) + "," + std::to_string(g) + "," + std::to_string(b) + ")"};
        };
        // The multiview pass drew both layers (red upper-left half / green upper-right half) ...
        if (auto f = expect(0, 2, 5, 255, 0, 0, "multiview pass, view 0")) return f;
        if (auto f = expect(1, 13, 5, 0, 255, 0, "multiview pass, view 1")) return f;
        if (auto f = expect(0, 13, 5, 0, 0, 0, "multiview pass leaves the far half of view 0 clear")) return f;
        if (auto f = expect(1, 2, 5, 0, 0, 0, "multiview pass leaves the far half of view 1 clear")) return f;
        // ... and the per-view pass painted each layer's own quadrant blue, once per view, on top (Load kept what the first pass drew).
        if (auto f = expect(0, 2, 12, 0, 0, 255, "per-view pass, view 0 quadrant")) return f;
        if (auto f = expect(1, 13, 12, 0, 0, 255, "per-view pass, view 1 quadrant")) return f;
        if (auto f = expect(0, 13, 12, 0, 0, 0, "per-view pass must not touch the other view's quadrant (view 0)")) return f;
        if (auto f = expect(1, 2, 12, 0, 0, 0, "per-view pass must not touch the other view's quadrant (view 1)")) return f;
        return std::nullopt;
    }

    struct NamedProbe {
        const char *name;
        std::optional<Failure> (*run)(Harness &);
    };

    const NamedProbe kProbes[] = {
        {"clip space +Y up, origin top-left", probe_clip_orientation},
        {"multiview: one draw, two layers (SV_ViewID)", probe_multiview},
        {"render graph view modes: multiview pass + per-view pass", probe_render_graph_views},
        {"depth range 0..1 clipping and SV_InstanceID", probe_depth_range},
        {"depth test order", probe_depth_test_order},
        {"winding, front face and culling", probe_winding},
        {"viewport and scissor origin", probe_viewport_scissor},
        {"SV_Position and derivatives", probe_fragment_position_and_derivatives},
        {"sRGB render target encode", probe_srgb_target},
        {"alpha blending", probe_alpha_blend},
        {"multisample resolve", probe_msaa_resolve},
        {"render bundles", probe_render_bundle},
        {"dynamic cull state", probe_dynamic_cull_state},
        {"integer semantics", probe_integer_semantics},
        {"float semantics", probe_float_semantics},
        {"dispatch ids, atomics, shared memory", probe_dispatch_ids_and_atomics},
        {"push constants and uniform buffers", probe_push_and_uniform},
        {"texture upload origin and sampling", probe_texture_upload_and_sampling},
    };

    struct BackendRun {
        RHI::BackendType backend;
        const char *name;
        WindowManager::WindowGraphicsApi api;
    };

} // namespace

int main() {
    const BackendRun backends[] = {
        {RHI::BackendType::Vulkan, "Vulkan", WindowManager::WindowGraphicsApi::Vulkan},
        {RHI::BackendType::D3D12, "D3D12", WindowManager::WindowGraphicsApi::Direct3D},
        {RHI::BackendType::Metal, "Metal", WindowManager::WindowGraphicsApi::Metal},
        {RHI::BackendType::WebGpu, "WebGpu", WindowManager::WindowGraphicsApi::WebGPU},
    };
    std::string only;
    if (const char *filter = std::getenv("STURDY_CONFORMANCE_BACKENDS")) only = filter;

    WindowManager::WindowManager window_manager;
    int failures = 0;
    int ran = 0;
    for (const BackendRun &backend : backends) {
        if (!only.empty() && only.find(backend.name) == std::string::npos) continue;
        WindowManager::WindowConfig window_config{};
        window_config.title = "BackendConformanceGpuTest";
        window_config.extent = {64, 64};
        window_config.visible = false;
        window_config.graphics_api = backend.api;
        auto window_id = window_manager.spawn_window<WindowManager::SDL3::SDL3Window>(window_config);
        if (!window_id) {
            std::cout << "[" << backend.name << "] SKIP: could not create a window\n";
            continue;
        }
        Renderer::Renderer renderer;
        std::string skip_reason;
        auto initialized = window_manager.with_window(*window_id, [&](WindowManager::Window &window) {
            Core::RendererCreateInfo info{};
            info.backend = backend.backend;
            info.app_name = "BackendConformanceGpuTest";
            info.window = &window;
            auto surface = renderer.initialize(info);
            if (!surface) {
                skip_reason = surface.error().message;
                return false;
            }
            return true;
        });
        if (!initialized || !*initialized) {
            std::cout << "[" << backend.name << "] SKIP: not available here (" << skip_reason << ")\n";
            continue;
        }
        RHI::RhiDevice &device = *renderer.rhi_device();
        auto target = Renderer::shader_target_for_device(device);
        if (!target) {
            std::cout << "[" << backend.name << "] SKIP: no shader target\n";
            continue;
        }
        ++ran;
        Harness harness{device, *target};
        std::cout << "[" << backend.name << "] " << device.adapter_info().name << "\n";
        {
            // What the backend turned on by asking for everything the hardware has (informational: a feature the hardware lacks is just absent).
            std::string enabled;
            for (const RHI::Feature feature : {RHI::Feature::DynamicRendering, RHI::Feature::BindlessResources, RHI::Feature::MeshShader,
                                               RHI::Feature::SubgroupOperations, RHI::Feature::ImageCubeArray, RHI::Feature::HostQueryReset,
                                               RHI::Feature::DrawIndirectCount, RHI::Feature::MultiDrawIndirect, RHI::Feature::IndependentBlend,
                                               RHI::Feature::Multiview, RHI::Feature::ExtendedDynamicState, RHI::Feature::ShaderFloat16,
                                               RHI::Feature::ShaderInt64, RHI::Feature::SampleRateShading, RHI::Feature::SwapchainMaintenance}) {
                if (device.is_enabled(feature)) {
                    enabled += std::string{enabled.empty() ? "" : ", "} + RHI::feature_name(feature);
                }
            }
            std::cout << "  enabled fast paths: " << (enabled.empty() ? "none" : enabled) << "\n";
        }
        for (const NamedProbe &probe : kProbes) {
            const auto failure = probe.run(harness);
            if (failure && failure->message.rfind("SKIP", 0) == 0) {
                std::cout << "  skip  " << probe.name << ": " << failure->message.substr(5) << "\n";
            } else if (failure) {
                ++failures;
                std::cout << "  FAIL  " << probe.name << ": " << failure->message << "\n";
            } else {
                std::cout << "  ok    " << probe.name << "\n";
            }
        }
    }
    if (ran == 0) {
        std::cout << "SKIP: no graphics backend could start\n";
        return 0;
    }
    std::cout << (failures == 0 ? "all probes agree with the CPU on every backend that ran\n" : "backend deviations found\n");
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
