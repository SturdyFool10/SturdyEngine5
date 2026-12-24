#pragma once

#include <Foundation/Foundation.hpp>

#include <Renderer/UI/UiInstancedPipeline.hpp>
#include <Renderer/UI/UiStroke.hpp>

namespace SFT::UI {

    using UiStrokeDrawBatch = UiInstancedDrawBatch;
    using UiStrokeFrameResources = UiInstancedFrameResources;

    /// Untextured sibling of UiQuadPipeline (UiQuadPipeline.hpp) — draws polyline segments as antialiased capsules instead of
    /// rounded rects. See Shaders/ui_stroke.slang's own doc comment for the instancing/AA model.
    using UiStrokePipeline = UiInstancedPipeline<UiStrokeInstance>;

    /// Creates the stroke pipeline for `color_format`.
    [[nodiscard]] inline Core::RendererExpected<UiStrokePipeline> create_ui_stroke_pipeline(
        RHI::RhiDevice &device, RHI::Format color_format, bool enable_shader_disk_cache = true) {
        return UiStrokePipeline::create(device, color_format, enable_shader_disk_cache,
                                        UiInstancedPipelineSpec{.shader_path = "Shaders/ui_stroke.slang", .module_name = "ui_stroke"});
    }

} // namespace SFT::UI
