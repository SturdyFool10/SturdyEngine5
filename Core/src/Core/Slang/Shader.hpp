#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#pragma endregion

#pragma region Imports


#include <Core/Slang/ShaderError.hpp>
#include <Core/Slang/ShaderSource.hpp>
#include <Core/Slang/ShaderTypes.hpp>
#include <Core/Slang/ShaderReflection.hpp>
#pragma endregion

using std::shared_ptr;
using std::string_view;

namespace SFT::Core::Slang {


    inline constexpr u64 shader_unbounded_size = ~u64{0};


    inline constexpr u64 shader_unknown_size = shader_unbounded_size - 1;

    struct ShaderCompilerState;
    struct ShaderState;
    struct HostCallableState;

    /// Compiled CPU code that can be called in-process, produced by `Shader::host_callable`.
    ///
    /// Slang's CPU entry points are plain C functions: for an entry point `name` the module exports `name` (a range of thread groups),
    /// `name_Group` (one group) and `name_Thread` (one thread), each taking `(Varying*, EntryPointUniforms*, GlobalUniforms*)`. See
    /// Slang's docs/cpu-target.md for the layouts. Entry points cannot be called `main` on a CPU target.
    ///
    /// The code stays valid as long as any copy of this object exists. Calling it concurrently from several threads is fine for entry points
    /// that only write to disjoint outputs (the usual compute pattern).
    class HostCallableModule {
      public:
        HostCallableModule() noexcept;
        ~HostCallableModule();
        HostCallableModule(const HostCallableModule &) noexcept;
        HostCallableModule &operator=(const HostCallableModule &) noexcept;
        HostCallableModule(HostCallableModule &&) noexcept;
        HostCallableModule &operator=(HostCallableModule &&) noexcept;

        [[nodiscard]] explicit operator bool() const noexcept;

        /// The address of an exported function, or null if the module has none by that name.
        [[nodiscard]] void *find_function(const string &name) const noexcept;

        /// The address of an exported variable (a `__global public __extern_cpp` one), or null.
        [[nodiscard]] void *find_symbol(const string &name) const noexcept;

      private:
        friend class Shader;
        explicit HostCallableModule(shared_ptr<HostCallableState> state) noexcept;

        shared_ptr<HostCallableState> state_;
    };




    class Shader {
      public:

        /// Constructs a `Shader` in its default state.
        ///
        /// @note This function does not throw exceptions.
        Shader() = default;
        /// Destroys the `Shader` and releases resources owned by it.
        ///
        /// @note This function does not throw exceptions.
        ~Shader();


        /// Constructs a `Shader` from another instance.
        ///
        /// @note This function does not throw exceptions.
        Shader(const Shader &) = default;
        /// Assigns a new value to this `Shader`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        Shader &operator=(const Shader &) = default;
        /// Constructs a `Shader` from another instance.
        ///
        /// @note This function does not throw exceptions.
        Shader(Shader &&) noexcept = default;
        /// Assigns a new value to this `Shader`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        Shader &operator=(Shader &&) noexcept = default;


        /// Converts the `Shader` to `bool`.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] explicit operator bool() const noexcept;


        /// Returns the current or globally available reflection value.
        ///
        /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const ShaderReflection &reflection() const noexcept;


        /// Returns a human-readable name for the supplied module value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        [[nodiscard]] string_view module_name() const noexcept;


        /// Retrieves or produces the entry point code selected by the supplied arguments.
        ///
        /// @param entry_point_index Zero-based index of the target element or entry.
        /// @param target_index Zero-based index of the target element or entry.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] ShaderExpected<ShaderBytecode> entry_point_code(usize entry_point_index, usize target_index = 0) const;


        /// Retrieves or produces the entry point code selected by the supplied arguments.
        ///
        /// @param entry_point_index Zero-based index of the target element or entry.
        /// @param target `target` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] ShaderExpected<ShaderBytecode> entry_point_code(usize entry_point_index, ShaderTargetFormat target) const;


