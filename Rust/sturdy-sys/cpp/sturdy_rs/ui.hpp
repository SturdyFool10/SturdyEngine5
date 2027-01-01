// Rust <-> SturdyEngine 5 UI overlay shim: builds one frame of the engine's Clay-style immediate
// mode UI (`SFT::UI::Context`, via `Engine::UiContext`) from a registered Rust closure, plus
// read-only accessors for pointer/text-input state. See ui.rs's module doc comment for scope and
// for why this binds the element/text primitives rather than `Renderer::UiOverlayHooks` directly.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <rust/cxx.h>

#include <Renderer/Text/FontManager.hpp>
#include <Renderer/UI/Docking/DockWorkspace.hpp>

#include <Engine/ForeignUi.hpp>
#include <Renderer/Scene.hpp>
#include <Renderer/UI/UI.hpp>

#include "sturdy_rs/shim.hpp"

namespace sturdy_rs::ui {

    /// `EngineView` re-exported into this bridge's own namespace: `sturdy_rs::ui`'s generated
    /// `ui_bridge.h` refers to it fully-qualified as `::sturdy_rs::ui::EngineView` (matching this
    /// bridge's `namespace = "sturdy_rs::ui"`), not `::sturdy_rs::EngineView` -- unqualified lookup
    /// from inside this namespace would find the latter, but the generated header needs the former
    /// to actually name something.
    using EngineView = sturdy_rs::EngineView;

    struct UiDrawHandle;
    struct UiDebugViewTheme;
    struct UiTreeBuilderHandle;
    struct UiTreeDirtyHandle;
    struct UiTreeDescInfo;
    struct UiTreeFrameInfo;
    struct UiTreeOutcome;
    struct UiTreeStatsInfo;
    struct UiElementDesc;
    struct UiBounds;
    struct UiTextStyle;
    struct UiTexture;
    struct UiSvgOutcome;
    struct UiScrollMetrics;
    struct UiPointerSnapshot;
    struct UiTextInputSnapshot;
    struct UiStrokePath;
    struct UiStrokeGradient;
    struct UiFillQuad;
    struct UiSector;
    struct UiCustomShader;
    struct UiGraphDesc;
    struct UiDockPlacement;
    struct UiDockTabDrag;
    struct UiDockPanelInfo;
    struct UiDockEvents;
    struct UiEffectOutcome;
    struct UiEffectSpec;
    struct UiGradientStop;
    struct UiGradientNode;
    struct UiGradientSpec;
    struct UiEffectOptions;
    struct UiEffectPassDesc;
    struct UiNodeDesc;
    struct UiNodeOutcome;

    /// Owned by Rust via `UniquePtr`; see src/ui.rs.
    using DockWorkspace = SFT::UI::Docking::DockWorkspace;

    /// For sibling shims (ui_widgets.cpp): the UI context of the frame open on this thread (null
    /// outside the draw hook), the engine element declaration for a bridge element description, and
    /// a way to leave a scope open on the session so Rust's `ui_end_element` closes it.
    SFT::UI::Context *ui_session_context() noexcept;
    SFT::UI::ElementDecl ui_session_element_decl(const UiElementDesc &desc);
    void ui_session_push_scope(SFT::UI::ElementScope &&scope);

    void ui_set_draw_hook(rust::Box<UiDrawHandle> hook);
    void ui_clear_draw_hook() noexcept;

