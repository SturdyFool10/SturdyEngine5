#pragma once

#include <Foundation/Foundation.hpp>

#include <Renderer/UI/UiInstancedPipeline.hpp>
#include <Renderer/UI/UiSector.hpp>

namespace SFT::UI {

    using UiSectorDrawBatch = UiInstancedDrawBatch;
    using UiSectorFrameResources = UiInstancedFrameResources;

    /// Untextured sibling of UiQuadPipeline/UiStrokePipeline — draws annular sectors ("pie slices") instead of rects or capsules.
    /// See Shaders/ui_sector.slang's own doc comment for the instancing/AA model.
    using UiSectorPipeline = UiInstancedPipeline<UiSectorInstance>;

    /// Creates the sector pipeline for `color_format`.
    [[nodiscard]] inline Core::RendererExpected<UiSectorPipeline> create_ui_sector_pipeline(
        RHI::RhiDevice &device, RHI::Format color_format, bool enable_shader_disk_cache = true) {
        return UiSectorPipeline::create(device, color_format, enable_shader_disk_cache,
                                        UiInstancedPipelineSpec{.shader_path = "Shaders/ui_sector.slang", .module_name = "ui_sector"});
    }

} // namespace SFT::UI
