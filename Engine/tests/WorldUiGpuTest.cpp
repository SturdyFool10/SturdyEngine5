/// UI in the world from the ECS: an entity with an off-screen `UiTree`, a `WorldTransform` and a `WorldUiPanel` shows up as a panel in the engine's
/// frame (composited by the node render graph, compiled asynchronously), follows its entity, hides on request, and receives pointer input from a
/// camera ray. Needs a real Vulkan device; prints SKIP and succeeds without one.

#include <Async/Scheduler.hpp>
#include <Engine/EngineModule.hpp>
#include <Engine/WorldUi.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <thread>

namespace {

    using namespace SFT;
    int failures = 0;
    constexpr u32 kSize = 128;

    bool check(bool condition, const std::string &message) {
        if (!condition) {
            Foundation::log_error("FAILED: {}", message);
            ++failures;
        }
        return condition;
    }

    /// The target's texel at (`x`, `y`) as 0-255 RGB.
    std::optional<std::array<u32, 3>> read_texel(Engine::Engine &engine, Engine::RenderTargetHandle target, u32 x, u32 y) {
        RHI::RhiDevice *device = engine.rhi_device();
        const Renderer::TextureResource *resource = engine.renderer()->texture(engine.offscreen_render_target_texture(target));
        if (device == nullptr || resource == nullptr) return std::nullopt;
        const RHI::Format format = resource->format;
        u32 texel_bytes = 0;
        switch (format) {
            case RHI::Format::BGRA8Unorm:
            case RHI::Format::BGRA8UnormSrgb:
            case RHI::Format::RGBA8Unorm:
            case RHI::Format::RGBA8UnormSrgb: texel_bytes = 4; break;
            case RHI::Format::RGBA16Float: texel_bytes = 8; break;
            default: return std::nullopt;
        }
        const u64 row_pitch = ((static_cast<u64>(kSize) * texel_bytes + 255u) / 256u) * 256u;
        auto buffer = device->create_buffer(RHI::BufferDesc{.size = row_pitch * kSize, .usage = RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::HostReadback, .label = "world ui readback"});
        auto encoder = device->create_command_encoder(RHI::CommandEncoderDesc{.label = "world ui readback"});
        if (!buffer || !encoder) return std::nullopt;
        RHI::TextureBarrier to_transfer{.texture = resource->texture, .src_stage = RHI::PipelineStage::FragmentShader | RHI::PipelineStage::ComputeShader, .src_access = RHI::AccessFlags::ShaderRead,
                                        .dst_stage = RHI::PipelineStage::Transfer, .dst_access = RHI::AccessFlags::TransferRead, .old_layout = RHI::TextureLayout::ShaderReadOnly,
                                        .new_layout = RHI::TextureLayout::TransferSrc};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_transfer, 1});
        (*encoder)->copy_texture_to_buffer(resource->texture, *buffer,
                                           RHI::BufferTextureCopy{.buffer_offset = 0, .buffer_row_length = static_cast<u32>(row_pitch / texel_bytes), .buffer_image_height = kSize, .mip_level = 0,
                                                                  .base_array_layer = 0, .array_layer_count = 1, .texture_offset = {0, 0, 0}, .texture_extent = {kSize, kSize, 1}});
        RHI::TextureBarrier back = to_transfer;
        std::swap(back.src_stage, back.dst_stage);
        std::swap(back.src_access, back.dst_access);
        std::swap(back.old_layout, back.new_layout);
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&back, 1});
        auto command_buffer = (*encoder)->finish();
        auto fence = device->create_fence(RHI::FenceDesc{.label = "world ui readback fence"});
        if (!command_buffer || !fence) return std::nullopt;
        const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
        if (!device->submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1}, .fence = *fence, .flags = RHI::SubmitFlags::OneShot})) return std::nullopt;
        auto waited = device->wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
        if (!waited || !*waited) return std::nullopt;
        auto mapped = device->map_buffer(*buffer);
        if (!mapped) return std::nullopt;
        const auto *texel = reinterpret_cast<const u8 *>(mapped->data()) + y * row_pitch + static_cast<u64>(x) * texel_bytes;
        std::array<u32, 3> rgb{};
        if (texel_bytes == 8) {
            const auto *halves = reinterpret_cast<const u16 *>(texel);
            for (int c = 0; c < 3; ++c) rgb[c] = static_cast<u32>(std::clamp(glm::unpackHalf1x16(halves[c]), 0.0f, 1.0f) * 255.0f + 0.5f);
        } else if (format == RHI::Format::BGRA8Unorm || format == RHI::Format::BGRA8UnormSrgb) {
            rgb = {texel[2], texel[1], texel[0]};
        } else {
            rgb = {texel[0], texel[1], texel[2]};
        }
        device->unmap_buffer(*buffer);
        device->destroy_fence(*fence);
        device->destroy_command_buffer(*command_buffer);
        device->destroy_buffer(*buffer);
        return rgb;
    }

    bool is_red(const std::optional<std::array<u32, 3>> &rgb) { return rgb && (*rgb)[0] > 170 && (*rgb)[1] < 90 && (*rgb)[2] < 90; }
    std::string text(const std::optional<std::array<u32, 3>> &rgb) { return rgb ? std::format("{},{},{}", (*rgb)[0], (*rgb)[1], (*rgb)[2]) : std::string{"none"}; }

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());

    WindowManager::WindowManager window_manager;
    WindowManager::WindowConfig window_config{};
    window_config.title = "WorldUiGpuTest";
    window_config.extent = {kSize, kSize};
    window_config.visible = false;
    window_config.graphics_api = WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        Foundation::log_info("SKIP: could not create a window ({})", window_id.error().message);
        return 0;
    }
    auto engine = std::make_unique<Engine::Engine>();
    std::optional<Core::RenderSurfaceHandle> surface;
    std::string skip_reason;
    (void)window_manager.with_window(*window_id, [&](WindowManager::Window &window) {
        auto initialized = engine->initialize(window);
        if (!initialized) {
            skip_reason = initialized.error().message;
            return false;
        }
        surface = *initialized;
        return true;
    });
    if (!surface) {
        Foundation::log_info("SKIP: no Vulkan device available ({})", skip_reason);
        return 0;
    }
    Engine::WindowSnapshot snapshot{};
    snapshot.id = surface->window_id;
    snapshot.size = {kSize, kSize};
    snapshot.framebuffer_size = {kSize, kSize};
    engine->window_state().sync({snapshot}, surface->window_id);

    // The scene's own off-screen target and the panel's UI target.
    auto main_target = engine->create_offscreen_render_target(Engine::OffscreenRenderTargetDescription{.width = kSize, .height = kSize, .label = UString{std::string_view{"scene"}}});
    auto ui_target = engine->create_offscreen_render_target(Engine::OffscreenRenderTargetDescription{.width = kSize, .height = kSize, .label = UString{std::string_view{"panel ui"}}});
    if (!check(main_target.has_value() && ui_target.has_value(), "the off-screen targets are created")) return 1;

    // The monitor: solid red UI; an entity 2 x 2 m wide at z = -1, the camera at z = 3 looking at the origin.
    const auto draw_ui = [](Engine::UiTreeFrame &frame) {
        auto root = frame.ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(frame.extent.x), UI::SizingAxis::fixed(frame.extent.y)}, .background_color = UI::Color{1.0, 0.0, 0.0, 1.0}});
    };
    Engine::Camera camera = Engine::Camera::perspective(50.0f, 1.0f, 0.1f, 100.0f);
    camera.set_position(glm::vec3{0.0f, 0.0f, 3.0f});
    camera.look_at(glm::vec3{0.0f});
    const glm::mat4 vp = camera.view_projection_matrix();

    const Ecs::Entity monitor = engine->ecs_world().spawn(
        Engine::UiTree{Engine::UiTreeDesc{.name = "monitor", .target = Engine::UiOffscreenTarget{*ui_target}, .builder = draw_ui, .rebuild = Engine::UiRebuildPolicy::OnDirty,
                                          .clear_color = {1.0f, 0.0f, 0.0f, 1.0f}}},
        Engine::WorldTransform{glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 0.0f, -1.0f})}, Engine::WorldUiPanel{.size = {2.0f, 2.0f}});

    u64 frame_index = 0;
    const auto render_scene_frame = [&]() {
        engine->update(1.0 / 60.0);
        (void)engine->render_ui_tree_targets();
        Engine::RenderFrameParameters params{};
        params.camera = camera;
        params.render_graph.description().bloom.enabled = false;
        params.render_graph.description().temporal_upscaler.enabled = false;
        (void)params.render_graph.set_present_target(*main_target);
        const Core::FrameInput frame{.delta_seconds = 1.0 / 60.0, .frame_index = frame_index++, .framebuffer_width = kSize, .framebuffer_height = kSize};
        const Core::RendererResult result = engine->render(engine->prepare_render_frame(*surface, frame, params));
        engine->wait_idle();
        return result.has_value();
    };

    // ---- frames while the panel's kernel compiles: the engine keeps rendering ----
    check(render_scene_frame(), "a frame renders while the world panel is still being prepared");
    check(engine->world_ui().panel_count() == 1, "the engine sees one world UI panel");
    // The first frame requested the kernel; wait for it (frames keep working meanwhile).
    bool shown = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!render_scene_frame()) {
            check(false, "a frame failed while the panel was being prepared");
            break;
        }
        if (is_red(read_texel(*engine, *main_target, kSize / 2, kSize / 2))) {
            shown = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    check(shown, std::format("the panel appears in the frame once its kernel is ready (center {})", text(read_texel(*engine, *main_target, kSize / 2, kSize / 2))));
    check(!is_red(read_texel(*engine, *main_target, 4, 4)), std::format("outside the panel the scene shows (corner {})", text(read_texel(*engine, *main_target, 4, 4))));
    check(engine->render_health().frames_failed == 0, std::format("no frame failed: {}", engine->render_health().last_error));

    // ---- it follows its entity: moved far to the side it leaves the middle of the view ----
    if (auto transform = engine->ecs_world().get_component<Engine::WorldTransform>(monitor)) transform->value = glm::translate(glm::mat4{1.0f}, glm::vec3{6.0f, 0.0f, -1.0f});
    check(render_scene_frame() && render_scene_frame(), "frames render after the entity moved");
    check(!is_red(read_texel(*engine, *main_target, kSize / 2, kSize / 2)), std::format("the moved panel is out of the middle (center {})", text(read_texel(*engine, *main_target, kSize / 2, kSize / 2))));
    if (auto transform = engine->ecs_world().get_component<Engine::WorldTransform>(monitor)) transform->value = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 0.0f, -1.0f});

    // ---- pointer routing: a camera ray through the middle hits the panel at the middle of its UI; one through the corner misses ----
    (void)engine->update(1.0 / 60.0), (void)0;
    const auto hit = engine->world_ui().point_from_screen(vp, camera.position(), glm::vec2{kSize / 2.0f, kSize / 2.0f}, glm::vec2{static_cast<f32>(kSize)}, true);
    check(hit.has_value() && hit->entity == monitor && std::abs(hit->pixel.x - kSize / 2.0f) < 4.0f && std::abs(hit->pixel.y - kSize / 2.0f) < 4.0f,
          "a ray through the middle of the screen hits the middle of the panel's UI");
    check(!engine->world_ui().point_from_screen(vp, camera.position(), glm::vec2{2.0f, 2.0f}, glm::vec2{static_cast<f32>(kSize)}, false).has_value(), "a ray through the corner misses the panel");

    // ---- hiding it, and removing it ----
    if (auto panel = engine->ecs_world().get_component<Engine::WorldUiPanel>(monitor)) panel->visible = false;
    check(render_scene_frame() && render_scene_frame(), "frames render with the panel hidden");
    check(!is_red(read_texel(*engine, *main_target, kSize / 2, kSize / 2)), "a hidden panel is not drawn");
    if (auto panel = engine->ecs_world().get_component<Engine::WorldUiPanel>(monitor)) panel->visible = true;
    check(render_scene_frame() && render_scene_frame(), "frames render with the panel shown again");
    check(is_red(read_texel(*engine, *main_target, kSize / 2, kSize / 2)), "showing it again draws it again");
    // ---- the whole frame through the node graph: the world UI feature is one more node, the panel still shows ----
    engine->frame_graph().install();
    check(render_scene_frame() && render_scene_frame(), "frames render through the engine's node graph");
    check(engine->frame_graph().node("world_ui").has_value() || engine->frame_graph().node("tone_mapping").has_value(), "the engine's passes are nodes");
    check(is_red(read_texel(*engine, *main_target, kSize / 2, kSize / 2)), std::format("the world UI panel shows with the frame running as a node graph (center {})", text(read_texel(*engine, *main_target, kSize / 2, kSize / 2))));
    engine->frame_graph().uninstall();
    check(render_scene_frame() && render_scene_frame() && is_red(read_texel(*engine, *main_target, kSize / 2, kSize / 2)), "and with the flat feature list again");
    engine->ecs_world().destroy(monitor);
    check(render_scene_frame() && render_scene_frame(), "frames render after the entity was destroyed");
    check(engine->world_ui().panel_count() == 0 && !is_red(read_texel(*engine, *main_target, kSize / 2, kSize / 2)), "destroying the entity removes the panel");

    engine.reset();
    Async::Scheduler::shutdown();
    if (failures != 0) {
        Foundation::log_error("{} check(s) failed", failures);
        return 1;
    }
    Foundation::log_info("WorldUiGpuTest: ok");
    std::puts("WorldUiGpuTest: ok"); // the log hides info lines; this one proves the checks ran rather than skipped
    return 0;
}
