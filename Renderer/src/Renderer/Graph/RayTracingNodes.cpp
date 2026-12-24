#include <Renderer/Graph/RayTracingNodes.hpp>

#include <Renderer/Graph/KernelPipelines.hpp>
#include <Renderer/RendererModule.hpp>

#include <algorithm>
#include <cstring>

namespace SFT::Renderer::Graph {

    namespace {

        [[nodiscard]] NodeResult error(NodeError::Code code, UString message) { return std::unexpected(NodeError{code, std::move(message)}); }

        /// Geometry and ranges a build refers to, kept alive until the pass has recorded.
        struct BuildStorage {
            RHI::AccelerationStructureGeometryDesc geometry;
            RHI::AccelerationStructureBuildRangeInfo range;
            RHI::AccelerationStructureBuildDesc build;
        };

        [[nodiscard]] u64 scratch_alignment(RHI::RhiDevice &device) { return std::max<u64>(device.feature_properties().ray_tracing.min_acceleration_structure_scratch_offset_alignment, 1u); }

        /// Creates the scratch buffer for `sizes` and points `build` at it. The buffer is adopted by the lowering context (freed when the GPU is done).
        [[nodiscard]] NodeResult attach_scratch(LoweringContext &lc, RHI::AccelerationStructureBuildDesc &build, const RHI::AccelerationStructureBuildSizes &sizes) {
            RHI::RhiDevice &device = lc.device;
            const u64 alignment = scratch_alignment(device);
            auto scratch = device.create_buffer(RHI::BufferDesc{.size = sizes.build_scratch_size + alignment, .usage = RHI::BufferUsage::AccelerationStructureScratch, .memory = RHI::MemoryLocation::DeviceLocal,
                                                                .label = "graph acceleration structure scratch"});
            if (!scratch) return error(NodeError::Code::AllocationFailed, scratch.error().message);
            lc.adopt(*scratch);
            auto address = device.buffer_device_address(*scratch);
            if (!address) return error(NodeError::Code::Failed, address.error().message);
            build.scratch_buffer = *scratch;
            build.scratch_offset = ((*address + alignment - 1u) / alignment) * alignment - *address;
            return {};
        }

        PinDecl structure_pin(const char *name, PinDirection direction, bool top_level, u64 size, bool multi = false) {
            PinDecl pin;
            pin.name = name;
            pin.direction = direction;
            pin.type = "acceleration_structure";
            pin.multi = multi;
            pin.access = direction == PinDirection::Output ? AccessKind::AccelerationStructureBuild : AccessKind::AccelerationStructureRead;
            if (direction == PinDirection::Output) pin.resource = ResourceDesc::acceleration_structure(top_level, size);
            return pin;
        }

        /// After a build the structure's memory is visible to later passes on any stage.
        void barrier_after_build(RHI::CommandEncoder &encoder) {
            const RHI::GlobalBarrier barrier{.src_stage = RHI::PipelineStage::AccelerationStructureBuild,
                                             .src_access = RHI::AccessFlags::AccelerationStructureWrite,
                                             .dst_stage = RHI::PipelineStage::AllCommands,
                                             .dst_access = RHI::AccessFlags::AccelerationStructureRead | RHI::AccessFlags::ShaderRead};
            encoder.barrier(std::span<const RHI::GlobalBarrier>{&barrier, 1}, {}, {});
        }

    } // namespace

