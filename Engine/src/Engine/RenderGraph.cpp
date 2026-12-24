#include <Engine/RenderGraph.hpp>

#include <glm/gtc/type_ptr.hpp>
#include <glm/vector_relational.hpp>
#include <Foundation/Iter.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>

namespace SFT::Engine {

    namespace {
        /// Performs the finite operation for `Engine` using the supplied arguments.
        ///
        /// @param value Value consumed by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool finite(glm::vec4 value) noexcept {
            return std::isfinite(value.x) && std::isfinite(value.y) &&
                   std::isfinite(value.z) && std::isfinite(value.w);
        }

        /// Returns the current or globally available next graph generation value.
        ///
        /// @return Returns the current next graph generation value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u32 next_graph_generation() noexcept {
            static std::atomic<u32> next{1};
            u32 generation = next.fetch_add(1, std::memory_order_relaxed);
            if (generation == 0) {
                generation = next.fetch_add(1, std::memory_order_relaxed);
            }
            return generation;
        }
    } // namespace

    /// Renders the requested content using the current rendering state.
    ///
    /// @param description Description of the resource or operation to perform.
    ///
    /// @note This function does not throw exceptions.
    RenderGraph::RenderGraph(EmptyTag, RenderGraphDescription description) noexcept
        : description_(std::move(description)), generation_(next_graph_generation()) {}

    /// Renders the requested content using the current rendering state.
    ///
    /// @note This function does not throw exceptions.
    RenderGraph::RenderGraph() noexcept
        : RenderGraph(EmptyTag{}, RenderGraphDescription{}) {
        build_standard_topology();
    }

    /// Renders the requested content using the current rendering state.
    ///
    /// @param description Description of the resource or operation to perform.
    ///
    /// @note This function does not throw exceptions.
    RenderGraph::RenderGraph(RenderGraphDescription description) noexcept
        : RenderGraph(EmptyTag{}, std::move(description)) {
        build_standard_topology();
    }

    /// Renders the requested content using the current rendering state.
    ///
    /// @param other Other object used by the operation.
    ///
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    RenderGraph::RenderGraph(const RenderGraph &other)
        : description_(other.description_),
          generation_(other.generation_),
          textures_(other.textures_),
          passes_(other.passes_),
          outputs_(other.outputs_),
          presented_texture_(other.presented_texture_) {
        rebase_handles();
    }

    /// Assigns a new value to this `Engine`.
    ///
    /// @param other Other object used by the operation.
    ///
    /// @return Returns `*this` so the operation can be chained.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    RenderGraph &RenderGraph::operator=(const RenderGraph &other) {
        if (this == &other) {
            return *this;
        }
        description_ = other.description_;
        generation_ = other.generation_;
        textures_ = other.textures_;
        passes_ = other.passes_;
        outputs_ = other.outputs_;
        presented_texture_ = other.presented_texture_;
        rebase_handles();
        return *this;
    }

    /// Returns the current or globally available rebase handles value.
    ///
    /// @return Returns the current rebase handles value.
    /// @note This function does not throw exceptions.
    void RenderGraph::rebase_handles() noexcept {
        generation_ = next_graph_generation();
        for (RenderGraphTextureDescription &texture : textures_) {
            if (texture.extent.input) {
                texture.extent.input.generation = generation_;
            }
        }
        for (usize index = 0; index < passes_.size(); ++index) {
            RenderGraphPassDescription &pass = passes_[index];

            pass.handle = RenderGraphPassHandle{
                .index = static_cast<u32>(index),
                .generation = generation_,
            };
            if (pass.input) {
                pass.input.generation = generation_;
            }
            if (pass.output) {
                pass.output.generation = generation_;
            }
            for (RenderGraphTextureHandle &extra : pass.fullscreen_effect.extra_inputs) {
                if (extra) {
                    extra.generation = generation_;
                }
            }
        }
        for (RenderGraphTextureHandle &output : outputs_) {
            if (output) {
                output.generation = generation_;
            }
        }
        if (presented_texture_) {
            presented_texture_.generation = generation_;
        }
    }

    /// Returns the current or globally available standard value.
    ///
    /// @return Returns the current standard value.
    /// @note This function does not throw exceptions.
    RenderGraph RenderGraph::standard() noexcept { return {}; }

    /// Reports whether this `Engine` contains no elements or payload.
    ///
    /// @param description Description of the resource or operation to perform.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    RenderGraph RenderGraph::empty(RenderGraphDescription description) noexcept {
        return RenderGraph{EmptyTag{}, std::move(description)};
    }

    /// Returns the current or globally available overlay only value.
    ///
    /// @return Returns the current overlay only value.
    /// @note This function does not throw exceptions.
    RenderGraph RenderGraph::overlay_only() noexcept {
        RenderGraph graph;
        graph.description_.scene.enabled = false;
        graph.description_.shadows.enabled = false;
        graph.description_.ambient_occlusion.enabled = false;
        graph.description_.anti_aliasing.post_process = PostProcessAntiAliasing::None;
        graph.description_.bloom.enabled = false;
        graph.description_.tone_mapping.enabled = false;
        // An overlay-only window still has the application's own diagnostics to feed.
        graph.description_.frame_timings = true;
        graph.description_.restir_gi.enabled = false;
        graph.description_.motion_blur.enabled = false;
        return graph;
    }

    /// Returns the current or globally available description value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const RenderGraphDescription &RenderGraph::description() const noexcept { return description_; }
    /// Returns the current or globally available description value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    RenderGraphDescription &RenderGraph::description() noexcept { return description_; }
    /// Returns the current or globally available scene value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const SceneRenderSettings &RenderGraph::scene() const noexcept { return description_.scene; }
    /// Returns the current or globally available scene value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    SceneRenderSettings &RenderGraph::scene() noexcept { return description_.scene; }
    /// Returns the current or globally available shadows value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const ShadowSettings &RenderGraph::shadows() const noexcept { return description_.shadows; }
    /// Returns the current or globally available shadows value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    ShadowSettings &RenderGraph::shadows() noexcept { return description_.shadows; }
    /// Returns the current or globally available ambient occlusion value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const AmbientOcclusionSettings &RenderGraph::ambient_occlusion() const noexcept { return description_.ambient_occlusion; }
    /// Returns the current or globally available ambient occlusion value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    AmbientOcclusionSettings &RenderGraph::ambient_occlusion() noexcept { return description_.ambient_occlusion; }
    /// Returns the current or globally available anti aliasing value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const AntiAliasingSettings &RenderGraph::anti_aliasing() const noexcept { return description_.anti_aliasing; }
    /// Returns the current or globally available anti aliasing value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    AntiAliasingSettings &RenderGraph::anti_aliasing() noexcept { return description_.anti_aliasing; }
    /// Returns the current or globally available bloom value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const BloomSettings &RenderGraph::bloom() const noexcept { return description_.bloom; }
    /// Returns the current or globally available bloom value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    BloomSettings &RenderGraph::bloom() noexcept { return description_.bloom; }
    /// Returns the current or globally available tone mapping value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const ToneMappingSettings &RenderGraph::tone_mapping() const noexcept { return description_.tone_mapping; }
    /// Returns the current or globally available tone mapping value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    ToneMappingSettings &RenderGraph::tone_mapping() noexcept { return description_.tone_mapping; }
    const LightingSettings &RenderGraph::lighting() const noexcept { return description_.lighting; }
    LightingSettings &RenderGraph::lighting() noexcept { return description_.lighting; }
    const VolumetricFogSettings &RenderGraph::volumetric_fog() const noexcept { return description_.volumetric_fog; }
    VolumetricFogSettings &RenderGraph::volumetric_fog() noexcept { return description_.volumetric_fog; }
    const ReflectionSettings &RenderGraph::reflections() const noexcept { return description_.reflections; }
    ReflectionSettings &RenderGraph::reflections() noexcept { return description_.reflections; }
    const DepthOfFieldSettings &RenderGraph::depth_of_field() const noexcept { return description_.depth_of_field; }
    DepthOfFieldSettings &RenderGraph::depth_of_field() noexcept { return description_.depth_of_field; }
    const ColorGradeSettings &RenderGraph::color_grade() const noexcept { return description_.color_grade; }
    ColorGradeSettings &RenderGraph::color_grade() noexcept { return description_.color_grade; }
    /// Returns the current or globally available ReSTIR GI value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const RestirGiSettings &RenderGraph::restir_gi() const noexcept { return description_.restir_gi; }
    /// Returns the current or globally available ReSTIR GI value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    RestirGiSettings &RenderGraph::restir_gi() noexcept { return description_.restir_gi; }
    /// Returns the current or globally available motion blur value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const MotionBlurSettings &RenderGraph::motion_blur() const noexcept { return description_.motion_blur; }
    /// Returns the current or globally available motion blur value.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    MotionBlurSettings &RenderGraph::motion_blur() noexcept { return description_.motion_blur; }
    const CameraEmulationSettings &RenderGraph::camera_emulation() const noexcept { return description_.camera_emulation; }
    CameraEmulationSettings &RenderGraph::camera_emulation() noexcept { return description_.camera_emulation; }
    const AutoExposureSettings &RenderGraph::auto_exposure() const noexcept { return description_.auto_exposure; }
    AutoExposureSettings &RenderGraph::auto_exposure() noexcept { return description_.auto_exposure; }
    const ScreenSpaceGiSettings &RenderGraph::screen_space_gi() const noexcept { return description_.screen_space_gi; }
    ScreenSpaceGiSettings &RenderGraph::screen_space_gi() noexcept { return description_.screen_space_gi; }
    const TemporalUpscalerSettings &RenderGraph::temporal_upscaler() const noexcept { return description_.temporal_upscaler; }
    TemporalUpscalerSettings &RenderGraph::temporal_upscaler() noexcept { return description_.temporal_upscaler; }
    /// Returns the current or globally available execution mode value.
    ///
    /// @return Returns the current execution mode value.
    /// @note This function does not throw exceptions.
    RenderGraphExecutionMode RenderGraph::execution_mode() const noexcept { return description_.execution_mode; }

    /// Returns the current or globally available textures value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const std::vector<RenderGraphTextureDescription> &RenderGraph::textures() const noexcept { return textures_; }
    /// Returns the current or globally available passes value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const std::vector<RenderGraphPassDescription> &RenderGraph::passes() const noexcept { return passes_; }
    /// Presents the completed frame to the target surface or swapchain.
    ///
    /// @return Returns the current presented texture value.
    /// @note This function does not throw exceptions.
    RenderGraphTextureHandle RenderGraph::presented_texture() const noexcept { return presented_texture_; }

    /// Returns the current or globally available selected render target value.
    ///
    /// @return Returns the current selected render target value.
    /// @note This function does not throw exceptions.
    RenderTargetHandle RenderGraph::selected_render_target() const noexcept {
        const auto present = std::ranges::find_if(passes_, [](const RenderGraphPassDescription &pass) {
            return pass.kind == RenderGraphPassKind::Present;
        });
        return present != passes_.end() ? present->target : RenderTargetHandle{};
    }

    bool RenderGraph::set_present_target(RenderTargetHandle target) noexcept {
        RenderGraphPassDescription *present = nullptr;
        for (RenderGraphPassDescription &pass : passes_) {
            if (pass.kind == RenderGraphPassKind::Present) {
                if (present != nullptr) {
                    return false;
                }
                present = &pass;
            }
        }
        if (present == nullptr) {
            return false;
        }
        present->target = target;
        return true;
    }

    /// Reports whether pass holds for this `Engine`.
    ///
    /// @param kind `kind` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    bool RenderGraph::contains_pass(RenderGraphPassKind kind) const noexcept {
        return std::ranges::any_of(passes_, [kind](const RenderGraphPassDescription &pass) {
            return pass.kind == kind;
        });
    }

    /// Presents the completed frame to the target surface or swapchain.
    ///
    /// @return Returns the current presentation path value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    std::vector<RenderGraphPassHandle> RenderGraph::presentation_path() const {
        const auto valid_texture = [this](RenderGraphTextureHandle handle) noexcept {
            return handle && handle.generation == generation_ && handle.index < textures_.size();
        };

        std::vector<i32> producer(textures_.size(), -1);
        usize present_index = passes_.size();
        for (usize index = 0; index < passes_.size(); ++index) {
            const RenderGraphPassDescription &pass = passes_[index];
            if (valid_texture(pass.output)) {
                producer[pass.output.index] = static_cast<i32>(index);
            }
            if (pass.kind == RenderGraphPassKind::Present) {
                present_index = index;
            }
        }
        if (present_index == passes_.size() || !valid_texture(passes_[present_index].input)) {
            return {};
        }

        std::vector<RenderGraphPassHandle> reverse_path;
        reverse_path.reserve(passes_.size());
        reverse_path.push_back(passes_[present_index].handle);
        RenderGraphTextureHandle cursor = passes_[present_index].input;
        while (valid_texture(cursor) && reverse_path.size() <= passes_.size()) {
            const i32 producer_index = producer[cursor.index];
            if (producer_index < 0 || static_cast<usize>(producer_index) >= passes_.size()) {
                return {};
            }
            const RenderGraphPassDescription &pass = passes_[static_cast<usize>(producer_index)];
            reverse_path.push_back(pass.handle);
            if (!pass.input) {
                std::ranges::reverse(reverse_path);
                return reverse_path;
            }
            cursor = pass.input;
        }
        return {};
    }

    /// Presents the completed frame to the target surface or swapchain.
    ///
    /// @param kind `kind` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    bool RenderGraph::presentation_contains_pass(RenderGraphPassKind kind) const {
        const std::vector<RenderGraphPassHandle> path = presentation_path();
        return std::ranges::any_of(path, [this, kind](RenderGraphPassHandle handle) {
            return handle.generation == generation_ && handle.index < passes_.size() &&
                   passes_[handle.index].kind == kind;
        });
    }

    /// Marks output using the supplied arguments and current state.
    ///
    /// @param texture Texture used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    void RenderGraph::mark_output(RenderGraphTextureHandle texture) {
        if (!Foundation::iter(outputs_).any([texture](RenderGraphTextureHandle output) { return output == texture; })) {
            outputs_.push_back(texture);
        }
    }

    /// Returns the current or globally available outputs value.
    ///
    /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    const std::vector<RenderGraphTextureHandle> &RenderGraph::outputs() const noexcept { return outputs_; }

    /// Returns the current or globally available execution passes value.
    ///
    /// @return Returns the current execution passes value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    std::vector<RenderGraphPassHandle> RenderGraph::execution_passes() const {
        const auto valid_texture = [this](RenderGraphTextureHandle handle) noexcept {
            return handle && handle.generation == generation_ && handle.index < textures_.size();
        };
        std::vector<i32> producer(textures_.size(), -1);
        usize present_index = passes_.size();
        for (usize index = 0; index < passes_.size(); ++index) {
            if (valid_texture(passes_[index].output)) {
                producer[passes_[index].output.index] = static_cast<i32>(index);
            }
            if (passes_[index].kind == RenderGraphPassKind::Present) {
                present_index = index;
            }
        }

        std::vector<bool> live(passes_.size(), false);
        std::vector<RenderGraphTextureHandle> pending = outputs_;
        if (valid_texture(presented_texture_)) {
            pending.push_back(presented_texture_);
        }
        while (!pending.empty()) {
            const RenderGraphTextureHandle texture = pending.back();
            pending.pop_back();
            if (!valid_texture(texture) || producer[texture.index] < 0) {
                continue;
            }
            const usize pass_index = static_cast<usize>(producer[texture.index]);
            if (live[pass_index]) {
                continue;
            }
            live[pass_index] = true;
            if (passes_[pass_index].input) {
                pending.push_back(passes_[pass_index].input);
            }
        }
        if (present_index < passes_.size()) {
            live[present_index] = true;
        }

        std::vector<RenderGraphPassHandle> result;
        result.reserve(passes_.size());
        for (usize index = 0; index < passes_.size(); ++index) {
            if (live[index]) {
                result.push_back(passes_[index].handle);
            }
        }
        return result;
    }

    /// Creates a texture from the supplied parameters.
    ///
    /// @param description Description of the resource or operation to perform.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    RenderGraphTextureHandle RenderGraph::create_texture(RenderGraphTextureDescription description) {
        const RenderGraphTextureHandle handle{
            .index = static_cast<u32>(textures_.size()),
            .generation = generation_,
        };
        textures_.push_back(std::move(description));
        return handle;
    }

    /// Adds builtin pass using the supplied arguments and current state.
    ///
    /// @param kind `kind` value used by the operation.
    /// @param input `input` value used by the operation.
    /// @param output `output` value used by the operation.
    /// @param label `label` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    RenderGraphTextureHandle RenderGraph::add_builtin_pass(
        RenderGraphPassKind kind,
        RenderGraphTextureHandle input,
        RenderGraphTextureDescription output,
        UString label) {
        const RenderGraphTextureHandle output_handle = create_texture(std::move(output));
        const RenderGraphPassHandle pass_handle{
            .index = static_cast<u32>(passes_.size()),
            .generation = generation_,
        };
        passes_.push_back(RenderGraphPassDescription{
            .handle = pass_handle,
            .kind = kind,
            .input = input,
            .output = output_handle,
            .label = std::move(label),
        });
        return output_handle;
    }

    /// Adds fullscreen effect using the supplied arguments and current state.
    ///
    /// @param input `input` value used by the operation.
    /// @param effect `effect` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    RenderGraphTextureHandle RenderGraph::add_fullscreen_effect(
        RenderGraphTextureHandle input,
        const FullscreenEffectDescription &effect) {
        const RenderGraphTextureHandle output = create_texture(RenderGraphTextureDescription{
            .format = RenderGraphTextureFormat::Inherit,
            .extent = RenderGraphExtent::relative_to(input),
            .label = effect.label,
        });
        const RenderGraphPassHandle pass_handle{
            .index = static_cast<u32>(passes_.size()),
            .generation = generation_,
        };
        passes_.push_back(RenderGraphPassDescription{
            .handle = pass_handle,
            .kind = RenderGraphPassKind::FullscreenEffect,
            .input = input,
            .output = output,
            .fullscreen_effect = effect,
            .label = effect.label,
        });
        return output;
    }

    /// Adds compute effect using the supplied arguments and current state.
    ///
    /// @param input `input` value used by the operation.
    /// @param effect `effect` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    RenderGraphTextureHandle RenderGraph::add_compute_effect(
        RenderGraphTextureHandle input,
        const ComputeEffectDescription &effect) {
        const RenderGraphTextureHandle output = create_texture(RenderGraphTextureDescription{
            .format = RenderGraphTextureFormat::Inherit,
            .extent = RenderGraphExtent::relative_to(input),
            .label = effect.label,
        });
        const RenderGraphPassHandle pass_handle{
            .index = static_cast<u32>(passes_.size()),
            .generation = generation_,
        };
        passes_.push_back(RenderGraphPassDescription{
            .handle = pass_handle,
            .kind = RenderGraphPassKind::ComputeEffect,
            .input = input,
            .output = output,
            .compute_effect = effect,
            .label = effect.label,
        });
        return output;
    }

    /// Adds copy using the supplied arguments and current state.
    ///
    /// @param input `input` value used by the operation.
    /// @param copy `copy` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    RenderGraphTextureHandle RenderGraph::add_copy(
        RenderGraphTextureHandle input,
        const CopyDescription &copy) {
        const RenderGraphTextureHandle output = create_texture(RenderGraphTextureDescription{
            .format = RenderGraphTextureFormat::Inherit,
            .extent = RenderGraphExtent::relative_to(input),
            .label = copy.label,
        });
        const RenderGraphPassHandle pass_handle{
            .index = static_cast<u32>(passes_.size()),
            .generation = generation_,
        };
        passes_.push_back(RenderGraphPassDescription{
            .handle = pass_handle,
            .kind = RenderGraphPassKind::Copy,
            .input = input,
            .output = output,
            .copy = copy,
            .label = copy.label,
        });
        return output;
    }

    /// Adds present pass using the supplied arguments and current state.
    ///
    /// @param input `input` value used by the operation.
    /// @param target `target` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    RenderGraphPassHandle RenderGraph::add_present_pass(
        RenderGraphTextureHandle input, RenderTargetHandle target) {
        const RenderGraphPassHandle pass_handle{
            .index = static_cast<u32>(passes_.size()),
            .generation = generation_,
        };
        passes_.push_back(RenderGraphPassDescription{
            .handle = pass_handle,
            .kind = RenderGraphPassKind::Present,
            .input = input,
            .target = target,
            .label = UString{"present"_ustr},
        });
        presented_texture_ = input;
        return pass_handle;
    }

    /// Builds standard topology.
    ///
    /// @return Returns the current build standard topology value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    void RenderGraph::build_standard_topology() {
        RenderGraphTextureHandle color = compose(RenderModules::DeferredScene{});
        color = compose(RenderModules::AntiAliasing{.input = color});
        color = compose(RenderModules::Bloom{.input = color});
        color = compose(RenderModules::ToneMapping{.input = color});
        (void)compose(RenderModules::Present{.input = color});
    }

    /// Performs the enabled operation for `Engine` using the supplied arguments.
    ///
    /// @param feature `feature` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    bool RenderGraph::enabled(RenderFeature feature) const noexcept {
        switch (feature) {
            case RenderFeature::Scene:
                return description_.scene.enabled;
            case RenderFeature::Shadows:
                return description_.shadows.enabled;
            case RenderFeature::AmbientOcclusion:
                return description_.ambient_occlusion.enabled;
            case RenderFeature::AntiAliasing:
                return description_.anti_aliasing.msaa_samples > 1 ||
                       description_.anti_aliasing.post_process != PostProcessAntiAliasing::None;
            case RenderFeature::Bloom:
                return description_.bloom.enabled;
            case RenderFeature::ToneMapping:
                return description_.tone_mapping.enabled;
            case RenderFeature::FrameTimings:
                return description_.frame_timings;
            case RenderFeature::RestirGi:
                return description_.restir_gi.enabled;
            case RenderFeature::MotionBlur:
                return description_.motion_blur.enabled;
        }
        return false;
    }

    /// Sets the enabled for this `Engine`.
    ///
    /// @param feature `feature` value used by the operation.
    /// @param enabled_value Value consumed by the operation.
    ///
    /// @return Returns `*this` so the operation can be chained.
    /// @note This function does not throw exceptions.
    RenderGraph &RenderGraph::set_enabled(RenderFeature feature, bool enabled_value) noexcept {
        switch (feature) {
            case RenderFeature::Scene:
                description_.scene.enabled = enabled_value;
                break;
            case RenderFeature::Shadows:
                description_.shadows.enabled = enabled_value;
                break;
            case RenderFeature::AmbientOcclusion:
                description_.ambient_occlusion.enabled = enabled_value;
                break;
            case RenderFeature::AntiAliasing:
                description_.anti_aliasing.post_process =
                    enabled_value ? PostProcessAntiAliasing::Fxaa : PostProcessAntiAliasing::None;
                if (!enabled_value) {
                    description_.anti_aliasing.msaa_samples = 1;
                }
                break;
            case RenderFeature::Bloom:
                description_.bloom.enabled = enabled_value;
                break;
            case RenderFeature::ToneMapping:
                description_.tone_mapping.enabled = enabled_value;
                break;
            case RenderFeature::FrameTimings:
                description_.frame_timings = enabled_value;
                break;
            case RenderFeature::RestirGi:
                description_.restir_gi.enabled = enabled_value;
                break;
            case RenderFeature::MotionBlur:
                description_.motion_blur.enabled = enabled_value;
                break;
        }
        return *this;
    }

    /// Enables the supplied or associated value/state using the supplied arguments and current state.
    ///
    /// @param feature `feature` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    RenderGraph &RenderGraph::enable(RenderFeature feature) noexcept { return set_enabled(feature, true); }
    /// Disables the supplied or associated value/state using the supplied arguments and current state.
    ///
    /// @param feature `feature` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    RenderGraph &RenderGraph::disable(RenderFeature feature) noexcept { return set_enabled(feature, false); }

    /// Sets the execution mode for this `Engine`.
    ///
    /// @param mode Mode controlling how the operation is performed.
    ///
    /// @return Returns `*this` so the operation can be chained.
    /// @note This function does not throw exceptions.
    RenderGraph &RenderGraph::set_execution_mode(RenderGraphExecutionMode mode) noexcept {
        description_.execution_mode = mode;
        return *this;
    }

    /// Sets the resolution scale for this `Engine`.
    ///
    /// @param scale `scale` value used by the operation.
    ///
    /// @return Returns `*this` so the operation can be chained.
    /// @note This function does not throw exceptions.
    RenderGraph &RenderGraph::set_resolution_scale(f32 scale) noexcept {
        description_.resolution_scale = scale;
        return *this;
    }

    /// Sets the background color for this `Engine`.
    ///
    /// @param color `color` value used by the operation.
    ///
    /// @return Returns `*this` so the operation can be chained.
    /// @note This function does not throw exceptions.
    RenderGraph &RenderGraph::set_background_color(glm::vec4 color) noexcept {
        description_.scene.use_background_color = true;
        description_.scene.background_color[0] = color.r;
        description_.scene.background_color[1] = color.g;
        description_.scene.background_color[2] = color.b;
        description_.scene.background_color[3] = color.a;
        return *this;
    }

    /// Returns the current or globally available inherit camera background value.
    ///
    /// @return Returns `*this` so the operation can be chained.
    /// @note This function does not throw exceptions.
    RenderGraph &RenderGraph::inherit_camera_background() noexcept {
        description_.scene.use_background_color = false;
        return *this;
    }

    /// Sets the tone mapping for this `Engine`.
    ///
    /// @param operation `operation` value used by the operation.
    /// @param exposure `exposure` value used by the operation.
    /// @param white_point `white_point` value used by the operation.
    /// @param saturation `saturation` value used by the operation.
    ///
    /// @return Returns `*this` so the operation can be chained.
    /// @note This function does not throw exceptions.
    RenderGraph &RenderGraph::set_tone_mapping(ToneMappingOperator operation,
                                               f32 exposure,
                                               f32 white_point,
                                               f32 saturation) noexcept {
        description_.tone_mapping.enabled = operation != ToneMappingOperator::None;
        description_.tone_mapping.operation = operation;
        description_.tone_mapping.exposure = exposure;
        description_.tone_mapping.white_point = white_point;
        description_.tone_mapping.saturation = saturation;
        return *this;
    }

    namespace {

        /// A validation failure: `nullopt` everywhere below means the checked part is fine.
        using Failure = std::optional<RenderGraphError>;

        RenderGraphError graph_error(RenderGraphErrorCode code, ustr message) {
            return RenderGraphError{.code = code, .message = UString{message}};
        }

        // ---- settings (one check per settings group) ----

        Failure check_resolution_and_background(const RenderGraphDescription &d) {
            if (!std::isfinite(d.resolution_scale) || d.resolution_scale < 0.1f || d.resolution_scale > 2.0f) {
                return graph_error(RenderGraphErrorCode::InvalidResolutionScale, "Render graph resolution_scale must be finite and in [0.1, 2.0]."_ustr);
            }
            if (d.scene.use_background_color && !finite(glm::make_vec4(d.scene.background_color))) {
                return graph_error(RenderGraphErrorCode::InvalidBackgroundColor, "Render graph background color must contain only finite values."_ustr);
            }
            if (!std::isfinite(d.scene.background_intensity) || d.scene.background_intensity < 0.0f) {
                return graph_error(RenderGraphErrorCode::InvalidBackgroundColor, "Render graph background intensity must be finite and non-negative."_ustr);
            }
            return std::nullopt;
        }

        Failure check_spectral_path_tracing(const SceneRenderSettings &scene) {
            if (scene.path_samples_per_pixel < 1 || scene.path_samples_per_pixel > 64 ||
                scene.path_max_bounces < 1 || scene.path_max_bounces > 64 ||
                scene.path_russian_roulette_start_bounce > scene.path_max_bounces ||
                scene.caustic_photon_count > 4u * 1024u * 1024u ||
                !std::isfinite(scene.caustic_gather_radius) || scene.caustic_gather_radius <= 0.0f ||
                !std::isfinite(scene.wavelength_min_nm) || !std::isfinite(scene.wavelength_max_nm) ||
                scene.wavelength_min_nm < 360.0f || scene.wavelength_max_nm > 830.0f ||
                scene.wavelength_min_nm >= scene.wavelength_max_nm) {
                return graph_error(RenderGraphErrorCode::InvalidSpectralPathTracingSettings,
                                   "Spectral path tracing requires 1-64 samples/bounces, roulette no later than the final bounce, at most 4M photons, a positive gather radius, and an ordered wavelength interval inside [360, 830] nm."_ustr);
            }
            return std::nullopt;
        }

        Failure check_shadows(const ShadowSettings &shadows) {
            if (shadows.atlas_size < 512 || shadows.atlas_size > 16384 || shadows.atlas_size % 8 != 0 ||
                shadows.cascade_count < 1 || shadows.cascade_count > 4 ||
                !std::isfinite(shadows.max_distance) || shadows.max_distance <= 0.0f ||
                !std::isfinite(shadows.cascade_split_lambda) || shadows.cascade_split_lambda < 0.0f || shadows.cascade_split_lambda > 1.0f ||
                !std::isfinite(shadows.cascade_blend) || shadows.cascade_blend < 0.0f || shadows.cascade_blend > 0.5f ||
                !std::isfinite(shadows.depth_bias) || shadows.depth_bias < 0.0f ||
                !std::isfinite(shadows.slope_bias) || shadows.slope_bias < 0.0f ||
                !std::isfinite(shadows.normal_bias) || shadows.normal_bias < 0.0f || shadows.normal_bias > 4.0f ||
                !std::isfinite(shadows.contact_shadow_distance) || shadows.contact_shadow_distance < 0.0f ||
                !std::isfinite(shadows.contact_shadow_thickness) || shadows.contact_shadow_thickness < 0.0f ||
                shadows.contact_shadow_steps < 2 || shadows.contact_shadow_steps > 12 ||
                shadows.max_shadowed_spot_lights > 8 || shadows.max_shadowed_point_lights > 4) {
                return graph_error(RenderGraphErrorCode::InvalidShadowSettings,
                                   "Shadow settings are outside their supported atlas, cascade, bias, or local-light ranges."_ustr);
            }
            return std::nullopt;
        }

        Failure check_ambient_occlusion(const AmbientOcclusionSettings &ao) {
            if (!std::isfinite(ao.radius) || ao.radius <= 0.0f ||
                !std::isfinite(ao.intensity) || ao.intensity < 0.0f || ao.intensity > 1.0f ||
                !std::isfinite(ao.falloff_range) || ao.falloff_range < 0.05f || ao.falloff_range > 1.0f ||
                !std::isfinite(ao.thin_occluder_compensation) || ao.thin_occluder_compensation < 0.0f ||
                ao.thin_occluder_compensation > 0.7f ||
                !std::isfinite(ao.final_value_power) || ao.final_value_power < 0.5f || ao.final_value_power > 5.0f ||
                !std::isfinite(ao.sample_distribution_power) || ao.sample_distribution_power < 1.0f ||
                ao.sample_distribution_power > 3.0f) {
                return graph_error(RenderGraphErrorCode::InvalidAmbientOcclusionSettings,
                                   "Ambient occlusion requires a finite positive radius, intensity in [0, 1], falloff range in [0.05, 1], thin-occluder compensation in [0, 0.7], final value power in [0.5, 5], and sample distribution power in [1, 3]."_ustr);
            }
            return std::nullopt;
        }

        Failure check_anti_aliasing(const AntiAliasingSettings &aa) {
            if ((aa.msaa_samples != 1 && aa.msaa_samples != 2 && aa.msaa_samples != 4 && aa.msaa_samples != 8) ||
                !std::isfinite(aa.subpixel_quality) || aa.subpixel_quality < 0.0f || aa.subpixel_quality > 1.0f ||
                !std::isfinite(aa.edge_threshold) || aa.edge_threshold < 0.0312f || aa.edge_threshold > 0.5f) {
                return graph_error(RenderGraphErrorCode::InvalidAntiAliasingSettings,
                                   "Anti-aliasing requires 1/2/4/8 MSAA samples, subpixel quality in [0, 1], and edge threshold in [0.0312, 0.5]."_ustr);
            }
            return std::nullopt;
        }

        Failure check_bloom(const BloomSettings &bloom) {
            if (!std::isfinite(bloom.threshold) || bloom.threshold < 0.0f ||
                !std::isfinite(bloom.soft_knee) || bloom.soft_knee < 0.0f || bloom.soft_knee > 1.0f ||
                !std::isfinite(bloom.intensity) || bloom.intensity < 0.0f ||
                !std::isfinite(bloom.scatter) || bloom.scatter < 0.0f || bloom.scatter > 1.0f ||
                !std::isfinite(bloom.downsample_ratio) || bloom.downsample_ratio < 1.25f ||
                bloom.downsample_ratio > 2.0f || bloom.max_levels < 1 || bloom.max_levels > 12) {
                return graph_error(RenderGraphErrorCode::InvalidBloomSettings,
                                   "Render graph bloom requires a non-negative threshold/intensity, soft_knee and scatter in [0, 1], downsample_ratio in [1.25, 2], and max_levels in [1, 12]."_ustr);
            }
            return std::nullopt;
        }

        Failure check_tone_mapping(const ToneMappingSettings &tone) {
            if (!std::isfinite(tone.exposure) || tone.exposure < 0.0f ||
                !std::isfinite(tone.white_point) || tone.white_point <= 0.0f ||
                !std::isfinite(tone.saturation) || tone.saturation < 0.0f || tone.saturation > 4.0f) {
                return graph_error(RenderGraphErrorCode::InvalidToneMappingSettings,
                                   "Render graph tonemapping requires finite non-negative exposure, positive white point, and saturation in [0, 4]."_ustr);
            }
            if (!std::isfinite(tone.hdr_paper_white_nits) || tone.hdr_paper_white_nits <= 0.0f ||
                !std::isfinite(tone.hdr_peak_nits) || tone.hdr_peak_nits < tone.hdr_paper_white_nits) {
                return graph_error(RenderGraphErrorCode::InvalidToneMappingSettings,
                                   "Render graph HDR output requires a positive paper-white and a peak nits value at or above it."_ustr);
            }
            const HermiteSplineSettings &hermite = tone.hermite_spline;
            if (!std::isfinite(hermite.toe_strength) || hermite.toe_strength < 0.0f || hermite.toe_strength > 1.0f ||
                !std::isfinite(hermite.toe_length) || hermite.toe_length < 0.0f || hermite.toe_length > 1.0f ||
                !std::isfinite(hermite.shoulder_strength) || hermite.shoulder_strength < 0.0f ||
                !std::isfinite(hermite.shoulder_length) || hermite.shoulder_length < 0.0f || hermite.shoulder_length > 1.0f ||
                !std::isfinite(hermite.shoulder_angle) || hermite.shoulder_angle < 0.0f || hermite.shoulder_angle > 1.0f) {
                return graph_error(RenderGraphErrorCode::InvalidToneMappingSettings,
                                   "Render graph Hermite spline settings must be finite; toe/shoulder length and shoulder angle must lie in [0, 1], and shoulder strength must be non-negative."_ustr);
            }
            const PsychoVSettings &psycho_v = tone.psycho_v;
            if (!std::isfinite(psycho_v.highlights) || psycho_v.highlights <= 0.0f ||
                !std::isfinite(psycho_v.shadows) || psycho_v.shadows <= 0.0f ||
                !std::isfinite(psycho_v.contrast) || psycho_v.contrast <= 0.0f ||
                !std::isfinite(psycho_v.purity_scale) || psycho_v.purity_scale < 0.0f ||
                !std::isfinite(psycho_v.gamut_compression) || psycho_v.gamut_compression < 0.0f || psycho_v.gamut_compression > 1.0f ||
                !std::isfinite(psycho_v.compression) || psycho_v.compression < 0.0f ||
                !finite(glm::vec4{glm::make_vec3(psycho_v.adapted_gray_bt709), 1.0f}) ||
                !finite(glm::vec4{glm::make_vec3(psycho_v.background_gray_bt709), 1.0f}) ||
                glm::any(glm::lessThanEqual(glm::make_vec3(psycho_v.adapted_gray_bt709), glm::vec3{0.0f})) ||
                glm::any(glm::lessThanEqual(glm::make_vec3(psycho_v.background_gray_bt709), glm::vec3{0.0f}))) {
                return graph_error(RenderGraphErrorCode::InvalidToneMappingSettings,
                                   "Render graph PsychoV settings must be finite, with positive highlights/shadows/contrast, non-negative purity/compression, gamut_compression in [0, 1], and positive adapted/background gray points."_ustr);
            }
            return std::nullopt;
        }

    } // namespace

    /// Checks the graph's structure: handles, producers before consumers, extents, effect declarations, HDR/display ordering, and the shape
    /// of the presentation path. One method per rule, run in the order a malformed graph is most likely to trip them.
    class RenderGraph::TopologyValidator {
      public:
        explicit TopologyValidator(const RenderGraph &graph)
            : g_(graph), producer_(graph.textures_.size(), -1), scene_linear_hdr_(graph.textures_.size(), false),
              display_encoded_(graph.textures_.size(), false) {}

        [[nodiscard]] Failure run() {
            if (g_.passes_.empty() || g_.textures_.empty()) {
                return graph_error(RenderGraphErrorCode::InvalidPassGraph, "Render graph must contain at least one module and one texture."_ustr);
            }
            for (usize index = 0; index < g_.passes_.size(); ++index) {
                if (Failure failure = check_pass(index)) return failure;
            }
            if (Failure failure = check_graph_outputs()) return failure;
            if (Failure failure = check_presented_texture()) return failure;
            const std::vector<RenderGraphPassHandle> path = g_.presentation_path();
            if (path.empty()) {
                return graph_error(RenderGraphErrorCode::InvalidPassGraph, "Present does not have a complete producer path back to the scene module."_ustr);
            }
            if (Failure failure = check_side_branches(path)) return failure;
            return check_presentation_order(path);
        }

      private:
        [[nodiscard]] bool valid_texture(RenderGraphTextureHandle handle) const noexcept {
            return handle && handle.generation == g_.generation_ && handle.index < g_.textures_.size();
        }

        [[nodiscard]] bool produced(RenderGraphTextureHandle handle) const noexcept { return valid_texture(handle) && producer_[handle.index] >= 0; }

        [[nodiscard]] Failure check_pass(usize index) {
            const RenderGraphPassDescription &pass = g_.passes_[index];
            if (!pass.handle || pass.handle.generation != g_.generation_ || pass.handle.index != index) {
                return graph_error(RenderGraphErrorCode::InvalidPassGraph, "Render graph contains a stale or foreign pass handle."_ustr);
            }
            if (pass.kind == RenderGraphPassKind::DeferredScene) return check_scene_pass(index, pass);
            if (pass.kind == RenderGraphPassKind::Present) return check_present_pass(pass);
            return check_module_pass(index, pass);
        }

        [[nodiscard]] Failure check_scene_pass(usize index, const RenderGraphPassDescription &pass) {
            if (++scene_count_ != 1 || index != 0 || pass.input || !valid_texture(pass.output) || producer_[pass.output.index] >= 0) {
                return graph_error(RenderGraphErrorCode::UnsupportedPassOrder, "The deferred-scene module must be the graph's first and only scene producer."_ustr);
            }
            producer_[pass.output.index] = static_cast<i32>(index);
            scene_linear_hdr_[pass.output.index] = true;
            return std::nullopt;
        }

        [[nodiscard]] Failure check_present_pass(const RenderGraphPassDescription &pass) {
            if (++present_count_ != 1 || !valid_texture(pass.input) || pass.output || producer_[pass.input.index] < 0) {
                return graph_error(RenderGraphErrorCode::InvalidPassGraph,
                                   "Present must consume a texture produced earlier by this graph and may not produce another texture."_ustr);
            }
            present_input_ = pass.input;
            return std::nullopt;
        }

        [[nodiscard]] Failure check_output_declaration(const RenderGraphPassDescription &pass) const {
            const RenderGraphTextureDescription &output = g_.textures_[pass.output.index];
            if (output.mip_levels == 0 || !std::isfinite(output.extent.scale_x) || !std::isfinite(output.extent.scale_y) ||
                output.extent.scale_x <= 0.0f || output.extent.scale_y <= 0.0f ||
                (output.extent.mode == RenderGraphExtentMode::RelativeToInput && output.extent.input != pass.input) ||
                (output.extent.mode == RenderGraphExtentMode::Absolute && (output.extent.width == 0 || output.extent.height == 0))) {
                return graph_error(RenderGraphErrorCode::InvalidPassGraph, "Render graph texture extent or mip declaration is invalid."_ustr);
            }
            return std::nullopt;
        }

        [[nodiscard]] Failure check_effect_declaration(const RenderGraphPassDescription &pass) const {
            if (pass.kind == RenderGraphPassKind::FullscreenEffect) {
                for (RenderGraphTextureHandle extra : pass.fullscreen_effect.extra_inputs) {
                    if (!produced(extra)) {
                        return graph_error(RenderGraphErrorCode::InvalidFullscreenEffect,
                                           "A fullscreen effect's extra input must be a texture produced earlier by this graph."_ustr);
                    }
                }
                if (pass.fullscreen_effect.shader_path.empty() || pass.fullscreen_effect.module_name.empty() ||
                    pass.fullscreen_effect.fragment_entry_point.empty()) {
                    return graph_error(RenderGraphErrorCode::InvalidFullscreenEffect,
                                       "Fullscreen effects require a shader path, module name, and fragment entry point."_ustr);
                }
            }
            if (pass.kind == RenderGraphPassKind::ComputeEffect &&
                (pass.compute_effect.shader_path.empty() || pass.compute_effect.module_name.empty() || pass.compute_effect.compute_entry_point.empty())) {
                return graph_error(RenderGraphErrorCode::InvalidComputeEffect,
                                   "Compute effects require a shader path, module name, and compute entry point."_ustr);
            }
            return std::nullopt;
        }

        /// A pass between the scene and Present: its input needs an earlier producer, its output exactly one, and HDR/display ordering must hold.
        [[nodiscard]] Failure check_module_pass(usize index, const RenderGraphPassDescription &pass) {
            if (!valid_texture(pass.input) || producer_[pass.input.index] < 0 || !valid_texture(pass.output) || producer_[pass.output.index] >= 0) {
                return graph_error(RenderGraphErrorCode::InvalidPassGraph,
                                   "Each module input must have an earlier producer and each output must have exactly one producer."_ustr);
            }
            if (Failure failure = check_output_declaration(pass)) return failure;
            if (Failure failure = check_effect_declaration(pass)) return failure;
            const bool custom_hdr_operation = pass.kind == RenderGraphPassKind::FullscreenEffect || pass.kind == RenderGraphPassKind::ComputeEffect ||
                                              pass.kind == RenderGraphPassKind::Copy;
            // A fullscreen effect may consume a display-encoded (post-tone-mapping) texture: display-space grading, grain, sharpening, LUTs.
            const bool display_space_effect = pass.kind == RenderGraphPassKind::FullscreenEffect && display_encoded_[pass.input.index];
            if (custom_hdr_operation && !scene_linear_hdr_[pass.input.index] && !display_space_effect) {
                return graph_error(RenderGraphErrorCode::UnsupportedPassOrder,
                                   "Custom compute and copy passes require a scene-linear HDR input before tone mapping; only fullscreen raster effects may run on the display-encoded image after it."_ustr);
            }
            producer_[pass.output.index] = static_cast<i32>(index);
            display_encoded_[pass.output.index] = pass.kind == RenderGraphPassKind::ToneMapping || display_space_effect;
            scene_linear_hdr_[pass.output.index] = pass.kind != RenderGraphPassKind::ToneMapping && scene_linear_hdr_[pass.input.index];
            return std::nullopt;
        }

        [[nodiscard]] Failure check_graph_outputs() const {
            for (RenderGraphTextureHandle output : g_.outputs_) {
                if (!produced(output)) {
                    return graph_error(RenderGraphErrorCode::InvalidGraphOutput, "Every explicit graph output must be produced by this graph."_ustr);
                }
            }
            return std::nullopt;
        }

        [[nodiscard]] Failure check_presented_texture() const {
            if (scene_count_ != 1 || present_count_ != 1 || !valid_texture(g_.presented_texture_) || g_.presented_texture_ != present_input_) {
                return graph_error(RenderGraphErrorCode::InvalidPassGraph,
                                   "The graph requires exactly one scene producer and one Present node with a matching output."_ustr);
            }
            return std::nullopt;
        }

        /// Passes that execute but are not on the presentation path must be custom raster/compute/copy branches in scene-linear space.
        [[nodiscard]] Failure check_side_branches(const std::vector<RenderGraphPassHandle> &path) const {
            std::vector<bool> on_presentation_path(g_.passes_.size(), false);
            for (RenderGraphPassHandle handle : path) {
                if (handle.index < on_presentation_path.size()) on_presentation_path[handle.index] = true;
            }
            for (RenderGraphPassHandle handle : g_.execution_passes()) {
                if (handle.index >= g_.passes_.size() || on_presentation_path[handle.index]) continue;
                const RenderGraphPassKind kind = g_.passes_[handle.index].kind;
                const bool supported_branch = kind == RenderGraphPassKind::FullscreenEffect || kind == RenderGraphPassKind::ComputeEffect ||
                                              kind == RenderGraphPassKind::Copy;
                if (!supported_branch) {
                    return graph_error(RenderGraphErrorCode::UnsupportedPassOrder,
                                       "Explicit non-presentation outputs currently support custom raster, compute, and copy branches only."_ustr);
                }
                if (display_encoded_[g_.passes_[handle.index].output.index]) {
                    return graph_error(RenderGraphErrorCode::UnsupportedPassOrder, "Display-space effects must be on the presentation path, not a side branch."_ustr);
                }
            }
            return std::nullopt;
        }

        /// What the presentation path has passed so far, for the ordering rules.
        struct PathProgress {
            bool scene = false;
            bool anti_aliasing = false;
            bool bloom = false;
            bool tone_mapping = false;
            bool present = false;
        };

        /// The presentation path is scene, [anti-aliasing], [bloom], custom passes, tone mapping, more fullscreen effects, Present - in that order.
        [[nodiscard]] Failure check_presentation_order(const std::vector<RenderGraphPassHandle> &path) const {
            const bool path_has_anti_aliasing = std::ranges::any_of(path, [this](RenderGraphPassHandle handle) {
                return handle.index < g_.passes_.size() && g_.passes_[handle.index].kind == RenderGraphPassKind::AntiAliasing;
            });
            PathProgress seen;
            for (usize path_index = 0; path_index < path.size(); ++path_index) {
                if (Failure failure = check_path_step(g_.passes_[path[path_index].index], path_index, path.size(), path_has_anti_aliasing, seen)) return failure;
            }
            if (!seen.scene || !seen.tone_mapping || !seen.present) {
                return graph_error(RenderGraphErrorCode::InvalidPassGraph,
                                   "The current renderer lowering requires scene, tone-mapping, and present modules on the presentation path."_ustr);
            }
            return std::nullopt;
        }

        [[nodiscard]] static Failure check_path_step(const RenderGraphPassDescription &pass, usize path_index, usize path_size, bool path_has_anti_aliasing,
                                                    PathProgress &seen) {
            switch (pass.kind) {
                case RenderGraphPassKind::DeferredScene:
                    if (seen.scene || path_index != 0) {
                        return graph_error(RenderGraphErrorCode::UnsupportedPassOrder, "The presentation path must begin with the deferred scene module."_ustr);
                    }
                    seen.scene = true;
                    break;
                case RenderGraphPassKind::AntiAliasing:
                    if (seen.anti_aliasing || seen.bloom || seen.tone_mapping) {
                        return graph_error(RenderGraphErrorCode::UnsupportedPassOrder,
                                           "Anti-aliasing may appear once before bloom and tone mapping on the presentation path."_ustr);
                    }
                    seen.anti_aliasing = true;
                    break;
                case RenderGraphPassKind::Bloom:
                    if (seen.bloom || seen.tone_mapping) {
                        return graph_error(RenderGraphErrorCode::UnsupportedPassOrder, "Bloom may appear once before tone mapping on the presentation path."_ustr);
                    }
                    seen.bloom = true;
                    break;
                case RenderGraphPassKind::FullscreenEffect:
                case RenderGraphPassKind::ComputeEffect:
                case RenderGraphPassKind::Copy:
                    if (path_has_anti_aliasing && !seen.anti_aliasing) {
                        return graph_error(RenderGraphErrorCode::UnsupportedPassOrder,
                                           "Custom HDR passes on the presentation path must run after the anti-aliasing module."_ustr);
                    }
                    if (seen.tone_mapping && pass.kind != RenderGraphPassKind::FullscreenEffect) {
                        return graph_error(RenderGraphErrorCode::UnsupportedPassOrder,
                                           "Custom HDR compute and copy passes must run before tone mapping on the presentation path; only fullscreen effects may follow it."_ustr);
                    }
                    break;
                case RenderGraphPassKind::ToneMapping:
                    if (seen.tone_mapping) {
                        return graph_error(RenderGraphErrorCode::UnsupportedPassOrder, "Tone mapping may appear only once on the presentation path."_ustr);
                    }
                    seen.tone_mapping = true;
                    break;
                case RenderGraphPassKind::Present:
                    if (seen.present || path_index + 1 != path_size) {
                        return graph_error(RenderGraphErrorCode::UnsupportedPassOrder, "Present must terminate the presentation path."_ustr);
                    }
                    seen.present = true;
                    break;
            }
            return std::nullopt;
        }

        const RenderGraph &g_;
        /// The pass that produces each texture, or -1.
        std::vector<i32> producer_;
        std::vector<bool> scene_linear_hdr_;
        /// True for a texture holding display-encoded (post-tone-mapping) values.
        std::vector<bool> display_encoded_;
        usize scene_count_ = 0;
        usize present_count_ = 0;
        RenderGraphTextureHandle present_input_{};
    };

    /// Validates topology.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RenderGraphErrorCode::InvalidPassGraph`, `RenderGraphErrorCode::UnsupportedPassOrder`, `RenderGraphErrorCode::InvalidFullscreenEffect`, `RenderGraphErrorCode::InvalidComputeEffect`, `RenderGraphErrorCode::InvalidGraphOutput`.
    /// @note This function does not throw exceptions.
    RenderGraphResult RenderGraph::validate_topology() const noexcept {
        if (Failure failure = TopologyValidator(*this).run()) return std::unexpected(*failure);
        return {};
    }

    /// Validates the supplied value or current state.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RenderGraphErrorCode::InvalidResolutionScale`, `RenderGraphErrorCode::InvalidBackgroundColor`, `RenderGraphErrorCode::InvalidSpectralPathTracingSettings`, `RenderGraphErrorCode::InvalidShadowSettings`, `RenderGraphErrorCode::InvalidAmbientOcclusionSettings`, `RenderGraphErrorCode::InvalidAntiAliasingSettings` among others.
    /// @note This function does not throw exceptions.
    RenderGraphResult RenderGraph::validate() const noexcept {
        const RenderGraphDescription &d = description_;
        for (const Failure &failure : {check_resolution_and_background(d), check_spectral_path_tracing(d.scene), check_shadows(d.shadows),
                                       check_ambient_occlusion(d.ambient_occlusion), check_anti_aliasing(d.anti_aliasing), check_bloom(d.bloom),
                                       check_tone_mapping(d.tone_mapping)}) {
            if (failure) return std::unexpected(*failure);
        }
        return validate_topology();
    }

    /// Returns the current or globally available normalized value.
    ///
    /// @return Returns the current normalized value.
    /// @note This function does not throw exceptions.
    RenderGraph RenderGraph::normalized() const noexcept {
        RenderTargetHandle fallback_target{};
        usize present_count = 0;
        for (const RenderGraphPassDescription &pass : passes_) {
            if (pass.kind == RenderGraphPassKind::Present) {
                fallback_target = pass.target;
                ++present_count;
            }
        }
        if (present_count != 1) {
            fallback_target = {};
        }

        RenderGraph result = *this;
        RenderGraphDescription &desc = result.description_;
        desc.resolution_scale = std::isfinite(desc.resolution_scale)
                                    ? std::clamp(desc.resolution_scale, 0.1f, 2.0f)
                                    : 1.0f;
        if (desc.scene.use_background_color && !finite(glm::make_vec4(desc.scene.background_color))) {
            desc.scene.use_background_color = false;
        }
        desc.scene.background_intensity = std::isfinite(desc.scene.background_intensity)
                                              ? std::max(desc.scene.background_intensity, 0.0f)
                                              : 1.0f;
        desc.scene.path_samples_per_pixel = std::clamp(desc.scene.path_samples_per_pixel, 1u, 64u);
        desc.scene.path_max_bounces = std::clamp(desc.scene.path_max_bounces, 1u, 64u);
        desc.scene.path_russian_roulette_start_bounce = std::min(
            desc.scene.path_russian_roulette_start_bounce, desc.scene.path_max_bounces);
        desc.scene.caustic_photon_count = std::min(desc.scene.caustic_photon_count, 4u * 1024u * 1024u);
        desc.scene.caustic_gather_radius = std::isfinite(desc.scene.caustic_gather_radius) &&
                                                   desc.scene.caustic_gather_radius > 0.0f
                                               ? desc.scene.caustic_gather_radius : 0.075f;
        desc.scene.wavelength_min_nm = std::isfinite(desc.scene.wavelength_min_nm)
                                           ? std::clamp(desc.scene.wavelength_min_nm, 360.0f, 829.0f) : 380.0f;
        desc.scene.wavelength_max_nm = std::isfinite(desc.scene.wavelength_max_nm)
                                           ? std::clamp(desc.scene.wavelength_max_nm,
                                                        desc.scene.wavelength_min_nm + 1.0f, 830.0f) : 780.0f;
        ShadowSettings &shadows = desc.shadows;
        shadows.atlas_size = std::clamp(shadows.atlas_size, 512u, 16384u);
        shadows.atlas_size -= shadows.atlas_size % 8u;
        shadows.cascade_count = std::clamp(shadows.cascade_count, 1u, 4u);
        shadows.max_distance = std::isfinite(shadows.max_distance) && shadows.max_distance > 0.0f
                                   ? shadows.max_distance : 250.0f;
        shadows.cascade_split_lambda = std::isfinite(shadows.cascade_split_lambda)
                                           ? std::clamp(shadows.cascade_split_lambda, 0.0f, 1.0f) : 0.65f;
        shadows.cascade_blend = std::isfinite(shadows.cascade_blend)
                                    ? std::clamp(shadows.cascade_blend, 0.0f, 0.5f) : 0.10f;
        shadows.depth_bias = std::isfinite(shadows.depth_bias) ? std::max(shadows.depth_bias, 0.0f) : 0.75f;
        shadows.slope_bias = std::isfinite(shadows.slope_bias) ? std::max(shadows.slope_bias, 0.0f) : 1.0f;
        shadows.normal_bias = std::isfinite(shadows.normal_bias)
                                  ? std::clamp(shadows.normal_bias, 0.0f, 4.0f)
                                  : 0.75f;
        shadows.max_shadowed_spot_lights = std::min(shadows.max_shadowed_spot_lights, 8u);
        shadows.max_shadowed_point_lights = std::min(shadows.max_shadowed_point_lights, 4u);
        shadows.contact_shadow_distance = std::isfinite(shadows.contact_shadow_distance)
                                              ? std::clamp(shadows.contact_shadow_distance, 0.0f, 5.0f)
                                              : 0.5f;
        shadows.contact_shadow_thickness = std::isfinite(shadows.contact_shadow_thickness)
                                               ? std::clamp(shadows.contact_shadow_thickness, 0.0f, 1.0f)
                                               : 0.05f;
        shadows.contact_shadow_steps = std::clamp(shadows.contact_shadow_steps, 2u, 12u);
        AmbientOcclusionSettings &ao = desc.ambient_occlusion;
        ao.radius = std::isfinite(ao.radius) && ao.radius > 0.0f ? ao.radius : 1.0f;
        ao.intensity = std::isfinite(ao.intensity) ? std::clamp(ao.intensity, 0.0f, 1.0f) : 1.0f;
        ao.falloff_range = std::isfinite(ao.falloff_range) ? std::clamp(ao.falloff_range, 0.05f, 1.0f) : 0.615f;
        ao.thin_occluder_compensation = std::isfinite(ao.thin_occluder_compensation)
                                            ? std::clamp(ao.thin_occluder_compensation, 0.0f, 0.7f)
                                            : 0.0f;
        ao.final_value_power = std::isfinite(ao.final_value_power)
                                   ? std::clamp(ao.final_value_power, 0.5f, 5.0f)
                                   : 2.2f;
        ao.sample_distribution_power = std::isfinite(ao.sample_distribution_power)
                                           ? std::clamp(ao.sample_distribution_power, 1.0f, 3.0f)
                                           : 2.0f;
        AntiAliasingSettings &aa = desc.anti_aliasing;
        if (desc.scene.integrator == SceneIntegrator::FullPathTracing) {
            aa.msaa_samples = 1;
        }
        if (aa.msaa_samples != 1 && aa.msaa_samples != 2 &&
            aa.msaa_samples != 4 && aa.msaa_samples != 8) {
            aa.msaa_samples = 1;
        }
        aa.subpixel_quality = std::isfinite(aa.subpixel_quality)
                                  ? std::clamp(aa.subpixel_quality, 0.0f, 1.0f) : 0.75f;
        aa.edge_threshold = std::isfinite(aa.edge_threshold)
                                ? std::clamp(aa.edge_threshold, 0.0312f, 0.5f) : 0.125f;
        desc.bloom.threshold = std::isfinite(desc.bloom.threshold) ? std::max(desc.bloom.threshold, 0.0f) : 0.0f;
        desc.bloom.soft_knee = std::isfinite(desc.bloom.soft_knee) ? std::clamp(desc.bloom.soft_knee, 0.0f, 1.0f) : 0.5f;
        desc.bloom.intensity = std::isfinite(desc.bloom.intensity) ? std::max(desc.bloom.intensity, 0.0f) : 0.04f;
        desc.bloom.scatter = std::isfinite(desc.bloom.scatter) ? std::clamp(desc.bloom.scatter, 0.0f, 1.0f) : 0.7f;
        desc.bloom.downsample_ratio = std::isfinite(desc.bloom.downsample_ratio)
            ? std::clamp(desc.bloom.downsample_ratio, 1.25f, 2.0f)
            : 1.61803398875f;
        desc.bloom.max_levels = std::clamp(desc.bloom.max_levels, 1u, 12u);
        desc.tone_mapping.exposure = std::isfinite(desc.tone_mapping.exposure)
                                         ? std::max(desc.tone_mapping.exposure, 0.0f)
                                         : 1.0f;
        desc.tone_mapping.white_point = std::isfinite(desc.tone_mapping.white_point) && desc.tone_mapping.white_point > 0.0f
                                            ? desc.tone_mapping.white_point
                                            : 1.0f;
        desc.tone_mapping.saturation = std::isfinite(desc.tone_mapping.saturation)
                                           ? std::clamp(desc.tone_mapping.saturation, 0.0f, 4.0f)
                                           : 1.0f;
        desc.tone_mapping.hdr_paper_white_nits = std::isfinite(desc.tone_mapping.hdr_paper_white_nits) && desc.tone_mapping.hdr_paper_white_nits > 0.0f
                                                     ? desc.tone_mapping.hdr_paper_white_nits
                                                     : 203.0f;
        desc.tone_mapping.hdr_peak_nits = std::isfinite(desc.tone_mapping.hdr_peak_nits)
                                              ? std::max(desc.tone_mapping.hdr_peak_nits, desc.tone_mapping.hdr_paper_white_nits)
                                              : 1000.0f;
        HermiteSplineSettings &hermite = desc.tone_mapping.hermite_spline;
        hermite.toe_strength = std::isfinite(hermite.toe_strength) ? std::clamp(hermite.toe_strength, 0.0f, 1.0f) : 0.5f;
        hermite.toe_length = std::isfinite(hermite.toe_length) ? std::clamp(hermite.toe_length, 0.0f, 1.0f) : 0.5f;
        hermite.shoulder_strength = std::isfinite(hermite.shoulder_strength) ? std::max(hermite.shoulder_strength, 0.0f) : 2.0f;
        hermite.shoulder_length = std::isfinite(hermite.shoulder_length) ? std::clamp(hermite.shoulder_length, 0.0f, 1.0f) : 0.5f;
        hermite.shoulder_angle = std::isfinite(hermite.shoulder_angle) ? std::clamp(hermite.shoulder_angle, 0.0f, 1.0f) : 1.0f;
        PsychoVSettings &psycho_v = desc.tone_mapping.psycho_v;
        psycho_v.highlights = std::isfinite(psycho_v.highlights) && psycho_v.highlights > 0.0f ? psycho_v.highlights : 1.0f;
        psycho_v.shadows = std::isfinite(psycho_v.shadows) && psycho_v.shadows > 0.0f ? psycho_v.shadows : 1.0f;
        psycho_v.contrast = std::isfinite(psycho_v.contrast) && psycho_v.contrast > 0.0f ? psycho_v.contrast : 1.0f;
        psycho_v.purity_scale = std::isfinite(psycho_v.purity_scale) ? std::max(psycho_v.purity_scale, 0.0f) : 1.0f;
        psycho_v.gamut_compression = std::isfinite(psycho_v.gamut_compression) ? std::clamp(psycho_v.gamut_compression, 0.0f, 1.0f) : 1.0f;
        psycho_v.compression = std::isfinite(psycho_v.compression) ? std::max(psycho_v.compression, 0.0f) : 0.0f;
        if (!finite(glm::vec4{glm::make_vec3(psycho_v.adapted_gray_bt709), 1.0f}) ||
            glm::any(glm::lessThanEqual(glm::make_vec3(psycho_v.adapted_gray_bt709), glm::vec3{0.0f}))) {
            std::fill_n(psycho_v.adapted_gray_bt709, 3, 0.18f);
        }
        if (!finite(glm::vec4{glm::make_vec3(psycho_v.background_gray_bt709), 1.0f}) ||
            glm::any(glm::lessThanEqual(glm::make_vec3(psycho_v.background_gray_bt709), glm::vec3{0.0f}))) {
            std::fill_n(psycho_v.background_gray_bt709, 3, 0.18f);
        }

        if (!result.validate_topology()) {
            RenderGraph fallback{desc};
            const auto present = std::ranges::find_if(
                fallback.passes_, [](const RenderGraphPassDescription &pass) {
                    return pass.kind == RenderGraphPassKind::Present;
                });
            if (present != fallback.passes_.end()) {
                present->target = fallback_target;
            }
            return fallback;
        }
        return result;
    }

} // namespace SFT::Engine