    bool ui_register_font(EngineView &engine, rust::Str path, std::uint16_t font_id);
    struct FontSource;
    rust::String ui_register_font_stack(EngineView &engine, std::uint16_t font_id, const FontSource &primary,
                                        const FontSource &emoji, const rust::Vec<FontSource> &fallbacks,
                                        rust::Str features);
    void ui_unregister_font(EngineView &engine, std::uint16_t font_id);
    struct FontRoleResult;
    struct FontFeatureInfo;
    struct FontSpecDesc;
    struct FontAxisDetail;
    rust::Vec<FontFeatureInfo> ui_font_features(const FontSpecDesc &spec, rust::Str script, rust::Str language, rust::String &error);
    rust::Vec<rust::String> ui_font_scripts(const FontSpecDesc &spec, rust::String &error);
    rust::Vec<FontAxisDetail> ui_font_axes(const FontSpecDesc &spec, rust::String &error);
    /// The font manager request a Rust `FontRequest` describes (shared with the 3D text bridge); `error` says why it could not be built.
    std::optional<SFT::Text::StackRequest> ui_stack_request(const FontSpecDesc &spec, std::string &error);
    FontRoleResult ui_register_font_role(EngineView &engine, std::uint16_t font_id, const FontSpecDesc &spec);
    FontRoleResult ui_font_for(EngineView &engine, const FontSpecDesc &spec);
    rust::String ui_set_default_font_fallbacks(EngineView &engine, const FontSource &emoji, const FontSource &fallback);
    void ui_set_bindless_textures(bool enabled);
    bool ui_bindless_textures();
    rust::Vec<rust::String> ui_system_font_families();
    struct FontManagerSettings;
    struct FontFaceDesc;
    FontManagerSettings font_manager_settings();
    void font_manager_configure(const FontManagerSettings &settings);
    rust::String font_manager_set_role_families(rust::Str role, const rust::Vec<rust::String> &families);
    rust::String font_manager_set_group_families(rust::Str group, const rust::Vec<rust::String> &families);
    std::size_t font_manager_register_font_path(rust::Str path);
    std::size_t font_manager_register_font_bytes(rust::Slice<const std::uint8_t> bytes);
    std::size_t font_manager_register_font_static(std::uint64_t static_ptr, std::uint64_t static_len);
    void font_manager_prewarm();
    rust::Vec<FontFaceDesc> font_manager_faces();
    rust::Vec<rust::String> font_manager_search_directories();
    FontFaceDesc font_manager_resolve_role(rust::Str role, std::uint16_t weight, bool italic, rust::String &error);
    FontFaceDesc font_manager_resolve_group(rust::Str group, std::uint16_t weight, bool italic, rust::String &error);
    FontFaceDesc font_manager_find_face(rust::Str family, std::uint16_t weight, bool italic);
    std::uint8_t font_manager_cjk_variant();
    struct FontAxisInfo;
    rust::Vec<FontAxisInfo> ui_font_variation_axes(const FontSource &source, rust::String &error);
    bool ui_register_text_font(std::uint64_t registry_font_id, std::uint16_t font_id);

    /// `hdr_output` is the *surface's current* HDR state (not the startup config), so a live HDR toggle rebuilds the
    /// UI renderer in the matching format on the next frame.
    bool ui_run_frame(EngineView &engine, std::uint32_t framebuffer_width,
                      std::uint32_t framebuffer_height, double delta_seconds, bool hdr_output);

    UiBounds ui_element_bounds(rust::Str id);
    bool ui_clicked_outside(rust::Str id);
    bool ui_pointer_over_any() noexcept;
    bool ui_try_capture_pointer(rust::Str id);
    bool ui_has_pointer_capture(rust::Str id);
    bool ui_pointer_captured() noexcept;
    void ui_release_pointer(rust::Str id);
    bool ui_scroll_into_view(rust::Str container_id, rust::Str target_id);
    std::array<float, 2> ui_viewport_size() noexcept;

    std::size_t ui_hit_test_text(const UiTextStyle &style, rust::Str content, float local_x);
    std::array<float, 2> ui_measure_text(const UiTextStyle &style, rust::Str content);
    std::array<float, 2> ui_measure_text_wrapped(const UiTextStyle &style, rust::Str content, float max_width);
    rust::String ui_ellipsize(const UiTextStyle &style, rust::Str content, float max_width);
    bool ui_is_new(rust::Str id);
    std::uint8_t ui_proximity(rust::Str id, float margin, rust::Str container_id);
    void ui_set_scroll_follow_end(rust::Str id, bool follow);
    bool ui_take_relayout_request();
    void ui_set_hdr_reference_white(float scale) noexcept;
    void ui_set_hdr_paper_white_nits(float nits) noexcept;
    void ui_set_raw_pixel_layout(bool raw) noexcept;
    void ui_set_hit_test_fixed(bool fixed) noexcept;
    void ui_set_layout_passes(std::uint8_t passes) noexcept;
    std::uint8_t ui_layout_pass() noexcept;
    void ui_set_debug_view(bool enabled) noexcept;
    bool ui_debug_view() noexcept;
    void ui_set_debug_view_theme(const UiDebugViewTheme &theme) noexcept;
    UiDebugViewTheme ui_debug_view_theme() noexcept;