    std::expected<u64, UString> blas_size(RHI::RhiDevice &device, u32 vertex_count, u32 triangle_count, u32 vertex_stride, bool indexed) {
        if (!device.is_enabled(RHI::Feature::AccelerationStructures)) return std::unexpected(UString{"this device has no acceleration structure support"});
        (void)indexed;
        const RHI::AccelerationStructureGeometryDesc geometry{.type = RHI::AccelerationStructureGeometryType::Triangles,
                                                              .flags = RHI::AccelerationStructureGeometryFlags::Opaque,
                                                              .triangles = RHI::AccelerationStructureTrianglesDesc{.vertex_format = RHI::VertexFormat::Float32x3, .vertex_stride = vertex_stride,
                                                                                                                   .max_vertex = vertex_count > 0 ? vertex_count - 1 : 0, .index_format = RHI::IndexFormat::Uint32}};
        const RHI::AccelerationStructureBuildRangeInfo range{.primitive_count = triangle_count};
        const RHI::AccelerationStructureBuildDesc build{.type = RHI::AccelerationStructureType::BottomLevel, .flags = RHI::AccelerationStructureBuildFlags::PreferFastTrace,
                                                        .geometries = std::span<const RHI::AccelerationStructureGeometryDesc>{&geometry, 1},
                                                        .ranges = std::span<const RHI::AccelerationStructureBuildRangeInfo>{&range, 1}};
        auto sizes = device.acceleration_structure_build_sizes(build);
        if (!sizes) return std::unexpected(sizes.error().message);
        return sizes->acceleration_structure_size;
    }

    std::expected<u64, UString> tlas_size(RHI::RhiDevice &device, u32 instance_count) {
        if (!device.is_enabled(RHI::Feature::AccelerationStructures)) return std::unexpected(UString{"this device has no acceleration structure support"});
        const RHI::AccelerationStructureGeometryDesc geometry{.type = RHI::AccelerationStructureGeometryType::Instances, .flags = RHI::AccelerationStructureGeometryFlags::Opaque};
        const RHI::AccelerationStructureBuildRangeInfo range{.primitive_count = instance_count};
        const RHI::AccelerationStructureBuildDesc build{.type = RHI::AccelerationStructureType::TopLevel, .flags = RHI::AccelerationStructureBuildFlags::PreferFastTrace,
                                                        .geometries = std::span<const RHI::AccelerationStructureGeometryDesc>{&geometry, 1},
                                                        .ranges = std::span<const RHI::AccelerationStructureBuildRangeInfo>{&range, 1}};
        auto sizes = device.acceleration_structure_build_sizes(build);
        if (!sizes) return std::unexpected(sizes.error().message);
        return sizes->acceleration_structure_size;
    }

    namespace {

        PipelineRequest ray_query_request(const PropertyBag &c) {
            ComputeKernelPayload payload;
            payload.shader_path = c.get_string("shader_path");
            payload.module_name = c.get_string("module_name");
            payload.entry_point = c.get_string("entry_point", "computeMain");
            if (const UString source = c.get_string("source"); !source.empty()) payload.source = source;
            payload.label = "ray query " + payload.module_name;
            const UString logical_name = "rt_ray_query:" + payload.module_name;
            return make_compute_kernel_request(logical_name, std::move(payload));
        }

        PipelineRequest trace_rays_request(const PropertyBag &c) {
            RayTracingKernelPayload payload;
            payload.shader_path = c.get_string("shader_path");
            payload.module_name = c.get_string("module_name");
            payload.raygen = c.get_string("raygen", "rayGenMain");
            payload.miss = c.get_string("miss", "missMain");
            payload.closest_hit = c.get_string("closest_hit", "closestHitMain");
            payload.max_recursion_depth = static_cast<u32>(std::max<i64>(c.get_int("max_recursion_depth", 1), 1));
            if (const UString source = c.get_string("source"); !source.empty()) payload.source = source;
            payload.label = "trace rays " + payload.module_name;
            const UString logical_name = "rt_trace_rays:" + payload.module_name;
            return make_ray_tracing_kernel_request(logical_name, std::move(payload));
        }

