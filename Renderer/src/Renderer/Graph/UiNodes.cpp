#include <Renderer/Graph/UiNodes.hpp>

#include <format>

#include <Renderer/FrameUpload.hpp>
#include <Renderer/RendererModule.hpp>

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/mat4x4.hpp>

namespace SFT::Renderer::Graph {

    namespace {

        struct PanelConstants {
            glm::mat4 inverse_view_projection;
            glm::mat4 view_projection;
            glm::vec4 camera_position;
            glm::vec4 origin;
            glm::vec4 u_axis;
            glm::vec4 v_axis;
            glm::uvec4 extent;
            glm::vec4 tint;
        };

        [[nodiscard]] glm::vec3 vec3_of(const PropertyBag &config, const ustr &key, glm::vec3 fallback) {
            const PropertyValue *value = config.find(key);
            if (value == nullptr || !std::holds_alternative<std::vector<f64>>(*value)) return fallback;
            const auto &v = std::get<std::vector<f64>>(*value);
            if (v.size() < 3) return fallback;
            return glm::vec3{static_cast<f32>(v[0]), static_cast<f32>(v[1]), static_cast<f32>(v[2])};
        }

        [[nodiscard]] NodeResult error(NodeError::Code code, UString message) { return std::unexpected(NodeError{code, std::move(message)}); }

        [[nodiscard]] PipelineRequest panel_request() {
            return make_compute_kernel_request("ui_world_panel", ComputeKernelPayload{.shader_path = "Shaders/ui_world_panel.slang", .module_name = "ui_world_panel", .entry_point = "panelMain",
                                                                                      .label = "ui world panel"});
        }

        [[nodiscard]] bool reversed_depth(const CameraView &camera) {
            const auto depth_at = [&](f32 distance) {
                const glm::vec4 clip = camera.projection * glm::vec4{0.0f, 0.0f, -distance, 1.0f};
                return clip.z / clip.w;
            };
            return depth_at(camera.near_plane) > depth_at(camera.far_plane);
        }

    } // namespace

    void UiLayerSources::set(UString name, UiOverlayProvider provider) {
        auto guard = providers_.lock();
        (*guard)[std::move(name)] = std::move(provider);
    }
    void UiLayerSources::remove(const ustr &name) {
        auto guard = providers_.lock();
        guard->erase(UString{name});
    }
    UiOverlayProvider UiLayerSources::find(const ustr &name) const {
        auto guard = providers_.lock();
        const auto it = guard->find(UString{name});
        return it == guard->end() ? UiOverlayProvider{} : it->second;
    }

    PropertyBag world_panel_config(const WorldPanelGeometry &g, f64 opacity) {
        PropertyBag bag;
        bag.set("origin", std::vector<f64>{g.origin.x, g.origin.y, g.origin.z});
        bag.set("u", std::vector<f64>{g.u.x, g.u.y, g.u.z});
        bag.set("v", std::vector<f64>{g.v.x, g.v.y, g.v.z});
        bag.set("opacity", opacity);
        return bag;
    }

