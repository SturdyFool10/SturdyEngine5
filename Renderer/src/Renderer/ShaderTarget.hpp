#pragma once

#include <Foundation/Foundation.hpp>

#include <string_view>
#include <vector>

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>

namespace SFT::Renderer {

    using std::vector;


    struct RendererShaderTarget {
        Core::Slang::ShaderTarget slang_target;
        RHI::ShaderLanguage module_language = RHI::ShaderLanguage::SpirV;
    };


    /// The Slang profile the renderer's DXIL shaders are compiled for, on a driver whose highest shader model is `shader_model` (encoded like
    /// `D3D_SHADER_MODEL`: 0x6A is 6.10, as `RHI::AdapterInfo::shader_model` reports it). The newest model is used where the driver has it
    /// (up to 6.10, which needs the Agility SDK runtime and DXC 1.10), otherwise the highest the driver supports, down to 6.0. 0 (not
    /// reported) means 6.6.
    [[nodiscard]] const char *dxil_profile_for_shader_model(u32 shader_model) noexcept;

    /// The shader model to compile DXIL for: what the driver reports (see `dxil_profile_for_shader_model`), lowered to what the DXC in use can
    /// compile (`Core::Slang::highest_dxil_shader_model()`, 0 when unknown, which lowers nothing).
    [[nodiscard]] u32 effective_dxil_shader_model(u32 driver_shader_model, u32 compiler_shader_model) noexcept;

    /// Whether a D3D12 driver whose highest shader model is `shader_model` (as `dxil_profile_for_shader_model` reads it) gets DXBC shaders
    /// (Shader Model 5.1) because it predates DXIL (6.0). 0, not reported, is not that.
    [[nodiscard]] constexpr bool shader_model_needs_dxbc(u32 shader_model) noexcept { return shader_model != 0 && shader_model < 0x60; }


    /// Performs the shader target for device operation using the supplied arguments.
    ///
    /// @param device Device used or affected by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::Unsupported`.
    [[nodiscard]] Core::RendererExpected<RendererShaderTarget> shader_target_for_device(const RHI::RhiDevice &device);


    /// Performs the shader compile targets for device operation using the supplied arguments.
    ///
    /// @param device Device used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] vector<Core::Slang::ShaderTarget> shader_compile_targets_for_device(
        const RHI::RhiDevice &device);

    /// Performs the shader compile targets for device operation using the supplied arguments.
    ///
    /// @param device Device used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] vector<Core::Slang::ShaderTarget> shader_compile_targets_for_device(
        const RHI::RhiDevice *device);

    /// Turns one entry point of a compiled shader into a GPU shader module: fetches the bytecode for `target` and creates the module.
    ///
    /// @param device Device that creates the module.
    /// @param shader Compiled shader that owns the entry point.
    /// @param target What `shader_target_for_device` chose for `device`.
    /// @param entry_point Entry point name inside `shader`.
    /// @param label Names the module on the device and in errors; must outlive the call.
    ///
    /// @return The module, or an error naming `label` and whether bytecode generation or module creation failed.
    [[nodiscard]] Core::RendererExpected<RHI::ShaderModuleHandle> create_entry_point_module(
        RHI::RhiDevice &device, const Core::Slang::Shader &shader, const RendererShaderTarget &target,
        std::string_view entry_point, const char *label);

} // namespace SFT::Renderer
