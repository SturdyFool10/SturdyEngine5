#include <mutex>
#include <cstdlib>
#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <slang-com-ptr.h>
#include <slang.h>

#include <algorithm>
#include <cstdint>
#include <cctype>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <vector>
#pragma endregion

#include <Core/Slang/ShaderLibrary.hpp>
#include <Async/Mutex.hpp>
#include <Core/Slang/BundledDxc.hpp>
#include <Core/Slang/EmbeddedShaders.hpp>
#include <Core/Slang/ShaderPath.hpp>
#include <Core/Slang/Shader.hpp>

#include <cstdlib>
#include <Core/Slang/ShaderError.hpp>
#include <Core/Slang/ShaderSource.hpp>
#include <Core/Slang/ShaderTypes.hpp>
#include <Core/Slang/ShaderReflection.hpp>

using std::bad_alloc;
using std::exception;
using std::find_if;
using std::ifstream;
using std::ios;
using std::make_shared;
using std::memcpy;
using std::numeric_limits;
using std::shared_ptr;
using std::streamoff;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;
using std::filesystem::path;

using filesystem_path = path;

namespace SFT::Core::Slang {

    namespace {

        /// Performs the blob string operation for `Slang` using the supplied arguments.
        ///
        /// @param blob `blob` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] string blob_string(slang::IBlob *blob) {
            if (!blob || !blob->getBufferPointer() || blob->getBufferSize() == 0) {
                return {};
            }

            const auto *data = static_cast<const char *>(blob->getBufferPointer());
            usize size = blob->getBufferSize();
            if (size > 0 && data[size - 1] == '\0') {
                --size;
            }
            return string{data, size};
        }

        /// Returns a human-readable name for the supplied path stem or module value.
        ///
        /// @param path Filesystem path identifying the target resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] string path_stem_or_module_name(const string &path) {
            const filesystem_path file_path = shader_path_from_utf8(path);
            string stem = shader_path_to_utf8(file_path.stem());
            if (!stem.empty()) {
                return stem;
            }

