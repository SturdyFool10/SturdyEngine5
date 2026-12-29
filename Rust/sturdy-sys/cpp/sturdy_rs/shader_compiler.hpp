// Rust <-> SturdyEngine 5 Slang-shader-compiler shim. See src/shader_compiler.rs for why this
// exists (making the raw RHI pipeline path testable from Rust, distinct from
// sturdy::assets::Assets::load_shader's file-based, Asset-producing path).
#pragma once

#include <cstdint>

#include <memory>

#include <rust/cxx.h>

#include <Core/Slang/Shader.hpp>
#include <Core/Slang/ShaderVariant.hpp>

namespace sturdy_rs::shader_compiler {

    enum class ShaderStage : std::uint8_t;
    struct EntryPointRequest;
    struct ShaderCompileResult;

    struct TargetDesc;
    struct MacroDesc;
    struct EntryPointDesc;
    struct CompileOptionsDesc;
    struct FullCompileResult;
    using VariantCacheBox = SFT::Core::Slang::ShaderVariantCache;
    using HostModuleBox = SFT::Core::Slang::HostCallableModule;

    FullCompileResult compile_shader(bool from_file, rust::Str module_name, rust::Str path, rust::Str source,
                                     const CompileOptionsDesc &options);
    FullCompileResult reflect_shader(bool from_file, rust::Str module_name, rust::Str path, rust::Str source,
                                     const CompileOptionsDesc &options);
    std::unique_ptr<VariantCacheBox> variant_cache_new(bool from_file, rust::Str module_name, rust::Str path,
                                                       rust::Str source, const CompileOptionsDesc &options,
                                                       bool enable_disk_cache);
    FullCompileResult variant_cache_get(VariantCacheBox &cache, const rust::Vec<MacroDesc> &defines);
    std::uint64_t variant_cache_size(const VariantCacheBox &cache);
    bool variant_cache_contains(const VariantCacheBox &cache, const rust::Vec<MacroDesc> &defines);
    void variant_cache_invalidate(VariantCacheBox &cache);
    rust::String variant_key_canonical(const rust::Vec<MacroDesc> &defines);
    std::uint64_t variant_key_hash(const rust::Vec<MacroDesc> &defines);

    /// Compiles `source` for a `HostCallable` target and returns the live CPU module of `entry_point`. Throws (a `cxx` `Result` error) with the
    /// compiler's message on failure.
    std::unique_ptr<HostModuleBox> host_module_compile(bool from_file, rust::Str module_name, rust::Str path, rust::Str source,
                                                       const CompileOptionsDesc &options, rust::Str entry_point);
    /// Address of an exported function of the module, `0` if it has none by that name.
    std::uint64_t host_module_function(const HostModuleBox &module, rust::Str name);
    /// `0` none, `1` slang-llvm, `2` a system C++ compiler.
    std::uint8_t cpu_jit_backend();
    void set_cpu_jit_library_path(rust::Str path);

    ShaderCompileResult compile_slang_spirv(rust::Str source, rust::Str module_name,
                                            rust::Slice<const EntryPointRequest> entry_points);

} // namespace sturdy_rs::shader_compiler