        /// Retrieves or produces the entry point code selected by the supplied arguments.
        ///
        /// @param entry_point_name Name used to identify or label the target.
        /// @param target_index Zero-based index of the target element or entry.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] ShaderExpected<ShaderBytecode> entry_point_code(const ustr &entry_point_name, usize target_index = 0) const;


        /// Retrieves or produces the entry point code selected by the supplied arguments.
        ///
        /// @param entry_point_name Name used to identify or label the target.
        /// @param target `target` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] ShaderExpected<ShaderBytecode> entry_point_code(const ustr &entry_point_name, ShaderTargetFormat target) const;


        /// The CPU machine code of one entry point, for a `ShaderTargetFormat::HostCallable` target, ready to call.
        ///
        /// @param entry_point_index Which entry point (reflection order).
        /// @param target_index Which of the compile's targets; it must be a `HostCallable` one.
        ///
        /// @return The live module, or the reason there is none: the target is not `HostCallable`, there is no CPU back-end (see
        /// `ShaderCompiler::cpu_jit_backend`), or the back-end rejected the code.
        [[nodiscard]] ShaderExpected<HostCallableModule> host_callable(usize entry_point_index, usize target_index = 0) const;

        /// Releases compiler state using the supplied arguments and current state.
        ///
        /// @note This function does not throw exceptions.
        void release_compiler_state() noexcept;

      private:
        friend class ShaderCompiler;
        /// Constructs a `Shader` from the supplied initialization values.
        ///
        /// @param state `state` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        explicit Shader(shared_ptr<ShaderState> state) noexcept;

        shared_ptr<ShaderState> state_;
    };


    class ShaderCompiler {
      public:


        /// Constructs a `ShaderCompiler` that shares the process-wide Slang session.
        ///
        /// Creating a Slang session costs 60-110 ms, and Slang serializes the creation, so every default compiler uses the one session instead of
        /// paying that for each shader. Compiles through it are serialized with one another (a Slang session is not thread-safe). Use `isolated()`
        /// for a compiler that can run at the same time as the others.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        ShaderCompiler();

        /// A compiler with a Slang session of its own: it can compile while other compilers do, at the price of creating its session on first use.
        [[nodiscard]] static ShaderCompiler isolated();

        /// Drops the process-wide session shared by default compilers (a later compile creates it again). Gives back its memory once the
        /// shaders compiled through it are gone.
        static void release_shared_session() noexcept;
        /// Destroys the `ShaderCompiler` and releases resources owned by it.
        ///
        /// @note This function does not throw exceptions.
        ~ShaderCompiler();


        /// Constructs a `ShaderCompiler` from another instance.
        ///
        /// @note This function does not throw exceptions.
        ShaderCompiler(const ShaderCompiler &) = default;
        /// Assigns a new value to this `ShaderCompiler`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        ShaderCompiler &operator=(const ShaderCompiler &) = default;
        /// Constructs a `ShaderCompiler` from another instance.
        ///
        /// @note This function does not throw exceptions.
        ShaderCompiler(ShaderCompiler &&) noexcept = default;
        /// Assigns a new value to this `ShaderCompiler`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        ShaderCompiler &operator=(ShaderCompiler &&) noexcept = default;


        /// Compiles the supplied source or pipeline state.
        ///
        /// @param source Source value or resource.
        /// @param options Configuration values controlling the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] ShaderExpected<Shader> compile(const ShaderSource &source, const ShaderCompileOptions &options = {});


        /// Compiles the supplied source or pipeline state.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        template <StaticShaderSource StaticShader>
        [[nodiscard]] ShaderExpected<Shader> compile(const ShaderCompileOptions &options = {}) {
            return compile(shader_source_from_type<StaticShader>(), options);
        }