            return "runtime_shader";
        }


        /// Reads text file from the associated source.
        ///
        /// @param path Filesystem path identifying the target resource.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::FileReadFailed`.
        [[nodiscard]] ShaderExpected<string> read_text_file(const string &path) {
            if (auto override_source = find_shader_module_override_for_path(path)) {
                return std::move(*override_source);
            }
            ifstream file(shader_path_from_utf8(path), ios::binary);
            bool disk_ok = static_cast<bool>(file);
            string contents;
            if (disk_ok) {
                file.seekg(0, ios::end);
                const streamoff size = file.tellg();
                if (size > 0) {
                    contents.resize(static_cast<usize>(size));
                    file.seekg(0, ios::beg);
                    file.read(contents.data(), size);
                }
                disk_ok = static_cast<bool>(file) || file.eof();
            }
            if (disk_ok) {
                return contents;
            }

            // Say what is actually wrong with the file: "not found" and "found but unreadable" call for different fixes.
            std::error_code status_error;
            const bool exists = std::filesystem::exists(shader_path_from_utf8(path), status_error);
            string reason;
            if (status_error) {
                reason = "its status cannot be read: " + status_error.message();
            } else if (!exists) {
                reason = "it does not exist";
            } else if (std::filesystem::is_directory(shader_path_from_utf8(path), status_error)) {
                reason = "it is a directory";
            } else {
                reason = "it exists but could not be read (permissions, or another process has it locked)";
            }
            if (const EmbeddedShaderSource *embedded = find_embedded_shader(path)) {
                Foundation::log_info("Slang: '{}' is not used from disk ({}); using the copy embedded in the engine.", path, reason);
                return string{embedded->source};
            }
            return shader_error(ShaderErrorCode::FileReadFailed,
                                "Failed to open Slang shader file '" + path + "': " + reason + ", and the engine has no embedded copy of it.");
        }


        class EmbeddedFallbackFileSystem final : public ISlangFileSystem {
          public:
            /// Returns the current or globally available instance value.
            ///
            /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
            /// @note This function does not throw exceptions.
            [[nodiscard]] static EmbeddedFallbackFileSystem &instance() noexcept {
                static EmbeddedFallbackFileSystem *singleton = new EmbeddedFallbackFileSystem();
                return *singleton;
            }

            /// Performs the query interface operation for `EmbeddedFallbackFileSystem` using the supplied arguments.
            ///
            /// @param uuid `uuid` value used by the operation.
            /// @param outObject `outObject` value used by the operation.
            ///
            /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
            /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
            /// @note This function does not throw exceptions.
            SLANG_NO_THROW SlangResult SLANG_MCALL queryInterface(SlangUUID const &uuid, void **outObject) override {
                ISlangUnknown *found = get_interface(uuid);
                if (found == nullptr) {
                    return SLANG_E_NO_INTERFACE;
                }
                *outObject = found;
                return SLANG_OK;
            }
            /// Returns the current or globally available add ref value.
            ///
            /// @return Returns the current add ref value.
            /// @note This function does not throw exceptions.
            SLANG_NO_THROW uint32_t SLANG_MCALL addRef() override { return 1; }
            /// Releases the supplied or associated value/state using the supplied arguments and current state.
            ///
            /// @return Returns the current release value.
            /// @note This function does not throw exceptions.
            SLANG_NO_THROW uint32_t SLANG_MCALL release() override { return 1; }

            /// Performs the cast as operation for `EmbeddedFallbackFileSystem` using the supplied arguments.
            ///
            /// @param guid `guid` value used by the operation.
            ///
            /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
            /// @note This function does not throw exceptions.
            SLANG_NO_THROW void *SLANG_MCALL castAs(const SlangUUID &guid) override { return get_interface(guid); }

            /// Loads the requested data or resource.
            ///
            /// @param path Filesystem path identifying the target resource.
            /// @param outBlob `outBlob` value used by the operation.
            ///
            /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
            /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
            /// @note This function does not throw exceptions.
            SLANG_NO_THROW SlangResult SLANG_MCALL loadFile(char const *path, ISlangBlob **outBlob) override {
                if (path == nullptr || outBlob == nullptr) {
                    return SLANG_E_INVALID_ARG;
                }

                if (auto override_source = find_shader_module_override_for_path(path)) {
                    *outBlob = make_owned_blob(std::move(*override_source));
                    return SLANG_OK;
                }

                ifstream file(shader_path_from_utf8(path), ios::binary);
                if (file) {
                    string contents;
                    file.seekg(0, ios::end);
                    const streamoff size = file.tellg();
                    if (size > 0) {
                        contents.resize(static_cast<usize>(size));
                        file.seekg(0, ios::beg);
                        file.read(contents.data(), size);
                    }
                    if (file || file.eof()) {
                        *outBlob = make_owned_blob(std::move(contents));
                        return SLANG_OK;
                    }
                }

                if (const EmbeddedShaderSource *embedded = find_embedded_shader(path)) {
                    Foundation::log_info("Slang: import '{}' not found on disk, using the embedded copy.", path);
                    *outBlob = make_owned_blob(string{embedded->source});
                    return SLANG_OK;
                }

                return SLANG_E_CANNOT_OPEN;
            }

          private:
            /// Constructs a `EmbeddedFallbackFileSystem` in its default state.
            ///
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            EmbeddedFallbackFileSystem() = default;

            /// Returns the interface associated with this `EmbeddedFallbackFileSystem`.
            ///
            /// @param uuid `uuid` value used by the operation.
            ///
            /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
            /// @note Absence is represented by a null pointer rather than an exception.
            /// @note This function does not throw exceptions.
            [[nodiscard]] ISlangUnknown *get_interface(const SlangUUID &uuid) noexcept {
                if (uuid == ISlangUnknown::getTypeGuid() || uuid == ISlangCastable::getTypeGuid() ||
                    uuid == ISlangFileSystem::getTypeGuid()) {
                    return this;
                }
                return nullptr;
            }


            class OwnedTextBlob final : public ISlangBlob {
              public:
                /// Constructs a `OwnedTextBlob` from the supplied initialization values.
                ///
                /// @param text Text consumed by the operation.
                ///
                /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
                explicit OwnedTextBlob(string text) : text_(std::move(text)) {}

                /// Performs the query interface operation for `OwnedTextBlob` using the supplied arguments.
                ///
                /// @param uuid `uuid` value used by the operation.
                /// @param outObject `outObject` value used by the operation.
                ///
                /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
                /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
                /// @note This function does not throw exceptions.
                SLANG_NO_THROW SlangResult SLANG_MCALL queryInterface(SlangUUID const &uuid, void **outObject) override {
                    if (uuid == ISlangUnknown::getTypeGuid() || uuid == ISlangBlob::getTypeGuid()) {
                        addRef();
                        *outObject = this;
                        return SLANG_OK;
                    }
                    return SLANG_E_NO_INTERFACE;
                }
                /// Returns the current or globally available add ref value.
                ///
                /// @return Returns the current add ref value.
                /// @note This function does not throw exceptions.
                SLANG_NO_THROW uint32_t SLANG_MCALL addRef() override { return ++ref_count_; }
                /// Releases the supplied or associated value/state using the supplied arguments and current state.
                ///
                /// @return Returns the current release value.
                /// @note This function does not throw exceptions.
                SLANG_NO_THROW uint32_t SLANG_MCALL release() override {
                    const uint32_t remaining = --ref_count_;
                    if (remaining == 0) {
                        delete this;
                    }
                    return remaining;
                }

                /// Returns the current or globally available get buffer pointer value.
                ///
                /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
                /// @note This function does not throw exceptions.
                SLANG_NO_THROW void const *SLANG_MCALL getBufferPointer() override { return text_.data(); }
                /// Returns the current or globally available get buffer size value.
                ///
                /// @return Returns the current get buffer size value.
                /// @note This function does not throw exceptions.
                SLANG_NO_THROW size_t SLANG_MCALL getBufferSize() override { return text_.size(); }

              private:
                string text_;
                uint32_t ref_count_ = 0;
            };

            /// Creates an owned blob value from the supplied arguments.
            ///
            /// @param text Text consumed by the operation.
            ///
            /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            [[nodiscard]] static ISlangBlob *make_owned_blob(string text) {
                auto *blob = new OwnedTextBlob(std::move(text));
                blob->addRef();
                return blob;
            }
        };

        [[nodiscard]] const char *shader_target_format_name(ShaderTargetFormat format) noexcept {
            switch (format) {
                case ShaderTargetFormat::Spirv: return "SPIR-V";
                case ShaderTargetFormat::Dxil: return "DXIL";
                case ShaderTargetFormat::Hlsl: return "HLSL";
                case ShaderTargetFormat::Glsl: return "GLSL";
                case ShaderTargetFormat::Metal: return "Metal";
                case ShaderTargetFormat::Wgsl: return "WGSL";
                case ShaderTargetFormat::Dxbc: return "DXBC";
                case ShaderTargetFormat::CppSource: return "C++";
                case ShaderTargetFormat::HostCallable: return "host-callable CPU code";
            }
            return "unknown";
        }

        /// Converts the value to slang target representation.
        ///
        /// @param format Format used for the resource, render target, or conversion.
        ///
        /// @return Returns the value converted to slang target representation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] SlangCompileTarget to_slang_target(ShaderTargetFormat format) noexcept {
            switch (format) {
                case ShaderTargetFormat::Spirv:
                    return SLANG_SPIRV;
                case ShaderTargetFormat::Dxil:
                    return SLANG_DXIL;
                case ShaderTargetFormat::Hlsl:
                    return SLANG_HLSL;
                case ShaderTargetFormat::Glsl:
                    return SLANG_GLSL;
                case ShaderTargetFormat::Metal:
                    return SLANG_METAL;
                case ShaderTargetFormat::Wgsl:
                    return SLANG_WGSL;
                case ShaderTargetFormat::Dxbc:
                    return SLANG_DXBC;
                case ShaderTargetFormat::CppSource:
                    return SLANG_CPP_SOURCE;
                case ShaderTargetFormat::HostCallable:
                    return SLANG_SHADER_HOST_CALLABLE;
            }

            return SLANG_TARGET_UNKNOWN;
        }

        /// Performs the default profile operation for `Slang` using the supplied arguments.
        ///
        /// @param format Format used for the resource, render target, or conversion.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const char *default_profile(ShaderTargetFormat format) noexcept {
            switch (format) {
                case ShaderTargetFormat::Spirv:
                    return "spirv_1_5";
                case ShaderTargetFormat::Dxil:
                case ShaderTargetFormat::Hlsl:
                    return "sm_6_6";
                case ShaderTargetFormat::Glsl:
                    return "GLSL_460";
                case ShaderTargetFormat::Metal:
                    return "";
                case ShaderTargetFormat::Wgsl:
                    return "";
                case ShaderTargetFormat::Dxbc:
                    return "sm_5_1";
                case ShaderTargetFormat::CppSource:
                case ShaderTargetFormat::HostCallable:
                    return "";
            }

            return "";
        }

        /// Converts the value to slang optimization level representation.
        ///
        /// @param level `level` value used by the operation.
        ///
        /// @return Returns the value converted to slang optimization level representation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] SlangOptimizationLevel to_slang_optimization_level(ShaderOptimizationLevel level) noexcept {
            switch (level) {
                case ShaderOptimizationLevel::None:
                    return SLANG_OPTIMIZATION_LEVEL_NONE;
                case ShaderOptimizationLevel::Default:
                    return SLANG_OPTIMIZATION_LEVEL_DEFAULT;
                case ShaderOptimizationLevel::High:
                    return SLANG_OPTIMIZATION_LEVEL_HIGH;
                case ShaderOptimizationLevel::Maximal:
                    return SLANG_OPTIMIZATION_LEVEL_MAXIMAL;
            }

            return SLANG_OPTIMIZATION_LEVEL_DEFAULT;
        }

        /// The level a compile really runs at. Asking for `Default` means "the engine's choice": `High` for SPIR-V and DXIL, which makes the
        /// generated code noticeably smaller (about a sixth for the screen-space reflection shader: more inlining and dead code removed
        /// than at the old default) at no cost in features, and `Default` when WGSL is a target, whose uniformity analysis is sensitive to how
        /// the shader is shaped. `STURDY_SHADER_OPTIMIZATION` (none, default, high, maximal) overrides that choice for a run, e.g. to compare
        /// or to rule the optimizer out when chasing a miscompile; a level asked for explicitly is never overridden.
        [[nodiscard]] ShaderOptimizationLevel effective_optimization(ShaderOptimizationLevel requested, bool targets_wgsl) noexcept {
            if (requested != ShaderOptimizationLevel::Default) {
                return requested;
            }
            if (const char *value = std::getenv("STURDY_SHADER_OPTIMIZATION"); value != nullptr) {
                const std::string_view name{value};
                if (name == "none") return ShaderOptimizationLevel::None;
                if (name == "default") return ShaderOptimizationLevel::Default;
                if (name == "high") return ShaderOptimizationLevel::High;
                if (name == "maximal") return ShaderOptimizationLevel::Maximal;
            }
            return targets_wgsl ? ShaderOptimizationLevel::Default : ShaderOptimizationLevel::High;
        }

        /// Converts the value to slang stage representation.
        ///
        /// @param stage `stage` value used by the operation.
        ///
        /// @return Returns the value converted to slang stage representation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] SlangStage to_slang_stage(ShaderStage stage) noexcept {
            switch (stage) {
                case ShaderStage::Vertex:
                    return SLANG_STAGE_VERTEX;
                case ShaderStage::Hull:
                    return SLANG_STAGE_HULL;
                case ShaderStage::Domain:
                    return SLANG_STAGE_DOMAIN;
                case ShaderStage::Geometry:
                    return SLANG_STAGE_GEOMETRY;
                case ShaderStage::Fragment:
                    return SLANG_STAGE_FRAGMENT;
                case ShaderStage::Compute:
                    return SLANG_STAGE_COMPUTE;
                case ShaderStage::RayGeneration:
                    return SLANG_STAGE_RAY_GENERATION;
                case ShaderStage::Intersection:
                    return SLANG_STAGE_INTERSECTION;
                case ShaderStage::AnyHit:
                    return SLANG_STAGE_ANY_HIT;
                case ShaderStage::ClosestHit:
                    return SLANG_STAGE_CLOSEST_HIT;
                case ShaderStage::Miss:
                    return SLANG_STAGE_MISS;
                case ShaderStage::Callable:
                    return SLANG_STAGE_CALLABLE;
                case ShaderStage::Mesh:
                    return SLANG_STAGE_MESH;
                case ShaderStage::Amplification:
                    return SLANG_STAGE_AMPLIFICATION;
                case ShaderStage::Dispatch:
                    return SLANG_STAGE_DISPATCH;
                case ShaderStage::Unknown:
                    break;
            }

            return SLANG_STAGE_NONE;
        }

        /// Creates or converts a value from slang stage representation.
        ///
        /// @param stage `stage` value used by the operation.
        ///
        /// @return Returns the newly constructed or converted value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] ShaderStage from_slang_stage(SlangStage stage) noexcept {
            switch (stage) {
                case SLANG_STAGE_VERTEX:
                    return ShaderStage::Vertex;
                case SLANG_STAGE_HULL:
                    return ShaderStage::Hull;
                case SLANG_STAGE_DOMAIN:
                    return ShaderStage::Domain;
                case SLANG_STAGE_GEOMETRY:
                    return ShaderStage::Geometry;
                case SLANG_STAGE_FRAGMENT:
                    return ShaderStage::Fragment;
                case SLANG_STAGE_COMPUTE:
                    return ShaderStage::Compute;
                case SLANG_STAGE_RAY_GENERATION:
                    return ShaderStage::RayGeneration;
                case SLANG_STAGE_INTERSECTION:
                    return ShaderStage::Intersection;
                case SLANG_STAGE_ANY_HIT:
                    return ShaderStage::AnyHit;
                case SLANG_STAGE_CLOSEST_HIT:
                    return ShaderStage::ClosestHit;
                case SLANG_STAGE_MISS:
                    return ShaderStage::Miss;
                case SLANG_STAGE_CALLABLE:
                    return ShaderStage::Callable;
                case SLANG_STAGE_MESH:
                    return ShaderStage::Mesh;
                case SLANG_STAGE_AMPLIFICATION:
                    return ShaderStage::Amplification;
                case SLANG_STAGE_DISPATCH:
                    return ShaderStage::Dispatch;
                default:
                    return ShaderStage::Unknown;
            }
        }

        /// Creates or converts a value from slang type kind representation.
        ///
        /// @param kind `kind` value used by the operation.
        ///
        /// @return Returns the newly constructed or converted value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] ShaderTypeKind from_slang_type_kind(slang::TypeReflection::Kind kind) noexcept {
            using Kind = slang::TypeReflection::Kind;
            switch (kind) {
                case Kind::Struct:
                    return ShaderTypeKind::Struct;
                case Kind::Array:
                    return ShaderTypeKind::Array;
                case Kind::Matrix:
                    return ShaderTypeKind::Matrix;
                case Kind::Vector:
                    return ShaderTypeKind::Vector;
                case Kind::Scalar:
                    return ShaderTypeKind::Scalar;
                case Kind::ConstantBuffer:
                    return ShaderTypeKind::ConstantBuffer;
                case Kind::Resource:
                    return ShaderTypeKind::Resource;
                case Kind::SamplerState:
                    return ShaderTypeKind::SamplerState;
                case Kind::TextureBuffer:
                    return ShaderTypeKind::TextureBuffer;
                case Kind::ShaderStorageBuffer:
                    return ShaderTypeKind::ShaderStorageBuffer;
                case Kind::ParameterBlock:
                    return ShaderTypeKind::ParameterBlock;
                case Kind::GenericTypeParameter:
                    return ShaderTypeKind::GenericTypeParameter;
                case Kind::Interface:
                    return ShaderTypeKind::Interface;
                case Kind::OutputStream:
                    return ShaderTypeKind::OutputStream;
                case Kind::Specialized:
                    return ShaderTypeKind::Specialized;
                case Kind::Feedback:
                    return ShaderTypeKind::Feedback;
                case Kind::Pointer:
                    return ShaderTypeKind::Pointer;
                case Kind::DynamicResource:
                    return ShaderTypeKind::DynamicResource;
                case Kind::MeshOutput:
                    return ShaderTypeKind::MeshOutput;
                case Kind::Enum:
                    return ShaderTypeKind::Enum;
                case Kind::None:
                    break;
            }

            return ShaderTypeKind::Unknown;
        }

        /// Creates or converts a value from slang scalar type representation.
        ///
        /// @param scalar `scalar` value used by the operation.
        ///
        /// @return Returns the newly constructed or converted value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] ShaderScalarType from_slang_scalar_type(slang::TypeReflection::ScalarType scalar) noexcept {
            switch (scalar) {
                case slang::TypeReflection::Void:
                    return ShaderScalarType::Void;
                case slang::TypeReflection::Bool:
                    return ShaderScalarType::Bool;
                case slang::TypeReflection::Int32:
                    return ShaderScalarType::Int32;
                case slang::TypeReflection::UInt32:
                    return ShaderScalarType::UInt32;
                case slang::TypeReflection::Int64:
                    return ShaderScalarType::Int64;
                case slang::TypeReflection::UInt64:
                    return ShaderScalarType::UInt64;
                case slang::TypeReflection::Float16:
                    return ShaderScalarType::Float16;
                case slang::TypeReflection::Float32:
                    return ShaderScalarType::Float32;
                case slang::TypeReflection::Float64:
                    return ShaderScalarType::Float64;
                case slang::TypeReflection::Int8:
                    return ShaderScalarType::Int8;
                case slang::TypeReflection::UInt8:
                    return ShaderScalarType::UInt8;
                case slang::TypeReflection::Int16:
                    return ShaderScalarType::Int16;
                case slang::TypeReflection::UInt16:
                    return ShaderScalarType::UInt16;
                case slang::TypeReflection::IntPtr:
                    return ShaderScalarType::IntPtr;
                case slang::TypeReflection::UIntPtr:
                    return ShaderScalarType::UIntPtr;
                case slang::TypeReflection::BFloat16:
                    return ShaderScalarType::BFloat16;
                case slang::TypeReflection::FloatE4M3:
                    return ShaderScalarType::FloatE4M3;
                case slang::TypeReflection::FloatE5M2:
                    return ShaderScalarType::FloatE5M2;
                case slang::TypeReflection::None:
                    break;
            }

            return ShaderScalarType::None;
        }

        /// Creates or converts a value from slang category representation.
        ///
        /// @param category `category` value used by the operation.
        ///
        /// @return Returns the newly constructed or converted value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] ShaderParameterCategory from_slang_category(slang::ParameterCategory category) noexcept {
            switch (category) {
                case slang::ParameterCategory::Mixed:
                    return ShaderParameterCategory::Mixed;
                case slang::ParameterCategory::ConstantBuffer:
                    return ShaderParameterCategory::ConstantBuffer;
                case slang::ParameterCategory::ShaderResource:
                    return ShaderParameterCategory::ShaderResource;
                case slang::ParameterCategory::UnorderedAccess:
                    return ShaderParameterCategory::UnorderedAccess;
                case slang::ParameterCategory::VaryingInput:
                    return ShaderParameterCategory::VaryingInput;
                case slang::ParameterCategory::VaryingOutput:
                    return ShaderParameterCategory::VaryingOutput;
                case slang::ParameterCategory::SamplerState:
                    return ShaderParameterCategory::SamplerState;
                case slang::ParameterCategory::Uniform:
                    return ShaderParameterCategory::Uniform;
                case slang::ParameterCategory::DescriptorTableSlot:
                    return ShaderParameterCategory::DescriptorTableSlot;
                case slang::ParameterCategory::SpecializationConstant:
                    return ShaderParameterCategory::SpecializationConstant;
                case slang::ParameterCategory::PushConstantBuffer:
                    return ShaderParameterCategory::PushConstantBuffer;
                case slang::ParameterCategory::RegisterSpace:
                    return ShaderParameterCategory::RegisterSpace;
                case slang::ParameterCategory::GenericResource:
                    return ShaderParameterCategory::Generic;
                case slang::ParameterCategory::RayPayload:
                    return ShaderParameterCategory::RayPayload;
                case slang::ParameterCategory::HitAttributes:
                    return ShaderParameterCategory::HitAttributes;
                case slang::ParameterCategory::CallablePayload:
                    return ShaderParameterCategory::CallablePayload;
                case slang::ParameterCategory::ShaderRecord:
                    return ShaderParameterCategory::ShaderRecord;
                case slang::ParameterCategory::ExistentialTypeParam:
                    return ShaderParameterCategory::ExistentialTypeParam;
                case slang::ParameterCategory::ExistentialObjectParam:
                    return ShaderParameterCategory::ExistentialObjectParam;
                case slang::ParameterCategory::SubElementRegisterSpace:
                    return ShaderParameterCategory::SubElementRegisterSpace;
                case slang::ParameterCategory::InputAttachmentIndex:
                    return ShaderParameterCategory::Subpass;
                case slang::ParameterCategory::MetalArgumentBufferElement:
                    return ShaderParameterCategory::MetalArgumentBufferElement;
                case slang::ParameterCategory::MetalAttribute:
                    return ShaderParameterCategory::MetalAttribute;
                case slang::ParameterCategory::MetalPayload:
                    return ShaderParameterCategory::MetalPayload;
                case slang::ParameterCategory::None:
                    break;
            }

            return ShaderParameterCategory::None;
        }

        /// Creates or converts a value from slang binding type representation.
        ///
        /// @param type Type value to inspect, select, or convert.
        ///
        /// @return Returns the newly constructed or converted value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] ShaderBindingType from_slang_binding_type(slang::BindingType type) noexcept {
            switch (type) {
                case slang::BindingType::Sampler:
                    return ShaderBindingType::Sampler;
                case slang::BindingType::Texture:
                    return ShaderBindingType::Texture;
                case slang::BindingType::ConstantBuffer:
                    return ShaderBindingType::ConstantBuffer;
                case slang::BindingType::ParameterBlock:
                    return ShaderBindingType::ParameterBlock;
                case slang::BindingType::TypedBuffer:
                    return ShaderBindingType::TypedBuffer;
                case slang::BindingType::RawBuffer:
                    return ShaderBindingType::RawBuffer;
                case slang::BindingType::CombinedTextureSampler:
                    return ShaderBindingType::CombinedTextureSampler;
                case slang::BindingType::InputRenderTarget:
                    return ShaderBindingType::InputRenderTarget;
                case slang::BindingType::InlineUniformData:
                    return ShaderBindingType::InlineUniformData;
                case slang::BindingType::RayTracingAccelerationStructure:
                    return ShaderBindingType::RayTracingAccelerationStructure;
                case slang::BindingType::VaryingInput:
                    return ShaderBindingType::VaryingInput;
                case slang::BindingType::VaryingOutput:
                    return ShaderBindingType::VaryingOutput;
                case slang::BindingType::ExistentialValue:
                    return ShaderBindingType::ExistentialValue;
                case slang::BindingType::PushConstant:
                    return ShaderBindingType::PushConstant;
                case slang::BindingType::MutableTexture:
                    return ShaderBindingType::MutableTexture;
                case slang::BindingType::MutableTypedBuffer:
                    return ShaderBindingType::MutableTypedBuffer;
                case slang::BindingType::MutableRawBuffer:
                    return ShaderBindingType::MutableRawBuffer;
                case slang::BindingType::Unknown:
                case slang::BindingType::MutableFlag:
                case slang::BindingType::BaseMask:
                case slang::BindingType::ExtMask:
                    break;
            }

            return ShaderBindingType::Unknown;
        }

        /// Creates or converts a value from slang resource shape representation.
        ///
        /// @param shape `shape` value used by the operation.
        ///
        /// @return Returns the newly constructed or converted value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] ShaderResourceShape from_slang_resource_shape(SlangResourceShape shape) noexcept {
            switch (shape & SLANG_RESOURCE_BASE_SHAPE_MASK) {
                case SLANG_TEXTURE_1D:
                    return ShaderResourceShape::Texture1D;
                case SLANG_TEXTURE_2D:
                    return ShaderResourceShape::Texture2D;
                case SLANG_TEXTURE_3D:
                    return ShaderResourceShape::Texture3D;
                case SLANG_TEXTURE_CUBE:
                    return ShaderResourceShape::TextureCube;
                case SLANG_TEXTURE_BUFFER:
                    return ShaderResourceShape::TextureBuffer;
                case SLANG_STRUCTURED_BUFFER:
                    return ShaderResourceShape::StructuredBuffer;
                case SLANG_BYTE_ADDRESS_BUFFER:
                    return ShaderResourceShape::ByteAddressBuffer;
                case SLANG_ACCELERATION_STRUCTURE:
                    return ShaderResourceShape::AccelerationStructure;
                case SLANG_TEXTURE_SUBPASS:
                    return ShaderResourceShape::TextureSubpass;
                default:
                    return ShaderResourceShape::Unknown;
            }
        }

        /// Creates or converts a value from slang resource access representation.
        ///
        /// @param access `access` value used by the operation.
        ///
        /// @return Returns the newly constructed or converted value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] ShaderResourceAccess from_slang_resource_access(SlangResourceAccess access) noexcept {
            switch (access) {
                case SLANG_RESOURCE_ACCESS_NONE:
                    return ShaderResourceAccess::None;
                case SLANG_RESOURCE_ACCESS_READ:
                    return ShaderResourceAccess::Read;
                case SLANG_RESOURCE_ACCESS_READ_WRITE:
                    return ShaderResourceAccess::ReadWrite;
                case SLANG_RESOURCE_ACCESS_RASTER_ORDERED:
                    return ShaderResourceAccess::RasterOrdered;
                case SLANG_RESOURCE_ACCESS_APPEND:
                    return ShaderResourceAccess::Append;
                case SLANG_RESOURCE_ACCESS_CONSUME:
                    return ShaderResourceAccess::Consume;
                case SLANG_RESOURCE_ACCESS_WRITE:
                    return ShaderResourceAccess::Write;
                case SLANG_RESOURCE_ACCESS_FEEDBACK:
                    return ShaderResourceAccess::Feedback;
                default:
                    return ShaderResourceAccess::Unknown;
            }
        }

        /// Creates or converts a value from slang matrix layout representation.
        ///
        /// @param mode Mode controlling how the operation is performed.
        ///
        /// @return Returns the newly constructed or converted value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] ShaderMatrixLayout from_slang_matrix_layout(SlangMatrixLayoutMode mode) noexcept {
            switch (mode) {
                case SLANG_MATRIX_LAYOUT_ROW_MAJOR:
                    return ShaderMatrixLayout::RowMajor;
                case SLANG_MATRIX_LAYOUT_COLUMN_MAJOR:
                    return ShaderMatrixLayout::ColumnMajor;
                default:
                    return ShaderMatrixLayout::Unknown;
            }
        }

        /// Returns the normalize size for this `Slang`.
        ///
        /// @param value Value consumed by the operation.
        ///
        /// @return Returns the requested count or size.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u64 normalize_size(size_t value) noexcept {
            if (value == SLANG_UNKNOWN_SIZE) {
                return shader_unknown_size;
            }
            if (value == SLANG_UNBOUNDED_SIZE) {
                return shader_unbounded_size;
            }

            return static_cast<u64>(value);
        }

        /// Normalizes u32 using the supplied arguments and current state.
        ///
        /// @param value Value consumed by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u32 normalize_u32(size_t value) noexcept {
            if (value == SLANG_UNKNOWN_SIZE || value == SLANG_UNBOUNDED_SIZE || value > numeric_limits<u32>::max()) {
                return numeric_limits<u32>::max();
            }

            return static_cast<u32>(value);
        }

        /// Normalizes slang unsigned using the supplied arguments and current state.
        ///
        /// @param value Value consumed by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u32 normalize_slang_unsigned(unsigned value) noexcept {
            if (value == static_cast<unsigned>(SLANG_UNKNOWN_SIZE) || value == static_cast<unsigned>(SLANG_UNBOUNDED_SIZE)) {
                return numeric_limits<u32>::max();
            }

            return value;
        }

        /// Normalizes slang int using the supplied arguments and current state.
        ///
        /// @param value Value consumed by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u32 normalize_slang_int(SlangInt value) noexcept {
            if (value < 0 || static_cast<unsigned long long>(value) > numeric_limits<u32>::max()) {
                return numeric_limits<u32>::max();
            }

            return static_cast<u32>(value);
        }

        /// Returns a human-readable name for the supplied type full value.
        ///
        /// @param type Type value to inspect, select, or convert.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] string type_full_name(slang::TypeReflection *type) {
            if (!type) {
                return {};
            }

            ::Slang::ComPtr<slang::IBlob> name_blob;
            if (SLANG_SUCCEEDED(type->getFullName(name_blob.writeRef()))) {
                string name = blob_string(name_blob);
                if (!name.empty()) {
                    return name;
                }
            }

            const char *name = type->getName();
            return name ? string{name} : string{};
        }

        /// Parses binding range into structured state.
        ///
        /// @param type_layout `type_layout` value used by the operation.
        /// @param range_index Zero-based index of the target element or entry.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderBindingRangeReflection parse_binding_range(slang::TypeLayoutReflection *type_layout, SlangInt range_index, bool query_image_format = true) {
            ShaderBindingRangeReflection range{};
            if (!type_layout) {
                return range;
            }

            range.type = from_slang_binding_type(type_layout->getBindingRangeType(range_index));
            range.descriptor_set = normalize_slang_int(type_layout->getBindingRangeDescriptorSetIndex(range_index));
            range.descriptor_range_index = normalize_slang_int(type_layout->getBindingRangeFirstDescriptorRangeIndex(range_index));
            range.descriptor_range_count = normalize_slang_int(type_layout->getBindingRangeDescriptorRangeCount(range_index));
            range.count = normalize_slang_int(type_layout->getBindingRangeBindingCount(range_index));


            range.specializable = type_layout->isBindingRangeSpecializable(range_index);

            if (range.descriptor_range_count > 0 && range.descriptor_range_count != numeric_limits<u32>::max() &&
                range.descriptor_set != numeric_limits<u32>::max() &&
                range.descriptor_range_index != numeric_limits<u32>::max()) {
                range.binding = normalize_slang_int(type_layout->getDescriptorSetDescriptorRangeIndexOffset(
                    static_cast<SlangInt>(range.descriptor_set),
                    static_cast<SlangInt>(range.descriptor_range_index)));

                // Slang's WGSL emission lowers a CombinedTextureSampler into two separate `@binding`
                // declarations -- texture then its own sampler, always contiguous -- inside
                // slang-ir-lower-combined-texture-sampler.cpp, a lowering pass that runs during code
                // *emission* (slang-emit.cpp), strictly after the layout this reflection API reads
                // from was already computed. That means getBindingRangeDescriptorRangeCount() never
                // reports more than 1 for this binding type on any target, including WGSL -- it is
                // not a usable signal here, confirmed by dumping actual WGSL output (`slangc
                // gbuffer_geometry.slang -target wgsl`) and its `-reflection-json`: a Sampler2D always
                // reflects as one descriptorTableSlot at index N, and the *next* declared parameter's
                // index silently skips N+1 (the sampler Slang placed right after it in the emitted
                // text) to N+2. So "sampler binding = texture binding + 1" is Slang's own emission
                // convention, not a guess this engine invented -- confirmed empirically, not
                // discoverable through Slang's reflection API for this specific lowering pass.
                if (range.type == ShaderBindingType::CombinedTextureSampler) {
                    range.second_binding = range.binding + 1;
                }
            }

            if (slang::TypeLayoutReflection *leaf = type_layout->getBindingRangeLeafTypeLayout(range_index)) {
                range.category = from_slang_category(leaf->getParameterCategory());
                range.access = from_slang_resource_access(leaf->getResourceAccess());
                if (range.type == ShaderBindingType::Sampler) {
                    if (const char *leaf_name = leaf->getName()) {
                        range.is_comparison_sampler = std::string_view(leaf_name) == "SamplerComparisonState";
                    }
                } else if (range.type == ShaderBindingType::Texture) {
                    range.is_depth_texture = (leaf->getResourceShape() & SLANG_TEXTURE_SHADOW_FLAG) != 0;
                    range.is_multisampled_texture = (leaf->getResourceShape() & SLANG_TEXTURE_MULTISAMPLE_FLAG) != 0;
                }
            }
            // getBindingRangeImageFormat() is only meaningful for a storage-texture binding range, and
            // is only safe to call at all on a fully linked+composed program's layout: confirmed via
            // two real crashes (one on a PushConstant range, one on a genuine MutableTexture range)
            // that Slang's own C API implementation segfaults when called through
            // ShaderCompiler::reflect()'s bare, unlinked module layout (used for shader *discovery*,
            // which never needed image_format anyway) -- the same call is safe on
            // ShaderCompiler::compile()'s linked_program layout, which is the only place this field's
            // value is ever actually consumed (ReflectionBinding.cpp's to_rhi_storage_format()).
            // `query_image_format` is false only on the discovery path (see ShaderCompiler::reflect()),
            // true everywhere else; restricting to MutableTexture on top of that avoids calling into
            // this API for any range kind the RHI binding path never reads it for anyway.
            // Slang's implementation dereferences the range's leaf variable without a null check, and a
            // storage texture that is itself a top-level shader parameter (a bare `WTexture2D outputLut;`)
            // has none, so asking for its format segfaults on the WebGPU path. Skip it in that case.
            if (query_image_format && range.type == ShaderBindingType::MutableTexture &&
                type_layout->getBindingRangeLeafVariable(range_index) != nullptr) {
                range.image_format = static_cast<u32>(type_layout->getBindingRangeImageFormat(range_index));
            }

            return range;
        }

        /// Parses type layout into structured state.
        ///
        /// @param type_layout `type_layout` value used by the operation.
        /// @param depth Depth of the target extent.
        ///
        /// @return Returns shared ownership of the created object; it remains alive until the final shared owner releases it.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] shared_ptr<ShaderTypeReflection> parse_type_layout(slang::TypeLayoutReflection *type_layout, u32 depth = 0, bool query_image_format = true) {
            auto type = make_shared<ShaderTypeReflection>();
            if (!type_layout) {
                return type;
            }

            slang::TypeReflection *slang_type = type_layout->getType();
            type->name = type_layout->getName() ? type_layout->getName() : "";
            type->full_name = type_full_name(slang_type);
            type->kind = from_slang_type_kind(type_layout->getKind());
            type->scalar_type = from_slang_scalar_type(type_layout->getScalarType());
            type->resource_shape = from_slang_resource_shape(type_layout->getResourceShape());
            type->resource_access = from_slang_resource_access(type_layout->getResourceAccess());
            type->matrix_layout = from_slang_matrix_layout(type_layout->getMatrixLayoutMode());
            type->row_count = type_layout->getRowCount();
            type->column_count = type_layout->getColumnCount();
            type->element_count = normalize_size(type_layout->getElementCount());
            type->size = normalize_size(type_layout->getSize());
            type->stride = normalize_size(type_layout->getStride());
            type->alignment = type_layout->getAlignment();

            const SlangInt binding_range_count = type_layout->getBindingRangeCount();
            for (SlangInt index = 0; index < binding_range_count; ++index) {
                type->binding_ranges.push_back(parse_binding_range(type_layout, index, query_image_format));
            }

            // Constant/structured buffers and parameter blocks carry their members on the wrapped
            // element type, not on the wrapper itself.
            if (depth < 16 &&
                (type->kind == ShaderTypeKind::ConstantBuffer || type->kind == ShaderTypeKind::ParameterBlock ||
                 type->kind == ShaderTypeKind::TextureBuffer || type->kind == ShaderTypeKind::ShaderStorageBuffer)) {
                if (slang::TypeLayoutReflection *element_layout = type_layout->getElementTypeLayout()) {
                    type->element_type = parse_type_layout(element_layout, depth + 1, query_image_format);
                }
            }


            if (depth >= 16) {
                return type;
            }

            const unsigned int field_count = type_layout->getFieldCount();
            type->fields.reserve(field_count);
            for (unsigned int field_index = 0; field_index < field_count; ++field_index) {
                slang::VariableLayoutReflection *field_layout = type_layout->getFieldByIndex(field_index);
                if (!field_layout) {
                    continue;
                }

                ShaderFieldReflection field{};
                field.name = field_layout->getName() ? field_layout->getName() : "";
                field.type = parse_type_layout(field_layout->getTypeLayout(), depth + 1, query_image_format);
                field.offset = normalize_size(field_layout->getOffset());
                if (field.type) {
                    field.size = field.type->size;
                    field.stride = field.type->stride;
                }
                type->fields.push_back(std::move(field));
            }

            return type;
        }

        /// Parses parameter layout into structured state.
        ///
        /// @param layout `layout` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderParameterReflection parse_parameter_layout(slang::VariableLayoutReflection *layout, bool query_image_format = true) {
            ShaderParameterReflection parameter{};
            if (!layout) {
                return parameter;
            }


            const slang::ParameterCategory native_category = layout->getCategory();

            parameter.name = layout->getName() ? layout->getName() : "";
            parameter.type = parse_type_layout(layout->getTypeLayout(), 0, query_image_format);
            parameter.category = from_slang_category(native_category);
            parameter.stage = from_slang_stage(layout->getStage());

            const unsigned int category_count = layout->getCategoryCount();
            parameter.categories.reserve(category_count);
            bool has_push_constant_component = native_category == slang::ParameterCategory::PushConstantBuffer;
            for (unsigned int index = 0; index < category_count; ++index) {
                const slang::ParameterCategory category = layout->getCategoryByIndex(index);
                parameter.categories.push_back(from_slang_category(category));
                has_push_constant_component |= category == slang::ParameterCategory::PushConstantBuffer;
            }


            const slang::ParameterCategory effective_category =
                has_push_constant_component ? slang::ParameterCategory::PushConstantBuffer : native_category;
            if (has_push_constant_component) {
                parameter.category = ShaderParameterCategory::PushConstantBuffer;
            }


            parameter.binding = normalize_slang_unsigned(layout->getBindingIndex());
            parameter.binding_space = normalize_slang_unsigned(layout->getBindingSpace());
            parameter.offset = normalize_size(layout->getOffset(effective_category));
            parameter.semantic_name = layout->getSemanticName() ? layout->getSemanticName() : "";
            parameter.semantic_index = normalize_u32(layout->getSemanticIndex());

            if (parameter.type) {
                slang::TypeLayoutReflection *type_layout = layout->getTypeLayout();


                // A push-constant block and a constant buffer both wrap an element type, and what a
                // caller wants from either is the element's size in *bytes*. Asking the wrapper
                // itself gives the size in its own category instead -- for a constant buffer that is
                // a descriptor-slot count, so it reports 1 no matter how large the block is. That
                // matters beyond tidiness on WebGPU, where a push-constant block is compiled as a
                // constant buffer (see ReflectionBinding's emulated_push_constant_set) and this is
                // the only place its byte size can still be recovered.
                const bool wraps_an_element =
                    has_push_constant_component ||
                    (type_layout != nullptr &&
                     type_layout->getKind() == slang::TypeReflection::Kind::ConstantBuffer);
                slang::TypeLayoutReflection *element =
                    type_layout != nullptr ? type_layout->getElementTypeLayout() : nullptr;
                if (wraps_an_element && element != nullptr) {
                    parameter.size = normalize_size(element->getSize());
                } else if (type_layout != nullptr) {
                    parameter.size = normalize_size(type_layout->getSize(effective_category));
                } else {
                    parameter.size = parameter.type->size;
                }
                parameter.stride = parameter.type->stride;
                parameter.binding_ranges = parameter.type->binding_ranges;

                // getBindingRangeImageFormat() reads a binding range's leafVariable, which Slang only
                // threads through correctly when the range is reached via the whole program's
                // aggregate global-scope type layout -- querying a *standalone* global resource
                // variable's own isolated type layout (exactly what happens here, one parameter at a
                // time) loses that linkage and always reports "unknown", even though the `[format(...)]`
                // attribute is genuinely present (confirmed: the same linked program's ProgramLayout::
                // toJson() dump correctly shows it). VariableLayoutReflection::getImageFormat() reads
                // the attribute directly off this parameter's own AST variable instead of walking
                // through that lossy path, so it works precisely in the single-binding-range case this
                // guards -- a parameter wrapping more than one range (e.g. a struct/array of resources)
                // has no single variable this fallback could unambiguously apply to.
                if (query_image_format && parameter.binding_ranges.size() == 1 &&
                    parameter.binding_ranges.front().type == ShaderBindingType::MutableTexture &&
                    parameter.binding_ranges.front().image_format == 0) {
                    const auto direct_format = static_cast<u32>(layout->getImageFormat());
                    if (direct_format != 0) {
                        parameter.binding_ranges.front().image_format = direct_format;
                    }
                }
            }

            return parameter;
        }

        /// Appends the supplied value or range to the current contents.
        ///
        /// @param out `out` value used by the operation.
        /// @param layout `layout` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void append_fields_as_parameters(vector<ShaderParameterReflection> &out, slang::VariableLayoutReflection *layout,
                                         bool query_image_format = true) {
            if (!layout || !layout->getTypeLayout()) {
                return;
            }

            slang::TypeLayoutReflection *type_layout = layout->getTypeLayout();
            const unsigned int field_count = type_layout->getFieldCount();
            if (field_count == 0) {
                out.push_back(parse_parameter_layout(layout, query_image_format));
                return;
            }

            out.reserve(out.size() + field_count);
            for (unsigned int index = 0; index < field_count; ++index) {
                if (slang::VariableLayoutReflection *field = type_layout->getFieldByIndex(index)) {
                    out.push_back(parse_parameter_layout(field, query_image_format));
                }
            }
        }

        /// Parses descriptor set into structured state.
        ///
        /// @param layout `layout` value used by the operation.
        /// @param set_index Zero-based index of the target element or entry.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderDescriptorSetReflection parse_descriptor_set(slang::TypeLayoutReflection *layout, SlangInt set_index) {
            ShaderDescriptorSetReflection set{};
            if (!layout) {
                return set;
            }

            set.space = normalize_slang_int(layout->getDescriptorSetSpaceOffset(set_index));

            const SlangInt range_count = layout->getDescriptorSetDescriptorRangeCount(set_index);
            set.ranges.reserve(range_count > 0 ? static_cast<usize>(range_count) : 0);
            for (SlangInt range_index = 0; range_index < range_count; ++range_index) {
                ShaderDescriptorRangeReflection range{};
                range.type = from_slang_binding_type(layout->getDescriptorSetDescriptorRangeType(set_index, range_index));
                range.category = from_slang_category(layout->getDescriptorSetDescriptorRangeCategory(set_index, range_index));
                range.binding = normalize_slang_int(layout->getDescriptorSetDescriptorRangeIndexOffset(set_index, range_index));
                range.count = normalize_slang_int(layout->getDescriptorSetDescriptorRangeDescriptorCount(set_index, range_index));
                set.ranges.push_back(range);
            }

            return set;
        }

        /// Parses reflection into structured state.
        ///
        /// @param linked_program `linked_program` value used by the operation.
        /// @param target_index Zero-based index of the target element or entry.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::ReflectionFailed`.
        [[nodiscard]] ShaderExpected<ShaderReflection> parse_reflection(slang::IComponentType *linked_program, usize target_index,
                                                                        bool query_image_format = true) {
            ::Slang::ComPtr<slang::IBlob> diagnostics;
            slang::ProgramLayout *layout = linked_program->getLayout(static_cast<SlangInt>(target_index), diagnostics.writeRef());
            if (!layout) {
                return shader_error(ShaderErrorCode::ReflectionFailed, "Slang failed to produce shader reflection.", blob_string(diagnostics));
            }

            ShaderReflection reflection{};
            reflection.global_constant_buffer_binding = normalize_u32(layout->getGlobalConstantBufferBinding());
            reflection.global_constant_buffer_size = normalize_size(layout->getGlobalConstantBufferSize());
            reflection.bindless_space_index = static_cast<i32>(layout->getBindlessSpaceIndex());

            const unsigned global_count = layout->getParameterCount();
            reflection.global_parameters.reserve(global_count);
            for (unsigned index = 0; index < global_count; ++index) {
                reflection.global_parameters.push_back(parse_parameter_layout(layout->getParameterByIndex(index), query_image_format));
            }

            const SlangUInt entry_point_count = layout->getEntryPointCount();
            reflection.entry_points.reserve(entry_point_count);
            for (SlangUInt index = 0; index < entry_point_count; ++index) {
                slang::EntryPointReflection *entry_point = layout->getEntryPointByIndex(index);
                if (!entry_point) {
                    continue;
                }

                ShaderEntryPointReflection entry{};
                entry.name = entry_point->getName() ? entry_point->getName() : "";
                entry.name_override = entry_point->getNameOverride() ? entry_point->getNameOverride() : "";
                entry.stage = from_slang_stage(entry_point->getStage());
                entry.uses_sample_rate_input = entry_point->usesAnySampleRateInput();
                entry.has_default_constant_buffer = entry_point->hasDefaultConstantBuffer();

                SlangUInt thread_group_size[3] = {};
                entry_point->getComputeThreadGroupSize(3, thread_group_size);
                entry.compute_thread_group_size = {
                    static_cast<u32>(thread_group_size[0]),
                    static_cast<u32>(thread_group_size[1]),
                    static_cast<u32>(thread_group_size[2]),
                };

                SlangUInt wave_size = 0;
                entry_point->getComputeWaveSize(&wave_size);
                entry.compute_wave_size = static_cast<u32>(wave_size);

                const unsigned parameter_count = entry_point->getParameterCount();
                entry.parameters.reserve(parameter_count);
                for (unsigned parameter_index = 0; parameter_index < parameter_count; ++parameter_index) {
                    entry.parameters.push_back(parse_parameter_layout(entry_point->getParameterByIndex(parameter_index), query_image_format));
                }

                append_fields_as_parameters(entry.result_parameters, entry_point->getResultVarLayout(), query_image_format);
                reflection.entry_points.push_back(std::move(entry));
            }

            if (slang::TypeLayoutReflection *global_params = layout->getGlobalParamsTypeLayout()) {
                const SlangInt set_count = global_params->getDescriptorSetCount();
                reflection.descriptor_sets.reserve(set_count > 0 ? static_cast<usize>(set_count) : 0);
                for (SlangInt set_index = 0; set_index < set_count; ++set_index) {
                    reflection.descriptor_sets.push_back(parse_descriptor_set(global_params, set_index));
                }
            }

            const SlangUInt hashed_count = layout->getHashedStringCount();
            reflection.hashed_strings.reserve(hashed_count);
            for (SlangUInt index = 0; index < hashed_count; ++index) {
                size_t count = 0;
                const char *string = layout->getHashedString(index, &count);
                if (string) {
                    reflection.hashed_strings.emplace_back(string, count);
                }
            }

            ::Slang::ComPtr<slang::IBlob> json_blob;
            if (SLANG_SUCCEEDED(layout->toJson(json_blob.writeRef()))) {
                reflection.json = blob_string(json_blob);
            }

            return reflection;
        }

        /// Resolves entry points into the concrete value used by the engine.
        ///
        /// @param module `module` value used by the operation.
        /// @param options Configuration values controlling the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::EntryPointNotFound`, `ShaderErrorCode::InvalidArgument`.
        [[nodiscard]] ShaderExpected<vector<::Slang::ComPtr<slang::IEntryPoint>>> resolve_entry_points(
            slang::IModule *module,
            const ShaderCompileOptions &options) {
            vector<::Slang::ComPtr<slang::IEntryPoint>> entry_points;

            if (options.entry_points.empty()) {
                const SlangInt32 count = module->getDefinedEntryPointCount();
                entry_points.reserve(count > 0 ? static_cast<usize>(count) : 0);
                for (SlangInt32 index = 0; index < count; ++index) {
                    ::Slang::ComPtr<slang::IEntryPoint> entry_point;
                    const SlangResult result = module->getDefinedEntryPoint(index, entry_point.writeRef());
                    if (SLANG_FAILED(result)) {
                        return shader_error(ShaderErrorCode::EntryPointNotFound, "Failed to read a Slang module entry point.");
                    }
                    entry_points.push_back(std::move(entry_point));
                }

                return entry_points;
            }

            entry_points.reserve(options.entry_points.size());
            for (const ShaderEntryPointRequest &request : options.entry_points) {
                if (request.name.empty()) {
                    return shader_error(ShaderErrorCode::InvalidArgument, "Slang shader entry point name cannot be empty.");
                }

                ::Slang::ComPtr<slang::IBlob> diagnostics;
                ::Slang::ComPtr<slang::IEntryPoint> entry_point;
                SlangResult result = SLANG_FAIL;
                if (request.stage == ShaderStage::Unknown) {
                    result = module->findEntryPointByName(request.name.c_str(), entry_point.writeRef());
                } else {
                    result = module->findAndCheckEntryPoint(request.name.c_str(), to_slang_stage(request.stage), entry_point.writeRef(), diagnostics.writeRef());
                }

                if (SLANG_FAILED(result) || !entry_point.get()) {
                    return shader_error(
                        ShaderErrorCode::EntryPointNotFound,
                        "Failed to find Slang shader entry point: " + request.name,
                        blob_string(diagnostics));
                }

                entry_points.push_back(std::move(entry_point));
            }

            return entry_points;
        }

        /// Builds target descs.
        ///
        /// @param global_session `global_session` value used by the operation.
        /// @param targets `targets` value used by the operation.
        /// @param options Configuration values controlling the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::InvalidArgument`.
        [[nodiscard]] ShaderExpected<vector<slang::TargetDesc>> build_target_descs(
            slang::IGlobalSession *global_session,
            const vector<ShaderTarget> &targets) {
            if (targets.empty()) {
                return shader_error(ShaderErrorCode::InvalidArgument, "At least one Slang shader target is required.");
            }


            vector<slang::TargetDesc> target_descs;
            target_descs.reserve(targets.size());
            for (const ShaderTarget &target : targets) {
                const char *profile = target.profile.empty() ? default_profile(target.format) : target.profile.c_str();
                slang::TargetDesc desc{};
                desc.format = to_slang_target(target.format);
                desc.profile = global_session->findProfile(profile);
                desc.flags = kDefaultTargetFlags;

                // findProfile answers "unknown" for a name this Slang does not have, and compiling without a profile then changes what is
                // generated without any error. For the formats the renderer consumes that is a mistake worth stopping on.
                if (*profile != '\0' && desc.profile == SLANG_PROFILE_UNKNOWN) {
                    const string message = std::format("This Slang does not know the profile '{}' requested for a {} target.", profile,
                                                       shader_target_format_name(target.format));
                    if (target.format == ShaderTargetFormat::Spirv || is_direct3d_bytecode(target.format) ||
                        target.format == ShaderTargetFormat::Hlsl) {
                        return shader_error(ShaderErrorCode::InvalidArgument, message);
                    }
                    Foundation::log_warn("Slang: {} It will be compiled without a profile.", message);
                }

                if (desc.format == SLANG_TARGET_UNKNOWN) {
                    return shader_error(ShaderErrorCode::InvalidArgument, "Unsupported Slang shader target.");
                }

                target_descs.push_back(desc);
            }

            return target_descs;
        }

    } // namespace

    namespace {

        /// Where `slang-llvm` is, when the application says so (`ShaderCompiler::set_cpu_jit_library_path`).
        std::mutex &cpu_jit_path_mutex() {
            static std::mutex mutex;
            return mutex;
        }
        std::string &cpu_jit_path_storage() {
            static std::string path;
            return path;
        }

        /// Points the session at `slang-llvm` if a location was configured (by the application or the `STURDY_SLANG_LLVM` environment variable).
        /// Without one, Slang looks beside the program, which is where it is shipped.
        void apply_cpu_jit_path(slang::IGlobalSession *session) {
            std::string path;
            {
                const std::lock_guard lock(cpu_jit_path_mutex());
                path = cpu_jit_path_storage();
            }
            if (path.empty()) {
                if (const char *env = std::getenv("STURDY_SLANG_LLVM"); env != nullptr) {
                    path = env;
                }
            }
            if (!path.empty()) {
                session->setDownstreamCompilerPath(SLANG_PASS_THROUGH_LLVM, path.c_str());
            }
        }

        /// Creates the process's Slang global session on first use, and makes it use the bundled DXC where there is one (see BundledDxc.hpp), so
        /// DXIL generation needs nothing installed beside the program.
        [[nodiscard]] ShaderExpected<void> ensure_global_session(::Slang::ComPtr<slang::IGlobalSession> &global_session) {
            if (global_session.get()) {
                return {};
            }
            const Foundation::Stopwatch creation_clock;
            const SlangResult result = slang::createGlobalSession(global_session.writeRef());
            Foundation::log_info("Slang: created a global session in {}", creation_clock.elapsed_human());
            if (SLANG_FAILED(result) || !global_session.get()) {
                return shader_error(ShaderErrorCode::InitializationFailed,
                                    std::format("Failed to create the Slang global session (Slang result 0x{:08x}); no shader can be compiled in this process.",
                                                static_cast<unsigned>(result)));
            }
            prepare_bundled_dxc(global_session.get());
            apply_cpu_jit_path(global_session.get());
            return {};
        }

    } // namespace

    struct ShaderCompilerState {


        Async::Mutex<::Slang::ComPtr<slang::IGlobalSession>> global_session;
    };

    struct ShaderState {
        string module_name;
        vector<ShaderTarget> targets;
        ShaderReflection reflection;
        ::Slang::ComPtr<slang::ISession> session;
        ::Slang::ComPtr<slang::IModule> module;
        ::Slang::ComPtr<slang::IComponentType> linked_program;


        vector<ShaderBytecode> baked_bytecode;
    };

    /// Keeps CPU code alive: the library Slang generated, and the compile it came from.
    struct HostCallableState {
        ::Slang::ComPtr<ISlangSharedLibrary> library;
        shared_ptr<ShaderState> shader;
    };

    namespace {


        /// Loads shader module.
        ///
        /// @param global_session `global_session` value used by the operation.
        /// @param source Source value or resource.
        /// @param options Configuration values controlling the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::InvalidArgument`, `ShaderErrorCode::InitializationFailed`, `ShaderErrorCode::CompilationFailed`.
        [[nodiscard]] ShaderExpected<shared_ptr<ShaderState>> load_shader_module(
            slang::IGlobalSession *global_session,
            const ShaderSource &source,
            const ShaderCompileOptions &options) {
            string module_name = source.module_name.cpp_string();
            string path = source.path;
            string source_text = source.source;
            vector<string> effective_search_paths = options.search_paths;

            if (source.kind == ShaderSourceKind::File) {
                if (path.empty()) {
                    return shader_error(ShaderErrorCode::InvalidArgument, "Slang shader file path cannot be empty.");
                }

                if (module_name.empty()) {
                    module_name = path_stem_or_module_name(path);
                }

                auto loaded = read_text_file(path);
                if (!loaded) {
                    return unexpected(loaded.error());
                }
                source_text = std::move(*loaded);

                const filesystem_path parent_path = shader_path_from_utf8(path).parent_path();
                if (!parent_path.empty()) {
                    effective_search_paths.push_back(shader_path_to_utf8(parent_path));
                }
            } else if (module_name.empty()) {
                module_name = "runtime_shader";
            }

            if (source_text.empty()) {
                return shader_error(ShaderErrorCode::InvalidArgument, "Slang shader source cannot be empty.");
            }
            if (path.empty()) {
                path = module_name + ".slang";
            }

            auto target_descs = build_target_descs(global_session, options.targets);
            if (!target_descs) {
                return unexpected(target_descs.error());
            }

            vector<const char *> search_paths;
            search_paths.reserve(effective_search_paths.size());
            for (const string &search_path : effective_search_paths) {
                search_paths.push_back(search_path.c_str());
            }

            // WebGPU has no push constants, so every shader here that declares one carries an
            // `#ifdef SFT_EMULATE_PUSH_CONSTANTS` alternative that binds the same block as an
            // ordinary uniform buffer in the reserved set the WebGPU backend fills per draw. The
            // macro is defined centrally rather than at each call site because it is a property of
            // the target language, not of any caller's intent -- there is no WGSL consumer that
            // could want the push-constant form, because it does not exist there.
            //
            // Session macros apply to every target in the session, so a session mixing WGSL with
            // another target would silently miscompile the other one. Nothing does that today (the
            // only multi-target session is D3D12's SPIR-V + DXIL pair), and this rejects it rather
            // than letting it through quietly if that ever changes.
            const bool targets_wgsl =
                std::ranges::any_of(options.targets, [](const ShaderTarget &target) {
                    return target.format == ShaderTargetFormat::Wgsl;
                });
            if (targets_wgsl && options.targets.size() > 1) {
                return shader_error(
                    ShaderErrorCode::InvalidArgument,
                    "A Slang session cannot compile WGSL alongside another target: WGSL needs the "
                    "SFT_EMULATE_PUSH_CONSTANTS macro, and preprocessor macros are session-wide.");
            }

            vector<slang::PreprocessorMacroDesc> macros;
            macros.reserve(options.macros.size() + 1);
            for (const ShaderMacro &macro : options.macros) {
                if (!macro.name.empty()) {
                    macros.push_back(slang::PreprocessorMacroDesc{macro.name.c_str(), macro.value.c_str()});
                }
            }
            if (targets_wgsl) {
                macros.push_back(slang::PreprocessorMacroDesc{"SFT_EMULATE_PUSH_CONSTANTS", "1"});
            }


            const slang::CompilerOptionEntry compiler_options[] = {
                slang::CompilerOptionEntry{
                    slang::CompilerOptionName::Optimization,
                    slang::CompilerOptionValue{
                        slang::CompilerOptionValueKind::Int,
                        static_cast<std::int32_t>(to_slang_optimization_level(effective_optimization(options.optimization, targets_wgsl))),
                        0,
                        nullptr,
                        nullptr,
                    },
                },


                slang::CompilerOptionEntry{
                    slang::CompilerOptionName::VulkanUseEntryPointName,
                    slang::CompilerOptionValue{
                        slang::CompilerOptionValueKind::Int,
                        1,
                        0,
                        nullptr,
                        nullptr,
                    },
                },
            };

            slang::SessionDesc session_desc{};
            session_desc.targets = target_descs->data();
            session_desc.targetCount = static_cast<SlangInt>(target_descs->size());
            session_desc.searchPaths = search_paths.empty() ? nullptr : search_paths.data();
            session_desc.searchPathCount = static_cast<SlangInt>(search_paths.size());
            session_desc.preprocessorMacros = macros.empty() ? nullptr : macros.data();
            session_desc.preprocessorMacroCount = static_cast<SlangInt>(macros.size());
            session_desc.compilerOptionEntries = const_cast<slang::CompilerOptionEntry *>(compiler_options);
            session_desc.compilerOptionEntryCount = static_cast<std::uint32_t>(sizeof(compiler_options) / sizeof(compiler_options[0]));
            session_desc.allowGLSLSyntax = static_cast<bool>(options.allow_glsl_syntax);
            session_desc.skipSPIRVValidation = static_cast<bool>(options.skip_spirv_validation);
            session_desc.enableEffectAnnotations = static_cast<bool>(options.enable_effect_annotations);


            session_desc.fileSystem = &EmbeddedFallbackFileSystem::instance();

            auto shader_state = make_shared<ShaderState>();
            shader_state->module_name = module_name;
            shader_state->targets = options.targets;
            for (ShaderTarget &target : shader_state->targets) {
                if (target.profile.empty()) {
                    target.profile = default_profile(target.format);
                }
            }

            SlangResult result = global_session->createSession(session_desc, shader_state->session.writeRef());
            if (SLANG_FAILED(result) || !shader_state->session.get()) {
                return shader_error(ShaderErrorCode::InitializationFailed,
                                    std::format("Failed to create a Slang session for '{}' (Slang result 0x{:08x}).", module_name, static_cast<unsigned>(result)));
            }

            ::Slang::ComPtr<slang::IBlob> diagnostics;
            shader_state->module = shader_state->session->loadModuleFromSourceString(
                module_name.c_str(),
                path.c_str(),
                source_text.c_str(),
                diagnostics.writeRef());
            if (!shader_state->module.get()) {
                return shader_error(ShaderErrorCode::CompilationFailed, "Failed to load Slang shader module: " + module_name, blob_string(diagnostics));
            }
            // Warnings of a module that loaded are not an error, but they are the only hint at why it behaves oddly on one target.
            if (const string notes = blob_string(diagnostics); !notes.empty()) {
                Foundation::log_debug("Slang: '{}' loaded with diagnostics:\n{}", module_name, notes);
            }

            return shader_state;
        }

    } // namespace

    /// Creates or converts a value from source representation.
    ///
    /// @param module_name Name used to identify or label the target.
    /// @param source Source value or resource.
    /// @param path Filesystem path identifying the target resource.
    ///
    /// @return Returns the newly constructed or converted value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    ShaderSource ShaderSource::from_source(UString module_name, string source, string path) {
        ShaderSource shader_source{};
        shader_source.kind = ShaderSourceKind::SourceString;
        shader_source.module_name = std::move(module_name);
        shader_source.path = std::move(path);
        shader_source.source = std::move(source);
        return shader_source;
    }

    /// Creates or converts a value from file representation.
    ///
    /// @param path Filesystem path identifying the target resource.
    /// @param module_name Name used to identify or label the target.
    ///
    /// @return Returns the newly constructed or converted value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    ShaderSource ShaderSource::from_file(string path, UString module_name) {
        ShaderSource shader_source{};
        shader_source.kind = ShaderSourceKind::File;
        shader_source.module_name = std::move(module_name);
        shader_source.path = std::move(path);
        return shader_source;
    }

    /// Performs the shader operation for `Slang` using the supplied arguments.
    ///
    /// @param state `state` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    Shader::Shader(shared_ptr<ShaderState> state) noexcept
        : state_(std::move(state)) {
    }

    /// Destroys the `Slang` and releases resources owned by it.
    ///
    /// @note Destruction does not return a failure status; resource-release failures are handled by the operations performed during teardown.
    Shader::~Shader() = default;

    /// Converts the `Slang` to `bool`.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function does not throw exceptions.
    Shader::operator bool() const noexcept {
        return static_cast<bool>(state_);
    }

    /// Returns the current or globally available reflection value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const ShaderReflection &Shader::reflection() const noexcept {
        static const ShaderReflection empty{};
        return state_ ? state_->reflection : empty;
    }

    /// Returns a human-readable name for the supplied module value.
    ///
    /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
    /// @note This function does not throw exceptions.
    string_view Shader::module_name() const noexcept {
        return state_ ? string_view{state_->module_name} : string_view{};
    }

    /// Retrieves or produces the entry point code selected by the supplied arguments.
    ///
    /// @param entry_point_index Zero-based index of the target element or entry.
    /// @param target_index Zero-based index of the target element or entry.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::OperationFailed`, `ShaderErrorCode::InvalidArgument`, `ShaderErrorCode::CodeGenerationFailed`.
    ShaderExpected<ShaderBytecode> Shader::entry_point_code(usize entry_point_index, usize target_index) const {
        if (!state_) {
            return shader_error(ShaderErrorCode::OperationFailed, "Cannot get bytecode from an empty Slang shader.");
        }
        if (entry_point_index >= state_->reflection.entry_points.size()) {
            return shader_error(ShaderErrorCode::InvalidArgument, "Slang shader entry point index is out of range.");
        }
        if (target_index >= state_->targets.size()) {
            return shader_error(ShaderErrorCode::InvalidArgument, "Slang shader target index is out of range.");
        }
        if (state_->targets[target_index].format == ShaderTargetFormat::HostCallable) {
            return shader_error(ShaderErrorCode::InvalidArgument,
                                "A host-callable target produces live CPU code, not bytes. Use Shader::host_callable().");
        }


        if (!state_->baked_bytecode.empty()) {
            const usize baked_index = entry_point_index * state_->targets.size() + target_index;
            if (baked_index >= state_->baked_bytecode.size()) {
                return shader_error(ShaderErrorCode::OperationFailed,
                                    "Cached shader has no bytecode for this entry point/target pair.");
            }
            return state_->baked_bytecode[baked_index];
        }

        if (!state_->linked_program.get()) {
            return shader_error(ShaderErrorCode::OperationFailed, "Cannot get bytecode from an empty Slang shader.");
        }

        ::Slang::ComPtr<slang::IBlob> code;
        ::Slang::ComPtr<slang::IBlob> diagnostics;
        const SlangResult result = state_->linked_program->getEntryPointCode(
            static_cast<SlangInt>(entry_point_index),
            static_cast<SlangInt>(target_index),
            code.writeRef(),
            diagnostics.writeRef());

        if (SLANG_FAILED(result) || !code.get()) {
            // Callers log only `message`, so the compiler's own reason goes into it (a missing DXC on Windows, a rejected
            // construct, ...); without it every code-generation failure reads the same.
            string reason = blob_string(diagnostics);
            constexpr usize max_reason = 600;
            if (reason.size() > max_reason) {
                reason.resize(max_reason);
                reason += "...";
            }
            string message = "Slang failed to generate entry point code.";
            if (!reason.empty()) {
                message += " Compiler said: " + reason;
            }
            // For DXIL the likeliest cause is the DXC it depends on; say what is known about that rather than leaving the reader to guess.
            if (state_->targets[target_index].format == ShaderTargetFormat::Dxil) {
                const DxcStatus dxc = bundled_dxc_status();
                if (dxc.health != DxcHealth::Ok && dxc.health != DxcHealth::NotApplicable) {
                    message += " DXC setup: " + dxc.describe();
                }
            }
            return shader_error(ShaderErrorCode::CodeGenerationFailed, std::move(message), blob_string(diagnostics));
        }

        if (const string notes = blob_string(diagnostics); !notes.empty()) {
            Foundation::log_debug("Slang: code generation for '{}' reported:\n{}", state_->module_name, notes);
        }

        ShaderBytecode bytecode{};
        bytecode.target = state_->targets[target_index].format;
        bytecode.profile = state_->targets[target_index].profile.empty() ? default_profile(bytecode.target) : state_->targets[target_index].profile;
        bytecode.entry_point = state_->reflection.entry_points[entry_point_index].name;

        const usize size = code->getBufferSize();
        bytecode.bytes.resize(size);
        if (size > 0) {
            memcpy(bytecode.bytes.data(), code->getBufferPointer(), size);
        }

        // Metal takes the threadgroup size at dispatch time, not from the shader, and MSL carries no `numthreads`. The Metal backend reads
        // it back from this trailer comment, written from the entry point's reflection, when it builds a compute pipeline.
        if (bytecode.target == ShaderTargetFormat::Metal) {
            // `round` must mean what it means in the SPIR-V and DXIL outputs: ties to even (0.5 -> 0, 2.5 -> 2). Slang writes MSL's round(), which
            // rounds halves away from zero (0.5 -> 1, 2.5 -> 3), so a shader that rounds would differ on Metal alone. MSL's rint() is ties-to-even.
            // (Checked by BackendConformanceGpuTest on devices and RendererMetalShaderTargetTest on any host.)
            {
                static constexpr std::string_view from = "round(";
                std::string text(reinterpret_cast<const char *>(bytecode.bytes.data()), bytecode.bytes.size());
                std::string rewritten;
                rewritten.reserve(text.size());
                usize cursor = 0;
                for (usize at = text.find(from); at != std::string::npos; at = text.find(from, cursor)) {
                    const char before = at > 0 ? text[at - 1] : ' ';
                    const bool part_of_name = std::isalnum(static_cast<unsigned char>(before)) != 0 || before == '_';
                    rewritten.append(text, cursor, at - cursor);
                    rewritten.append(part_of_name ? std::string_view{from} : std::string_view{"rint("});
                    cursor = at + from.size();
                }
                rewritten.append(text, cursor, std::string::npos);
                bytecode.bytes.assign(reinterpret_cast<const byte *>(rewritten.data()), reinterpret_cast<const byte *>(rewritten.data()) + rewritten.size());
            }
            const ShaderEntryPointReflection &entry = state_->reflection.entry_points[entry_point_index];
            // Mesh and task (amplification) shaders are dispatched in threadgroups too, so they carry the size the same way.
            if (entry.stage == ShaderStage::Compute || entry.stage == ShaderStage::Mesh || entry.stage == ShaderStage::Amplification) {
                const string trailer = "\n// sturdy:numthreads " + std::to_string(entry.compute_thread_group_size[0]) + " " +
                                       std::to_string(entry.compute_thread_group_size[1]) + " " +
                                       std::to_string(entry.compute_thread_group_size[2]) + "\n";
                const auto *begin = reinterpret_cast<const byte *>(trailer.data());
                bytecode.bytes.insert(bytecode.bytes.end(), begin, begin + trailer.size());
            }
        }

        return bytecode;
    }

    /// Retrieves or produces the entry point code selected by the supplied arguments.
    ///
    /// @param entry_point_index Zero-based index of the target element or entry.
    /// @param target `target` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::OperationFailed`, `ShaderErrorCode::InvalidArgument`.
    ShaderExpected<ShaderBytecode> Shader::entry_point_code(usize entry_point_index, ShaderTargetFormat target) const {
        if (!state_) {
            return shader_error(ShaderErrorCode::OperationFailed, "Cannot get bytecode from an empty Slang shader.");
        }

        const auto found = find_if(state_->targets.begin(), state_->targets.end(),
                                   [target](const ShaderTarget &candidate) { return candidate.format == target; });
        if (found == state_->targets.end()) {
            return shader_error(ShaderErrorCode::InvalidArgument,
                                "The requested Slang shader target was not compiled for this shader.");
        }

        return entry_point_code(entry_point_index, static_cast<usize>(found - state_->targets.begin()));
    }

    /// Releases compiler state using the supplied arguments and current state.
    ///
    /// @return Returns the current release compiler state value.
    /// @note This function does not throw exceptions.
    void Shader::release_compiler_state() noexcept {
        if (!state_) {
            return;
        }
        state_->linked_program.setNull();
        state_->module.setNull();
        state_->session.setNull();
    }

    /// Retrieves or produces the entry point code selected by the supplied arguments.
    ///
    /// @param entry_point_name Name used to identify or label the target.
    /// @param target_index Zero-based index of the target element or entry.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::OperationFailed`, `ShaderErrorCode::EntryPointNotFound`.
    ShaderExpected<ShaderBytecode> Shader::entry_point_code(const ustr &entry_point_name, usize target_index) const {
        if (!state_) {
            return shader_error(ShaderErrorCode::OperationFailed, "Cannot get bytecode from an empty Slang shader.");
        }

        const auto found = find_if(
            state_->reflection.entry_points.begin(),
            state_->reflection.entry_points.end(),
            [&entry_point_name](const ShaderEntryPointReflection &entry_point) {
                return entry_point.name == entry_point_name || entry_point.name_override == entry_point_name;
            });

        if (found == state_->reflection.entry_points.end()) {
            return shader_error(ShaderErrorCode::EntryPointNotFound, UString{"Slang shader entry point was not reflected: "} + entry_point_name);
        }

        return entry_point_code(static_cast<usize>(found - state_->reflection.entry_points.begin()), target_index);
    }

    /// Retrieves or produces the entry point code selected by the supplied arguments.
    ///
    /// @param entry_point_name Name used to identify or label the target.
    /// @param target `target` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::OperationFailed`, `ShaderErrorCode::EntryPointNotFound`.
    ShaderExpected<ShaderBytecode> Shader::entry_point_code(const ustr &entry_point_name, ShaderTargetFormat target) const {
        if (!state_) {
            return shader_error(ShaderErrorCode::OperationFailed, "Cannot get bytecode from an empty Slang shader.");
        }

        const auto found = find_if(
            state_->reflection.entry_points.begin(),
            state_->reflection.entry_points.end(),
            [&entry_point_name](const ShaderEntryPointReflection &entry_point) {
                return entry_point.name == entry_point_name || entry_point.name_override == entry_point_name;
            });
        if (found == state_->reflection.entry_points.end()) {
            return shader_error(ShaderErrorCode::EntryPointNotFound, UString{"Slang shader entry point was not reflected: "} + entry_point_name);
        }

        return entry_point_code(static_cast<usize>(found - state_->reflection.entry_points.begin()), target);
    }

    /// Performs the shader compiler operation for `Slang` using the supplied arguments.
    ///
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    namespace {

        /// The state default compilers share. Never destroyed: Slang wants its global session freed after everything made from it, which a
        /// static destructor cannot promise.
        [[nodiscard]] const shared_ptr<ShaderCompilerState> &shared_compiler_state() {
            static const auto *state = new shared_ptr<ShaderCompilerState>(make_shared<ShaderCompilerState>());
            return *state;
        }

    } // namespace

    ShaderExpected<HostCallableModule> Shader::host_callable(usize entry_point_index, usize target_index) const {
        if (!state_ || !state_->linked_program.get()) {
            return shader_error(ShaderErrorCode::OperationFailed, "Cannot get CPU code from an empty Slang shader.");
        }
        if (entry_point_index >= state_->reflection.entry_points.size()) {
            return shader_error(ShaderErrorCode::InvalidArgument, "Slang shader entry point index is out of range.");
        }
        if (target_index >= state_->targets.size() || state_->targets[target_index].format != ShaderTargetFormat::HostCallable) {
            return shader_error(ShaderErrorCode::InvalidArgument, "Shader::host_callable needs a ShaderTargetFormat::HostCallable target.");
        }

        auto holder = make_shared<HostCallableState>();
        ::Slang::ComPtr<slang::IBlob> diagnostics;
        const SlangResult result = state_->linked_program->getEntryPointHostCallable(
            static_cast<SlangInt>(entry_point_index),
            static_cast<SlangInt>(target_index),
            holder->library.writeRef(),
            diagnostics.writeRef());
        if (SLANG_FAILED(result) || !holder->library.get()) {
            string reason = blob_string(diagnostics);
            constexpr usize max_reason = 1200;
            if (reason.size() > max_reason) {
                reason.resize(max_reason);
                reason += "...";
            }
            string message = "Slang failed to produce CPU code. Without slang-llvm beside the program (or STURDY_SLANG_LLVM / "
                             "ShaderCompiler::set_cpu_jit_library_path) a C++ compiler must be installed.";
            if (!reason.empty()) {
                message += " Compiler said: " + reason;
            }
            return shader_error(ShaderErrorCode::CodeGenerationFailed, std::move(message), blob_string(diagnostics));
        }
        holder->shader = state_;
        return HostCallableModule{std::move(holder)};
    }

    HostCallableModule::HostCallableModule() noexcept = default;
    HostCallableModule::~HostCallableModule() = default;
    HostCallableModule::HostCallableModule(const HostCallableModule &) noexcept = default;
    HostCallableModule &HostCallableModule::operator=(const HostCallableModule &) noexcept = default;
    HostCallableModule::HostCallableModule(HostCallableModule &&) noexcept = default;
    HostCallableModule &HostCallableModule::operator=(HostCallableModule &&) noexcept = default;
    HostCallableModule::HostCallableModule(shared_ptr<HostCallableState> state) noexcept
        : state_(std::move(state)) {
    }

    HostCallableModule::operator bool() const noexcept {
        return state_ && state_->library.get() != nullptr;
    }

    void *HostCallableModule::find_function(const string &name) const noexcept {
        if (!*this) {
            return nullptr;
        }
        return reinterpret_cast<void *>(state_->library->findFuncByName(name.c_str()));
    }

    void *HostCallableModule::find_symbol(const string &name) const noexcept {
        if (!*this) {
            return nullptr;
        }
        return state_->library->findSymbolAddressByName(name.c_str());
    }

    CpuJitBackend ShaderCompiler::cpu_jit_backend() {
        if (!state_) {
            return CpuJitBackend::None;
        }
        auto global_session = state_->global_session.lock();
        if (!ensure_global_session(*global_session)) {
            return CpuJitBackend::None;
        }
        slang::IGlobalSession *session = global_session->get();
        if (SLANG_SUCCEEDED(session->checkPassThroughSupport(SLANG_PASS_THROUGH_LLVM))) {
            return CpuJitBackend::Llvm;
        }
        for (const SlangPassThrough compiler : {SLANG_PASS_THROUGH_GCC, SLANG_PASS_THROUGH_CLANG, SLANG_PASS_THROUGH_VISUAL_STUDIO}) {
            if (SLANG_SUCCEEDED(session->checkPassThroughSupport(compiler))) {
                return CpuJitBackend::SystemCompiler;
            }
        }
        return CpuJitBackend::None;
    }

    void ShaderCompiler::set_cpu_jit_library_path(string path) {
        {
            const std::lock_guard lock(cpu_jit_path_mutex());
            cpu_jit_path_storage() = path;
        }
        auto global_session = shared_compiler_state()->global_session.lock();
        if (global_session->get() != nullptr && !path.empty()) {
            (*global_session)->setDownstreamCompilerPath(SLANG_PASS_THROUGH_LLVM, path.c_str());
        }
    }

    ShaderCompiler::ShaderCompiler()
        : state_(shared_compiler_state()) {
    }

    ShaderCompiler::ShaderCompiler(shared_ptr<ShaderCompilerState> state)
        : state_(std::move(state)) {
    }

    ShaderCompiler ShaderCompiler::isolated() {
        return ShaderCompiler{make_shared<ShaderCompilerState>()};
    }

    void ShaderCompiler::release_shared_session() noexcept {
        auto global_session = shared_compiler_state()->global_session.lock();
        global_session->setNull();
    }

    /// Destroys the `Slang` and releases resources owned by it.
    ///
    /// @note Destruction does not return a failure status; resource-release failures are handled by the operations performed during teardown.
    ShaderCompiler::~ShaderCompiler() = default;

    /// Releases session using the supplied arguments and current state.
    ///
    /// @return Returns the current release session value.
    /// @note This function does not throw exceptions.
    void ShaderCompiler::release_session() noexcept {
        if (!state_) {
            return;
        }
        auto global_session = state_->global_session.lock();
        global_session->setNull();
    }

    /// Performs the reflect operation for `Slang` using the supplied arguments.
    ///
    /// @param source Source value or resource.
    /// @param options Configuration values controlling the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::InitializationFailed`, `ShaderErrorCode::OutOfMemory`, `ShaderErrorCode::OperationFailed`.
    /// @note Allocation failure is converted to the implementation's out-of-memory error/status rather than escaping as `std::bad_alloc`.
    ShaderExpected<ShaderReflection> ShaderCompiler::reflect(const ShaderSource &source, const ShaderCompileOptions &options) {
        if (!state_) {
            return shader_error(ShaderErrorCode::InitializationFailed, "Slang shader compiler state is unavailable.");
        }

        const Foundation::Stopwatch stopwatch;
        try {
            auto global_session = state_->global_session.lock();

            if (auto created = ensure_global_session(*global_session); !created) {
                return unexpected(created.error());
            }


            auto shader_state = load_shader_module(global_session->get(), source, options);
            if (!shader_state) {
                return unexpected(shader_state.error());
            }

            // query_image_format=false: this reflects the bare, unlinked module (discovery/cataloging
            // only, never used to build an actual RHI pipeline) rather than a fully linked+composed
            // program. Calling getBindingRangeImageFormat() on a type layout reached this way is not
            // safe -- confirmed via two real crashes (a PushConstant range and a genuine
            // MutableTexture range) inside Slang's own C API implementation, which dereferences that
            // range's leafVariable unconditionally and gets a null one here. ShaderCompiler::compile()
            // reflects the real linked_program instead, where the same call is safe and is the only
            // place image_format's value is ever actually used (ReflectionBinding.cpp's
            // to_rhi_storage_format()) -- see parse_binding_range's own comment for the full story.
            //
            // When the caller asked for specific entry points, the bare module layout cannot describe them
            // (entry points only exist in a composed program), so compose and link exactly as compile()
            // does and reflect that -- still with query_image_format=false, since this result is never
            // used to build a pipeline.
            slang::IComponentType *reflected_program = (*shader_state)->module.get();
            ::Slang::ComPtr<slang::IComponentType> linked_program;
            if (!options.entry_points.empty()) {
                auto entry_points = resolve_entry_points((*shader_state)->module.get(), options);
                if (!entry_points) {
                    return unexpected(entry_points.error());
                }
                vector<slang::IComponentType *> components;
                components.reserve(entry_points->size() + 1);
                components.push_back((*shader_state)->module.get());
                for (const ::Slang::ComPtr<slang::IEntryPoint> &entry_point : *entry_points) {
                    components.push_back(entry_point.get());
                }

                ::Slang::ComPtr<slang::IBlob> diagnostics;
                ::Slang::ComPtr<slang::IComponentType> composed_program;
                SlangResult result = (*shader_state)->session->createCompositeComponentType(
                    components.data(), static_cast<SlangInt>(components.size()), composed_program.writeRef(), diagnostics.writeRef());
                if (SLANG_FAILED(result) || !composed_program.get()) {
                    return shader_error(ShaderErrorCode::CompilationFailed, "Failed to compose Slang shader program.", blob_string(diagnostics));
                }
                diagnostics.setNull();
                result = composed_program->link(linked_program.writeRef(), diagnostics.writeRef());
                if (SLANG_FAILED(result) || !linked_program.get()) {
                    return shader_error(ShaderErrorCode::CompilationFailed, "Failed to link Slang shader program.", blob_string(diagnostics));
                }
                reflected_program = linked_program.get();
            }
            ShaderExpected<ShaderReflection> reflection = parse_reflection(reflected_program, 0, false);


            Foundation::log_debug("Slang: reflected '{}' in {}", source.module_name, stopwatch.elapsed_human());
            return reflection;
        } catch (const bad_alloc &) {
            return shader_error(ShaderErrorCode::OutOfMemory, "Out of memory while reflecting Slang shader.");
        } catch (const exception &exception) {
            return shader_error(ShaderErrorCode::OperationFailed, string{"Unexpected exception while reflecting Slang shader: "} + exception.what());
        } catch (...) {
            return shader_error(ShaderErrorCode::OperationFailed, "Unexpected exception while reflecting Slang shader.");
        }
    }

    /// Retrieves or produces the from cached bytecode selected by the supplied arguments.
    ///
    /// @param module_name Name used to identify or label the target.
    /// @param targets `targets` value used by the operation.
    /// @param reflection `reflection` value used by the operation.
    /// @param bytecode `bytecode` value used by the operation.
    ///
    /// @return Returns the newly constructed or converted value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    Shader ShaderCompiler::from_cached_bytecode(
        UString module_name,
        vector<ShaderTarget> targets,
        ShaderReflection reflection,
        vector<ShaderBytecode> bytecode) const {
        auto shader_state = make_shared<ShaderState>();
        shader_state->module_name = module_name.cpp_string();
        shader_state->targets = std::move(targets);
        shader_state->reflection = std::move(reflection);
        shader_state->baked_bytecode = std::move(bytecode);


        return Shader{std::move(shader_state)};
    }

    /// Compiles the supplied source or pipeline state.
    ///
    /// @param source Source value or resource.
    /// @param options Configuration values controlling the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `ShaderErrorCode::InitializationFailed`, `ShaderErrorCode::CompilationFailed`, `ShaderErrorCode::OutOfMemory`, `ShaderErrorCode::OperationFailed`.
    /// @note Allocation failure is converted to the implementation's out-of-memory error/status rather than escaping as `std::bad_alloc`.
    ShaderExpected<Shader> ShaderCompiler::compile(const ShaderSource &source, const ShaderCompileOptions &options) {
        SFT_TRACE_SCOPE("ShaderCompiler::compile");
        if (!state_) {
            return shader_error(ShaderErrorCode::InitializationFailed, "Slang shader compiler state is unavailable.");
        }

        const Foundation::Stopwatch stopwatch;
        try {
            auto global_session = state_->global_session.lock();

            if (auto created = ensure_global_session(*global_session); !created) {
                return unexpected(created.error());
            }

            auto loaded_state = load_shader_module(global_session->get(), source, options);
            if (!loaded_state) {
                return unexpected(loaded_state.error());
            }
            shared_ptr<ShaderState> shader_state = std::move(*loaded_state);

            ::Slang::ComPtr<slang::IBlob> diagnostics;
            SlangResult result = SLANG_OK;

            auto entry_points = resolve_entry_points(shader_state->module.get(), options);
            if (!entry_points) {
                return unexpected(entry_points.error());
            }

            vector<slang::IComponentType *> components;
            components.reserve(entry_points->size() + 1);
            components.push_back(shader_state->module.get());
            for (const ::Slang::ComPtr<slang::IEntryPoint> &entry_point : *entry_points) {
                components.push_back(entry_point.get());
            }

            ::Slang::ComPtr<slang::IComponentType> composed_program;
            diagnostics.setNull();
            result = shader_state->session->createCompositeComponentType(
                components.data(),
                static_cast<SlangInt>(components.size()),
                composed_program.writeRef(),
                diagnostics.writeRef());
            if (SLANG_FAILED(result) || !composed_program.get()) {
                return shader_error(ShaderErrorCode::CompilationFailed, "Failed to compose Slang shader program.", blob_string(diagnostics));
            }

            diagnostics.setNull();
            result = composed_program->link(shader_state->linked_program.writeRef(), diagnostics.writeRef());
            if (SLANG_FAILED(result) || !shader_state->linked_program.get()) {
                return shader_error(ShaderErrorCode::CompilationFailed, "Failed to link Slang shader program.", blob_string(diagnostics));
            }

            // image_format is only ever consumed for a WGSL target (ReflectionBinding.cpp's
            // to_rhi_storage_format(), the sole reader, only matters to the WebGPU backend -- SPIR-V/
            // DXIL storage images carry no format at all, so Vulkan/D3D12 never need it). Restricting
            // the getBindingRangeImageFormat() call to exactly that case also happens to route around
            // a real crash confirmed only on the SPIR-V-target reflection of a MutableTexture range
            // with a `[format(...)]` attribute attached (segfaults inside Slang's own C API
            // implementation on native Linux; the identical call against the same shader's WGSL-target
            // reflection does not) -- since SPIR-V never needed this value anyway, not calling it there
            // is the correct scope, not a narrow workaround for the crash alone.
            const bool compiling_for_wgsl = std::ranges::any_of(
                options.targets, [](const ShaderTarget &target) { return target.format == ShaderTargetFormat::Wgsl; });
            auto reflection = parse_reflection(shader_state->linked_program.get(), 0, compiling_for_wgsl);
            if (!reflection) {
                return unexpected(reflection.error());
            }
            reflection->metal_slots = !options.targets.empty() && options.targets.front().format == ShaderTargetFormat::Metal;


            const auto spirv_target = std::ranges::find_if(
                options.targets,
                [](const ShaderTarget &target) { return target.format == ShaderTargetFormat::Spirv; });
            const auto dxil_target = std::ranges::find_if(
                options.targets,
                [](const ShaderTarget &target) { return is_direct3d_bytecode(target.format); });
            if (spirv_target != options.targets.end() && dxil_target != options.targets.end()) {
                const usize dxil_index = static_cast<usize>(std::distance(options.targets.begin(), dxil_target));
                // DXIL never needs a declared storage-image format any more than SPIR-V does (and this
                // branch is mutually exclusive with WGSL -- see the "cannot compile WGSL alongside
                // another target" check in load_shader_module), so this reflection query_image_format
                // is always false, same reasoning as the primary reflection call above.
                auto dxil_reflection = parse_reflection(shader_state->linked_program.get(), dxil_index, false);
                if (!dxil_reflection) {
                    return unexpected(dxil_reflection.error());
                }
                for (const ShaderParameterReflection &parameter : reflection->global_parameters) {
                    if (parameter.category != ShaderParameterCategory::PushConstantBuffer) {
                        continue;
                    }
                    const auto existing = std::ranges::find(
                        dxil_reflection->global_parameters, parameter.name, &ShaderParameterReflection::name);
                    if (existing == dxil_reflection->global_parameters.end()) {
                        dxil_reflection->global_parameters.push_back(parameter);
                        continue;
                    }


                    const u32 dxil_binding = existing->binding;
                    const u32 dxil_space = existing->binding_space;
                    dxil_reflection->global_parameters.erase(existing);
                    for (ShaderDescriptorSetReflection &set : dxil_reflection->descriptor_sets) {
                        if (set.space != dxil_space) {
                            continue;
                        }
                        std::erase_if(set.ranges, [dxil_binding](const ShaderDescriptorRangeReflection &range) {
                            return range.binding == dxil_binding &&
                                   (range.type == ShaderBindingType::ConstantBuffer ||
                                    range.category == ShaderParameterCategory::ConstantBuffer);
                        });
                    }
                    // Re-tag as PushConstantBuffer using the SPIR-V-side parameter (so both targets
                    // agree it's a push constant), but keep DXIL's own binding/space: DXIL has no
                    // push-constant concept, so Slang lowers this to an ordinary cbuffer at whatever
                    // register its whole-program layout assigned, which is almost never the same
                    // register the Vulkan side reports (Vulkan push constants aren't descriptor-bound
                    // at all, so that value is meaningless here). Losing the real DXIL register left
                    // the D3D12 backend with nothing but a hardcoded guess, which broke the moment a
                    // shader had a constant buffer other than the push-constant one — the observed
                    // failure was "Shader CBV descriptor range b1 is not fully bound in root
                    // signature" for a shader whose push constants Slang had placed at b1, not b0.
                    ShaderParameterReflection dxil_parameter = parameter;
                    dxil_parameter.binding = dxil_binding;
                    dxil_parameter.binding_space = dxil_space;
                    dxil_reflection->global_parameters.push_back(dxil_parameter);
                }
                reflection = std::move(dxil_reflection);
            }
            shader_state->reflection = std::move(*reflection);

            Foundation::log_info("Slang: compiled '{}' ({} entry point(s)) in {}",
                                 source.module_name,
                                 entry_points->size(),
                                 stopwatch.elapsed_human());
            return Shader{std::move(shader_state)};
        } catch (const bad_alloc &) {
            return shader_error(ShaderErrorCode::OutOfMemory, "Out of memory while compiling Slang shader.");
        } catch (const exception &exception) {
            return shader_error(ShaderErrorCode::OperationFailed, string{"Unexpected exception while compiling Slang shader: "} + exception.what());
        } catch (...) {
            return shader_error(ShaderErrorCode::OperationFailed, "Unexpected exception while compiling Slang shader.");
        }
    }


    namespace {

        [[nodiscard]] DxilAvailability probe_dxil() {
            DxilAvailability result;
            const DxcStatus dxc = bundled_dxc_status();
            for (const std::string &detail : dxc.details) {
                result.details.emplace_back(detail);
            }

            // Everything the user needs to act on, in one sentence: the compiler's own words first, then what the DXC setup knows.
            const auto with_dxc = [&dxc](UString message) {
                if (dxc.health != DxcHealth::NotApplicable && !dxc.summary.empty()) {
                    message += UString{" DXC: "} + UString{dxc.summary} + ".";
                }
                return message;
            };

            ShaderCompiler compiler;
            ShaderCompileOptions options{};
            options.targets = {ShaderTarget{.format = ShaderTargetFormat::Dxil, .profile = "sm_6_6"}};
            auto shader = compiler.compile(
                ShaderSource::from_source(
                    "sturdy_dxil_probe",
                    "[shader(\"compute\")] [numthreads(1, 1, 1)] void sturdyDxilProbe(uint3 id : SV_DispatchThreadID) {}"),
                options);
            if (!shader) {
                result.issue = DxilIssue::ProbeCompileFailed;
                result.message = with_dxc("The DXIL probe shader did not compile, so Slang itself is not working: " + shader.error().message + ".");
                if (!shader.error().diagnostics.empty()) {
                    result.details.push_back("Slang said: " + shader.error().diagnostics);
                }
                Foundation::log_warn("DXIL probe: {}", result.message);
                return result;
            }
            auto code = shader->entry_point_code(0, 0);
            if (!code) {
#if defined(_WIN32)
                result.issue = DxilIssue::CodeGenerationFailed;
                result.message = with_dxc("Slang could not generate DXIL: " + code.error().message);
#else
                result.issue = DxilIssue::SlangWithoutDxil;
                result.message = "This build of Slang cannot generate DXIL (it is only built with DXIL support on Windows): " + code.error().message;
#endif
                if (!code.error().diagnostics.empty()) {
                    result.details.push_back("Slang said: " + code.error().diagnostics);
                }
                Foundation::log_warn("DXIL probe: {}", result.message);
                return result;
            }
            // DXC without dxil.dll still produces a container, but an unsigned one, which the D3D12 runtime refuses at pipeline creation. A probe
            // that only checked for output would offer D3D12 and then fail every shader.
            if (!dxil_container_is_signed(code->bytes)) {
                result.issue = DxilIssue::Unsigned;
                result.message = with_dxc("DXC produced unsigned DXIL, because dxil.dll is missing or could not be loaded, and D3D12 rejects unsigned shaders.");
                Foundation::log_warn("DXIL probe: {}", result.message);
                return result;
            }
            result.available = true;
            // 6.6 is known to work (the probe above just did it); see how much newer the DXC in use goes. A model it does not know fails to
            // compile, and a newer validator than the dxil.dll in use fails to sign, so both are checked rather than assumed.
            result.highest_shader_model = 0x66;
            for (const unsigned candidate : {0x6Au, 0x69u, 0x68u, 0x67u}) {
                const std::string profile = std::format("sm_6_{}", candidate & 0xFu);
                ShaderCompileOptions newer{};
                newer.targets = {ShaderTarget{.format = ShaderTargetFormat::Dxil, .profile = profile}};
                auto newer_shader = compiler.compile(
                    ShaderSource::from_source(
                        "sturdy_dxil_probe_" + profile,
                        "[shader(\"compute\")] [numthreads(1, 1, 1)] void sturdyDxilProbe(uint3 id : SV_DispatchThreadID) {}"),
                    newer);
                if (!newer_shader) {
                    continue;
                }
                auto newer_code = newer_shader->entry_point_code(0, 0);
                if (newer_code && dxil_container_is_signed(newer_code->bytes)) {
                    result.highest_shader_model = candidate;
                    break;
                }
            }
            Foundation::log_info("DXIL: the DXC in use compiles up to Shader Model 6.{}.", result.highest_shader_model & 0xFu);
            if (dxc.health == DxcHealth::Degraded) {
                // It works, but not the way it was meant to; say so where a caller will see it rather than only in the setup log.
                result.issue = DxilIssue::Degraded;
                result.message = "DXIL generation works, but degraded. DXC: " + dxc.summary + ".";
                Foundation::log_warn("DXIL probe: {}", result.message);
            }
            return result;
        }

    } // namespace

    const DxilAvailability &dxil_availability() {
        static const DxilAvailability availability = probe_dxil();
        return availability;
    }

    bool dxil_generation_available() { return dxil_availability().available; }

    unsigned highest_dxil_shader_model() {
        const DxilAvailability &availability = dxil_availability();
        return availability.available ? availability.highest_shader_model : 0u;
    }

} // namespace SFT::Core::Slang
