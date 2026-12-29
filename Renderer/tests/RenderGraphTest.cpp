#include <Renderer/RenderGraph.hpp>
#include <Renderer/RenderGraphModule.hpp>

#include <iostream>

namespace {

    using SFT::Renderer::RenderGraph;
    using SFT::Renderer::RenderGraphBlackboard;
    using SFT::Renderer::RenderGraphBufferAccessDesc;
    using SFT::Renderer::RenderGraphBufferHandle;
    using SFT::Renderer::RenderGraphColorAttachmentDesc;
    using SFT::Renderer::RenderGraphCompileErrorCode;
    using SFT::Renderer::RenderGraphCopyDesc;
    using SFT::Renderer::RenderGraphImportedBufferDesc;
    using SFT::Renderer::RenderGraphImportedTextureDesc;
    using SFT::Renderer::RenderGraphSampledTextureReadDesc;
    using SFT::Renderer::RenderGraphStorageTextureAccessDesc;
    using SFT::Renderer::RenderGraphTextureDesc;
    using SFT::Renderer::RenderGraphTextureHandle;

    /// Checks the supplied condition and reports the accompanying diagnostic message when it is false.
    ///
    /// @param condition Condition controlling whether the operation proceeds.
    /// @param message Text consumed by the operation.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    bool check(bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
        }
        return condition;
    }

    struct TestSceneColor {
        [[maybe_unused]] static constexpr std::string_view name = "test.scene-color";
    };

    struct TestPresentationColor {
        [[maybe_unused]] static constexpr std::string_view name = "test.presentation-color";
    };

    struct TestSceneColorAlias {
        [[maybe_unused]] static constexpr std::string_view name = "test.scene-color";
    };

    /// Reports whether semantic blackboard is typed and reusable.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    bool semantic_blackboard_is_typed_and_reusable() {

        RenderGraphBlackboard blackboard;
        const RenderGraphTextureHandle first{3};
        const RenderGraphTextureHandle replacement{7};
        const RenderGraphTextureHandle presentation{11};

        blackboard.publish_texture<TestSceneColor>(first);
        blackboard.publish_texture<TestPresentationColor>(presentation);
        bool passed = check(blackboard.texture<TestSceneColor>() == first,
                            "blackboard did not return the published scene texture");
        passed &= check(blackboard.texture<TestSceneColorAlias>() == first,
                        "value-based semantic identity did not survive a distinct tag type");
        passed &= check(blackboard.texture<TestPresentationColor>() == presentation,
                        "blackboard confused distinct semantic texture types");
        blackboard.publish_texture<TestSceneColor>(replacement);
        passed &= check(blackboard.texture<TestSceneColor>() == replacement,
                        "publishing a semantic replacement appended instead of updating");
        passed &= check(blackboard.texture_count() == 2,
                        "semantic replacement changed the blackboard entry count");
        blackboard.reset();
        passed &= check(!blackboard.contains_texture<TestSceneColor>() && blackboard.texture_count() == 0,
                        "blackboard reset retained live semantic resources");
        return passed;
    }

    /// Returns the current or globally available explicit outputs control liveness value.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    bool explicit_outputs_control_liveness() {

        RenderGraph graph;
        const RenderGraphTextureHandle unused_cache = graph.import_texture(RenderGraphImportedTextureDesc{
            .format = SFT::RHI::Format::RGBA16Float,
            .extent = SFT::RHI::Extent3D{.width = 32, .height = 32, .depth_or_layers = 1},
            .label = "unused imported cache",
        });
        const RenderGraphTextureHandle side_effect_target = graph.import_texture(RenderGraphImportedTextureDesc{
            .format = SFT::RHI::Format::RGBA16Float,
            .extent = SFT::RHI::Extent3D{.width = 32, .height = 32, .depth_or_layers = 1},
            .label = "side-effect target",
        });
        const RenderGraphTextureHandle presentation = graph.import_texture(RenderGraphImportedTextureDesc{
            .format = SFT::RHI::Format::RGBA16Float,
            .extent = SFT::RHI::Extent3D{.width = 32, .height = 32, .depth_or_layers = 1},
            .label = "presentation output",
        });

        graph.add_render_pass("dead imported write")
            .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = unused_cache});
        graph.add_render_pass("explicit side effect")
            .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = side_effect_target})
            .set_side_effect();
        graph.add_render_pass("presentation")
            .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = presentation});
        graph.mark_output(presentation);

        const RenderGraph::CompileResult compiled = graph.compile();
        bool passed = check(compiled.has_value(), "explicit-output graph failed to compile");
        if (!compiled) {
            return false;
        }
        passed &= check(compiled->order.size() == 2,
                        "unmarked imported writes were retained or explicit side effect was culled");
        passed &= check(compiled->order[0].index == 1 && compiled->order[1].index == 2,
                        "explicit output/side-effect liveness selected the wrong passes");
        return passed;
    }

    /// Returns the current or globally available invalid buffer ranges and access intent are rejected value.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    bool invalid_buffer_ranges_and_access_intent_are_rejected() {

        const auto compile_invalid_access = [](RenderGraphBufferAccessDesc access) {
            RenderGraph graph;
            const RenderGraphBufferHandle buffer = graph.import_buffer(RenderGraphImportedBufferDesc{
                .size = 128,
                .initial_stage = SFT::RHI::PipelineStage::None,
                .initial_access = SFT::RHI::AccessFlags::None,
                .final_stage = SFT::RHI::PipelineStage::None,
                .final_access = SFT::RHI::AccessFlags::None,
                .label = "validation buffer",
            });
            access.buffer = buffer;
            graph.add_compute_pass("invalid buffer access").add_buffer(access).set_side_effect();
            return graph.compile();
        };

        const RenderGraph::CompileResult empty_range = compile_invalid_access(RenderGraphBufferAccessDesc{
            .stages = SFT::RHI::PipelineStage::ComputeShader,
            .access = SFT::RHI::AccessFlags::ShaderRead,
            .offset = 128,
            .size = 0,
        });
        bool passed = check(!empty_range.has_value() &&
                            empty_range.error().code == RenderGraphCompileErrorCode::InvalidBufferAccess,
                            "empty to-end buffer range passed validation");

        const RenderGraph::CompileResult mismatched_intent = compile_invalid_access(RenderGraphBufferAccessDesc{
            .stages = SFT::RHI::PipelineStage::ComputeShader,
            .access = SFT::RHI::AccessFlags::ShaderRead,
            .read = false,
            .write = true,
        });
        passed &= check(!mismatched_intent.has_value() &&
                        mismatched_intent.error().code == RenderGraphCompileErrorCode::InvalidBufferAccess,
                        "buffer dependency intent disagreed with its barrier access mask");
        return passed;
    }

    /// Returns the current or globally available imported buffers drive dependencies and liveness value.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    bool imported_buffers_drive_dependencies_and_liveness() {

        RenderGraph graph;
        const RenderGraphBufferHandle culled_instances = graph.import_buffer(RenderGraphImportedBufferDesc{
            .size = 4096,
            .initial_stage = SFT::RHI::PipelineStage::None,
            .initial_access = SFT::RHI::AccessFlags::None,
            .final_stage = SFT::RHI::PipelineStage::None,
            .final_access = SFT::RHI::AccessFlags::None,
            .label = "culled instances",
        });
        const RenderGraphTextureHandle output = graph.import_texture(RenderGraphImportedTextureDesc{
            .format = SFT::RHI::Format::RGBA16Float,
            .extent = SFT::RHI::Extent3D{.width = 64, .height = 64, .depth_or_layers = 1},
            .label = "buffer dependency output",
        });
        graph.mark_output(output);

        graph.add_compute_pass("produce culled instances")
            .add_buffer(RenderGraphBufferAccessDesc{
                .buffer = culled_instances,
                .stages = SFT::RHI::PipelineStage::ComputeShader,
                .access = SFT::RHI::AccessFlags::ShaderWrite,
                .read = false,
                .write = true,
            });
        graph.add_render_pass("consume culled instances")
            .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = output})
            .add_buffer(RenderGraphBufferAccessDesc{
                .buffer = culled_instances,
                .stages = SFT::RHI::PipelineStage::VertexShader,
                .access = SFT::RHI::AccessFlags::ShaderRead,
            });

        const RenderGraph::CompileResult compiled = graph.compile();
        bool passed = check(compiled.has_value(), "buffer producer/consumer graph failed to compile");
        if (!compiled) {
            return false;
        }
        passed &= check(compiled->order.size() == 2,
                        "buffer producer was culled despite feeding a live render pass");
        passed &= check(compiled->order[0].kind == RenderGraph::PassKind::Compute &&
                        compiled->order[1].kind == RenderGraph::PassKind::Render,
                        "buffer dependency did not preserve producer-before-consumer order");
        passed &= check(compiled->levels.size() == 2 &&
                        compiled->levels[0] == 0 && compiled->levels[1] == 1,
                        "buffer hazard did not serialize parallel recording levels");
        return passed;
    }

    /// Computes copy branches and copy compatibility are validated using the supplied arguments and current state.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    bool compute_copy_branches_and_copy_compatibility_are_validated() {

        const auto build_branch = [](bool mark_output) {
            RenderGraph graph;
            const RenderGraphTextureHandle source = graph.import_texture(RenderGraphImportedTextureDesc{
                .format = SFT::RHI::Format::RGBA16Float,
                .extent = SFT::RHI::Extent3D{.width = 64, .height = 64, .depth_or_layers = 1},
                .label = "compute-copy source",
            });
            const RenderGraphTextureHandle computed = graph.create_texture(RenderGraphTextureDesc{
                .format = SFT::RHI::Format::RGBA16Float,
                .extent = SFT::RHI::Extent3D{.width = 64, .height = 64, .depth_or_layers = 1},
                .usage = SFT::RHI::TextureUsage::Storage | SFT::RHI::TextureUsage::Sampled |
                         SFT::RHI::TextureUsage::TransferSrc,
                .label = "compute output",
            });
            const RenderGraphTextureHandle copied = graph.create_texture(RenderGraphTextureDesc{
                .format = SFT::RHI::Format::RGBA16Float,
                .extent = SFT::RHI::Extent3D{.width = 64, .height = 64, .depth_or_layers = 1},
                .usage = SFT::RHI::TextureUsage::TransferDst | SFT::RHI::TextureUsage::Sampled,
                .label = "copy output",
            });
            graph.add_compute_pass("custom compute")
                .add_sampled_texture(source)
                .add_storage_texture(RenderGraphStorageTextureAccessDesc{
                    .texture = computed,
                    .read = false,
                    .write = true,
                });
            graph.add_copy_pass(RenderGraphCopyDesc{
                .source = computed,
                .destination = copied,
                .label = "custom exact copy",
            });
            if (mark_output) {
                graph.mark_output(copied);
            }
            return graph.compile();
        };

        const RenderGraph::CompileResult dead = build_branch(false);
        bool passed = check(dead.has_value() && dead->order.empty(),
                            "unmarked compute-copy branch was not culled");
        const RenderGraph::CompileResult live = build_branch(true);
        passed &= check(live.has_value() && live->order.size() == 2 &&
                        live->order[0].kind == RenderGraph::PassKind::Compute &&
                        live->order[1].kind == RenderGraph::PassKind::Copy,
                        "marked compute-copy branch did not retain both passes in dependency order");

        RenderGraph incompatible;
        const RenderGraphTextureHandle source = incompatible.import_texture(RenderGraphImportedTextureDesc{
            .format = SFT::RHI::Format::RGBA16Float,
            .extent = SFT::RHI::Extent3D{.width = 64, .height = 64, .depth_or_layers = 1},
            .usage = SFT::RHI::TextureUsage::TransferSrc,
            .label = "incompatible copy source",
        });
        const RenderGraphTextureHandle destination = incompatible.create_texture(RenderGraphTextureDesc{
            .format = SFT::RHI::Format::RGBA16Float,
            .extent = SFT::RHI::Extent3D{.width = 32, .height = 64, .depth_or_layers = 1},
            .usage = SFT::RHI::TextureUsage::TransferDst,
            .label = "incompatible copy destination",
        });
        incompatible.add_copy_pass(RenderGraphCopyDesc{.source = source, .destination = destination});
        incompatible.mark_output(destination);
        const RenderGraph::CompileResult rejected = incompatible.compile();
        passed &= check(!rejected.has_value() &&
                        rejected.error().code == RenderGraphCompileErrorCode::IncompatibleTextureCopy,
                        "exact copy accepted mismatched texture extents");
        return passed;
    }

    /// Returns the current or globally available transient chain contributes to compile levels value.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    bool transient_chain_contributes_to_compile_levels() {

        RenderGraph graph;
        const RenderGraphTextureHandle first = graph.create_texture(RenderGraphTextureDesc{
            .format = SFT::RHI::Format::RGBA16Float,
            .extent = SFT::RHI::Extent3D{.width = 64, .height = 64, .depth_or_layers = 1},
            .label = "first transient",
        });
        const RenderGraphTextureHandle second = graph.create_texture(RenderGraphTextureDesc{
            .format = SFT::RHI::Format::RGBA16Float,
            .extent = SFT::RHI::Extent3D{.width = 64, .height = 64, .depth_or_layers = 1},
            .label = "second transient",
        });
        const RenderGraphTextureHandle output = graph.import_texture(RenderGraphImportedTextureDesc{
            .format = SFT::RHI::Format::RGBA16Float,
            .extent = SFT::RHI::Extent3D{.width = 64, .height = 64, .depth_or_layers = 1},
            .label = "external output",
        });
        graph.mark_output(output);

        graph.add_render_pass("produce first")
            .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = first});
        graph.add_render_pass("produce second")
            .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = second})
            .add_sampled_texture(RenderGraphSampledTextureReadDesc{.texture = first});
        graph.add_render_pass("export")
            .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = output})
            .add_sampled_texture(RenderGraphSampledTextureReadDesc{.texture = second});

        const RenderGraph::CompileResult compiled = graph.compile();
        bool passed = check(compiled.has_value(), "transient chain failed to compile");
        if (!compiled) {
            return false;
        }
        passed &= check(compiled->order.size() == 3, "live transient chain was culled");
        passed &= check(compiled->levels.size() == 3, "compiled level array has the wrong size");
        passed &= check(compiled->levels[0] == 0 && compiled->levels[1] == 1 && compiled->levels[2] == 2,
                        "transient producer/consumer dependencies did not serialize recording levels");
        return passed;
    }

} // namespace

    /// Graphics-only passes are refused on compute and transfer queues (recording a blit there hung a real GPU), copies are fine anywhere.
    bool graphics_only_passes_are_refused_off_the_graphics_queue() {
        const auto texture = [](RenderGraph &graph, const char *label) {
            return graph.import_texture(RenderGraphImportedTextureDesc{
                .format = SFT::RHI::Format::RGBA8Unorm, .extent = SFT::RHI::Extent3D{.width = 8, .height = 8, .depth_or_layers = 1}, .label = label});
        };
        RenderGraph blits;
        blits.add_blit_pass(SFT::Renderer::RenderGraphBlitDesc{.source = texture(blits, "a"), .destination = texture(blits, "b")});
        RenderGraph renders;
        renders.add_render_pass("clear").add_color_attachment(RenderGraphColorAttachmentDesc{.texture = texture(renders, "c")});
        RenderGraph copies;
        copies.add_copy_pass(RenderGraphCopyDesc{.source = texture(copies, "d"), .destination = texture(copies, "e")});
        using Queue = SFT::RHI::QueueClass;
        bool passed = check(blits.unsupported_on_queue(Queue::Graphics).empty(), "a blit is fine on the graphics queue");
        passed &= check(!blits.unsupported_on_queue(Queue::Transfer).empty() && !blits.unsupported_on_queue(Queue::Compute).empty(), "a blit is refused on the transfer and compute queues");
        passed &= check(!renders.unsupported_on_queue(Queue::Compute).empty() && !renders.unsupported_on_queue(Queue::Transfer).empty(), "a render pass is refused off the graphics queue");
        passed &= check(copies.unsupported_on_queue(Queue::Transfer).empty() && copies.unsupported_on_queue(Queue::Compute).empty(), "a copy is fine on every queue");
        return passed;
    }

    /// With async compute allowed, the passes an async compute pass needs come first, so the graphics work that does not depend on it (here a shadow pass
    /// declared before everything) is scheduled after the point where the async work can start; without it the declared order is kept. A compute pass whose
    /// imported texture is not shared between the queue families stays where it is.
    bool async_compute_pulls_its_inputs_ahead_of_independent_graphics_work() {
        using SFT::Renderer::RenderGraphSampledTextureReadDesc;
        const auto build = [](RenderGraph &graph, bool concurrent_import) {
            const auto transient = [&graph](const char *label) {
                return graph.create_texture(RenderGraphTextureDesc{.format = SFT::RHI::Format::RGBA8Unorm,
                                                                   .extent = SFT::RHI::Extent3D{.width = 16, .height = 16, .depth_or_layers = 1},
                                                                   .usage = SFT::RHI::TextureUsage::ColorAttachment | SFT::RHI::TextureUsage::Sampled |
                                                                            SFT::RHI::TextureUsage::Storage,
                                                                   .label = label});
            };
            const RenderGraphTextureHandle presentation = graph.import_texture(RenderGraphImportedTextureDesc{
                .format = SFT::RHI::Format::RGBA8Unorm, .extent = SFT::RHI::Extent3D{.width = 16, .height = 16, .depth_or_layers = 1}, .label = "presentation"});
            const RenderGraphTextureHandle shared_input = graph.import_texture(RenderGraphImportedTextureDesc{
                .format = SFT::RHI::Format::RGBA8Unorm, .extent = SFT::RHI::Extent3D{.width = 16, .height = 16, .depth_or_layers = 1},
                .concurrent_queues = concurrent_import, .label = "imported input"});
            const RenderGraphTextureHandle shadow = transient("shadow");
            const RenderGraphTextureHandle gbuffer = transient("gbuffer");
            const RenderGraphTextureHandle ao = transient("ao");
            graph.add_render_pass("shadow").add_color_attachment(RenderGraphColorAttachmentDesc{.texture = shadow});
            graph.add_render_pass("gbuffer").add_color_attachment(RenderGraphColorAttachmentDesc{.texture = gbuffer});
            graph.add_compute_pass("ao")
                .add_sampled_texture(gbuffer)
                .add_sampled_texture(shared_input)
                .add_storage_texture(RenderGraphStorageTextureAccessDesc{.texture = ao, .read = false, .write = true})
                .set_async_compute();
            graph.add_render_pass("lighting")
                .add_color_attachment(RenderGraphColorAttachmentDesc{.texture = presentation})
                .add_sampled_texture(RenderGraphSampledTextureReadDesc{.texture = shadow})
                .add_sampled_texture(RenderGraphSampledTextureReadDesc{.texture = ao});
            graph.mark_output(presentation);
        };
        const auto labels = [](const RenderGraph &graph) {
            std::string joined;
            for (const auto &entry : graph.execution_plan()) {
                joined += entry.label.cpp_string() + " ";
            }
            return joined;
        };
        RenderGraph declared;
        build(declared, true);
        RenderGraph hoisted;
        hoisted.set_async_compute(true);
        build(hoisted, true);
        RenderGraph not_shared;
        not_shared.set_async_compute(true);
        build(not_shared, false);
        bool passed = check(labels(declared) == "shadow gbuffer ao lighting ", "without async compute the declared order changed");
        passed &= check(labels(hoisted) == "gbuffer ao shadow lighting ", "the async compute pass's inputs were not scheduled ahead of the independent shadow pass");
        passed &= check(labels(not_shared) == "shadow gbuffer ao lighting ", "a compute pass using an imported texture not shared between queues moved the order");
        return passed;
    }

/// Runs the executable entry point and returns its process exit status.
///
/// @return Returns the process/application exit status; zero conventionally indicates successful completion.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
int main() {
    const bool passed = graphics_only_passes_are_refused_off_the_graphics_queue() &&
                        async_compute_pulls_its_inputs_ahead_of_independent_graphics_work() &&
                        semantic_blackboard_is_typed_and_reusable() &&
                        explicit_outputs_control_liveness() &&
                        invalid_buffer_ranges_and_access_intent_are_rejected() &&
                        imported_buffers_drive_dependencies_and_liveness() &&
                        compute_copy_branches_and_copy_compatibility_are_validated() &&
                        transient_chain_contributes_to_compile_levels();
    return passed ? 0 : 1;
}
