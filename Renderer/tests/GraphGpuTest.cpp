// Node render graph on a real device (plans/render-graph-v2.md stage 10): application-defined nodes (a render pass, compute kernels, a copy)
// contributed by several systems on different threads, compiled into one snapshot, lowered onto the RenderGraph/RHI, shaders compiled and
// pipelines created asynchronously while rendering continues, frames in flight, and a shader edit while earlier work is still executing.
// SKIPs (exit 0) without a Vulkan device.

#include <Core/Core.hpp>
#include <Core/Renderer.hpp>
#include <Core/Slang/ShaderLibrary.hpp>
#include <Renderer/Graph/Lowering.hpp>
#include <Renderer/Graph/Scheduler.hpp>
#include <Renderer/RendererModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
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

    // RHI error and graph result messages are `UString`s, which do not convert to `std::string` implicitly.
    template <typename S>
        requires std::same_as<std::remove_cvref_t<S>, SFT::Foundation::UString>
    bool check(bool condition, const S &message) {
        return check(condition, message.cpp_string());
    }

    constexpr u32 kSize = 64;

    struct Gate {
        std::mutex m;
        std::condition_variable cv;
        bool open = false;
        void wait() {
            std::unique_lock lock(m);
            cv.wait(lock, [&] { return open; });
        }
        void release() {
            {
                std::lock_guard lock(m);
                open = true;
            }
            cv.notify_all();
        }
    };

    struct Log {
        std::mutex m;
        std::vector<std::string> entries;
        void add(std::string s) {
            std::lock_guard lock(m);
            entries.push_back(std::move(s));
        }
        bool ran(const std::string &s) {
            std::lock_guard lock(m);
            return std::ranges::find(entries, s) != entries.end();
        }
        usize count(const std::string &s) {
            std::lock_guard lock(m);
            return static_cast<usize>(std::ranges::count(entries, s));
        }
        void clear() {
            std::lock_guard lock(m);
            entries.clear();
        }
    };

    // ---- the shaders: generated from node configuration, so editing the config is a shader edit -------------------------------------

    std::string fill_source(f64 scale) {
        return "[format(\"rgba32f\")] RWTexture2D<float4> target;\n"
               "[shader(\"compute\")][numthreads(8, 8, 1)]\n"
               "void computeMain(uint3 id : SV_DispatchThreadID) {\n"
               "    uint w; uint h; target.GetDimensions(w, h);\n"
               "    if (id.x >= w || id.y >= h) return;\n"
               "    target[id.xy] = float4(" + std::to_string(scale) + ", float(id.x) / float(w), 0.5, 1.0);\n"
               "}\n";
    }

    const std::string combine_source =
        "Texture2D<float4> a;\nTexture2D<float4> b;\n[format(\"rgba32f\")] RWTexture2D<float4> target;\n"
        "[shader(\"compute\")][numthreads(8, 8, 1)]\n"
        "void computeMain(uint3 id : SV_DispatchThreadID) {\n"
        "    uint w; uint h; target.GetDimensions(w, h);\n"
        "    if (id.x >= w || id.y >= h) return;\n"
        "    target[id.xy] = a.Load(int3(id.xy, 0)) + b.Load(int3(id.xy, 0));\n"
        "}\n";

    struct KernelPayload {
        std::string module;
        std::string source;
    };

    PipelineRequest kernel_request(const std::string &logical, const std::string &source) {
        PipelineRequest r;
        r.identity.logical_name = logical;
        r.identity.source_hash = hash_string(source);
        r.identity.compiler_version = 1;
        r.identity.label = logical + "#" + std::to_string(r.identity.source_hash % 100000);
        r.identity.backend_id = 1;
        auto payload = std::make_shared<KernelPayload>();
        payload->module = "graph_gpu_test_" + std::to_string(r.identity.source_hash);
        payload->source = source;
        r.payload = payload;
        return r;
    }

    // ---- reading a texture back ------------------------------------------------------------------------------------------------------

    std::vector<f32> read_rgba32f(RHI::RhiDevice &device, const GpuTexture &texture) {
        const u64 bytes = static_cast<u64>(texture.extent.width) * texture.extent.height * 16;
        auto readback = device.create_buffer(RHI::BufferDesc{.size = bytes, .usage = RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::HostReadback, .label = "graph test readback"});
        auto encoder = device.create_command_encoder();
        if (!readback || !encoder) return {};
        const RHI::TextureBarrier to_copy{.texture = texture.texture,
                                          .src_stage = RHI::PipelineStage::AllCommands,
                                          .src_access = RHI::AccessFlags::ShaderWrite | RHI::AccessFlags::TransferWrite,
                                          .dst_stage = RHI::PipelineStage::Transfer,
                                          .dst_access = RHI::AccessFlags::TransferRead,
                                          .old_layout = RHI::TextureLayout::General,
                                          .new_layout = RHI::TextureLayout::TransferSrc};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_copy, 1});
        (*encoder)->copy_texture_to_buffer(texture.texture, *readback, RHI::BufferTextureCopy{.texture_extent = {texture.extent.width, texture.extent.height, 1}});
        auto command_buffer = (*encoder)->finish();
        auto fence = device.create_fence(RHI::FenceDesc{.label = "graph test readback"});
        if (!command_buffer || !fence) return {};
        const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
        std::vector<f32> pixels;
        if (device.submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1}, .fence = *fence, .flags = RHI::SubmitFlags::OneShot})) {
            auto waited = device.wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
            if (waited && *waited) {
                if (auto mapped = device.map_buffer(*readback)) {
                    pixels.resize(bytes / 4);
                    std::memcpy(pixels.data(), mapped->data(), bytes);
                    device.unmap_buffer(*readback);
                }
            }
        }
        device.destroy_fence(*fence);
        device.destroy_command_buffer(*command_buffer);
        device.destroy_buffer(*readback);
        return pixels;
    }

    bool near(f32 a, f32 b) { return std::abs(a - b) < 1e-3f; }

    std::string describe(const std::vector<f32> &p, u32 x, u32 y) {
        if (p.size() < (static_cast<usize>(y) * kSize + x) * 4 + 4) return "<no data>";
        const usize i = (static_cast<usize>(y) * kSize + x) * 4;
        return std::to_string(p[i]) + "," + std::to_string(p[i + 1]) + "," + std::to_string(p[i + 2]) + "," + std::to_string(p[i + 3]);
    }

} // namespace

