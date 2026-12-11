#pragma once

#include <Foundation/Foundation.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <Core/Core.hpp>

#include <Renderer/RenderGraph.hpp>

namespace SFT::Renderer {


    class RenderGraphBlackboard {
      public:
        /// Constructs a `RenderGraphBlackboard` in its default state.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        RenderGraphBlackboard();

        /// Resets the object to its baseline state.
        ///
        /// @note This function does not throw exceptions.
        void reset() noexcept;

        /// Performs the publish texture operation for `RenderGraphBlackboard` using the supplied arguments.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        template <typename Semantic>
        void publish_texture(RenderGraphTextureHandle texture) {
            publish_texture_entry(semantic_key<Semantic>(), texture);
        }

        /// What a stretch of code touched on the blackboard: the semantic names it read and published. Attach one with `set_trace` to learn a
        /// frame feature's contract (which semantics it consumes and produces) without reading its source.
        struct Trace {
            std::vector<std::string> texture_reads, texture_writes, buffer_reads, buffer_writes;
        };
        void set_trace(Trace *trace) noexcept { trace_ = trace; }

        /// Every semantic currently published, for tools that map a graph handle back to its name.
        template <class Fn>
        void for_each_texture(Fn &&fn) const {
            for (const TextureEntry &entry : texture_entries_) fn(entry.key, entry.texture);
        }
        template <class Fn>
        void for_each_buffer(Fn &&fn) const {
            for (const BufferEntry &entry : buffer_entries_) fn(entry.key, entry.buffer);
        }

        /// The same operations by a name known only at run time (a graph node bridging its pins to semantics). The name is copied and kept for the
        /// life of the process, so any string is fine.
        void publish_texture_by_key(std::string_view key, RenderGraphTextureHandle texture) { publish_texture_entry(intern_key(key), texture); }
        [[nodiscard]] RenderGraphTextureHandle texture_by_key(std::string_view key) const noexcept { return texture_entry(key); }
        void publish_buffer_by_key(std::string_view key, RenderGraphBufferHandle buffer) { publish_buffer_entry(intern_key(key), buffer); }
        [[nodiscard]] RenderGraphBufferHandle buffer_by_key(std::string_view key) const noexcept { return buffer_entry(key); }
        /// A stable copy of `key` (blackboard entries refer to their names by view).
        [[nodiscard]] static std::string_view intern_key(std::string_view key);

        /// Returns the current or globally available texture value.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        template <typename Semantic>
        [[nodiscard]] RenderGraphTextureHandle texture() const noexcept {
            return texture_entry(semantic_key<Semantic>());
        }

        /// Buffers travel the same way: a feature publishes one under a semantic and its consumers look it up.
        template <typename Semantic>
        void publish_buffer(RenderGraphBufferHandle buffer) {
            publish_buffer_entry(semantic_key<Semantic>(), buffer);
        }

        template <typename Semantic>
        [[nodiscard]] RenderGraphBufferHandle buffer() const noexcept {
            return buffer_entry(semantic_key<Semantic>());
        }

        /// Reports whether texture holds for this `RenderGraphBlackboard`.
        ///
        /// @return Returns `true` when the stated condition holds; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        template <typename Semantic>
        [[nodiscard]] bool contains_texture() const noexcept {
            return static_cast<bool>(texture<Semantic>());
        }

        /// Returns the texture count for this `RenderGraphBlackboard`.
        ///
        /// @return Returns the current texture count value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] usize texture_count() const noexcept;

