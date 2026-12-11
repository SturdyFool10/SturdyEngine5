// Ray-tracing acceleration structures as node graph resources on a real device: a triangle's vertex and index buffers (imported by name) feed an
// `rt.blas_build` node, its structure feeds an `rt.tlas_build` node, and a consumer node uses the finished top-level structure. The builds are recorded
// as raw-encoder passes ordered by the RenderGraph. SKIPs (exit 0) without a Vulkan device that has acceleration structures.

#include <Core/Core.hpp>
#include <Core/Renderer.hpp>
#include <Renderer/Graph/KernelPipelines.hpp>
#include <Renderer/Graph/Lowering.hpp>
#include <Renderer/Graph/RayTracingNodes.hpp>
#include <Renderer/RendererModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <thread>

namespace {

    using namespace SFT;
    using namespace SFT::Renderer::Graph;
    using namespace SFT::Renderer;

    int g_failures = 0;
    bool check(bool condition, const std::string &message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
        return condition;
    }

} // namespace

int main() {
    WindowManager::WindowManager window_manager;
    WindowManager::WindowConfig window_config{};
    window_config.title = "GraphRayTracingGpuTest";
    window_config.extent = {64, 64};
    window_config.visible = false;
    window_config.graphics_api = WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::cout << "SKIP: could not create a window\n";
        return 0;
    }
    SFT::Renderer::Renderer renderer;
    std::string skip_reason;
    auto initialized = window_manager.with_window(*window_id, [&](WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "GraphRayTracingGpuTest";
        info.features.raytracing = true; // ask for acceleration structures when the device has them
        info.window = &window;
        auto surface = renderer.initialize(info);
        if (!surface) {
            skip_reason = surface.error().message;
            return false;
        }
        return true;
    });
    if (!initialized || !*initialized) {
        std::cout << "SKIP: no Vulkan device available (" << skip_reason << ")\n";
        return 0;
    }
    RHI::RhiDevice *device = renderer.rhi_device();
    if (device == nullptr || !device->is_enabled(RHI::Feature::AccelerationStructures)) {
        std::cout << "SKIP: the device has no acceleration structure support\n";
        return 0;
    }
    SFT::Async::Scheduler::initialize(2);

    // ---- a triangle ----
    const float vertices[9] = {0.0f, 0.5f, 0.0f, -0.5f, -0.5f, 0.0f, 0.5f, -0.5f, 0.0f};
    const u32 indices[3] = {0, 1, 2};
    const auto make_buffer = [&](u64 size, const void *data) {
        auto buffer = device->create_buffer(RHI::BufferDesc{.size = size, .usage = RHI::BufferUsage::AccelerationStructureInput | RHI::BufferUsage::Storage | RHI::BufferUsage::TransferDst,
                                                            .memory = RHI::MemoryLocation::DeviceLocal, .label = "triangle"});
        if (!buffer) return RHI::BufferHandle{};
        (void)device->write_buffer(*buffer, 0, std::span<const std::byte>{static_cast<const std::byte *>(data), static_cast<usize>(size)});
        return *buffer;
    };
    const RHI::BufferHandle vertex_buffer = make_buffer(sizeof(vertices), vertices);
    const RHI::BufferHandle index_buffer = make_buffer(sizeof(indices), indices);
    check(vertex_buffer.is_valid() && index_buffer.is_valid(), "the triangle's buffers are created");

    auto blas_bytes = blas_size(*device, 3, 1);
    auto tlas_bytes = tlas_size(*device, 1);
    check(blas_bytes.has_value() && *blas_bytes > 0 && tlas_bytes.has_value() && *tlas_bytes > 0, "the device reports structure sizes");
    if (!blas_bytes || !tlas_bytes) return 1;

    // ---- the graph: import buffers -> BLAS -> TLAS -> a consumer ----
    auto registry = std::make_shared<NodeRegistry>();
    register_ray_tracing_nodes(*registry);
    auto log = std::make_shared<std::vector<std::string>>();
    std::atomic<u64> blas_address{0}, tlas_address{0};
    const auto buffer_import = [&](const char *name) {
        registry->register_type(std::make_shared<FunctionNodeType>(name, [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Cpu;
            PinDecl out;
            out.name = "out";
            out.direction = PinDirection::Output;
            out.type = "buffer";
            out.access = AccessKind::Token;
            out.resource = ResourceDesc::storage_buffer(1);
            out.resource.lifetime = Lifetime::External;
            out.resource.alias = AliasPolicy::Forbidden;
            d.pins.push_back(std::move(out));
        }));
    };
    buffer_import("test.import");
    // A consumer: uses the finished top-level structure (here it only inspects it and keeps the chain alive).
    registry->register_type(std::make_shared<FunctionNodeType>(
        "test.consumer",
        [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::RayTracing;
            d.side_effect = true;
            PinDecl in;
            in.name = "tlas";
            in.direction = PinDirection::Input;
            in.type = "acceleration_structure";
            in.access = AccessKind::AccelerationStructureRead;
            d.pins.push_back(std::move(in));
        },
        [&](ExecuteContext &ctx) -> NodeResult {
            auto &lc = *ctx.backend_as<LoweringContext>();
            const RHI::AccelerationStructureHandle tlas = lc.acceleration_structure(ctx, "tlas");
            auto address = lc.device.acceleration_structure_device_address(tlas);
            tlas_address = address ? *address : 0;
            // Reading the structure's token orders this pass after the build.
            const RenderGraphBufferHandle token = lc.buffer(ctx, "tlas");
            const UString label = LoweringContext::label(ctx);
            lc.graph.add_compute_pass(label)
                .set_raw_encoder(true)
                .set_side_effect(true)
                .add_buffer(RenderGraphBufferAccessDesc{.buffer = token, .stages = RHI::PipelineStage::ComputeShader, .access = RHI::AccessFlags::AccelerationStructureRead, .read = true, .write = false})
                .set_execute([](RenderGraphComputeContext &) -> Core::RendererResult { return {}; });
            return {};
        }));

    auto definition = std::make_shared<GraphDefinition>(registry);
    const NodeId vb = *definition->add_node("test.import", "tri.vertices");
    const NodeId ib = *definition->add_node("test.import", "tri.indices");
    const NodeId blas = *definition->add_node("rt.blas_build", "tri.blas", PropertyBag{{"vertex_count", i64{3}}, {"triangle_count", i64{1}}, {"size", static_cast<i64>(*blas_bytes)}});
    const NodeId tlas = *definition->add_node("rt.tlas_build", "tri.tlas", PropertyBag{{"size", static_cast<i64>(*tlas_bytes)}});
    const NodeId consumer = *definition->add_node("test.consumer", "tri.consumer");
    check(definition->connect(vb, "out", blas, "vertices").has_value() && definition->connect(ib, "out", blas, "indices").has_value() && definition->connect(blas, "blas", tlas, "blas").has_value() &&
              definition->connect(tlas, "tlas", consumer, "tlas").has_value(),
          "the nodes connect (buffer -> BLAS -> TLAS -> consumer)");
    check(!definition->connect(vb, "out", tlas, "blas").has_value(), "a buffer cannot feed an acceleration structure pin");

    // A ray-query kernel traces the finished top-level structure: one ray straight down at the triangle's middle, one far to the side.
    const std::string trace_source =
        "RaytracingAccelerationStructure scene;\n[format(\"rgba32f\")] WTexture2D<float4> result;\n"
        "[shader(\"compute\")][numthreads(1, 1, 1)]\n"
        "void traceMain(uint3 id : SV_DispatchThreadID) {\n"
        "    RayDesc ray;\n"
        "    ray.Origin = id.x == 0 ? float3(0.0, 0.0, 1.0) : float3(2.0, 2.0, 1.0);\n"
        "    ray.Direction = float3(0.0, 0.0, -1.0);\n"
        "    ray.TMin = 0.001;\n    ray.TMax = 10.0;\n"
        "    RayQuery<RAY_FLAG_NONE> query;\n"
        "    query.TraceRayInline(scene, RAY_FLAG_NONE, 0xff, ray);\n"
        "    while (query.Proceed()) {}\n"
        "    float hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1.0 : 0.0;\n"
        "    result.Store(int2(id.xy), float4(hit, query.CommittedRayT(), 0.0, 1.0));\n"
        "}\n";
    const bool can_trace = device->is_enabled(RHI::Feature::RayQuery);
    NodeId query_node{};
    if (can_trace) {
        query_node = *definition->add_node("rt.ray_query", "tri.query",
                                           PropertyBag{{"shader_path", std::string("Shaders/graph_rt_probe.slang")}, {"module_name", std::string("graph_rt_probe")}, {"entry_point", std::string("traceMain")},
                                                       {"source", trace_source}, {"width", i64{2}}, {"height", i64{1}}, {"group_size", i64{1}}, {"exported", true}});
        check(definition->connect(tlas, "tlas", query_node, "tlas").has_value(), "the TLAS feeds the ray query node");
    }

    RenderGraphBackendConfig backend_config;
    backend_config.renderer = &renderer;
    auto backend = std::make_shared<RenderGraphBackend>(*device, backend_config);
    auto kernels = make_compute_kernel_service(renderer);
    backend->import_buffer("tri.vertices.out", vertex_buffer, sizeof(vertices));
    backend->import_buffer("tri.indices.out", index_buffer, sizeof(indices));
    check(backend->capabilities().features.contains("acceleration_structures"), "the backend reports acceleration structure support to the compiler");

    SchedulerConfig config;
    config.backend = backend;
    config.pipelines = kernels;
    GraphScheduler scheduler(definition, std::move(config));
    ExecutionHandle h = scheduler.flush();
    check(h.wait(ExecutionStage::GpuComplete) && h.result().outcome == ExecutionOutcome::Complete, "the build graph executes on the GPU: " + h.result().message);
    for (const Diagnostic &d : h.result().diagnostics) {
        if (d.severity == Severity::Error) std::cerr << "  diagnostic: " << d.code << ' ' << d.node << ' ' << d.message << '\n';
    }
    check(h.snapshot() && h.snapshot()->stats().scheduled == (can_trace ? 6u : 5u), "all nodes are in the plan");
    // Order: the TLAS build comes after the BLAS build; the consumer after the TLAS.
    const auto &plan = *h.snapshot();
    check(plan.find("tri.blas") && plan.find("tri.tlas") && plan.find("tri.consumer") && plan.find("tri.blas")->order < plan.find("tri.tlas")->order && plan.find("tri.tlas")->order < plan.find("tri.consumer")->order,
          "builds are ordered by their dependencies");
    check(tlas_address.load() != 0, "the top-level structure has a device address");

    // A second execution reuses everything (and rebuilds); with ray queries, the kernel is ready by now and traces the structure.
    if (can_trace) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
        while (kernels->stats().created < 1 && kernels->stats().failed == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        check(kernels->stats().failed == 0, "the ray query kernel compiles");
        if (kernels->stats().failed != 0) {
            for (const char *k : {"graph_rt_probe"}) std::cerr << "  kernel error for " << k << ": " << kernels->error(PipelineKey{0, k}) << '\n';
        }
    }
    ExecutionHandle again = scheduler.flush();
    check(again.wait(ExecutionStage::GpuComplete) && again.result().outcome == ExecutionOutcome::Complete, "the graph executes again");
    if (can_trace) {
        const auto result = backend->exported_texture("tri.query.result");
        check(result.has_value(), "the ray query's result texture exists");
        if (result) {
            // Read the 2 x 1 RGBA32F result back.
            auto readback = device->create_buffer(RHI::BufferDesc{.size = 32, .usage = RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::HostReadback, .label = "rt result"});
            auto encoder = device->create_command_encoder();
            if (readback && encoder) {
                const RHI::TextureBarrier to_copy{.texture = result->texture, .src_stage = RHI::PipelineStage::AllCommands, .src_access = RHI::AccessFlags::ShaderWrite, .dst_stage = RHI::PipelineStage::Transfer,
                                                  .dst_access = RHI::AccessFlags::TransferRead, .old_layout = RHI::TextureLayout::General, .new_layout = RHI::TextureLayout::TransferSrc};
                (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_copy, 1});
                (*encoder)->copy_texture_to_buffer(result->texture, *readback, RHI::BufferTextureCopy{.texture_extent = {2, 1, 1}});
                auto command_buffer = (*encoder)->finish();
                auto fence = device->create_fence(RHI::FenceDesc{});
                if (command_buffer && fence) {
                    const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
                    if (device->submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1}, .fence = *fence, .flags = RHI::SubmitFlags::OneShot})) {
                        (void)device->wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
                        if (auto mapped = device->map_buffer(*readback)) {
                            float pixels[8];
                            std::memcpy(pixels, mapped->data(), sizeof(pixels));
                            device->unmap_buffer(*readback);
                            check(pixels[0] == 1.0f && std::abs(pixels[1] - 1.0f) < 1e-3f, "the ray through the triangle's middle hits it at distance 1: " + std::to_string(pixels[0]) + ", " + std::to_string(pixels[1]));
                            check(pixels[4] == 0.0f, "the ray off to the side misses: " + std::to_string(pixels[4]));
                        }
                    }
                    device->destroy_fence(*fence);
                    device->destroy_command_buffer(*command_buffer);
                }
                device->destroy_buffer(*readback);
            }
        }
        backend->release_export("tri.query.result");
    }

    scheduler.wait_idle();
    device->destroy_buffer(vertex_buffer);
    device->destroy_buffer(index_buffer);
    backend.reset();
    SFT::Async::Scheduler::shutdown();
    if (g_failures == 0) std::cout << "GraphRayTracingGpuTest: ok\n";
    return g_failures == 0 ? 0 : 1;
}