    void register_ui_nodes(NodeRegistry &registry, std::shared_ptr<UiLayerSources> sources) {
        // ---- a UI drawn into a graph texture ----
        registry.register_type(std::make_shared<FunctionNodeType>(
            "ui.layer",
            [](NodeDecl &decl, const PropertyBag &config) {
                decl.kind = NodeKind::Graphics;
                PinDecl out;
                out.name = "out";
                out.direction = PinDirection::Output;
                out.access = AccessKind::ColorAttachmentWrite;
                const bool hdr = config.get_string("format", "rgba16f") != "rgba8";
                out.resource = ResourceDesc::texture_2d(hdr ? RHI::Format::RGBA16Float : RHI::Format::RGBA8Unorm, static_cast<u32>(std::max<i64>(config.get_int("width", 0), 1)),
                                                        static_cast<u32>(std::max<i64>(config.get_int("height", 0), 1)),
                                                        RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferSrc);
                if (config.get_int("width", 0) <= 0 || config.get_int("height", 0) <= 0) out.resource.texture.size_source = config.get_string("size_source", "frame.presentation");
                decl.pins.push_back(std::move(out));
            },
            [sources](ExecuteContext &ctx) -> NodeResult {
                auto &lc = *ctx.backend_as<LoweringContext>();
                if (lc.frame == nullptr) return error(NodeError::Code::Unsupported, "ui.layer draws through the frame's UI machinery and needs a frame host");
                const UString source = ctx.config->get_string("source");
                const UiOverlayProvider provider = sources->find(source);
                if (!provider) return error(NodeError::Code::InvalidInput, std::format("no UI layer source named '{}'", source));
                const ResolvedPin *out = ctx.pin("out");
                if (out == nullptr || !out->connected) return {};
                const RHI::Extent3D size = out->desc.texture.extent;
                const Core::Extent2D extent{size.width, size.height};
                const std::vector<OverlayPass> overlays = provider(*lc.frame, extent);
                const Core::RendererResult drawn = add_overlays_to_target(*lc.frame, overlays, lc.texture(ctx, "out"), extent, out->desc.texture.format, true);
                if (!drawn) return error(NodeError::Code::Failed, drawn.error().message);
                return {};
            }));

        // ---- a UI texture placed in the scene ----
        registry.register_type(std::make_shared<FunctionNodeType>(
            "ui.world_panel",
            [](NodeDecl &decl, const PropertyBag &) {
                decl.kind = NodeKind::Compute;
                decl.missing_shader = MissingShaderPolicy::Skip;
                for (const char *name : {"scene", "depth", "ui"}) {
                    PinDecl in;
                    in.name = name;
                    in.direction = PinDirection::Input;
                    in.access = AccessKind::SampledRead;
                    decl.pins.push_back(std::move(in));
                }
                PinDecl out;
                out.name = "out";
                out.direction = PinDirection::Output;
                out.access = AccessKind::StorageWrite;
                out.resource = ResourceDesc::texture_2d(RHI::Format::RGBA16Float, 1, 1,
                                                        RHI::TextureUsage::Storage | RHI::TextureUsage::Sampled | RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::TransferSrc |
                                                            RHI::TextureUsage::TransferDst);
                out.resource.texture.size_source = "frame.render";
                decl.pins.push_back(std::move(out));
                PipelineRequirement requirement;
                requirement.key = panel_request().identity.key();
                requirement.logical_name = "ui_world_panel";
                decl.pipelines.push_back(std::move(requirement));
            },
            [](ExecuteContext &ctx) -> NodeResult {
                auto &lc = *ctx.backend_as<LoweringContext>();
                if (lc.frame == nullptr || ctx.service == nullptr || ctx.pipelines.empty()) return error(NodeError::Code::Unsupported, "ui.world_panel needs a frame host with a pipeline service");
                FrameBuildContext &frame = *lc.frame;
                if (frame.transient_buffers == nullptr) return error(NodeError::Code::Unsupported, "the frame has no transient buffer pool");
                const ComputeKernelId *kernel = compute_kernel_of(ctx.service->get(ctx.pipelines.front()));
                if (kernel == nullptr) return error(NodeError::Code::ShaderUnavailable, "the world panel kernel is not ready");
                const PropertyBag &c = *ctx.config;

                PanelConstants constants{};
                constants.view_projection = frame.view_projection;
                constants.inverse_view_projection = glm::inverse(frame.view_projection);
                constants.camera_position = glm::vec4{frame.camera.world_position, 1.0f};
                constants.origin = glm::vec4{vec3_of(c, "origin", glm::vec3{0.0f}), 0.0f};
                constants.u_axis = glm::vec4{vec3_of(c, "u", glm::vec3{1.0f, 0.0f, 0.0f}), static_cast<f32>(c.get_float("opacity", 1.0))};
                constants.v_axis = glm::vec4{vec3_of(c, "v", glm::vec3{0.0f, -1.0f, 0.0f}), static_cast<f32>(c.get_float("depth_bias", 2.0e-5))};
                const Core::Extent2D extent = frame.module.render_extent;
                const u32 flags = (reversed_depth(frame.camera) ? 1u : 0u) | (c.get_bool("double_sided") ? 2u : 0u) | (c.get_bool("premultiplied") ? 4u : 0u);
                constants.extent = glm::uvec4{extent.x, extent.y, flags, std::bit_cast<u32>(static_cast<f32>(c.get_float("curvature", 0.0)))};
                constants.tint = glm::vec4{vec3_of(c, "tint", glm::vec3{1.0f}), static_cast<f32>(c.get_float("brightness", 1.0))};
                auto buffer = upload_transient_buffer(frame.device, *frame.transient_buffers, RHI::BufferUsage::Uniform, std::as_bytes(std::span<const PanelConstants>{&constants, 1}), "ui world panel");
                if (!buffer) return error(NodeError::Code::AllocationFailed, buffer.error().message);

                const RenderGraphTextureHandle scene = lc.texture(ctx, "scene"), depth = lc.texture(ctx, "depth"), ui = lc.texture(ctx, "ui"), out = lc.texture(ctx, "out");
                if (!scene || !depth || !ui || !out) return error(NodeError::Code::InvalidInput, "ui.world_panel needs scene, depth, ui and out");
                const RHI::BufferHandle constants_buffer = *buffer;
                const ComputeKernelId kernel_id = *kernel;
                SFT::Renderer::Renderer *renderer = &frame.renderer;
                const UString pass_label = LoweringContext::label(ctx);
                lc.graph.add_compute_pass(pass_label)
                    .add_sampled_texture(scene)
                    .add_sampled_texture(depth)
                    .add_sampled_texture(ui)
                    .add_storage_texture(RenderGraphStorageTextureAccessDesc{.texture = out, .read = false, .write = true})
                    .set_execute([renderer, &lc, kernel_id, constants_buffer, scene, depth, ui, out, extent](RenderGraphComputeContext &cc) -> Core::RendererResult {
                        std::vector<RHI::BindGroupHandle> groups;
                        const ComputeBufferBinding buffers[] = {{.name = "panel", .buffer = constants_buffer, .size = sizeof(PanelConstants)}};
                        const ComputeBinding bindings[] = {{"sceneColor", cc.texture(scene).default_view},
                                                           {"sceneDepth", cc.texture(depth).default_view},
                                                           {"panelColor", cc.texture(ui).default_view},
                                                           {"colorOut", cc.texture(out).default_view}};
                        const Core::RendererResult result = renderer->record_compute_kernel(cc.compute_pass(), kernel_id, bindings, {}, glm::uvec3{(extent.x + 7u) / 8u, (extent.y + 7u) / 8u, 1u}, groups, buffers);
                        lc.adopt(std::move(groups));
                        return result;
                    });
                return {};
            },
            [](PrepareContext &ctx, const PropertyBag &) -> NodeResult {
                if (ctx.pipelines != nullptr) (void)ctx.pipelines->request(panel_request());
                return {};
            }));
    }

} // namespace SFT::Renderer::Graph
