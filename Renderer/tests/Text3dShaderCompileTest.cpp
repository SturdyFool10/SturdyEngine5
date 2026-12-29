// Compile-only check of Shaders/text_3d.slang for every target the 3D text pipeline can run on (SPIR-V, HLSL/DXIL, WGSL), with and without the
// scene-depth test. A device-less test: it catches a shader one backend's front end rejects (WGSL's uniformity analysis in particular, which
// is why the atlas sample and the derivative come before any branch), which a GPU test on Vulkan alone never would. DXIL needs the DirectX
// compiler, which is not available everywhere, so a DXIL failure is reported but does not fail the test.

#include <Core/Slang/Shader.hpp>
#include <Core/Slang/ShaderVariant.hpp>

#include <filesystem>
#include <iostream>
#include <string>

namespace {
    namespace slang = SFT::Core::Slang;

    int failures = 0;

    void compile(const char *name, slang::ShaderTargetFormat format, const char *profile, bool depth, bool required) {
        const slang::ShaderCompileOptions options{
            .targets = {slang::ShaderTarget{.format = format, .profile = profile}},
            .entry_points = {
                slang::ShaderEntryPointRequest{.name = "vertexMain", .stage = slang::ShaderStage::Vertex},
                slang::ShaderEntryPointRequest{.name = "fragmentMain", .stage = slang::ShaderStage::Fragment},
            },
            .macros = {slang::ShaderMacro{.name = "SFT_TEXT3D_DEPTH", .value = depth ? "1" : "0"}},
        };
        slang::ShaderVariantCache cache{slang::ShaderSource::from_file("Shaders/text_3d.slang", "text_3d"), options, slang::ShaderCompiler{},
                                        false};
        std::string problem;
        auto shader = cache.get_or_compile_base();
        if (!shader) {
            problem = shader.error().message + "\n" + shader.error().diagnostics;
        } else {
            for (const char *entry : {"vertexMain", "fragmentMain"}) {
                auto code = shader->entry_point_code(entry, format);
                if (!code || code->bytes.empty()) {
                    problem = std::string{entry} + ": " + (code ? "no code" : code.error().message);
                    break;
                }
            }
        }
        const std::string label = std::string{name} + (depth ? " (depth)" : "");
        if (problem.empty()) {
            std::cout << label << ": ok\n";
        } else if (required) {
            std::cerr << "FAILED: " << label << ": " << problem << '\n';
            ++failures;
        } else {
            std::cout << "note: " << label << " did not compile here: " << problem << '\n';
        }
    }
} // namespace

int main() {
    std::filesystem::current_path(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path());
    for (const bool depth : {false, true}) {
        compile("spirv", slang::ShaderTargetFormat::Spirv, "spirv_1_5", depth, true);
        compile("hlsl", slang::ShaderTargetFormat::Hlsl, "sm_6_6", depth, true);
        compile("dxil", slang::ShaderTargetFormat::Dxil, "sm_6_6", depth, false);
        compile("wgsl", slang::ShaderTargetFormat::Wgsl, "", depth, true);
    }
    return failures == 0 ? 0 : 1;
}
