#include <Async/Async.hpp>
#include <Renderer/RendererModule.hpp>
#include <Renderer/UI/UI.hpp>
#include <WindowManager/WindowManager.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

// Headless GPU test for pixel snapping (UI/UiPixelSnap.hpp): a bordered box and a radio-style ring are laid out at fractional
// positions and sizes, drawn once with snapping on and once off, and read back. Checks:
//   * snapped: both borders of the box are exactly 2 px wide, carry the same light, and no pixel on a straight edge is half covered
//     (control: without snapping some are);
//   * snapped: the ring's left and right sides carry the same light and it is as tall as it is wide (without snapping they differ).
// It needs a real Vulkan device: otherwise it prints SKIP and succeeds.

namespace {

    using namespace SFT;
    using namespace SFT::Renderer;

    int g_failures = 0;
    constexpr u32 kSize = 256;

    bool check(bool condition, const std::string &message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
        return condition;
    }

    struct Image {
        std::vector<u8> rgb;
        [[nodiscard]] const u8 *at(u32 x, u32 y) const { return &rgb[(static_cast<usize>(y) * kSize + x) * 3]; }
    };

    struct Harness {
        SFT::Renderer::Renderer renderer;
        Core::RenderSurfaceHandle surface{};
        OffscreenRenderTargetHandle target{};
        u64 frame = 0;
    };