        /// Performs the reflect operation for `ShaderCompiler` using the supplied arguments.
        ///
        /// @param source Source value or resource.
        /// @param options Configuration values controlling the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] ShaderExpected<ShaderReflection> reflect(const ShaderSource &source, const ShaderCompileOptions &options = {});


        /// Retrieves or produces the from cached bytecode selected by the supplied arguments.
        ///
        /// @param module_name Name used to identify or label the target.
        /// @param targets `targets` value used by the operation.
        /// @param reflection `reflection` value used by the operation.
        /// @param bytecode `bytecode` value used by the operation.
        ///
        /// @return Returns the newly constructed or converted value.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] Shader from_cached_bytecode(
            UString module_name,
            vector<ShaderTarget> targets,
            ShaderReflection reflection,
            vector<ShaderBytecode> bytecode) const;


        /// Releases session using the supplied arguments and current state.
        ///
        /// @note This function does not throw exceptions.
        void release_session() noexcept;

        /// Which CPU back-end `ShaderTargetFormat::HostCallable` will use in this process (creates the compiler session if needed).
        [[nodiscard]] CpuJitBackend cpu_jit_backend();

        /// Where to find the `slang-llvm` library, if it is not beside the program. Applies to sessions created afterwards and to the current one.
        /// The `STURDY_SLANG_LLVM` environment variable does the same without code.
        static void set_cpu_jit_library_path(string path);

      private:
        explicit ShaderCompiler(shared_ptr<ShaderCompilerState> state);

        shared_ptr<ShaderCompilerState> state_;
    };

    /// Why signed DXIL cannot be generated here, or what is not ideal about how it can.
    enum class DxilIssue {
        /// Nothing wrong.
        None,
        /// Works, but not as intended (for example a DXC that Slang refused and then found elsewhere); `message`/`details` say what.
        Degraded,
        /// This build of Slang cannot target DXIL at all.
        SlangWithoutDxil,
        /// The trivial probe shader did not compile, so Slang itself is not working.
        ProbeCompileFailed,
        /// Slang compiled it but could not produce DXIL: no usable DXC (missing, blocked, wrong architecture, ...).
        CodeGenerationFailed,
        /// DXIL came out, but unsigned: `dxil.dll` is missing or could not be loaded. D3D12 rejects that at pipeline creation.
        Unsigned,
    };

    /// The outcome of the DXIL probe, with the specifics a caller needs to tell a user what is wrong.
    struct DxilAvailability {
        bool available = false;
        DxilIssue issue = DxilIssue::None;
        /// One accurate sentence: what is wrong (or degraded) and why, naming files and error codes where there are any.
        UString message;
        /// Further specifics, one per entry: the compiler's own diagnostics, each DXC setup problem.
        vector<UString> details;
        /// The highest Shader Model the DXC in use compiles to signed DXIL, encoded like `D3D_SHADER_MODEL` (0x6A is 6.10), found by compiling a
        /// trivial shader at 6.10, 6.9, 6.8 and 6.7 and falling back to 0x66 (6.6, which every DXC the engine has shipped does); 0 when no DXIL
        /// can be generated at all. The renderer compiles for the lower of this and what the driver reports.
        unsigned highest_shader_model = 0;
    };

    /// Whether signed DXIL (what D3D12 consumes) can be generated in this process, and if not (or not fully) why. On Windows the engine carries
    /// DXC itself (see BundledDxc.hpp), so nothing needs installing; a `dxcompiler.dll` and `dxil.dll` beside the program take precedence.
    /// Probed once by compiling a trivial shader and checking that the DXIL comes out signed, then cached; the result is also logged.
    [[nodiscard]] const DxilAvailability &dxil_availability();

    /// `dxil_availability().available`.
    [[nodiscard]] bool dxil_generation_available();

    /// `dxil_availability().highest_shader_model`: 0 when DXIL cannot be generated here (the caller keeps what it would have used).
    [[nodiscard]] unsigned highest_dxil_shader_model();

} // namespace SFT::Core::Slang