        /// Ray-tracing shaders run in their own pipeline stage, which the graph's compute-stage barriers do not cover; fence around the trace.
        void barrier_around_trace(RHI::CommandEncoder &encoder, bool before) {
            const RHI::GlobalBarrier barrier = before ? RHI::GlobalBarrier{.src_stage = RHI::PipelineStage::AllCommands,
                                                                           .src_access = RHI::AccessFlags::MemoryWrite,
                                                                           .dst_stage = RHI::PipelineStage::RayTracingShader,
                                                                           .dst_access = RHI::AccessFlags::AccelerationStructureRead | RHI::AccessFlags::ShaderRead | RHI::AccessFlags::ShaderWrite}
                                                     : RHI::GlobalBarrier{.src_stage = RHI::PipelineStage::RayTracingShader,
                                                                          .src_access = RHI::AccessFlags::ShaderWrite,
                                                                          .dst_stage = RHI::PipelineStage::AllCommands,
                                                                          .dst_access = RHI::AccessFlags::MemoryRead | RHI::AccessFlags::ShaderRead};
            encoder.barrier(std::span<const RHI::GlobalBarrier>{&barrier, 1}, {}, {});
        }

    } // namespace

    void register_ray_tracing_nodes(NodeRegistry &registry) {
        // ---- a ray-tracing pipeline (ray generation + miss + closest hit) over a structure ----
        registry.register_type(std::make_shared<FunctionNodeType>(
            "rt.trace_rays",
            [](NodeDecl &decl, const PropertyBag &c) {
                decl.kind = NodeKind::RayTracing;
                decl.required_features = {"ray_tracing_pipeline"};
                decl.missing_shader = MissingShaderPolicy::Skip;
                decl.pins.push_back(structure_pin("tlas", PinDirection::Input, true, 0));
                PinDecl out;
                out.name = "result";
                out.direction = PinDirection::Output;
                out.access = AccessKind::StorageWrite;
                out.exported = c.get_bool("exported");
                out.resource = ResourceDesc::texture_2d(RHI::Format::RGBA32Float, static_cast<u32>(std::max<i64>(c.get_int("width", 1), 1)), static_cast<u32>(std::max<i64>(c.get_int("height", 1), 1)),
                                                        RHI::TextureUsage::Storage | RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferSrc);
                decl.pins.push_back(std::move(out));
                PipelineRequirement requirement;
                requirement.key = trace_rays_request(c).identity.key();
                requirement.logical_name = "rt_trace_rays:" + c.get_string("module_name");
                decl.pipelines.push_back(std::move(requirement));
            },
            [](ExecuteContext &ctx) -> NodeResult {
                auto &lc = *ctx.backend_as<LoweringContext>();
                const PropertyBag &c = *ctx.config;
                if (lc.renderer == nullptr || ctx.service == nullptr || ctx.pipelines.empty()) return error(NodeError::Code::Unsupported, "rt.trace_rays needs a renderer and a pipeline service");
                const RayTracingKernelId *kernel = ray_tracing_kernel_of(ctx.service->get(ctx.pipelines.front()));
                if (kernel == nullptr) return error(NodeError::Code::ShaderUnavailable, "the ray-tracing pipeline is not ready");
                const RHI::AccelerationStructureHandle structure = lc.acceleration_structure(ctx, "tlas");
                const RenderGraphBufferHandle token = lc.buffer(ctx, "tlas");
                const RenderGraphTextureHandle result = lc.texture(ctx, "result");
                if (!structure || !token || !result) return error(NodeError::Code::InvalidInput, "rt.trace_rays needs a structure and its output");
                const u32 width = static_cast<u32>(std::max<i64>(c.get_int("width", 1), 1)), height = static_cast<u32>(std::max<i64>(c.get_int("height", 1), 1));
                const UString structure_name = c.get_string("structure_binding", "scene"), output_name = c.get_string("output_binding", "result");
                Renderer *renderer = lc.renderer;
                const RayTracingKernelId kernel_id = *kernel;
                const UString label = LoweringContext::label(ctx);
                lc.graph.add_compute_pass(label)
                    .add_buffer(RenderGraphBufferAccessDesc{.buffer = token, .stages = RHI::PipelineStage::ComputeShader, .access = RHI::AccessFlags::AccelerationStructureRead, .read = true, .write = false})
                    .add_storage_texture(RenderGraphStorageTextureAccessDesc{.texture = result, .read = false, .write = true})
                    .set_raw_encoder()
                    .set_execute([renderer, &lc, kernel_id, structure, result, structure_name, output_name, width, height](RenderGraphComputeContext &cc) -> Core::RendererResult {
                        std::vector<RHI::BindGroupHandle> groups;
                        const ComputeBinding bindings[] = {{output_name, cc.texture(result).default_view}};
                        const ComputeAccelerationStructureBinding structures[] = {{structure_name, structure}};
                        barrier_around_trace(cc.command_encoder(), true);
                        const Core::RendererResult r = renderer->record_ray_tracing_kernel(cc.command_encoder(), kernel_id, bindings, {}, glm::uvec3{width, height, 1u}, groups, {}, structures);
                        barrier_around_trace(cc.command_encoder(), false);
                        lc.adopt(std::move(groups));
                        return r;
                    });
                return {};
            },
            [](PrepareContext &ctx, const PropertyBag &c) -> NodeResult {
                if (ctx.pipelines != nullptr) (void)ctx.pipelines->request(trace_rays_request(c));
                return {};
            }));

        // ---- a ray-query compute kernel over a structure ----
        registry.register_type(std::make_shared<FunctionNodeType>(
            "rt.ray_query",
            [](NodeDecl &decl, const PropertyBag &c) {
                decl.kind = NodeKind::Compute;
                decl.required_features = {"ray_query"};
                decl.missing_shader = MissingShaderPolicy::Skip;
                decl.pins.push_back(structure_pin("tlas", PinDirection::Input, true, 0));
                PinDecl out;
                out.name = "result";
                out.direction = PinDirection::Output;
                out.access = AccessKind::StorageWrite;
                out.exported = c.get_bool("exported");
                out.resource = ResourceDesc::texture_2d(RHI::Format::RGBA32Float, static_cast<u32>(std::max<i64>(c.get_int("width", 1), 1)), static_cast<u32>(std::max<i64>(c.get_int("height", 1), 1)),
                                                        RHI::TextureUsage::Storage | RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferSrc);
                decl.pins.push_back(std::move(out));
                PipelineRequirement requirement;
                requirement.key = ray_query_request(c).identity.key();
                requirement.logical_name = "rt_ray_query:" + c.get_string("module_name");
                decl.pipelines.push_back(std::move(requirement));
            },
            [](ExecuteContext &ctx) -> NodeResult {
                auto &lc = *ctx.backend_as<LoweringContext>();
                const PropertyBag &c = *ctx.config;
                if (lc.renderer == nullptr || ctx.service == nullptr || ctx.pipelines.empty()) return error(NodeError::Code::Unsupported, "rt.ray_query needs a renderer and a pipeline service");
                const ComputeKernelId *kernel = compute_kernel_of(ctx.service->get(ctx.pipelines.front()));
                if (kernel == nullptr) return error(NodeError::Code::ShaderUnavailable, "the ray query kernel is not ready");
                const RHI::AccelerationStructureHandle structure = lc.acceleration_structure(ctx, "tlas");
                const RenderGraphBufferHandle token = lc.buffer(ctx, "tlas");
                const RenderGraphTextureHandle result = lc.texture(ctx, "result");
                if (!structure || !token || !result) return error(NodeError::Code::InvalidInput, "rt.ray_query needs a structure and its output");
                const u32 width = static_cast<u32>(std::max<i64>(c.get_int("width", 1), 1)), height = static_cast<u32>(std::max<i64>(c.get_int("height", 1), 1));
                const u32 group = static_cast<u32>(std::max<i64>(c.get_int("group_size", 8), 1));
                const UString structure_name = c.get_string("structure_binding", "scene"), output_name = c.get_string("output_binding", "result");
                Renderer *renderer = lc.renderer;
                const ComputeKernelId kernel_id = *kernel;
                const UString label = LoweringContext::label(ctx);
                lc.graph.add_compute_pass(label)
                    .add_buffer(RenderGraphBufferAccessDesc{.buffer = token, .stages = RHI::PipelineStage::ComputeShader, .access = RHI::AccessFlags::AccelerationStructureRead, .read = true, .write = false})
                    .add_storage_texture(RenderGraphStorageTextureAccessDesc{.texture = result, .read = false, .write = true})
                    .set_execute([renderer, &lc, kernel_id, structure, result, structure_name, output_name, width, height, group](RenderGraphComputeContext &cc) -> Core::RendererResult {
                        std::vector<RHI::BindGroupHandle> groups;
                        const ComputeBinding bindings[] = {{output_name, cc.texture(result).default_view}};
                        const ComputeAccelerationStructureBinding structures[] = {{structure_name, structure}};
                        const Core::RendererResult r = renderer->record_compute_kernel(cc.compute_pass(), kernel_id, bindings, {}, glm::uvec3{(width + group - 1) / group, (height + group - 1) / group, 1u}, groups, {}, structures);
                        lc.adopt(std::move(groups));
                        return r;
                    });
                return {};
            },
            [](PrepareContext &ctx, const PropertyBag &c) -> NodeResult {
                if (ctx.pipelines != nullptr) (void)ctx.pipelines->request(ray_query_request(c));
                return {};
            }));

        // ---- bottom level: triangles -> structure ----
        registry.register_type(std::make_shared<FunctionNodeType>(
            "rt.blas_build",
            [](NodeDecl &decl, const PropertyBag &config) {
                decl.kind = NodeKind::RayTracing;
                decl.required_features = {"acceleration_structures"};
                PinDecl vertices;
                vertices.name = "vertices";
                vertices.direction = PinDirection::Input;
                vertices.type = "buffer";
                vertices.access = AccessKind::VertexIndexRead;
                decl.pins.push_back(std::move(vertices));
                if (config.get_bool("indexed", true)) {
                    PinDecl indices;
                    indices.name = "indices";
                    indices.direction = PinDirection::Input;
                    indices.type = "buffer";
                    indices.access = AccessKind::VertexIndexRead;
                    decl.pins.push_back(std::move(indices));
                }
                decl.pins.push_back(structure_pin("blas", PinDirection::Output, false, static_cast<u64>(std::max<i64>(config.get_int("size", 0), 0))));
            },
            [](ExecuteContext &ctx) -> NodeResult {
                auto &lc = *ctx.backend_as<LoweringContext>();
                const PropertyBag &c = *ctx.config;
                const bool indexed = c.get_bool("indexed", true);
                const RenderGraphBufferHandle vertex_token = lc.buffer(ctx, "vertices");
                const RenderGraphBufferHandle index_token = indexed ? lc.buffer(ctx, "indices") : RenderGraphBufferHandle{};
                const RenderGraphBufferHandle out_token = lc.buffer(ctx, "blas");
                const RHI::AccelerationStructureHandle structure = lc.acceleration_structure(ctx, "blas");
                const RenderGraphBufferAccess vertices = lc.graph.buffer_access(vertex_token);
                const RenderGraphBufferAccess indices = indexed ? lc.graph.buffer_access(index_token) : RenderGraphBufferAccess{};
                if (!structure || !out_token || !vertices) return error(NodeError::Code::InvalidInput, "rt.blas_build needs vertices and its output structure");

                auto storage = std::make_shared<BuildStorage>();
                const u32 stride = static_cast<u32>(c.get_int("vertex_stride", 12));
                const u32 vertex_count = static_cast<u32>(c.get_int("vertex_count", 0));
                storage->geometry = RHI::AccelerationStructureGeometryDesc{
                    .type = RHI::AccelerationStructureGeometryType::Triangles,
                    .flags = RHI::AccelerationStructureGeometryFlags::Opaque,
                    .triangles = RHI::AccelerationStructureTrianglesDesc{.vertex_buffer = vertices.buffer, .vertex_offset = static_cast<u64>(c.get_int("vertex_offset", 0)),
                                                                         .vertex_format = RHI::VertexFormat::Float32x3, .vertex_stride = stride, .max_vertex = vertex_count > 0 ? vertex_count - 1 : 0,
                                                                         .index_buffer = indices.buffer, .index_format = RHI::IndexFormat::Uint32}};
                storage->range = RHI::AccelerationStructureBuildRangeInfo{.primitive_count = static_cast<u32>(c.get_int("triangle_count", 0))};
                storage->build = RHI::AccelerationStructureBuildDesc{.type = RHI::AccelerationStructureType::BottomLevel, .flags = RHI::AccelerationStructureBuildFlags::PreferFastTrace,
                                                                     .dst = structure, .geometries = std::span<const RHI::AccelerationStructureGeometryDesc>{&storage->geometry, 1},
                                                                     .ranges = std::span<const RHI::AccelerationStructureBuildRangeInfo>{&storage->range, 1}};
                auto sizes = lc.device.acceleration_structure_build_sizes(storage->build);
                if (!sizes) return error(NodeError::Code::Failed, sizes.error().message);
                if (NodeResult scratch = attach_scratch(lc, storage->build, *sizes); !scratch) return scratch;

                const UString label = LoweringContext::label(ctx);
                auto &pass = lc.graph.add_compute_pass(label);
                // A pass whose only outputs are buffers is otherwise culled by the RenderGraph; the node already is live.
                pass.set_raw_encoder(true).set_side_effect(true);
                pass.add_buffer(RenderGraphBufferAccessDesc{.buffer = vertex_token, .stages = RHI::PipelineStage::AccelerationStructureBuild, .access = RHI::AccessFlags::ShaderRead, .read = true, .write = false});
                if (indexed) pass.add_buffer(RenderGraphBufferAccessDesc{.buffer = index_token, .stages = RHI::PipelineStage::AccelerationStructureBuild, .access = RHI::AccessFlags::ShaderRead, .read = true, .write = false});
                pass.add_buffer(RenderGraphBufferAccessDesc{.buffer = out_token, .stages = RHI::PipelineStage::AccelerationStructureBuild, .access = RHI::AccessFlags::AccelerationStructureWrite, .read = false, .write = true});
                pass.set_execute([storage](RenderGraphComputeContext &cc) -> Core::RendererResult {
                    cc.command_encoder().build_acceleration_structures(std::span<const RHI::AccelerationStructureBuildDesc>{&storage->build, 1});
                    barrier_after_build(cc.command_encoder());
                    return {};
                });
                return {};
            }));

        // ---- top level: instances of bottom-level structures -> structure ----
        registry.register_type(std::make_shared<FunctionNodeType>(
            "rt.tlas_build",
            [](NodeDecl &decl, const PropertyBag &config) {
                decl.kind = NodeKind::RayTracing;
                decl.required_features = {"acceleration_structures"};
                decl.pins.push_back(structure_pin("blas", PinDirection::Input, false, 0, true));
                decl.pins.push_back(structure_pin("tlas", PinDirection::Output, true, static_cast<u64>(std::max<i64>(config.get_int("size", 0), 0))));
            },
            [](ExecuteContext &ctx) -> NodeResult {
                auto &lc = *ctx.backend_as<LoweringContext>();
                const PropertyBag &c = *ctx.config;
                const RenderGraphBufferHandle out_token = lc.buffer(ctx, "tlas");
                const RHI::AccelerationStructureHandle structure = lc.acceleration_structure(ctx, "tlas");
                if (!structure || !out_token) return error(NodeError::Code::InvalidInput, "rt.tlas_build needs its output structure");

                // One instance per connected input, with the transform from the configuration.
                std::vector<RHI::AccelerationStructureInstance> instances;
                std::vector<RenderGraphBufferHandle> input_tokens;
                std::vector<f64> transforms;
                if (const PropertyValue *t = c.find("transforms"); t != nullptr && std::holds_alternative<std::vector<f64>>(*t)) transforms = std::get<std::vector<f64>>(*t);
                u32 index = 0;
                for (const ResolvedPin &pin : ctx.pins) {
                    if (pin.name != "blas" || !pin.connected || pin.resource == ~0u) continue;
                    // The pin's structure and ordering token, by resource (several pins share a name, so address this one directly).
                    ExecuteContext single = ctx;
                    single.pins = std::span<const ResolvedPin>(&pin, 1);
                    const RHI::AccelerationStructureHandle blas = lc.acceleration_structure(single, "blas");
                    input_tokens.push_back(lc.buffer(single, "blas"));
                    auto address = lc.device.acceleration_structure_device_address(blas);
                    if (!address) return error(NodeError::Code::Failed, address.error().message);
                    RHI::AccelerationStructureInstance instance;
                    instance.acceleration_structure_device_address = *address;
                    instance.set_custom_index_and_mask(index, 0xff);
                    if (transforms.size() >= (static_cast<usize>(index) + 1) * 12) {
                        for (usize k = 0; k < 12; ++k) instance.transform[k] = static_cast<f32>(transforms[static_cast<usize>(index) * 12 + k]);
                    }
                    instances.push_back(instance);
                    ++index;
                }
                if (instances.empty()) return error(NodeError::Code::InvalidInput, "rt.tlas_build needs at least one bottom-level structure");

                auto instance_buffer = lc.device.create_buffer(RHI::BufferDesc{.size = instances.size() * sizeof(RHI::AccelerationStructureInstance),
                                                                              .usage = RHI::BufferUsage::AccelerationStructureInput, .memory = RHI::MemoryLocation::HostUpload,
                                                                              .label = "graph TLAS instances"});
                if (!instance_buffer) return error(NodeError::Code::AllocationFailed, instance_buffer.error().message);
                lc.adopt(*instance_buffer);
                if (auto wrote = lc.device.write_buffer(*instance_buffer, 0, std::as_bytes(std::span<const RHI::AccelerationStructureInstance>{instances})); !wrote) {
                    return error(NodeError::Code::Failed, wrote.error().message);
                }

                auto storage = std::make_shared<BuildStorage>();
                storage->geometry = RHI::AccelerationStructureGeometryDesc{.type = RHI::AccelerationStructureGeometryType::Instances, .flags = RHI::AccelerationStructureGeometryFlags::Opaque,
                                                                           .instances = RHI::AccelerationStructureInstancesDesc{.buffer = *instance_buffer}};
                storage->range = RHI::AccelerationStructureBuildRangeInfo{.primitive_count = static_cast<u32>(instances.size())};
                storage->build = RHI::AccelerationStructureBuildDesc{.type = RHI::AccelerationStructureType::TopLevel, .flags = RHI::AccelerationStructureBuildFlags::PreferFastTrace,
                                                                     .dst = structure, .geometries = std::span<const RHI::AccelerationStructureGeometryDesc>{&storage->geometry, 1},
                                                                     .ranges = std::span<const RHI::AccelerationStructureBuildRangeInfo>{&storage->range, 1}};
                auto sizes = lc.device.acceleration_structure_build_sizes(storage->build);
                if (!sizes) return error(NodeError::Code::Failed, sizes.error().message);
                if (NodeResult scratch = attach_scratch(lc, storage->build, *sizes); !scratch) return scratch;

                const UString label = LoweringContext::label(ctx);
                auto &pass = lc.graph.add_compute_pass(label);
                pass.set_raw_encoder(true).set_side_effect(true);
                for (const RenderGraphBufferHandle token : input_tokens) {
                    pass.add_buffer(RenderGraphBufferAccessDesc{.buffer = token, .stages = RHI::PipelineStage::AccelerationStructureBuild, .access = RHI::AccessFlags::AccelerationStructureRead, .read = true, .write = false});
                }
                pass.add_buffer(RenderGraphBufferAccessDesc{.buffer = out_token, .stages = RHI::PipelineStage::AccelerationStructureBuild, .access = RHI::AccessFlags::AccelerationStructureWrite, .read = false, .write = true});
                pass.set_execute([storage](RenderGraphComputeContext &cc) -> Core::RendererResult {
                    cc.command_encoder().build_acceleration_structures(std::span<const RHI::AccelerationStructureBuildDesc>{&storage->build, 1});
                    barrier_after_build(cc.command_encoder());
                    return {};
                });
                return {};
            }));
    }

} // namespace SFT::Renderer::Graph