    bool ui_begin_element(const UiElementDesc &desc);
    UiEffectOutcome ui_effect_create(const UiEffectSpec &spec, const UiEffectOptions &options);
    UiEffectOutcome ui_effect_create_gradient(const UiGradientSpec &spec, const UiEffectOptions &options);
    UiEffectOutcome ui_effect_create_custom(rust::Str name, const UiEffectOptions &options);
    UiEffectOutcome ui_effect_add_pass(std::uint64_t effect, const UiEffectPassDesc &pass);
    UiEffectOutcome ui_effect_set_options(std::uint64_t effect, const UiEffectOptions &options);
    UiEffectOutcome ui_effect_release(std::uint64_t effect);
    UiNodeOutcome ui_node_spawn(EngineView &engine, const UiNodeDesc &node);
    UiNodeOutcome ui_node_update(EngineView &engine, std::uint32_t index, std::uint32_t generation, const UiNodeDesc &node);
    UiNodeOutcome ui_node_destroy(EngineView &engine, std::uint32_t index, std::uint32_t generation, bool recursive);
    UiNodeOutcome ui_node_state(EngineView &engine, std::uint32_t index, std::uint32_t generation);
    void ui_node_touch() noexcept;
    UiNodeOutcome ui_node_tree_spawn(EngineView &engine, std::uint32_t root_index, std::uint32_t root_generation, rust::Str name,
                                     std::int32_t layer, std::uint64_t offscreen_target);
    UiTreeOutcome ui_tree_spawn(EngineView &engine, const UiTreeDescInfo &desc, rust::Box<UiTreeBuilderHandle> builder,
                                rust::Box<UiTreeDirtyHandle> dirty, bool has_dirty);
    UiTreeOutcome ui_tree_set_builder(EngineView &engine, std::uint32_t index, std::uint32_t generation,
                                      rust::Box<UiTreeBuilderHandle> builder);
    UiTreeOutcome ui_tree_set_target(EngineView &engine, std::uint32_t index, std::uint32_t generation, std::uint32_t target_kind,
                                     std::uint64_t window, std::uint64_t offscreen_target, std::uint32_t headless_width,
                                     std::uint32_t headless_height);
    UiTreeOutcome ui_tree_set_rebuild_policy(EngineView &engine, std::uint32_t index, std::uint32_t generation, std::uint32_t policy,
                                             float rebuild_hz);
    UiTreeOutcome ui_tree_set_layer(EngineView &engine, std::uint32_t index, std::uint32_t generation, std::int32_t layer);
    UiTreeOutcome ui_tree_layer(EngineView &engine, std::uint32_t index, std::uint32_t generation);
    UiTreeOutcome ui_tree_request_rebuild(EngineView &engine, std::uint32_t index, std::uint32_t generation);
    UiTreeOutcome ui_tree_point_at(EngineView &engine, std::uint32_t index, std::uint32_t generation, bool has_uv, float u, float v,
                                   bool down);
    UiTreeOutcome ui_tree_scroll(EngineView &engine, std::uint32_t index, std::uint32_t generation, float dx, float dy);
    UiTreeOutcome ui_tree_add_text(EngineView &engine, std::uint32_t index, std::uint32_t generation, rust::Str text);
    UiTreeOutcome ui_tree_pointer_consumed(EngineView &engine, std::uint32_t index, std::uint32_t generation);
    UiTreeStatsInfo ui_tree_stats(EngineView &engine, std::uint32_t index, std::uint32_t generation);
    UiTreeOutcome ui_tree_count(EngineView &engine);
    UiTreeOutcome ui_tree_render_targets(EngineView &engine);
    UiTreeOutcome ui_tree_destroy(EngineView &engine, std::uint32_t index, std::uint32_t generation);
    bool ui_end_element();
    bool ui_text(rust::Str text, const UiTextStyle &style);

    bool ui_image(const UiElementDesc &desc, UiTexture texture);
    bool ui_image_sampled(const UiElementDesc &desc, UiTexture texture, bool nearest);
    bool ui_image_fitted(const UiElementDesc &desc, UiTexture texture, bool nearest, std::uint8_t fit, std::array<float, 2> position,
                         std::array<float, 2> intrinsic_size);
    UiSvgOutcome ui_load_svg(EngineView &engine, rust::Str path, float target_px);
    UiSvgOutcome ui_load_svg_data(EngineView &engine, rust::Str name, rust::Slice<const std::uint8_t> svg, float target_px);
    void ui_clear_svg_cache(EngineView &engine);
    void ui_set_svg_raster_scale(EngineView &engine, float scale);
    bool ui_svg(const UiElementDesc &desc, UiTexture texture);

    bool ui_hovered(rust::Str id);
    bool ui_clicked(rust::Str id);
    std::array<float, 2> ui_pointer_position() noexcept;
    bool ui_pointer_is_down() noexcept;

    UiPointerSnapshot ui_pointer_state(const EngineView &engine) noexcept;
    UiTextInputSnapshot ui_text_input_state(const EngineView &engine);

