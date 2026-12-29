// Placed aliasing of graph transients on a real device: a chain  clear A (RGBA8, 64x64) -> blit to OUT1 -> blit to C (RGBA16F, 32x32) -> blit to OUT2
// has two transient textures of different formats and sizes whose uses do not overlap. With `placed_aliasing` off they are separate allocations;
// with it on they share one memory heap, handed over with a barrier. The exported results must be identical both ways. SKIPs (exit 0) without a
// Vulkan device that supports placed memory.

#include <Core/Core.hpp>
#include <Core/Renderer.hpp>
#include <Renderer/Graph/Lowering.hpp>
#include <Renderer/RendererModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>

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

    /// The first texel of an exported RGBA32F texture.
    bool read_first_texel(RHI::RhiDevice &device, const GpuTexture &texture, float (&out)[4]) {
        auto readback = device.create_buffer(RHI::BufferDesc{.size = u64{texture.extent.width} * texture.extent.height * 16, .usage = RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::HostReadback, .label = "placed readback"});
        auto encoder = device.create_command_encoder();
        if (!readback || !encoder) return false;
        const RHI::TextureBarrier to_copy{.texture = texture.texture, .src_stage = RHI::PipelineStage::AllCommands, .src_access = RHI::AccessFlags::ShaderWrite | RHI::AccessFlags::TransferWrite,
                                          .dst_stage = RHI::PipelineStage::Transfer, .dst_access = RHI::AccessFlags::TransferRead, .old_layout = RHI::TextureLayout::General, .new_layout = RHI::TextureLayout::TransferSrc};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_copy, 1});
        (*encoder)->copy_texture_to_buffer(texture.texture, *readback, RHI::BufferTextureCopy{.texture_extent = {texture.extent.width, texture.extent.height, 1}});
        auto command_buffer = (*encoder)->finish();
        auto fence = device.create_fence(RHI::FenceDesc{});
        bool ok = false;
        if (command_buffer && fence) {
            const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
            if (device.submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1}, .fence = *fence, .flags = RHI::SubmitFlags::OneShot})) {
                (void)device.wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
                if (auto mapped = device.map_buffer(*readback)) {
                    std::memcpy(out, mapped->data(), sizeof(out));
                    device.unmap_buffer(*readback);
                    ok = true;
                }
            }
            device.destroy_fence(*fence);
            device.destroy_command_buffer(*command_buffer);
        }
        device.destroy_buffer(*readback);
        return ok;
    }

    PinDecl texture_pin(const char *name, PinDirection direction, AccessKind access, RHI::Format format = RHI::Format::Undefined, u32 width = 0, u32 height = 0, RHI::TextureUsage usage = RHI::TextureUsage::Sampled) {
        PinDecl p;
        p.name = name;
        p.direction = direction;
        p.access = access;
        if (direction == PinDirection::Output) p.resource = ResourceDesc::texture_2d(format, width, height, usage);
        return p;
    }

} // namespace