int main() {
    WindowManager::WindowManager window_manager;
    WindowManager::WindowConfig window_config{};
    window_config.title = "GraphGpuTest";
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
        info.app_name = "GraphGpuTest";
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
    if (device == nullptr) {
        std::cout << "SKIP: no RHI device\n";
        return 0;
    }
    SFT::Async::Scheduler::initialize(4);

    // ---- the asynchronous pipeline service: compiles shader modules and builds compute kernels on workers ----
    auto gate = std::make_shared<Gate>();
    PipelineServiceConfig service_config;
    service_config.compile = [gate](const PipelineRequest &, const Async::CancellationToken &) -> std::expected<CompiledShader, std::string> {
        gate->wait(); // lets the test hold shaders "still compiling"
        return CompiledShader{};
    };
    service_config.create = [&renderer](const PipelineRequest &request, const CompiledShader &, const Async::CancellationToken &) -> std::expected<std::shared_ptr<const void>, std::string> {
        const auto *payload = static_cast<const KernelPayload *>(request.payload.get());
        Core::Slang::override_shader_module(payload->module, payload->source);
        auto kernel = renderer.prepare_compute_kernel(SFT::Renderer::ComputeKernelDescription{
            .shader_path = "Shaders/" + payload->module + ".slang", .module_name = payload->module, .label = request.identity.label.cpp_string()});
        if (!kernel) return std::unexpected(kernel.error().message.cpp_string());
        return std::shared_ptr<const void>(std::make_shared<SFT::Renderer::ComputeKernelId>(*kernel));
    };
    auto service = std::make_shared<PipelineService>(std::move(service_config));
    SFT::Renderer::Renderer *renderer_ptr = &renderer;

    // ---- node types: all of them are application code; nothing here is known to the graph core ----
    auto log = std::make_shared<Log>();
    auto registry = std::make_shared<NodeRegistry>();

    const auto texture_out = [](const char *name, RHI::TextureUsage usage, AccessKind access) {
        PinDecl p;
        p.name = name;
        p.direction = PinDirection::Output;
        p.access = access;
        p.resource = ResourceDesc::texture_2d(RHI::Format::RGBA32Float, kSize, kSize, usage);
        return p;
    };
    const auto texture_in = [](const char *name, AccessKind access) {
        PinDecl p;
        p.name = name;
        p.direction = PinDirection::Input;
        p.access = access;
        return p;
    };

    // A render pass that clears its output (a "scene" stand-in).
    registry->register_type(std::make_shared<FunctionNodeType>(
        "gt.clear",
        [&](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Graphics;
            d.pins.push_back(texture_out("out", RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferSrc, AccessKind::ColorAttachmentWrite));
        },
        [log](ExecuteContext &ctx) -> NodeResult {
            log->add("clear");
            auto &lc = *ctx.backend_as<LoweringContext>();
            lc.graph.add_render_pass("gt.clear"_ustr)
                .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = lc.texture(ctx, "out"), .load_op = RHI::LoadOp::Clear, .store_op = RHI::StoreOp::Store,
                                                                     .clear_color = {0.9f, 0.1f, 0.2f, 1.0f}})
                .set_render_area(RHI::Rect2D{.x = 0, .y = 0, .width = kSize, .height = kSize})
                .set_execute([](RenderGraphContext &) -> Core::RendererResult { return {}; });
            return {};
        }));

    // A compute kernel whose source comes from its configuration; the pipeline is requested asynchronously.
    const auto kernel_node = [&](const std::string &type, bool two_inputs, std::function<std::string(const PropertyBag &)> source_of) {
        registry->register_type(std::make_shared<FunctionNodeType>(
            type,
            [=](NodeDecl &d, const PropertyBag &c) {
                d.kind = NodeKind::Compute;
                d.missing_shader = MissingShaderPolicy::UsePrevious;
                if (two_inputs) {
                    d.pins.push_back(texture_in("a", AccessKind::SampledRead));
                    d.pins.push_back(texture_in("b", AccessKind::SampledRead));
                }
                d.pins.push_back(texture_out("out", RHI::TextureUsage::Storage | RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferSrc, AccessKind::StorageWrite));
                const PipelineRequest request = kernel_request(type, source_of(c));
                PipelineRequirement req;
                req.key = request.identity.key();
                req.logical_name = type;
                d.pipelines.push_back(req);
            },
            [=](ExecuteContext &ctx) -> NodeResult {
                log->add(std::string(ctx.node_path));
                const std::shared_ptr<const void> kernel_ptr = service->get(ctx.pipelines.front());
                if (!kernel_ptr) return std::unexpected(NodeError{NodeError::Code::ShaderUnavailable, "the pipeline vanished"});
                const SFT::Renderer::ComputeKernelId kernel = *static_cast<const SFT::Renderer::ComputeKernelId *>(kernel_ptr.get());
                auto &lc = *ctx.backend_as<LoweringContext>();
                const RenderGraphTextureHandle out = lc.texture(ctx, "out");
                auto &pass = lc.graph.add_compute_pass(ustr{ctx.node_path});
                pass.add_storage_texture(RenderGraphStorageTextureAccessDesc{.texture = out, .read = false, .write = true});
                RenderGraphTextureHandle a, b;
                if (two_inputs) {
                    a = lc.texture(ctx, "a");
                    b = lc.texture(ctx, "b");
                    pass.add_sampled_texture(a).add_sampled_texture(b);
                }
                pass.set_execute([renderer_ptr, kernel, out, a, b, two_inputs, &lc, kernel_ptr](RenderGraphComputeContext &cc) -> Core::RendererResult {
                    std::vector<RHI::BindGroupHandle> groups;
                    std::vector<SFT::Renderer::ComputeBinding> bindings;
                    if (two_inputs) {
                        bindings.push_back({"a", cc.texture(a).default_view});
                        bindings.push_back({"b", cc.texture(b).default_view});
                    }
                    bindings.push_back({"target", cc.texture(out).default_view});
                    auto result = renderer_ptr->record_compute_kernel(cc.compute_pass(), kernel, bindings, {}, glm::uvec3{kSize / 8, kSize / 8, 1}, groups);
                    lc.adopt(std::move(groups));
                    return result;
                });
                return {};
            },
            [=](PrepareContext &ctx, const PropertyBag &c) -> NodeResult {
                if (ctx.pipelines != nullptr) (void)ctx.pipelines->request(kernel_request(type, source_of(c)));
                return {};
            }));
    };
    kernel_node("gt.fill", false, [](const PropertyBag &c) { return fill_source(c.get_float("scale", 0.25)); });
    kernel_node("gt.combine", true, [](const PropertyBag &) { return combine_source; });

    // Copies its input into an exported texture the application reads.
    registry->register_type(std::make_shared<FunctionNodeType>(
        "gt.export",
        [&](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Transfer;
            d.pins.push_back(texture_in("in", AccessKind::TransferRead));
            PinDecl result = texture_out("result", RHI::TextureUsage::TransferDst | RHI::TextureUsage::TransferSrc | RHI::TextureUsage::Sampled, AccessKind::TransferWrite);
            result.exported = true;
            d.pins.push_back(result);
        },
        [log](ExecuteContext &ctx) -> NodeResult {
            log->add("export");
            auto &lc = *ctx.backend_as<LoweringContext>();
            lc.graph.add_copy_pass(RenderGraphCopyDesc{.source = lc.texture(ctx, "in"), .destination = lc.texture(ctx, "result"), .label = "gt.export"_ustr});
            return {};
        }));

    // A "UI" node added by another system: its own render pass, a side effect, nobody reads it.
    registry->register_type(std::make_shared<FunctionNodeType>(
        "gt.ui",
        [&](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Graphics;
            d.side_effect = true;
            d.pins.push_back(texture_out("out", RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled, AccessKind::ColorAttachmentWrite));
        },
        [log](ExecuteContext &ctx) -> NodeResult {
            log->add("ui");
            auto &lc = *ctx.backend_as<LoweringContext>();
            lc.graph.add_render_pass("gt.ui"_ustr)
                .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = lc.texture(ctx, "out"), .load_op = RHI::LoadOp::Clear, .clear_color = {0.0f, 1.0f, 0.0f, 1.0f}})
                .set_render_area(RHI::Rect2D{.x = 0, .y = 0, .width = kSize, .height = kSize})
                .set_execute([](RenderGraphContext &) -> Core::RendererResult { return {}; });
            return {};
        }));

    // An optional effect that fails: the frame must survive it.
    registry->register_type(std::make_shared<FunctionNodeType>(
        "gt.broken",
        [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Cpu;
            d.side_effect = true;
            d.failure = FailurePolicy::OptionalEffect;
        },
        [log](ExecuteContext &) -> NodeResult {
            log->add("broken");
            return std::unexpected(NodeError{NodeError::Code::Failed, "optional effect failed"});
        }));

    auto definition = std::make_shared<GraphDefinition>(registry);
    RenderGraphBackendConfig backend_config;
    backend_config.gpu_timestamps = true;
    auto backend = std::make_shared<RenderGraphBackend>(*device, backend_config);
    SchedulerConfig scheduler_config;
    scheduler_config.backend = backend;
    scheduler_config.pipelines = service;
    scheduler_config.max_in_flight = 2;
    GraphScheduler scheduler(definition, std::move(scheduler_config));

    // ---- three systems contribute from three threads, with no coordination between them ----
    std::thread scene_system([&] {
        GraphRecorder rec = definition->record();
        const NodeRef clear = rec.add_node("gt.clear", "scene.clear");
        const NodeRef fill = rec.add_node("gt.fill", "scene.fill", PropertyBag{{"scale", 0.25}});
        const NodeRef combine = rec.add_node("gt.combine", "scene.combine");
        const NodeRef exported = rec.add_node("gt.export", "scene.export");
        rec.connect(clear, "out", combine, "a");
        rec.connect(fill, "out", combine, "b");
        rec.connect(combine, "out", exported, "in");
        const CommitResult r = rec.commit();
        check(r.errors.empty(), "the scene system's contribution applies");
    });
    std::thread ui_system([&] {
        GraphRecorder rec = definition->record();
        (void)rec.add_node("gt.ui", "ui.overlay");
        check(rec.commit().errors.empty(), "the UI system's contribution applies");
    });
    std::thread debug_system([&] {
        GraphRecorder rec = definition->record();
        (void)rec.add_node("gt.broken", "debug.broken");
        check(rec.commit().errors.empty(), "the debug system's contribution applies");
    });
    scene_system.join();
    ui_system.join();
    debug_system.join();

    // ---- execution 1: shaders are still compiling; the frame must not wait for them ----
    ExecutionHandle first = scheduler.flush();
    check(first.wait(ExecutionStage::GpuComplete), "the first execution finishes while shaders are still compiling");
    check(first.result().outcome == ExecutionOutcome::Complete, "it completes: " + first.result().message);
    check(log->ran("clear") && log->ran("ui") && !log->ran("scene.fill") && !log->ran("scene.combine") && !log->ran("export"),
          "work that does not need the missing pipelines runs; the affected nodes and their dependents wait");
    check(log->ran("broken"), "an optional effect ran");
    bool broken_reported = false;
    for (const Diagnostic &d : first.result().diagnostics) broken_reported |= d.code == "node-failed" && d.node == "debug.broken";
    check(broken_reported, "the optional effect's failure is reported without failing the frame");
    check(service->stats().requested >= 2, "the nodes asked for their pipelines");

    // ---- shaders finish: the next execution picks them up (no graph rebuild) ----
    gate->release();
    service->wait_idle();
    check(service->is_ready(kernel_request("gt.fill", fill_source(0.25)).identity.key()) && service->is_ready(kernel_request("gt.combine", combine_source).identity.key()), "both kernels are ready");
    log->clear();
    ExecutionHandle second = scheduler.flush();
    check(second.wait(ExecutionStage::GpuComplete) && second.result().outcome == ExecutionOutcome::Complete, "the second execution completes: " + second.result().message);
    check(log->ran("scene.fill") && log->ran("scene.combine") && log->ran("export"), "once ready, the pipelines run");
    check(second.snapshot() && second.snapshot()->stats().unchanged, "picking up the new pipelines did not recompile the graph");
    std::cout << "device async compute: " << (backend->capabilities().async_compute ? "yes" : "no") << ", queue segments in the last submission: " << backend->last_segment_count()
              << ", async nodes in the plan: " << (second.snapshot() ? second.snapshot()->stats().async_nodes : 0) << '\n';
    if (backend->capabilities().async_compute) {
        check(second.snapshot() && second.snapshot()->stats().async_nodes >= 1 && backend->last_segment_count() > 1, "with an async compute queue the plan is cut into queue segments");
    }
    check(!backend->last_pass_timings().empty(), "pass recording times are reported per pass");
    {
        // GPU times are filled in once the execution finished on the GPU; the passes are labelled with their node's path.
        bool fill_has_gpu_time = false;
        for (const PassTiming &t : backend->last_pass_timings()) fill_has_gpu_time |= t.label == "scene.fill" && t.gpu_ms > 0.0;
        check(fill_has_gpu_time, "the GPU time of a node's pass is reported under the node's path");
    }
    auto result = backend->exported_texture("scene.export.result");
    check(result.has_value(), "the exported texture exists");
    if (result) {
        const std::vector<f32> pixels = read_rgba32f(*device, *result);
        check(pixels.size() == static_cast<usize>(kSize) * kSize * 4, "read the exported image back");
        if (pixels.size() == static_cast<usize>(kSize) * kSize * 4) {
            // clear (0.9, 0.1, 0.2, 1) + fill (0.25, x/64, 0.5, 1) at x = 32.
            const usize i = (static_cast<usize>(10) * kSize + 32) * 4;
            check(near(pixels[i], 1.15f) && near(pixels[i + 1], 0.6f) && near(pixels[i + 2], 0.7f) && near(pixels[i + 3], 2.0f),
                  "clear + compute fill combined by a second compute pass, copied to the export: got " + describe(pixels, 32, 10));
            const usize j = (static_cast<usize>(63) * kSize + 0) * 4;
            check(near(pixels[j + 1], 0.1f), "the gradient starts at the left edge: " + describe(pixels, 0, 63));
        }
    }

    // ---- frames in flight ----
    std::vector<ExecutionHandle> frames;
    for (u64 i = 0; i < 6; ++i) frames.push_back(scheduler.frame_boundary(100 + i));
    bool all_ok = true;
    for (ExecutionHandle &h : frames) all_ok &= h.wait(ExecutionStage::GpuComplete) && h.result().outcome == ExecutionOutcome::Complete;
    check(all_ok, "six frames submitted back to back with two in flight all complete");
    check(scheduler.stats().failed == 0, "no execution failed");

    // ---- edit a shader while an execution is in flight: it keeps the old pipeline, the next run still renders with the previous variant, then the new one ----
    ExecutionHandle in_flight = scheduler.flush();
    (void)definition->set_property(*definition->find_node("scene.fill"), "scale", 0.5);
    check(in_flight.wait(ExecutionStage::GpuComplete) && in_flight.result().outcome == ExecutionOutcome::Complete, "an execution in flight is unaffected by the edit");
    log->clear();
    ExecutionHandle after_edit = scheduler.flush(); // the new variant is requested by prepare(); until it is ready the previous one renders
    check(after_edit.wait(ExecutionStage::GpuComplete) && log->ran("scene.fill"), "the node keeps rendering with the previous variant while the new one compiles");
    service->wait_idle();
    ExecutionHandle with_new = scheduler.flush();
    check(with_new.wait(ExecutionStage::GpuComplete) && with_new.result().outcome == ExecutionOutcome::Complete, "execution with the new shader completes");
    if (auto latest = backend->exported_texture("scene.export.result")) {
        const std::vector<f32> pixels = read_rgba32f(*device, *latest);
        if (pixels.size() == static_cast<usize>(kSize) * kSize * 4) {
            const usize i = (static_cast<usize>(10) * kSize + 32) * 4;
            check(near(pixels[i], 1.4f), "the edited shader's output shows up: " + describe(pixels, 32, 10));
        }
    }
    backend->release_export("scene.export.result");

    scheduler.wait_idle();
    service->wait_idle();
    SFT::Async::Scheduler::shutdown();
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "GraphGpuTest: ok\n";
    return 0;
}
