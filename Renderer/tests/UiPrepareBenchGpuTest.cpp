#include <Async/Async.hpp>
#include <Renderer/RendererModule.hpp>
#include <Renderer/UI/UI.hpp>
#include <Renderer/UI/Svg/SvgIcon.hpp>
#include <WindowManager/WindowManager.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <vector>

// Baseline for the UI CPU path (UiRenderer::prepare and the layout feeding it). Not a pass/fail test: it builds a UI with tens of
// thousands of glyph instances and a few thousand quads, renders it for a cold frame and then a run of steady frames, and logs both.
//
// The glyph set is deliberately small (a few dozen distinct glyphs repeated across every row): the text atlas is an LRU cache that
// only holds what is in use, so the steady frames measure the CPU loops (instance build, paint expansion) and not atlas fills. The
// first frame is reported separately because it pays the misses, rasterisation and uploads.
//
// Run with STURDY_PERF_LOG=1 for the per-phase PERFUI breakdown (reported every 2000 frames; raise STURDY_UI_BENCH_FRAMES to see it).
// STURDY_UI_BENCH_FRAMES (default 300) sets the steady frame count. Needs a real Vulkan device: otherwise prints SKIP and succeeds.

namespace {

    using namespace SFT;
    using namespace SFT::Renderer;

    constexpr u32 kWidth = 1920;
    constexpr u32 kHeight = 1080;
    constexpr u32 kRows = 90;          // text rows
    constexpr u32 kGlyphsPerRow = 560; // 90 * 560 = 50,400 glyph instances
    constexpr u32 kQuadColumns = 64;
    constexpr u32 kQuadRows = 48; // 3,072 quads
    constexpr u32 kWarmupFrames = 8;

    struct Harness {
        SFT::Renderer::Renderer renderer;
        Core::RenderSurfaceHandle surface{};
        OffscreenRenderTargetHandle target{};
        u64 frame = 0;
    };

    /// One long line built from a small repeating alphabet so the atlas working set stays tiny (ustr is immovable, so the caller builds it).
    std::string make_row_text() {
        constexpr std::string_view alphabet = "the quick brown fox jumps over a lazy dog 0123456789 ";
        std::string text;
        text.reserve(kGlyphsPerRow);
        for (u32 i = 0; i < kGlyphsPerRow; ++i) {
            text.push_back(alphabet[i % alphabet.size()]);
        }
        return text;
    }

    void build_ui(UI::Context &ctx, const ustr &row_text) {
        auto root = ctx.element(UI::ElementDecl{
            .sizing = {UI::SizingAxis::fixed(static_cast<f32>(kWidth)), UI::SizingAxis::fixed(static_cast<f32>(kHeight))},
            .direction = UI::LayoutDirection::TopToBottom,
        });
        for (u32 r = 0; r < kQuadRows; ++r) {
            auto row = ctx.element(UI::ElementDecl{
                .sizing = {UI::SizingAxis::grow(), UI::SizingAxis::fixed(4.0f)},
                .direction = UI::LayoutDirection::LeftToRight,
            });
            for (u32 c = 0; c < kQuadColumns; ++c) {
                const f64 shade = static_cast<f64>((r * 7 + c * 13) % 16) / 16.0;
                auto quad = ctx.element(UI::ElementDecl{
                    .sizing = {UI::SizingAxis::grow(), UI::SizingAxis::grow()},
                    .background_color = UI::Color{shade, 0.4, 1.0 - shade, 1.0},
                });
            }
        }
        for (u32 r = 0; r < kRows; ++r) {
            ctx.text(row_text, UI::TextStyle{.font_size = 8});
        }
    }

    /// Small helper: text from a runtime string (the UI copies it into the frame).
    void label(UI::Context &ctx, const std::string &text, UI::TextStyle style) {
        const ustr content(text.c_str(), text.size());
        ctx.text(content, style);
    }