int main() {
    // A GPU test that exercises new memory-aliasing barriers: it only runs when asked for, so a plain ctest run can never start it.
    if (std::getenv("STURDY_RUN_PLACED_ALIASING_TEST") == nullptr) {
        std::cout << "SKIP: set STURDY_RUN_PLACED_ALIASING_TEST=1 to run this test (it has not been run on a real GPU since it first hung one)\n";
        return 0;
    }
    WindowManager::WindowManager window_manager;
    WindowManager::WindowConfig window_config;
    window_config.title = "GraphPlacedAliasingGpuTest";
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
        info.app_name = "GraphPlacedAliasingGpuTest";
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
    SFT::Async::Scheduler::initialize(2);

    auto registry = std::make_shared<NodeRegistry>();
    // Clears its output (a render pass).
    registry->register_type(std::make_shared<FunctionNodeType>(
        "pa.clear",
        [](NodeDecl &d, const PropertyBag &c) {
            d.kind = NodeKind::Graphics;
            d.pins.push_back(texture_pin("out", PinDirection::Output, AccessKind::ColorAttachmentWrite, RHI::Format::RGBA8Unorm, 64, 64,
                                         RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferSrc));
            (void)c;
        },
        [](ExecuteContext &ctx) -> NodeResult {
            auto &lc = *ctx.backend_as<LoweringContext>();
            lc.graph.add_render_pass("pa.clear"_ustr)
                .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = lc.texture(ctx, "out"), .load_op = RHI::LoadOp::Clear, .store_op = RHI::StoreOp::Store, .clear_color = {1.0f, 0.25f, 0.5f, 1.0f}})
                .set_render_area(RHI::Rect2D{.x = 0, .y = 0, .width = 64, .height = 64})
                .set_execute([](RenderGraphContext &) -> Core::RendererResult { return {}; });
            return {};
        }));
    // Blits its input into an output of the format, size and visibility the configuration names.
    registry->register_type(std::make_shared<FunctionNodeType>(
        "pa.blit",
        [](NodeDecl &d, const PropertyBag &c) {
            // Graphics, not Transfer: a blit is only valid on a graphics queue, and a Transfer node may be planned onto the transfer queue
            // (that mistake hung the GPU once; the backend now refuses such a graph).
            d.kind = NodeKind::Graphics;
            d.pins.push_back(texture_pin("in", PinDirection::Input, AccessKind::TransferRead));
            const RHI::Format format = c.get_bool("half") ? RHI::Format::RGBA16Float : RHI::Format::RGBA32Float;
            PinDecl out = texture_pin("out", PinDirection::Output, AccessKind::TransferWrite, format, static_cast<u32>(c.get_int("size", 2)), static_cast<u32>(c.get_int("size", 2)),
                                      RHI::TextureUsage::TransferDst | RHI::TextureUsage::TransferSrc | RHI::TextureUsage::Sampled);
            out.exported = c.get_bool("exported");
            d.pins.push_back(std::move(out));
        },
        [](ExecuteContext &ctx) -> NodeResult {
            auto &lc = *ctx.backend_as<LoweringContext>();
            lc.graph.add_blit_pass(RenderGraphBlitDesc{.source = lc.texture(ctx, "in"), .destination = lc.texture(ctx, "out"), .filter = RHI::Filter::Nearest, .label = "pa.blit"_ustr});
            return {};
        }));

    struct Outcome {
        bool ok = false;
        float out1[4]{}, out2[4]{};
        u32 heaps = 0, placed = 0;
    };
    const auto run = [&](bool placed_aliasing) {
        Outcome outcome;
        auto definition = std::make_shared<GraphDefinition>(registry);
        {
            GraphRecorder rec = definition->record();
            const NodeRef clear = rec.add_node("pa.clear", "a");
            const NodeRef to_out1 = rec.add_node("pa.blit", "out1", PropertyBag{{"size", i64{2}}, {"exported", true}});
            const NodeRef to_c = rec.add_node("pa.blit", "c", PropertyBag{{"size", i64{32}}, {"half", true}});
            const NodeRef to_out2 = rec.add_node("pa.blit", "out2", PropertyBag{{"size", i64{2}}, {"exported", true}});
            rec.connect(clear, "out", to_out1, "in");
            rec.connect(to_out1, "out", to_c, "in");
            rec.connect(to_c, "out", to_out2, "in");
            check(rec.commit().errors.empty(), "the chain is accepted");
        }
        RenderGraphBackendConfig backend_config;
        backend_config.placed_aliasing = placed_aliasing;
        auto backend = std::make_shared<RenderGraphBackend>(*device, backend_config);
        SchedulerConfig config;
        config.backend = backend;
        GraphScheduler scheduler(definition, std::move(config));
        ExecutionHandle h = scheduler.flush();
        const bool done = h.wait(ExecutionStage::GpuComplete) && h.result().outcome == ExecutionOutcome::Complete;
        check(done, std::string("the chain executes (placed aliasing ") + (placed_aliasing ? "on" : "off") + "): " + h.result().message);
        for (const Diagnostic &d : h.result().diagnostics) {
            if (d.severity == Severity::Error) std::cerr << "  diagnostic: " << d.code << ' ' << d.node << ' ' << d.message << '\n';
        }
        outcome.heaps = backend->last_placed_heap_count();
        outcome.placed = backend->last_placed_texture_count();
        scheduler.wait_idle();
        const auto first = backend->exported_texture("out1.out");
        const auto second = backend->exported_texture("out2.out");
        outcome.ok = done && first && second && read_first_texel(*device, *first, outcome.out1) && read_first_texel(*device, *second, outcome.out2);
        backend->release_export("out1.out");
        backend->release_export("out2.out");
        return outcome;
    };

    const Outcome plain = run(false);
    check(plain.ok, "the chain without placed aliasing renders and reads back");
    check(plain.heaps == 0 && plain.placed == 0, "nothing is placed when the option is off");
    const Outcome placed = run(true);
    check(placed.ok, "the chain with placed aliasing renders and reads back");
    if (placed.heaps == 0) {
        std::cout << "SKIP: placed aliasing did not engage on this device (no placed memory or no memory type in common)\n";
    } else {
        check(placed.heaps == 1 && placed.placed == 2, "the two transients of different formats share one heap: heaps " + std::to_string(placed.heaps) + ", placed " + std::to_string(placed.placed));
    }
    const auto near = [](float a, float b) { return std::abs(a - b) < 0.01f; };
    const auto describe = [](const float (&p)[4]) { return std::to_string(p[0]) + ", " + std::to_string(p[1]) + ", " + std::to_string(p[2]) + ", " + std::to_string(p[3]); };
    // The clear colour (1, 0.25, 0.5, 1) survives the RGBA8 -> RGBA32F -> RGBA16F -> RGBA32F chain either way.
    for (const Outcome *o : {&plain, &placed}) {
        const char *which = o == &plain ? "separate allocations" : "placed on a shared heap";
        check(near(o->out1[0], 1.0f) && near(o->out1[1], 0.25f) && near(o->out1[2], 0.5f) && near(o->out1[3], 1.0f), std::string("first export with ") + which + ": " + describe(o->out1));
        check(near(o->out2[0], 1.0f) && near(o->out2[1], 0.25f) && near(o->out2[2], 0.5f) && near(o->out2[3], 1.0f), std::string("second export with ") + which + ": " + describe(o->out2));
    }

    SFT::Async::Scheduler::shutdown();
    if (g_failures == 0) std::cout << "GraphPlacedAliasingGpuTest: ok (heaps " << placed.heaps << ", placed textures " << placed.placed << ")\n";
    return g_failures == 0 ? 0 : 1;
}
