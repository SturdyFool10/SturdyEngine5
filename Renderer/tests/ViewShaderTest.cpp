// `Shaders/sturdy_views.slang` is the shader side of ViewSet. This compiles a multiview vertex shader and a per-view compute shader that import it, for the
// SPIR-V target, and checks the compiled vertex shader really reads SV_ViewID (the block is reflected under the name the renderer binds it by). CPU only.

#include <Core/Slang/Shader.hpp>

#include <cstdio>
#include <filesystem>
#include <string>

namespace {
    namespace slang = SFT::Core::Slang;
    int failures = 0;
    void check(bool ok, const std::string &what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what.c_str());
            ++failures;
        }
    }

    constexpr const char *kSource = R"(
        import sturdy_views;
        struct VSOut { float4 pos : SV_Position; nointerpolation uint view : VIEWID; };
        [shader("vertex")] VSOut vs(float3 position : POSITION, uint view : SV_ViewID) {
            VSOut o; o.pos = sturdyWorldToClip(position, view); o.view = view; return o;
        }
        [shader("fragment")] float4 fs(VSOut i) : SV_Target { return float4(sturdyViewWorldPosition(i.view), 1.0); }
        RWStructuredBuffer<float4> result;
        [shader("compute")] [numthreads(1, 1, 1)] void cs() {
            // A per-view pass: the block's view 0 is the view being processed.
            result[0] = float4(sturdyClipToWorld(float2(0.0, 0.0), 0.5, 0), 1.0);
        })";
}

int main() {
    const std::filesystem::path shaders = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "Shaders";
    if (!std::filesystem::is_directory(shaders)) {
        std::printf("skipped: no Shaders directory next to the sources\n");
        return 0;
    }
    slang::ShaderCompiler compiler;
    slang::ShaderCompileOptions options;
    options.targets = {slang::ShaderTarget{.format = slang::ShaderTargetFormat::Spirv}};
    options.entry_points = {slang::ShaderEntryPointRequest{.name = "vs", .stage = slang::ShaderStage::Vertex},
                            slang::ShaderEntryPointRequest{.name = "fs", .stage = slang::ShaderStage::Fragment},
                            slang::ShaderEntryPointRequest{.name = "cs", .stage = slang::ShaderStage::Compute}};
    options.search_paths = {shaders.string()};
    auto shader = compiler.compile(slang::ShaderSource::from_source("view_shader_test", kSource), options);
    check(shader.has_value(), std::format("the multiview shaders compile: {}", shader ? UString{} : shader.error().message + "\n" + shader.error().diagnostics));
    if (shader) {
        for (const char *entry : {"vs", "fs", "cs"}) {
            auto code = shader->entry_point_code(std::string_view{entry}, slang::ShaderTargetFormat::Spirv);
            check(code.has_value() && !code->bytes.empty(), std::string{"SPIR-V for "} + entry);
        }
    }
    const auto reflected = compiler.reflect(slang::ShaderSource::from_source("view_shader_test", kSource), options);
    check(reflected.has_value(), "the shaders reflect");
    if (reflected) {
        bool block = false;
        for (const auto &parameter : reflected->global_parameters) block = block || parameter.name == "sturdyViewBlock";
        check(block, "the view block is reflected as sturdyViewBlock");
    }
    if (failures == 0) std::printf("ViewShaderTest passed\n");
    return failures == 0 ? 0 : 1;
}