    void ui_pointer_set_position(EngineView &engine, std::array<float, 2> position) noexcept;
    void ui_pointer_set_down(EngineView &engine, bool down) noexcept;
    void ui_pointer_cancel(EngineView &engine) noexcept;
    void ui_pointer_clear_transitions(EngineView &engine) noexcept;
    void ui_pointer_add_scroll_delta(EngineView &engine, std::array<float, 2> delta) noexcept;
    void ui_pointer_clear_scroll_delta(EngineView &engine) noexcept;
    void ui_pointer_set_consumed(EngineView &engine, bool consumed) noexcept;
    void ui_text_input_apply_text(EngineView &engine, rust::Str text) noexcept;
    void ui_text_input_apply_composition(EngineView &engine, rust::Str text, std::int32_t cursor,
                                         std::int32_t selection_length) noexcept;
    void ui_text_input_apply_key(EngineView &engine, std::int32_t key, bool pressed, bool repeat) noexcept;
    void ui_text_input_clear_transitions(EngineView &engine) noexcept;

    void ui_focus(rust::Str id);
    bool ui_has_focus(rust::Str id);
    bool ui_focused();
    void ui_clear_focus(rust::Str id);

    bool ui_stroke_paths(const UiElementDesc &desc, rust::Slice<const UiStrokePath> paths);
    bool ui_stroke_gradient_path(const UiElementDesc &desc, const UiStrokePath &path, const UiStrokeGradient &gradient);
    bool ui_fill_quads(const UiElementDesc &desc, rust::Slice<const UiFillQuad> quads);
    bool ui_fill_sectors(const UiElementDesc &desc, rust::Slice<const UiSector> sectors);
    bool ui_begin_custom_element(const UiElementDesc &desc, const UiCustomShader &shader);
    bool ui_stroke_custom(const UiElementDesc &desc, rust::Slice<const float> points, float half_width, float feather_px,
                          const UiCustomShader &shader);
    bool ui_graph(const UiElementDesc &desc, const UiGraphDesc &graph);

    std::unique_ptr<DockWorkspace> ui_dock_workspace_new(rust::Str id_prefix);
    bool ui_dock_add_panel(DockWorkspace &workspace, rust::Str id, rust::Str title, bool closable,
                           const UiDockPlacement &placement);
    void ui_dock_remove_panel(DockWorkspace &workspace, rust::Str id);
    bool ui_dock_transfer_panel(DockWorkspace &origin, DockWorkspace &target, rust::Str id,
                                const UiDockPlacement &placement);
    bool ui_dock_panel_info(const DockWorkspace &workspace, rust::Str id, UiDockPanelInfo &out);
    bool ui_dock_active_tab_drag(const DockWorkspace &workspace, UiDockTabDrag &out);
    bool ui_dock_preview_foreign_drag_target(DockWorkspace &workspace, std::array<float, 2> local_pointer,
                                             UiDockPlacement &out);
    bool ui_dock_preview_foreign_drag(DockWorkspace &workspace, rust::Str foreign_panel,
                                      std::array<float, 2> local_pointer, bool released);
    void ui_dock_clear_foreign_drag_preview(DockWorkspace &workspace) noexcept;
    bool ui_dock_has_panel(const DockWorkspace &workspace, rust::Str id);
    bool ui_dock_is_empty(const DockWorkspace &workspace) noexcept;
    std::int64_t ui_dock_focused_leaf(const DockWorkspace &workspace) noexcept;
    void ui_dock_set_content_background(DockWorkspace &workspace, std::array<float, 4> color) noexcept;
    bool ui_dock_begin_frame(DockWorkspace &workspace, std::array<float, 4> rect, float delta_seconds);
    bool ui_dock_begin_panel_content(const DockWorkspace &workspace, rust::Str id);
    UiDockEvents ui_dock_end_frame(DockWorkspace &workspace);

    UiScrollMetrics ui_scroll_metrics(rust::Str container_id);
    bool ui_set_scroll_offset(rust::Str container_id, std::array<float, 2> offset);

    /// Non-bridged escape hatch: hands over whatever overlay the most recent `ui_run_frame` call
    /// finished building, if any (and if it has not already been taken). Called from `shim.cpp`'s
    /// `RustGameLogic::request_render_frame`, right after `ui_run_frame`, to append the result to
    /// that frame's `Engine::RenderFrameParameters::overlay_passes`. See ui.rs's module doc comment.
    [[nodiscard]] std::vector<SFT::Renderer::OverlayPass> ui_take_pending_overlays() noexcept;

    /// The engine's shared on-screen UI (window input + context + renderer) for this engine.
    [[nodiscard]] SFT::Engine::ScreenUi &screen(EngineView &engine);
    [[nodiscard]] inline SFT::Engine::ScreenUi &screen(const EngineView &engine) {
        return screen(const_cast<EngineView &>(engine));
    }

} // namespace sturdy_rs::ui