      private:
        void publish_texture_entry(std::string_view key, RenderGraphTextureHandle texture) {
            if (trace_ != nullptr) trace_->texture_writes.emplace_back(key);
            for (TextureEntry &entry : texture_entries_) {
                if (entry.key == key) {
                    entry.texture = texture;
                    return;
                }
            }
            texture_entries_.push_back(TextureEntry{.key = key, .texture = texture});
        }
        [[nodiscard]] RenderGraphTextureHandle texture_entry(std::string_view key) const noexcept {
            if (trace_ != nullptr) trace_->texture_reads.emplace_back(key);
            for (const TextureEntry &entry : texture_entries_) {
                if (entry.key == key) return entry.texture;
            }
            return {};
        }
        void publish_buffer_entry(std::string_view key, RenderGraphBufferHandle buffer) {
            if (trace_ != nullptr) trace_->buffer_writes.emplace_back(key);
            for (BufferEntry &entry : buffer_entries_) {
                if (entry.key == key) {
                    entry.buffer = buffer;
                    return;
                }
            }
            buffer_entries_.push_back(BufferEntry{.key = key, .buffer = buffer});
        }
        [[nodiscard]] RenderGraphBufferHandle buffer_entry(std::string_view key) const noexcept {
            if (trace_ != nullptr) trace_->buffer_reads.emplace_back(key);
            for (const BufferEntry &entry : buffer_entries_) {
                if (entry.key == key) return entry.buffer;
            }
            return {};
        }

        Trace *trace_ = nullptr;

        struct TextureEntry {
            std::string_view key;
            RenderGraphTextureHandle texture{};
        };

        /// Returns the current or globally available semantic key value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        template <typename Semantic>
        [[nodiscard]] static constexpr std::string_view semantic_key() noexcept {
            return std::string_view{Semantic::name};
        }

        struct BufferEntry {
            std::string_view key;
            RenderGraphBufferHandle buffer{};
        };
        std::vector<TextureEntry> texture_entries_;
        std::vector<BufferEntry> buffer_entries_;
    };

    namespace RenderGraphSemantics {


        struct SceneHdrColor {
            static constexpr std::string_view name = "sturdy.render.scene-hdr-color";
        };


        struct ResolvedSceneDepth {
            static constexpr std::string_view name = "sturdy.render.resolved-scene-depth";
        };


        struct RasterVisibilityDepth {
            static constexpr std::string_view name = "sturdy.render.raster-visibility-depth";
        };


        struct PresentationTarget {
            static constexpr std::string_view name = "sturdy.render.presentation-target";
        };


        struct ReusableSceneHdrScratch {
            static constexpr std::string_view name = "sturdy.render.reusable-scene-hdr-scratch";
        };


        /// Deferred base color (written by the `gbuffer` feature, read by lighting and the spectral paths).
        struct GBufferAlbedo {
            static constexpr std::string_view name = "sturdy.render.gbuffer-albedo";
        };

        /// Deferred encoded normals.
        struct GBufferNormal {
            static constexpr std::string_view name = "sturdy.render.gbuffer-normal";
        };

        /// Deferred material parameters (roughness/metallic/AO... per the material shaders).
        struct GBufferMaterial {
            static constexpr std::string_view name = "sturdy.render.gbuffer-material";
        };

        /// Deferred emissive radiance.
        struct GBufferEmissive {
            static constexpr std::string_view name = "sturdy.render.gbuffer-emissive";
        };

        /// Deferred per-pixel motion vectors.
        struct GBufferMotion {
            static constexpr std::string_view name = "sturdy.render.gbuffer-motion";
        };

        /// Cascaded directional shadow atlas (written by `shadow_maps`).
        struct DirectionalShadowAtlas {
            static constexpr std::string_view name = "sturdy.render.directional-shadow-atlas";
        };

        /// Spot-light shadow atlas (written by `shadow_maps`).
        struct PunctualShadowAtlas {
            static constexpr std::string_view name = "sturdy.render.punctual-shadow-atlas";
        };

        /// Hierarchical depth pyramid (written by `hiz_build`, read by instance culling next frame).
        struct HiZPyramid {
            static constexpr std::string_view name = "sturdy.render.hiz-pyramid";
        };

        /// Atmosphere transmittance LUT.
        struct TransmittanceLut {
            static constexpr std::string_view name = "sturdy.render.atmosphere-transmittance-lut";
        };

        /// Atmosphere multiple-scattering LUT.
        struct MultiScatteringLut {
            static constexpr std::string_view name = "sturdy.render.atmosphere-multi-scattering-lut";
        };

        /// Atmosphere sky-view LUT.
        struct SkyViewLut {
            static constexpr std::string_view name = "sturdy.render.atmosphere-sky-view-lut";
        };

