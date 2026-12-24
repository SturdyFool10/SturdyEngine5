#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <optional>
#include <span>
#include <string>
#include <vector>
#pragma endregion

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>

using std::optional;
using std::string;
using std::vector;

namespace SFT::Renderer {


    namespace slang = Core::Slang;


    /// Converts the backend-specific value to the corresponding RHI representation.
    ///
    /// @param stage `stage` value used by the operation.
    ///
    /// @return Returns the value converted to RHI shader stage representation.
    /// @note This function does not throw exceptions.
    [[nodiscard]] RHI::ShaderStage to_rhi_shader_stage(slang::ShaderStage stage) noexcept;


    /// Performs the reflected stage mask operation using the supplied arguments.
    ///
    /// @param reflection `reflection` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    [[nodiscard]] RHI::ShaderStage reflected_stage_mask(const slang::ShaderReflection &reflection) noexcept;


    /// Converts the backend-specific value to the corresponding RHI representation.
    ///
    /// @param type Type value to inspect, select, or convert.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    /// @note Normal inability to produce a value is represented by an empty optional.
    /// @note This function does not throw exceptions.
    [[nodiscard]] optional<RHI::BindingType> to_rhi_binding_type(slang::ShaderBindingType type) noexcept;


    struct GeneratedBindGroupLayout {
        u32 set = 0;
        vector<RHI::BindGroupLayoutEntry> entries;
    };


    /// Performs the generate bind group layouts operation using the supplied arguments.
    ///
    /// @param reflection `reflection` value used by the operation.
    /// @param visibility `visibility` value used by the operation.
    /// @param bindless_array_max_count Number of elements or operations to process.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] vector<GeneratedBindGroupLayout> generate_bind_group_layouts(
        const slang::ShaderReflection &reflection,
        RHI::ShaderStage visibility,
        u32 bindless_array_max_count = 4096);


    /// Descriptor set reserved engine-wide for a push-constant block that a target cannot express
    /// natively.
    ///
    /// WebGPU has no push constants, so every shader here that declares one also declares, behind
    /// `SFT_EMULATE_PUSH_CONSTANTS`, the same block as an ordinary uniform buffer at
    /// `[[vk::binding(0, 3)]]`. That set is reserved for exactly this: no shader binds anything else
    /// there on any target, which is what lets `generate_bind_group_layouts` leave it out of the
    /// layouts it reports and `generate_push_constant_ranges` read a range back out of it.
    ///
    /// Three is not arbitrary -- WebGPU only guarantees four bind groups, so it is the last index
    /// available, and therefore the one least likely to collide with a real binding.
    inline constexpr u32 emulated_push_constant_set = 3;

    /// Whether a push-constant payload of `payload` bytes fits the range a shader reflected as `reflected` bytes.
    ///
    /// Equal sizes fit. So does a payload that is shorter by only the alignment padding at the end of the block: where push constants are emulated by a uniform buffer
    /// (WGSL), the block is laid out std140, which rounds a struct's size up to a multiple of 16, so a struct of 24 bytes is reflected as 32. The tail is zero.
    ///
    /// @param payload Size of the bytes the effect supplies.
    /// @param reflected Size of the range the shader reflected.
    ///
    /// @return Returns `true` when the payload can be sent for the range.
    [[nodiscard]] constexpr bool push_constant_payload_fits(usize payload, u32 reflected) noexcept {
        return payload == reflected || (payload < reflected && (payload + 15) / 16 * 16 == reflected);
    }

    /// Performs the generate push constant ranges operation using the supplied arguments.
    ///
    /// @param reflection `reflection` value used by the operation.
    /// @param stages `stages` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] vector<RHI::PushConstantRange> generate_push_constant_ranges(const slang::ShaderReflection &reflection,
                                                                                RHI::ShaderStage stages);


    struct ReflectedUniform {
        string name;
        u64 offset = 0;
        u64 size = 0;
        slang::ShaderScalarType scalar = slang::ShaderScalarType::None;
        u32 rows = 0;
        u32 columns = 0;
    };

    namespace detail {

        /// Reports whether numeric leaf holds.
        ///
        /// @param type Type value to inspect, select, or convert.
        ///
        /// @return Returns `true` when the stated condition holds; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool is_numeric_leaf(const slang::ShaderTypeReflection &type) noexcept;


        /// Collects uniform leaves using the supplied arguments and current state.
        ///
        /// @param type Type value to inspect, select, or convert.
        /// @param name Name used to identify or label the target.
        /// @param base_offset Offset from the beginning of the relevant range or buffer.
        /// @param out `out` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void collect_uniform_leaves(const slang::ShaderTypeReflection &type,
                                           const string &name,
                                           u64 base_offset,
                                           vector<ReflectedUniform> &out);

    } // namespace detail


    /// Collects uniform fields using the supplied arguments and current state.
    ///
    /// @param reflection `reflection` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] vector<ReflectedUniform> collect_uniform_fields(const slang::ShaderReflection &reflection);


    struct ReflectedResource {
        string name;
        u32 set = 0;
        u32 binding = 0;
        RHI::BindingType type = RHI::BindingType::SampledTexture;
    };


    /// Collects resource bindings using the supplied arguments and current state.
    ///
    /// @param reflection `reflection` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] vector<ReflectedResource> collect_resource_bindings(const slang::ShaderReflection &reflection);

    /// Finds the position of `set` within `sets` (the per-layout set numbers `generate_bind_group_layouts` produced).
    ///
    /// @return The index of `set`, or `sets.size()` when it is absent.
    [[nodiscard]] inline usize bind_group_layout_index_for_set(std::span<const u32> sets, u32 set) noexcept {
        for (usize i = 0; i < sets.size(); ++i) {
            if (sets[i] == set) {
                return i;
            }
        }
        return sets.size();
    }

    /// Whether two rects cover the same pixels.
    [[nodiscard]] inline bool same_rect(const RHI::Rect2D &lhs, const RHI::Rect2D &rhs) noexcept {
        return lhs.x == rhs.x && lhs.y == rhs.y && lhs.width == rhs.width && lhs.height == rhs.height;
    }

} // namespace SFT::Renderer
