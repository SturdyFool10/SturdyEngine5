/// Node types written against the C ABI only, executed on a real device: a foreign node declares a render pass whose record callback receives the engine's
/// render pass encoder and graph texture as RHI handles, a second foreign node declares a blit from it, and the exported result is read back.
///
/// This exercises the one thing the headless test cannot: that a pass declared through the C ABI is recorded and runs on the GPU, with the callbacks called
/// from the engine's recording and the user data released afterwards. It starts a real Vulkan device, so it only runs when asked for
/// (`STURDY_RUN_FFI_GPU_TEST=1`); a plain ctest run skips it. SKIPs (exit 0) without a Vulkan device.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>

#include <Async/Scheduler.hpp>
#include <Engine/EngineModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    using namespace SFT;

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            (void)std::fprintf(stderr, "RenderGraphFfiGpuTest: %s\n", description);
            ++failures;
        }
    }

    struct Probe {
        int describe_calls = 0;
        int execute_calls = 0;
        int record_calls = 0;
        int resolved_ok = 0;
        int released = 0;
    };

    // ---- foreign node 1: clears a texture with a render pass whose record callback runs on the engine's encoder ----

    void STURDY_ABI_CALL describe_clear(SturdyNodeDecl decl, SturdyNodeConfig, void *user) {
        ++static_cast<Probe *>(user)->describe_calls;
        (void)sturdy_node_decl_set_kind(decl, STURDY_NODE_KIND_GRAPHICS);
        SturdyNodePinDesc out{};
        out.struct_size = sizeof(out);
        out.name = "out";
        out.direction = STURDY_NODE_PIN_OUTPUT;
        out.access = STURDY_NODE_ACCESS_COLOR_ATTACHMENT_WRITE;
        out.resource_kind = STURDY_NODE_RESOURCE_TEXTURE;
        out.format = STURDY_FORMAT_RGBA8_UNORM;
        out.width = 32;
        out.height = 32;
        out.texture_usage = STURDY_TEXTURE_USAGE_COLOR_ATTACHMENT | STURDY_TEXTURE_USAGE_SAMPLED | STURDY_TEXTURE_USAGE_TRANSFER_SRC;
        (void)sturdy_node_decl_add_pin(decl, &out);
    }

    SturdyResult STURDY_ABI_CALL record_clear(SturdyNodeRecord record, SturdyRenderPassEncoder pass, void *user) {
        auto *probe = static_cast<Probe *>(user);
        ++probe->record_calls;
        // The encoder is an ordinary RHI handle: any render pass function accepts it. Set the viewport (a harmless real call).
        const SturdyViewport viewport{0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f};
        if (sturdy_rhi_render_pass_set_viewport(pass, &viewport) != STURDY_OK) return STURDY_ERROR_INTERNAL;
        SturdyTexture texture{};
        SturdyTextureView view{};
        if (sturdy_node_record_texture(record, SturdyNodeTexture{0}, &texture, &view) == STURDY_OK && texture.id != 0 && view.id != 0) ++probe->resolved_ok;
        return STURDY_OK;
    }

    void STURDY_ABI_CALL release_probe_user(void *user) { ++static_cast<Probe *>(user)->released; }

    SturdyResult STURDY_ABI_CALL execute_clear(SturdyNodeContext context, void *user) {
        auto *probe = static_cast<Probe *>(user);
        ++probe->execute_calls;
        SturdyNodeTexture out{};
        if (sturdy_node_pin_texture(context, "out", &out) != STURDY_OK) return STURDY_ERROR_INTERNAL;
        SturdyNodeColorAttachment color{};
        color.texture = out;
        color.load_op = STURDY_LOAD_OP_CLEAR;
        color.store_op = STURDY_STORE_OP_STORE;
        color.clear_color[0] = 0.25f;
        color.clear_color[1] = 0.5f;
        color.clear_color[2] = 0.75f;
        color.clear_color[3] = 1.0f;
        SturdyNodeRenderPassDesc desc{};
        desc.struct_size = sizeof(desc);
        desc.label = "ffi clear";
        desc.color_attachments = &color;
        desc.color_attachment_count = 1;
        desc.render_area_width = 32;
        desc.render_area_height = 32;
        // The record callback runs later, on the engine's recording; a pass-owned pointer proves the release contract.
        return sturdy_node_add_render_pass(context, &desc, record_clear, probe, nullptr);
    }

    // ---- foreign node 2: blits its input to an exported RGBA32F texture ----

    void STURDY_ABI_CALL describe_blit(SturdyNodeDecl decl, SturdyNodeConfig, void *) {
        (void)sturdy_node_decl_set_kind(decl, STURDY_NODE_KIND_GRAPHICS); // a blit needs a graphics queue
        SturdyNodePinDesc in{};
        in.struct_size = sizeof(in);
        in.name = "in";
        in.direction = STURDY_NODE_PIN_INPUT;
        in.access = STURDY_NODE_ACCESS_TRANSFER_READ;
        (void)sturdy_node_decl_add_pin(decl, &in);
        SturdyNodePinDesc out{};
        out.struct_size = sizeof(out);
        out.name = "out";
        out.direction = STURDY_NODE_PIN_OUTPUT;
        out.access = STURDY_NODE_ACCESS_TRANSFER_WRITE;
        out.exported = STURDY_TRUE;
        out.resource_kind = STURDY_NODE_RESOURCE_TEXTURE;
        out.format = STURDY_FORMAT_RGBA32_FLOAT;
        out.width = 2;
        out.height = 2;
        out.texture_usage = STURDY_TEXTURE_USAGE_TRANSFER_DST | STURDY_TEXTURE_USAGE_TRANSFER_SRC | STURDY_TEXTURE_USAGE_SAMPLED;
        (void)sturdy_node_decl_add_pin(decl, &out);
    }

    SturdyResult STURDY_ABI_CALL execute_blit(SturdyNodeContext context, void *) {
        SturdyNodeTexture in{}, out{};
        if (sturdy_node_pin_texture(context, "in", &in) != STURDY_OK || sturdy_node_pin_texture(context, "out", &out) != STURDY_OK) return STURDY_ERROR_INTERNAL;
        return sturdy_node_add_blit_pass(context, "ffi blit", in, out, STURDY_FALSE);
    }

    [[nodiscard]] bool read_first_texel(RHI::RhiDevice &device, RHI::TextureHandle texture, uint32_t width, uint32_t height, float (&out)[4]) {
        auto readback = device.create_buffer(RHI::BufferDesc{.size = u64{width} * height * 16, .usage = RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::HostReadback, .label = "ffi readback"});
        auto encoder = device.create_command_encoder();
        if (!readback || !encoder) return false;
        const RHI::TextureBarrier to_copy{.texture = texture, .src_stage = RHI::PipelineStage::AllCommands, .src_access = RHI::AccessFlags::ShaderWrite | RHI::AccessFlags::TransferWrite,
                                          .dst_stage = RHI::PipelineStage::Transfer, .dst_access = RHI::AccessFlags::TransferRead, .old_layout = RHI::TextureLayout::General,
                                          .new_layout = RHI::TextureLayout::TransferSrc};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_copy, 1});
        (*encoder)->copy_texture_to_buffer(texture, *readback, RHI::BufferTextureCopy{.texture_extent = {width, height, 1}});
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

} // namespace