        /// GPU-culled indirect draw commands (buffer; `instance_culling` -> `gbuffer`).
        struct InstanceIndirectCommands {
            static constexpr std::string_view name = "sturdy.render.instance-indirect-commands";
        };

        /// GPU-culled instance index list (buffer; `instance_culling` -> `gbuffer`).
        struct CompactedInstanceIndices {
            static constexpr std::string_view name = "sturdy.render.compacted-instance-indices";
        };


        /// Screen-space ambient occlusion (written by `ambient_occlusion`, read by `lighting`).
        struct AmbientOcclusion {
            static constexpr std::string_view name = "sturdy.render.ambient-occlusion";
        };

        /// ReSTIR GI surfel irradiance (written by `global_illumination`, read by `lighting`).
        struct SurfelIrradiance {
            static constexpr std::string_view name = "sturdy.render.surfel-irradiance";
        };

        /// Half-resolution, exposure-free copy of last frame's lit scene color the screen-space GI reads radiance
        /// from (published by `screen_space_gi`, rewritten by `screen_space_gi_history`).
        struct ScreenSpaceGiRadianceHistory {
            static constexpr std::string_view name = "sturdy.render.ssgi-radiance-history";
        };

        /// The deferred lighting constants, `ShadowLightingGpuData` (buffer; uploaded by `lighting`, read by anything that
        /// lights: `volumetric_fog`). Shader side: `sturdy_lighting_data.slang`.
        struct LightingConstants {
            static constexpr std::string_view name = "sturdy.render.lighting-constants";
        };

        /// Every local light this frame as `LocalLightGpuData` (buffer; published by `lighting`).
        struct LocalLights {
            static constexpr std::string_view name = "sturdy.render.local-lights";
        };

        /// Per-cluster (first, count) ranges into `LightClusterIndices` (buffer; published by `lighting`).
        struct LightClusterRanges {
            static constexpr std::string_view name = "sturdy.render.light-cluster-ranges";
        };

        /// Flat light-index list the cluster ranges point into (buffer; published by `lighting`).
        struct LightClusterIndices {
            static constexpr std::string_view name = "sturdy.render.light-cluster-indices";
        };

        /// Sky prefiltered per roughness level, an octahedral atlas (sturdy_specular.slang; written by `reflections`, read by lighting).
        struct ReflectionEnvironment {
            static constexpr std::string_view name = "sturdy.render.reflection-environment";
        };

        /// Accumulated screen-space reflections: rgb radiance before exposure, a confidence (written by `reflections`).
        struct ScreenSpaceReflections {
            static constexpr std::string_view name = "sturdy.render.screen-space-reflections";
        };

        /// Last frame's lit color, exposure-free, as a chain of five progressively blurred half-resolution levels the reflection
        /// trace reads its glossiness from (published by `reflections`, rewritten by `reflections_history`). Level 0 is the
        /// sharpest.
        struct ReflectionColorLevel0 {
            static constexpr std::string_view name = "sturdy.render.reflection-color-level-0";
        };
        struct ReflectionColorLevel1 {
            static constexpr std::string_view name = "sturdy.render.reflection-color-level-1";
        };
        struct ReflectionColorLevel2 {
            static constexpr std::string_view name = "sturdy.render.reflection-color-level-2";
        };
        struct ReflectionColorLevel3 {
            static constexpr std::string_view name = "sturdy.render.reflection-color-level-3";
        };
        struct ReflectionColorLevel4 {
            static constexpr std::string_view name = "sturdy.render.reflection-color-level-4";
        };

        /// The atmosphere constants, `AtmosphereGpuData` (buffer; published by `atmosphere_luts`).
        struct AtmosphereConstants {
            static constexpr std::string_view name = "sturdy.render.atmosphere-constants";
        };

    } // namespace RenderGraphSemantics

    struct RenderGraphModuleBuildContext {
        RenderGraph &graph;
        RenderGraphBlackboard &resources;
        Core::Extent2D render_extent{};
        Core::Extent2D presentation_extent{};

        /// Renders texture extent using the current rendering state.
        ///
        /// @return Returns the current render texture extent value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RHI::Extent3D render_texture_extent() const noexcept;
    };

} // namespace SFT::Renderer