    bool read_back(Harness &h, Image &image) {
        RHI::RhiDevice *device = h.renderer.rhi_device();
        const TextureHandle sampled = h.renderer.offscreen_render_target_texture(h.target);
        const TextureResource *resource = h.renderer.texture(sampled);
        if (device == nullptr || resource == nullptr) return false;

        const u64 row_pitch = ((static_cast<u64>(kSize) * 4u + 255u) / 256u) * 256u;
        auto buffer = device->create_buffer(RHI::BufferDesc{
            .size = row_pitch * kSize,
            .usage = RHI::BufferUsage::TransferDst,
            .memory = RHI::MemoryLocation::HostReadback,
            .label = "ui pixel snap test readback",
        });
        if (!buffer) return false;
        auto encoder = device->create_command_encoder(RHI::CommandEncoderDesc{.label = "ui pixel snap test readback"});
        if (!encoder) return false;

        RHI::TextureBarrier to_transfer{
            .texture = resource->texture,
            .src_stage = RHI::PipelineStage::FragmentShader | RHI::PipelineStage::ComputeShader,
            .src_access = RHI::AccessFlags::ShaderRead,
            .dst_stage = RHI::PipelineStage::Transfer,
            .dst_access = RHI::AccessFlags::TransferRead,
            .old_layout = RHI::TextureLayout::ShaderReadOnly,
            .new_layout = RHI::TextureLayout::TransferSrc,
        };
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_transfer, 1});
        (*encoder)->copy_texture_to_buffer(resource->texture, *buffer,
                                           RHI::BufferTextureCopy{
                                               .buffer_offset = 0,
                                               .buffer_row_length = static_cast<u32>(row_pitch / 4u),
                                               .buffer_image_height = kSize,
                                               .mip_level = 0,
                                               .base_array_layer = 0,
                                               .array_layer_count = 1,
                                               .texture_offset = {0, 0, 0},
                                               .texture_extent = {kSize, kSize, 1},
                                           });
        RHI::TextureBarrier back{
            .texture = resource->texture,
            .src_stage = RHI::PipelineStage::Transfer,
            .src_access = RHI::AccessFlags::TransferRead,
            .dst_stage = RHI::PipelineStage::FragmentShader | RHI::PipelineStage::ComputeShader,
            .dst_access = RHI::AccessFlags::ShaderRead,
            .old_layout = RHI::TextureLayout::TransferSrc,
            .new_layout = RHI::TextureLayout::ShaderReadOnly,
        };
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&back, 1});
        auto command_buffer = (*encoder)->finish();
        if (!command_buffer) return false;
        auto fence = device->create_fence(RHI::FenceDesc{.label = "ui pixel snap test readback fence"});
        if (!fence) return false;
        const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
        RHI::SubmitDesc submit{
            .command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1},
            .fence = *fence,
            .flags = RHI::SubmitFlags::OneShot,
            .label = "ui pixel snap test readback submit",
        };
        if (!device->submit(submit)) return false;
        auto waited = device->wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
        if (!waited || !*waited) return false;

        auto mapped = device->map_buffer(*buffer);
        if (!mapped) return false;
        image.rgb.assign(static_cast<usize>(kSize) * kSize * 3, 0);
        for (u32 y = 0; y < kSize; ++y) {
            const auto *row = reinterpret_cast<const u8 *>(mapped->data()) + y * row_pitch;
            for (u32 x = 0; x < kSize; ++x) {
                u8 *dst = &image.rgb[(static_cast<usize>(y) * kSize + x) * 3];
                dst[0] = row[x * 4 + 2];
                dst[1] = row[x * 4 + 1];
                dst[2] = row[x * 4 + 0];
            }
        }
        device->unmap_buffer(*buffer);
        device->destroy_fence(*fence);
        device->destroy_command_buffer(*command_buffer);
        device->destroy_buffer(*buffer);
        return true;
    }


    /// Renders one overlay-only frame containing `ui`'s finished overlay into the off-screen target.
    bool render_ui_frame(Harness &h, UI::UiSurface &ui) {
        RenderFrameDesc desc{};
        desc.surface = h.surface;
        desc.offscreen_target = h.target;
        desc.frame.framebuffer_width = kSize;
        desc.frame.framebuffer_height = kSize;
        desc.frame.frame_index = h.frame++;
        desc.view.render_graph.render_scene = false;
        desc.view.render_graph.frame.tone_mapping.enabled = false;
        desc.view.render_graph.frame.bloom.enabled = false;
        desc.view.render_graph.frame.shadows.enabled = false;
        desc.view.render_graph.frame.ambient_occlusion.enabled = false;
        desc.view.render_graph.frame.execution_mode = SFT::RenderSettings::ExecutionMode::WaitForCompletion;
        desc.view.render_graph.overlay_passes.push_back(ui.finish_overlay(&h.renderer));
        if (Core::RendererResult r = h.renderer.render_frame(desc); !r) {
            std::cerr << "render_frame failed: " << r.error().message << '\n';
            return false;
        }
        h.renderer.wait_idle();
        return true;
    }

    // Two shapes at fractional positions and sizes, white 2 px borders on a black field, laid out on rows 30 px apart:
    //   row 0 (y 20):  a square-cornered box 40.6 x 20.4, x offset 10.3   - every pixel of an edge should be fully on or fully off
    //   row 1 (y 70):  a radio-style ring 20.4 x 20.4, x offset 10.7      - its left and right sides should look the same
    constexpr f32 kBoxX = 10.3f, kBoxW = 40.6f, kBoxH = 20.4f, kBoxY = 20.0f;
    constexpr f32 kRingX = 10.7f, kRingD = 20.4f, kRingY = 70.0f;

    void build_ui(UI::Context &ctx) {
        auto root = ctx.element(UI::ElementDecl{
            .sizing = {UI::SizingAxis::fixed(static_cast<f32>(kSize)), UI::SizingAxis::fixed(static_cast<f32>(kSize))},
            .direction = UI::LayoutDirection::TopToBottom,
            .background_color = UI::Color{0.0, 0.0, 0.0, 1.0},
        });
        // Ids come from the call site by default, and these lambdas run twice from one site, so each element gets an explicit id.
        const auto row = [&](UString line_id, UString lead_id, UString shape_id, f32 x, f32 w, f32 h, f32 radius) {
            auto line = ctx.element(UI::ElementDecl{
                .sizing = {UI::SizingAxis::fixed(static_cast<f32>(kSize)), UI::SizingAxis::fixed(h)},
                .direction = UI::LayoutDirection::LeftToRight,
                .id = std::move(line_id),
            });
            (void)line;
            // An element scope stays open until its variable dies, so siblings need their own blocks.
            {
                auto lead = ctx.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(x), UI::SizingAxis::fixed(1.0f)}, .id = std::move(lead_id)});
                (void)lead;
            }
            {
                auto shape = ctx.element(UI::ElementDecl{
                    .sizing = {UI::SizingAxis::fixed(w), UI::SizingAxis::fixed(h)},
                    .corner_radius = UI::CornerRadius::all(radius),
                    .border = UI::BorderStyle{.color = UI::Color{1.0, 1.0, 1.0, 1.0}, .width = UI::BorderWidth::all(2)},
                    .id = std::move(shape_id),
                });
                (void)shape;
            }
        };
        {
            auto top_gap = ctx.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(1.0f), UI::SizingAxis::fixed(kBoxY)}});
            (void)top_gap;
        }
        row(UString{"box_line"_ustr}, UString{"box_lead"_ustr}, UString{"box_shape"_ustr}, kBoxX, kBoxW, kBoxH, 0.0f);
        {
            auto mid_gap = ctx.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(1.0f), UI::SizingAxis::fixed(kRingY - kBoxY - kBoxH)}});
            (void)mid_gap;
        }
        row(UString{"ring_line"_ustr}, UString{"ring_lead"_ustr}, UString{"ring_shape"_ustr}, kRingX, kRingD, kRingD, kRingD * 0.5f);
    }

    /// A run of consecutive columns on row `y` whose green channel is above `threshold`.
    struct Run {
        u32 begin = 0, end = 0; // [begin, end)
        f64 sum = 0.0;
        [[nodiscard]] u32 width() const { return end - begin; }
    };
    std::vector<Run> runs_on_row(const Image &image, u32 y, u32 threshold = 24) {
        std::vector<Run> runs;
        for (u32 x = 0; x < kSize; ++x) {
            const u32 v = image.at(x, y)[1];
            if (v > threshold) {
                if (runs.empty() || runs.back().end != x) runs.push_back(Run{x, x, 0.0});
                runs.back().end = x + 1;
                runs.back().sum += v;
            }
        }
        return runs;
    }
    /// How many pixels of row `y` are neither fully on nor fully off.
    u32 soft_pixels_on_row(const Image &image, u32 y) {
        u32 soft = 0;
        for (u32 x = 0; x < kSize; ++x) {
            const u32 v = image.at(x, y)[1];
            if (v > 8 && v < 247) ++soft;
        }
        return soft;
    }

    bool render_scene(Harness &h, UI::UiSurface &ui, bool snap, Image &out) {
        for (int i = 0; i < 2; ++i) { // the second frame settles anything that depends on the previous layout
            UI::Context &ctx = ui.begin_frame({static_cast<f32>(kSize), static_cast<f32>(kSize)}, 1.0f / 60.0f);
            ctx.set_pixel_snapping(snap);
            build_ui(ctx);
            if (!render_ui_frame(h, ui)) return false;
        }
        return read_back(h, out);
    }

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());

    auto harness_owner = std::make_unique<Harness>();
    Harness &harness = *harness_owner;

    SFT::WindowManager::WindowManager window_manager;
    SFT::WindowManager::WindowConfig window_config{};
    window_config.title = "UiPixelSnapGpuTest";
    window_config.extent = {kSize, kSize};
    window_config.visible = false;
    window_config.graphics_api = SFT::WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<SFT::WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::cout << "SKIP: could not create a window (" << window_id.error().message << ")\n";
        return 0;
    }
    std::string skip_reason;
    auto initialized = window_manager.with_window(*window_id, [&](SFT::WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "UiPixelSnapGpuTest";
        info.window = &window;
        auto surface = harness.renderer.initialize(info);
        if (!surface) {
            skip_reason = surface.error().message;
            return false;
        }
        harness.surface = *surface;
        return true;
    });
    if (!initialized || !*initialized) {
        std::cout << "SKIP: no Vulkan device available (" << skip_reason << ")\n";
        return 0;
    }
    auto target = harness.renderer.create_offscreen_render_target(
        OffscreenRenderTargetDescription{.extent = {kSize, kSize}, .label = "ui pixel snap test target"});
    if (!target) {
        std::cerr << "FAILED: off-screen target: " << target.error().message << '\n';
        return 1;
    }
    harness.target = *target;

    UI::UiSurface ui;
    if (!ui.ensure_ready(*harness.renderer.rhi_device(), RHI::Format::BGRA8UnormSrgb)) {
        std::cerr << "FAILED: UI surface could not be created\n";
        return 1;
    }

    Image snapped, unsnapped;
    if (!render_scene(harness, ui, true, snapped) || !render_scene(harness, ui, false, unsnapped)) {
        std::cerr << "FAILED: render or readback\n";
        return 1;
    }

    // The box: the mid row crosses the left and right borders.
    const u32 box_mid = static_cast<u32>(kBoxY + kBoxH * 0.5f);
    const u32 ring_mid = static_cast<u32>(kRingY + kRingD * 0.5f);
    {
        const auto runs = runs_on_row(snapped, box_mid);
        check(runs.size() == 2, "snapped box: the mid row crosses two borders (got " + std::to_string(runs.size()) + ")");
        if (runs.size() == 2) {
            check(runs[0].width() == 2 && runs[1].width() == 2, "snapped box: both borders are exactly 2 px wide (got " +
                                                                    std::to_string(runs[0].width()) + " and " + std::to_string(runs[1].width()) + ")");
            check(runs[0].sum == runs[1].sum, "snapped box: both borders carry the same light");
        }
        check(soft_pixels_on_row(snapped, box_mid) == 0, "snapped box: no half-covered pixels on a straight edge (got " +
                                                             std::to_string(soft_pixels_on_row(snapped, box_mid)) + ")");
        check(soft_pixels_on_row(unsnapped, box_mid) > 0, "control: the same box without snapping does have half-covered pixels");
    }
    // The ring: left and right sides are mirror images.
    {
        const auto left_right = [&](const Image &image, const char *name) {
            const auto runs = runs_on_row(image, ring_mid);
            check(runs.size() == 2, std::string(name) + " ring: the center row crosses two sides (got " + std::to_string(runs.size()) + ")");
            if (runs.size() != 2) return 0.0;
            const f64 imbalance = std::abs(runs[0].sum - runs[1].sum) / std::max(runs[0].sum, runs[1].sum);
            std::cout << name << " ring: left run " << runs[0].width() << " px / light " << runs[0].sum << ", right run " << runs[1].width()
                      << " px / light " << runs[1].sum << ", imbalance " << imbalance << '\n';
            return imbalance;
        };
        const f64 snapped_imbalance = left_right(snapped, "snapped");
        const f64 raw_imbalance = left_right(unsnapped, "unsnapped");
        check(snapped_imbalance < 0.02, "snapped ring: left and right sides carry the same light (imbalance " + std::to_string(snapped_imbalance) + ")");
        check(snapped_imbalance <= raw_imbalance + 1e-9, "snapping never makes the ring more lopsided than it was");
        // The ring is round: it is as tall as it is wide.
        u32 top = kSize, bottom = 0, left = kSize, right = 0;
        for (u32 y = 0; y < kSize; ++y) {
            for (u32 x = 0; x < kSize; ++x) {
                if (snapped.at(x, y)[1] > 24 && y >= static_cast<u32>(kRingY) - 2 && y < static_cast<u32>(kRingY + kRingD) + 3) {
                    top = std::min(top, y); bottom = std::max(bottom, y); left = std::min(left, x); right = std::max(right, x);
                }
            }
        }
        check(bottom - top == right - left, "snapped ring: as tall as it is wide (" + std::to_string(right - left + 1) + " x " + std::to_string(bottom - top + 1) + ")");
    }

    ui.destroy(*harness.renderer.rhi_device());
    harness.renderer.wait_idle();
    // The renderer's swapchain must go before the window it presents to.
    harness_owner.reset();
    // Render recording uses Async::Scheduler workers; leaving them running at exit terminates the process.
    SFT::Async::Scheduler::shutdown();
    if (g_failures == 0) {
        std::cout << "UiPixelSnapGpuTest: ok\n";
    }
    return g_failures == 0 ? 0 : 1;
}