int main() {
    if (std::getenv("STURDY_RUN_FFI_GPU_TEST") == nullptr) {
        std::puts("SKIP: set STURDY_RUN_FFI_GPU_TEST=1 to run this test (it starts a real Vulkan device)");
        return 0;
    }
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());

    WindowManager::WindowManager window_manager;
    WindowManager::WindowConfig window_config{};
    window_config.title = "RenderGraphFfiGpuTest";
    window_config.extent = {64, 64};
    window_config.visible = false;
    window_config.graphics_api = WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::puts("SKIP: could not create a window");
        return 0;
    }
    auto engine_object = std::make_unique<Engine::Engine>();
    std::optional<Core::RenderSurfaceHandle> surface;
    std::string skip_reason;
    (void)window_manager.with_window(*window_id, [&](WindowManager::Window &window) {
        auto initialized = engine_object->initialize(window);
        if (!initialized) {
            skip_reason = initialized.error().message;
            return false;
        }
        surface = *initialized;
        return true;
    });
    if (!surface || engine_object->rhi_device() == nullptr) {
        std::printf("SKIP: no Vulkan device available (%s)\n", skip_reason.c_str());
        return 0;
    }
    RHI::RhiDevice &device = *engine_object->rhi_device();

    using SFT::Ffi::HandleKind;
    using SFT::Ffi::ScopedHandle;
    const ScopedHandle engine_handle{HandleKind::Engine, engine_object.get()};
    const SturdyEngine engine{engine_handle.token()};

    Probe probe;
    float first[4]{}, second[4]{};
    {
        SturdyRenderGraph graph{};
        check(sturdy_render_graph_create(engine, nullptr, &graph) == STURDY_OK, "a graph is created on the engine's device");
        SturdyNodeTypeDesc clear_type{};
        clear_type.struct_size = sizeof(clear_type);
        clear_type.name = "ffi.clear";
        clear_type.describe = describe_clear;
        clear_type.execute = execute_clear;
        clear_type.user = &probe;
        clear_type.release = release_probe_user;
        SturdyNodeTypeDesc blit_type{};
        blit_type.struct_size = sizeof(blit_type);
        blit_type.name = "ffi.blit";
        blit_type.describe = describe_blit;
        blit_type.execute = execute_blit;
        check(sturdy_render_graph_register_node_type(graph, &clear_type) == STURDY_OK && sturdy_render_graph_register_node_type(graph, &blit_type) == STURDY_OK,
              "the two foreign node types are registered");

        SturdyRenderGraphNode clear{}, blit{};
        check(sturdy_render_graph_add_node(graph, "ffi.clear", "clear", &clear) == STURDY_OK && sturdy_render_graph_add_node(graph, "ffi.blit", "blit", &blit) == STURDY_OK, "the nodes are added");
        check(sturdy_render_graph_connect(graph, clear, "out", blit, "in", 0, nullptr) == STURDY_OK, "the foreign nodes are connected");

        SturdyRenderGraphResult result{};
        check(sturdy_render_graph_execute(graph, 20000, &result) == STURDY_OK, "the graph executes");
        char message[512] = {};
        size_t length = 0;
        (void)sturdy_render_graph_last_message(graph, message, sizeof(message), &length);
        if (result.outcome != STURDY_RENDER_GRAPH_OUTCOME_COMPLETE) (void)std::fprintf(stderr, "execution message: %s\n", message);
        check(result.outcome == STURDY_RENDER_GRAPH_OUTCOME_COMPLETE && result.error_count == 0, "the execution completes with no errors");
        check(probe.execute_calls == 1 && probe.record_calls == 1, "the foreign execute ran once and its pass was recorded once");
        check(probe.resolved_ok == 1, "the record callback resolved the graph texture to RHI handles");

        SturdyTexture exported{};
        uint32_t width = 0, height = 0;
        check(sturdy_render_graph_exported_texture(graph, "blit.out", &exported, &width, &height) == STURDY_OK && width == 2 && height == 2, "the blit's exported texture is available");
        if (exported.id != 0) {
            check(read_first_texel(device, RHI::TextureHandle{exported.id}, width, height, first), "the exported texture is read back");
            check(std::abs(first[0] - 0.25f) < 0.01f && std::abs(first[1] - 0.5f) < 0.01f && std::abs(first[2] - 0.75f) < 0.01f && std::abs(first[3] - 1.0f) < 0.01f,
                  "the foreign clear reached the foreign blit's output");
        }
        (void)second;
        check(sturdy_render_graph_release_export(graph, "blit.out") == STURDY_OK, "the export is released");
        check(probe.released == 0, "the foreign data is kept while the graph lives");
        check(sturdy_render_graph_release(graph) == STURDY_OK, "the graph is released");
    }
    check(probe.released == 1, "the foreign type's data is released exactly once after the graph and its executions are gone");

    engine_object->wait_idle();
    engine_object.reset();
    if (failures == 0) std::puts("RenderGraphFfiGpuTest: ok");
    return failures == 0 ? 0 : 1;
}