    /// A dashboard-shaped workload that changes every frame: a sidebar of rows, a table whose numbers tick, cards with borders, rounded
    /// corners and wrapped paragraphs, and animated line graphs. Roughly 1,400 elements and 9-14k glyphs of mixed sizes.
    void build_dashboard(UI::Context &ctx, u32 frame) {
        const auto grow = UI::SizingAxis::grow();
        const f32 t = static_cast<f32>(frame) * (1.0f / 60.0f);
        auto root = ctx.element(UI::ElementDecl{
            .sizing = {UI::SizingAxis::fixed(static_cast<f32>(kWidth)), UI::SizingAxis::fixed(static_cast<f32>(kHeight))},
            .direction = UI::LayoutDirection::TopToBottom,
            .background_color = UI::Color{0.07, 0.08, 0.10, 1.0},
        });
        {
            auto bar = ctx.element(UI::ElementDecl{
                .sizing = {grow, UI::SizingAxis::fixed(40.0f)},
                .padding = UI::Padding{16, 16, 8, 8},
                .background_color = UI::Color{0.11, 0.12, 0.15, 1.0},
            });
            label(ctx, std::format("Dashboard - frame {} - {:.1f} fps", frame, 60.0 + 3.0 * std::sin(t)), UI::TextStyle{.font_size = 20});
        }
        auto body = ctx.element(UI::ElementDecl{.sizing = {grow, grow}, .direction = UI::LayoutDirection::LeftToRight});
        {
            auto side = ctx.element(UI::ElementDecl{
                .sizing = {UI::SizingAxis::fixed(260.0f), grow},
                .padding = UI::Padding::all(8),
                .child_gap = 4,
                .direction = UI::LayoutDirection::TopToBottom,
                .background_color = UI::Color{0.09, 0.10, 0.12, 1.0},
            });
            for (u32 i = 0; i < 36; ++i) {
                const bool hot = (i + frame / 20) % 9 == 0;
                auto item = ctx.element(UI::ElementDecl{
                    .sizing = {grow, UI::SizingAxis::fixed(22.0f)},
                    .padding = UI::Padding{10, 10, 3, 3},
                    .background_color = hot ? UI::Color{0.20, 0.35, 0.65, 1.0} : UI::Color{0.13, 0.14, 0.17, 1.0},
                    .corner_radius = UI::CornerRadius::all(6.0f),
                });
                label(ctx, std::format("Project item number {}", i * 37 % 101), UI::TextStyle{.font_size = 13});
            }
        }
        auto main = ctx.element(UI::ElementDecl{
            .sizing = {grow, grow},
            .padding = UI::Padding::all(12),
            .child_gap = 12,
            .direction = UI::LayoutDirection::TopToBottom,
        });
        {
            // Each section is its own block: an element scope stays open until its variable dies, so without the blocks a section would
            // become a child of the one before it.
            {
            // Cards.
            auto cards = ctx.element(UI::ElementDecl{
                .sizing = {grow, UI::SizingAxis::fixed(220.0f)}, .child_gap = 12, .direction = UI::LayoutDirection::LeftToRight});
            for (u32 c = 0; c < 4; ++c) {
                auto card = ctx.element(UI::ElementDecl{
                    .sizing = {grow, grow},
                    .padding = UI::Padding::all(12),
                    .child_gap = 6,
                    .direction = UI::LayoutDirection::TopToBottom,
                    .background_color = UI::Color{0.12, 0.13, 0.17, 1.0},
                    .corner_radius = UI::CornerRadius::all(12.0f),
                    .border = UI::BorderStyle{.color = UI::Color{0.3, 0.32, 0.4, 1.0}, .width = UI::BorderWidth::all(1)},
                });
                label(ctx, std::format("Card {} - {}", c + 1, 1000 + (frame * (c + 3)) % 9000), UI::TextStyle{.font_size = 22});
                label(ctx,
                      "The quick brown fox jumps over the lazy dog while the build farm reports steady progress on every pipeline, "
                      "and the scheduler keeps its queues short so latency stays low for interactive work across the whole cluster.",
                      UI::TextStyle{.font_size = 14});
            }
            }
            {
            // Table.
            auto table = ctx.element(UI::ElementDecl{
                .sizing = {grow, UI::SizingAxis::fixed(520.0f)},
                .direction = UI::LayoutDirection::TopToBottom,
                .background_color = UI::Color{0.10, 0.11, 0.14, 1.0},
                .corner_radius = UI::CornerRadius::all(8.0f),
            });
            for (u32 r = 0; r < 26; ++r) {
                auto row = ctx.element(UI::ElementDecl{
                    .sizing = {grow, UI::SizingAxis::fixed(19.0f)},
                    .padding = UI::Padding{8, 8, 1, 1},
                    .child_gap = 8,
                    .direction = UI::LayoutDirection::LeftToRight,
                    .background_color = (r & 1) ? UI::Color{0.12, 0.13, 0.16, 1.0} : UI::Color{0.10, 0.11, 0.14, 1.0},
                });
                for (u32 col = 0; col < 8; ++col) {
                    auto cell = ctx.element(UI::ElementDecl{.sizing = {grow, grow}});
                    const u32 v = (r * 7919 + col * 104729 + (col == 3 || col == 6 ? frame * 13 : 0)) % 1000000;
                    label(ctx, col == 0 ? std::format("node-{:03}", r) : std::format("{}.{:03}", v / 1000, v % 1000),
                          UI::TextStyle{.font_size = 12});
                }
            }
            }
            {
            // Graphs.
            auto graphs = ctx.element(UI::ElementDecl{
                .sizing = {grow, grow}, .child_gap = 12, .direction = UI::LayoutDirection::LeftToRight});
            for (u32 g = 0; g < 3; ++g) {
                std::vector<glm::vec2> points;
                points.reserve(256);
                for (u32 p = 0; p < 256; ++p) {
                    const f32 x = static_cast<f32>(p) * 1.4f;
                    points.emplace_back(x, 40.0f + 30.0f * std::sin(static_cast<f32>(p) * 0.07f * static_cast<f32>(g + 1) + t * 2.0f));
                }
                ctx.stroke_polyline(UI::ElementDecl{.sizing = {grow, grow},
                                                    .background_color = UI::Color{0.10, 0.11, 0.14, 1.0},
                                                    .corner_radius = UI::CornerRadius::all(8.0f)},
                                    points, UI::StrokeStyle{.color = UI::Color{0.3, 0.8, 0.5, 1.0}, .width = 2.0f});
            }
            }
        }
    }

