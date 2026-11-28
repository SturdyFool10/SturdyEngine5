// Checks, on any platform, the parts of the Metal backend that are plain CPU work: that Slang emits Metal Shading Language for the engine's
// shaders, that the threadgroup-size trailer the Metal backend reads is appended to compute entries, and that the generated bind-group
// layouts carry the same argument-table slots the MSL declares. The Metal device itself needs a Mac; this guards everything around it.

#include <Core/Slang/Shader.hpp>
#include <Foundation/Foundation.hpp>
#include <Renderer/ReflectionBinding.hpp>
#include <Renderer/ShaderTarget.hpp>
#include <RHI/RHI.hpp>

#include <cstdlib>
#include <filesystem>
#include <regex>
#include <set>
#include <string>

namespace {

    namespace slang = SFT::Core::Slang;
    namespace RHI = SFT::RHI;
    using SFT::Foundation::log_error;

    bool check(bool condition, const char *message) {
        if (!condition) {
            log_error("FAILED: {}", message);
        }
        return condition;
    }

    /// Every `[[<kind>(N)]]` index in `text`.
    std::set<unsigned> slots_in(const std::string &text, const char *kind) {
        std::set<unsigned> slots;
        const std::regex pattern{std::string{"\\[\\["} + kind + "\\(([0-9]+)\\)\\]\\]"};
        for (auto it = std::sregex_iterator(text.begin(), text.end(), pattern); it != std::sregex_iterator(); ++it) {
            slots.insert(static_cast<unsigned>(std::stoul((*it)[1].str())));
        }
        return slots;
    }

    bool metal_compute_shader_matches_its_layout(const std::filesystem::path &shaders_dir) {
        slang::ShaderCompileOptions options{};
        options.targets = {slang::ShaderTarget{.format = slang::ShaderTargetFormat::Metal, .profile = ""}};
        options.entry_points = {slang::ShaderEntryPointRequest{.name = "cullMain", .stage = slang::ShaderStage::Compute}};
        options.search_paths = {shaders_dir.string()};
        slang::ShaderCompiler compiler;
        auto shader = compiler.compile(slang::ShaderSource::from_file((shaders_dir / "gpu_instance_cull.slang").string(), "gpu_instance_cull"), options);
        if (!shader) {
            log_error("FAILED: Metal compile: {}\n{}", shader.error().message, shader.error().diagnostics);
            return false;
        }
        auto code = shader->entry_point_code(std::string_view{"cullMain"}, slang::ShaderTargetFormat::Metal);
        if (!code) {
            log_error("FAILED: Metal code generation: {}", code.error().message);
            return false;
        }
        const std::string msl{reinterpret_cast<const char *>(code->bytes.data()), code->bytes.size()};

        bool passed = check(static_cast<bool>(shader->reflection().metal_slots), "reflection of a Metal compile is not marked metal_slots");
        passed &= check(msl.find("// sturdy:numthreads 64 1 1") != std::string::npos,
                        "the compute entry carries no threadgroup size trailer (the shader declares numthreads(64, 1, 1))");

        const auto generated = SFT::Renderer::generate_bind_group_layouts(shader->reflection(), RHI::ShaderStage::Compute);
        passed &= check(!generated.empty(), "no bind-group layout was generated");
        std::set<unsigned> buffers, textures, samplers;
        for (const auto &layout : generated) {
            for (const RHI::BindGroupLayoutEntry &entry : layout.entries) {
                switch (entry.type) {
                    case RHI::BindingType::UniformBuffer:
                    case RHI::BindingType::StorageBuffer:
                    case RHI::BindingType::ReadOnlyStorageBuffer: buffers.insert(entry.shader_register); break;
                    case RHI::BindingType::SampledTexture:
                    case RHI::BindingType::StorageTexture: textures.insert(entry.shader_register); break;
                    case RHI::BindingType::Sampler: samplers.insert(entry.shader_register); break;
                    case RHI::BindingType::CombinedImageSampler:
                        textures.insert(entry.shader_register);
                        samplers.insert(entry.shader_register);
                        break;
                    default: break;
                }
            }
        }
        for (const RHI::PushConstantRange &range : SFT::Renderer::generate_push_constant_ranges(shader->reflection(), RHI::ShaderStage::Compute)) {
            buffers.insert(range.shader_register);
        }
        passed &= check(buffers == slots_in(msl, "buffer"), "layout buffer registers differ from the MSL [[buffer(N)]] slots");
        passed &= check(textures == slots_in(msl, "texture"), "layout texture registers differ from the MSL [[texture(N)]] slots");
        passed &= check(samplers == slots_in(msl, "sampler"), "layout sampler registers differ from the MSL [[sampler(N)]] slots");
        return passed;
    }

} // namespace

int main() {
    const auto shaders_dir = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "Shaders";
    return metal_compute_shader_matches_its_layout(shaders_dir) ? EXIT_SUCCESS : EXIT_FAILURE;
}
