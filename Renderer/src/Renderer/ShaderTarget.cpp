#include <Renderer/ShaderTarget.hpp>

#include <Renderer/TileGrid.hpp>

#include <algorithm>
#include <span>
#include <string>


namespace SFT::Renderer {

    const char *dxil_profile_for_shader_model(u32 shader_model) noexcept {
        constexpr u32 preferred = 0x6A;
        constexpr u32 minimum = 0x60;
        const u32 model = shader_model == 0 ? 0x66u : std::clamp(shader_model, minimum, preferred);
        switch (model) {
            case 0x60:
                return "sm_6_0";
            case 0x61:
                return "sm_6_1";
            case 0x62:
                return "sm_6_2";
            case 0x63:
                return "sm_6_3";
            case 0x64:
                return "sm_6_4";
            case 0x65:
                return "sm_6_5";
            case 0x67:
                return "sm_6_7";
            case 0x68:
                return "sm_6_8";
            case 0x69:
                return "sm_6_9";
            case 0x6A:
                return "sm_6_10";
            default:
                return "sm_6_6";
        }
    }

    u32 effective_dxil_shader_model(u32 driver_shader_model, u32 compiler_shader_model) noexcept {
        u32 model = driver_shader_model == 0 ? 0x66u : std::clamp(driver_shader_model, 0x60u, 0x6Au);
        if (compiler_shader_model != 0 && model > compiler_shader_model) {
            model = std::max(0x60u, compiler_shader_model);
        }
        return model;
    }

    /// Performs the shader target for device operation for `Renderer` using the supplied arguments.
    ///
    /// @param device Device used or affected by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::Unsupported`.
    Core::RendererExpected<RendererShaderTarget> shader_target_for_device(const RHI::RhiDevice &device) {
        switch (device.backend_type()) {
            case RHI::BackendType::Vulkan:
                // SPIR-V 1.5 is what Vulkan 1.2 (the lowest the backend runs on) accepts; newer Vulkan versions take it too, so one profile serves
                // every device.
                return RendererShaderTarget{
                    .slang_target = {.format = Core::Slang::ShaderTargetFormat::Spirv, .profile = "spirv_1_5"},
                    .module_language = RHI::ShaderLanguage::SpirV,
                };
            case RHI::BackendType::D3D12:
                // The highest shader model the driver reports, up to the 6.6 the renderer is written for (see dxil_profile_for_shader_model).
                // A driver that stops short of 6.0 has no DXIL at all and is given Shader Model 5.1 bytecode instead.
                if (shader_model_needs_dxbc(device.adapter_info().shader_model)) {
                    return RendererShaderTarget{
                        .slang_target = {.format = Core::Slang::ShaderTargetFormat::Dxbc, .profile = "sm_5_1"},
                        .module_language = RHI::ShaderLanguage::Dxbc,
                    };
                }
                return RendererShaderTarget{
                    .slang_target = {.format = Core::Slang::ShaderTargetFormat::Dxil,
                                     .profile = dxil_profile_for_shader_model(effective_dxil_shader_model(
                                         device.adapter_info().shader_model, Core::Slang::highest_dxil_shader_model()))},
                    .module_language = RHI::ShaderLanguage::Dxil,
                };
            case RHI::BackendType::WebGpu:
                // WGSL, not SPIR-V: Dawn is built here with only its WGSL front end enabled (see
                // sturdy_fetch_dawn), and WGSL is the only shading language WebGPU itself defines.
                // Slang emits it directly, so the same .slang sources feed this backend as every
                // other one. The profile is empty because WGSL has no profile/version axis for
                // Slang to select -- unlike SPIR-V's 1.x or Shader Model's 6.x.
                return RendererShaderTarget{
                    .slang_target = {.format = Core::Slang::ShaderTargetFormat::Wgsl, .profile = ""},
                    .module_language = RHI::ShaderLanguage::Wgsl,
                };
            case RHI::BackendType::Metal:
                // Metal Shading Language source, which the Metal backend compiles into an MTLLibrary at module creation (Slang cannot
                // emit a metallib, that needs Apple's offline compiler). Experimental: see plans/metal-backend.md.
                return RendererShaderTarget{
                    .slang_target = {.format = Core::Slang::ShaderTargetFormat::Metal, .profile = ""},
                    .module_language = RHI::ShaderLanguage::Msl,
                };
        }

        return std::unexpected(Core::GraphicsBackendError{
            .code = Core::GraphicsBackendErrorCode::Unsupported,
            .message = "Renderer shader modules are not supported for an unknown RHI backend.",
        });
    }

    /// Performs the shader compile targets for device operation for `Renderer` using the supplied arguments.
    ///
    /// @param device Device used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    vector<Core::Slang::ShaderTarget> shader_compile_targets_for_device(
        const RHI::RhiDevice &device) {
        if (device.backend_type() == RHI::BackendType::D3D12) {
            if (shader_model_needs_dxbc(device.adapter_info().shader_model)) {
                return {
                    {.format = Core::Slang::ShaderTargetFormat::Spirv, .profile = "spirv_1_5"},
                    {.format = Core::Slang::ShaderTargetFormat::Dxbc, .profile = "sm_5_1"},
                };
            }
            return {
                {.format = Core::Slang::ShaderTargetFormat::Spirv, .profile = "spirv_1_5"},
                {.format = Core::Slang::ShaderTargetFormat::Dxil,
                 .profile = dxil_profile_for_shader_model(effective_dxil_shader_model(
                     device.adapter_info().shader_model, Core::Slang::highest_dxil_shader_model()))},
            };
        }
        const auto target = shader_target_for_device(device);
        return target ? vector<Core::Slang::ShaderTarget>{target->slang_target}
                      : vector<Core::Slang::ShaderTarget>{};
    }

    /// Performs the shader compile targets for device operation for `Renderer` using the supplied arguments.
    ///
    /// @param device Device used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    vector<Core::Slang::ShaderTarget> shader_compile_targets_for_device(
        const RHI::RhiDevice *device) {
        return device != nullptr ? shader_compile_targets_for_device(*device)
                                 : vector<Core::Slang::ShaderTarget>{};
    }

    Core::RendererExpected<RHI::ShaderModuleHandle> create_entry_point_module(
        RHI::RhiDevice &device, const Core::Slang::Shader &shader, const RendererShaderTarget &target,
        std::string_view entry_point, const char *label) {
        auto code = shader.entry_point_code(entry_point, target.slang_target.format);
        if (!code) {
            UString message = UString{"generate "} + label + " bytecode failed: " + code.error().message;
            if (!code.error().diagnostics.empty()) message += "\n" + code.error().diagnostics;
            return std::unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed, std::move(message)});
        }
        auto module = device.create_shader_module(RHI::ShaderModuleDesc{
            .language = target.module_language,
            .code = std::span<const std::byte>{code->bytes.data(), code->bytes.size()},
            .label = label,
        });
        if (!module) {
            return std::unexpected(graphics_error_from_rhi(module.error(), (std::string("create ") + label).c_str()));
        }
        return *module;
    }

} // namespace SFT::Renderer