    /// Textures the widgets scene draws: small solid images (distinct handles, so texture batching has something to do) and SVG icons.
    std::vector<TextureHandle> g_image_textures;
    std::vector<TextureHandle> g_icon_textures;

    UString make_id(const std::string &text) {
        const ustr view(text.c_str(), text.size());
        return UString{view};
    }

    struct WidgetStates {
        std::vector<UI::ToggleState> switches, radios;
        std::vector<UI::SliderState> sliders;
        std::vector<UI::ButtonState> buttons;
    };
    constexpr u32 kSettingsRows = 36;

    /// A settings panel plus a gallery: switches, radios and continuous sliders (fractional thumb and fill positions that move every
    /// frame), buttons, a grid of images and a strip of SVG icons. Each widget has its own id.
    void build_widgets(UI::Context &ctx, u32 frame, WidgetStates &states) {
        const auto grow = UI::SizingAxis::grow();
        const f32 t = static_cast<f32>(frame) * (1.0f / 60.0f);
        const f32 dt = 1.0f / 60.0f;
        auto root = ctx.element(UI::ElementDecl{
            .sizing = {UI::SizingAxis::fixed(static_cast<f32>(kWidth)), UI::SizingAxis::fixed(static_cast<f32>(kHeight))},
            .padding = UI::Padding::all(12),
            .child_gap = 16,
            .direction = UI::LayoutDirection::LeftToRight,
            .background_color = UI::Color{0.07, 0.08, 0.10, 1.0},
        });
        {
            auto panel = ctx.element(UI::ElementDecl{
                .sizing = {UI::SizingAxis::fixed(760.0f), grow},
                .padding = UI::Padding::all(10),
                .child_gap = 4,
                .direction = UI::LayoutDirection::TopToBottom,
                .background_color = UI::Color{0.10, 0.11, 0.14, 1.0},
                .corner_radius = UI::CornerRadius::all(10.0f),
            });
            UI::ToggleStyle toggle_style{};
            UI::SliderStyle slider_style{};
            UI::ButtonStyle button_style{};
            button_style.corner_radius = UI::CornerRadius::all(6.0f);
            for (u32 r = 0; r < kSettingsRows; ++r) {
                const std::string n = std::to_string(r);
                auto row = ctx.element(UI::ElementDecl{
                    .sizing = {grow, UI::SizingAxis::fixed(24.0f)},
                    .child_gap = 14,
                    .child_alignment = {UI::AlignX::Left, UI::AlignY::Center},
                    .direction = UI::LayoutDirection::LeftToRight,
                    .id = make_id("row" + n),
                });
                {
                    auto label_cell = ctx.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(150.0f), grow}, .id = make_id("lc" + n)});
                    label(ctx, "Setting number " + n, UI::TextStyle{.font_size = 13});
                }
                (void)UI::switch_toggle(ctx,
                                        UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(41.3f), UI::SizingAxis::fixed(22.4f)}, .id = make_id("sw" + n)},
                                        toggle_style, states.switches[r], dt, ((r + frame / 90) & 1) != 0, true);
                const f64 value = 0.5 + 0.5 * std::sin(static_cast<f64>(t) * (0.6 + 0.05 * r) + r);
                (void)UI::slider(ctx,
                                 UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(237.7f), UI::SizingAxis::fixed(20.0f)}, .id = make_id("sl" + n)},
                                 UI::SliderConfig{.min = 0.0, .max = 1.0, .step = std::nullopt}, slider_style, states.sliders[r], value);
                for (u32 k = 0; k < 3; ++k) {
                    (void)UI::radio_button(ctx,
                                           UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(17.6f), UI::SizingAxis::fixed(17.6f)},
                                                           .id = make_id("rb" + n + "_" + std::to_string(k))},
                                           toggle_style, states.radios[r * 3 + k], dt, k == (r + frame / 120) % 3, true);
                }
                {
                    auto b = UI::button(ctx,
                                        UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(64.0f), UI::SizingAxis::fixed(22.0f)},
                                                        .child_alignment = {UI::AlignX::Center, UI::AlignY::Center},
                                                        .id = make_id("bt" + n)},
                                        button_style, states.buttons[r], dt);
                    label(ctx, "Apply", UI::TextStyle{.font_size = 12});
                }
            }
        }
        {
            auto gallery = ctx.element(UI::ElementDecl{
                .sizing = {grow, grow},
                .child_gap = 10,
                .direction = UI::LayoutDirection::TopToBottom,
            });
            for (u32 gy = 0; gy < 8; ++gy) {
                auto line = ctx.element(UI::ElementDecl{
                    .sizing = {grow, UI::SizingAxis::fixed(76.0f)}, .child_gap = 8, .direction = UI::LayoutDirection::LeftToRight,
                    .id = make_id("gl" + std::to_string(gy))});
                for (u32 gx = 0; gx < 12; ++gx) {
                    ctx.image(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(72.0f), UI::SizingAxis::fixed(72.0f)},
                                              .corner_radius = UI::CornerRadius::all(10.0f),
                                              .id = make_id("im" + std::to_string(gy) + "_" + std::to_string(gx))},
                              g_image_textures[(gy * 12 + gx) % g_image_textures.size()]);
                }
            }
            for (u32 sy = 0; sy < 6; ++sy) {
                auto line = ctx.element(UI::ElementDecl{
                    .sizing = {grow, UI::SizingAxis::fixed(26.0f)}, .child_gap = 6, .direction = UI::LayoutDirection::LeftToRight,
                    .id = make_id("il" + std::to_string(sy))});
                for (u32 sx = 0; sx < 24; ++sx) {
                    ctx.svg(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(24.0f), UI::SizingAxis::fixed(24.0f)},
                                            .id = make_id("ic" + std::to_string(sy) + "_" + std::to_string(sx))},
                            g_icon_textures[(sy * 24 + sx) % g_icon_textures.size()]);
                }
            }
        }
    }

    bool g_dashboard = false;
    bool g_widgets = false;
    WidgetStates g_widget_states;
    /// Per-frame time spent declaring the UI (begin_frame + the build function), for every frame run.
    std::vector<f64> g_build_ms;

    bool render_frame(Harness &h, UI::UiSurface &ui) {
        RenderFrameDesc desc{};
        desc.surface = h.surface;
        desc.offscreen_target = h.target;
        desc.frame.framebuffer_width = kWidth;
        desc.frame.framebuffer_height = kHeight;
        desc.frame.frame_index = h.frame++;
        desc.view.render_graph.render_scene = false;
        desc.view.render_graph.frame.tone_mapping.enabled = false;
        desc.view.render_graph.frame.bloom.enabled = false;
        desc.view.render_graph.frame.shadows.enabled = false;
        desc.view.render_graph.frame.ambient_occlusion.enabled = false;
        desc.view.render_graph.frame.execution_mode = SFT::RenderSettings::ExecutionMode::WaitForCompletion;
        desc.view.render_graph.overlay_passes.push_back(ui.finish_overlay(&h.renderer));
        if (Core::RendererResult r = h.renderer.render_frame(desc); !r) {
            Foundation::log_error("render_frame failed: {}", r.error().message);
            return false;
        }
        h.renderer.wait_idle();
        return true;
    }

    /// Builds the UI and renders it once; returns the wall time in milliseconds, or a negative value on failure.
    f64 run_frame(Harness &h, UI::UiSurface &ui, const ustr &row_text) {
        const auto start = std::chrono::steady_clock::now();
        UI::Context &ctx = ui.begin_frame({static_cast<f32>(kWidth), static_cast<f32>(kHeight)}, 1.0f / 60.0f);
        if (g_widgets) {
            build_widgets(ctx, static_cast<u32>(h.frame), g_widget_states);
        } else if (g_dashboard) {
            build_dashboard(ctx, static_cast<u32>(h.frame));
        } else {
            build_ui(ctx, row_text);
        }
        const auto built = std::chrono::steady_clock::now();
        g_build_ms.push_back(std::chrono::duration<f64, std::milli>(built - start).count());
        if (!render_frame(h, ui)) {
            return -1.0;
        }
        return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());

    u32 steady_frames = 300;
    if (const char *env = std::getenv("STURDY_UI_BENCH_FRAMES")) {
        steady_frames = std::max<u32>(1, static_cast<u32>(std::strtoul(env, nullptr, 10)));
    }

    if (const char *scene = std::getenv("STURDY_UI_BENCH_SCENE")) {
        g_dashboard = std::string_view{scene} == "dashboard";
        g_widgets = std::string_view{scene} == "widgets";
    }

    auto harness_owner = std::make_unique<Harness>();
    Harness &harness = *harness_owner;

    SFT::WindowManager::WindowManager window_manager;
    SFT::WindowManager::WindowConfig window_config{};
    window_config.title = "UiPrepareBenchGpuTest";
    window_config.extent = {kWidth, kHeight};
    window_config.visible = false;
    window_config.graphics_api = SFT::WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<SFT::WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        Foundation::log_warn("SKIP: could not create a window ({})", window_id.error().message);
        return 0;
    }
    std::string skip_reason;
    auto initialized = window_manager.with_window(*window_id, [&](SFT::WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "UiPrepareBenchGpuTest";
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
        Foundation::log_warn("SKIP: no Vulkan device available ({})", skip_reason);
        return 0;
    }
    auto target = harness.renderer.create_offscreen_render_target(
        OffscreenRenderTargetDescription{.extent = {kWidth, kHeight}, .label = "ui prepare bench target"});
    if (!target) {
        Foundation::log_error("off-screen target: {}", target.error().message);
        return 1;
    }
    harness.target = *target;

    UI::UiSurface ui;
    if (!ui.ensure_ready(*harness.renderer.rhi_device(), RHI::Format::BGRA8UnormSrgb)) {
        Foundation::log_error("UI surface could not be created");
        return 1;
    }

    if (g_widgets) {
        g_widget_states.switches.resize(kSettingsRows);
        g_widget_states.sliders.resize(kSettingsRows);
        g_widget_states.buttons.resize(kSettingsRows);
        g_widget_states.radios.resize(kSettingsRows * 3);
        // Eight distinct solid 8x8 images.
        for (u32 i = 0; i < 8; ++i) {
            std::vector<std::byte> pixels(8u * 8u * 4u);
            for (usize p = 0; p < 64; ++p) {
                pixels[p * 4] = static_cast<std::byte>(40 + i * 25);
                pixels[p * 4 + 1] = static_cast<std::byte>(200 - i * 20);
                pixels[p * 4 + 2] = static_cast<std::byte>(90 + (p % 8) * 20);
                pixels[p * 4 + 3] = std::byte{255};
            }
            auto created = harness.renderer.create_texture(8, 8, RHI::Format::RGBA8Unorm,
                                                           std::span<const std::byte>{pixels.data(), pixels.size()}, "bench image");
            if (!created) {
                Foundation::log_error("bench texture: {}", created.error().message);
                return 1;
            }
            g_image_textures.push_back(*created);
        }
        // Four SVG icons, rasterized the way the asset manager does (at the size the UI shows them, here 48 px for a 24 unit icon on a
        // 2x display).
        constexpr const char *icons[] = {
            R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#e8eaf0" stroke-width="2" stroke-linecap="round"><path d="M3 12 L12 3 L21 12"/><path d="M5 10 V20 H19 V10"/></svg>)svg",
            R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="#e8eaf0"><circle cx="12" cy="12" r="9"/></svg>)svg",
            R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#7fd1ff" stroke-width="2"><rect x="4" y="4" width="16" height="16" rx="3"/><path d="M8 12 L11 15 L16 9"/></svg>)svg",
            R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="#ffcf66"><path d="M12 2 L15 9 L22 9.5 L17 14.5 L18.5 22 L12 18 L5.5 22 L7 14.5 L2 9.5 L9 9 Z"/></svg>)svg",
        };
        for (const char *svg : icons) {
            const auto raster = UI::Svg::rasterize_svg_data(svg, 48.0f);
            if (!raster) {
                Foundation::log_error("bench svg did not rasterize");
                return 1;
            }
            auto created = harness.renderer.create_texture(raster->width, raster->height, RHI::Format::RGBA8Unorm,
                                                           std::span<const std::byte>{raster->rgba.data(), raster->rgba.size()}, "bench icon");
            if (!created) {
                Foundation::log_error("bench icon texture: {}", created.error().message);
                return 1;
            }
            g_icon_textures.push_back(*created);
        }
    }

    const std::string row_utf8 = make_row_text();
    const ustr row_text(row_utf8.c_str(), row_utf8.size());

    const f64 cold_ms = run_frame(harness, ui, row_text);
    if (cold_ms < 0.0) {
        return 1;
    }
    for (u32 i = 0; i < kWarmupFrames; ++i) {
        if (run_frame(harness, ui, row_text) < 0.0) {
            return 1;
        }
    }

    g_build_ms.clear();
    std::vector<f64> samples;
    samples.reserve(steady_frames);
    for (u32 i = 0; i < steady_frames; ++i) {
        const f64 ms = run_frame(harness, ui, row_text);
        if (ms < 0.0) {
            return 1;
        }
        samples.push_back(ms);
    }
    std::ranges::sort(g_build_ms);
    Foundation::log_warn("UiPrepareBench scene={} build_median_ms={:.3f} build_p95_ms={:.3f} (the rest of the frame is render_frame incl. prepare + GPU wait)",
                         g_widgets ? "widgets" : g_dashboard ? "dashboard" : "wall", g_build_ms[g_build_ms.size() / 2],
                         g_build_ms[std::min(g_build_ms.size() - 1, g_build_ms.size() * 95 / 100)]);
    std::ranges::sort(samples);
    f64 sum = 0.0;
    for (const f64 s : samples) {
        sum += s;
    }
    Foundation::log_warn("UiPrepareBench glyphs={} quads={} cold_ms={:.3f} steady n={} min_ms={:.3f} median_ms={:.3f} mean_ms={:.3f} p95_ms={:.3f}",
                         kRows * kGlyphsPerRow, kQuadColumns * kQuadRows, cold_ms, samples.size(), samples.front(),
                         samples[samples.size() / 2], sum / static_cast<f64>(samples.size()),
                         samples[std::min(samples.size() - 1, samples.size() * 95 / 100)]);

    ui.destroy(*harness.renderer.rhi_device());
    harness.renderer.wait_idle();
    // The renderer's swapchain must go before the window it presents to.
    harness_owner.reset();
    // Render recording uses Async::Scheduler workers; leaving them running at exit terminates the process.
    SFT::Async::Scheduler::shutdown();
    return 0;
}
