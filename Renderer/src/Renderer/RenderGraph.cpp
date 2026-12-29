#include <Renderer/RenderGraph.hpp>
#include <Foundation/Iter.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <limits>
#include <optional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <tracy/Tracy.hpp>

namespace SFT::Renderer {

    using std::optional;
    using std::pair;
    using std::string;
    using std::string_view;
    using std::unique_ptr;

    namespace {
        using CpuClock = std::chrono::steady_clock;

        const UString render_graph_blit_label{"render graph blit"_ustr};
        const UString render_graph_copy_label{"render graph copy"_ustr};

        /// Renders graph labeled error using the current rendering state.
        ///
        /// @param operation `operation` value used by the operation.
        /// @param label `label` value used by the operation.
        /// @param error Error value describing the failure.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] UString render_graph_labeled_error(
            const ustr &operation, const UString &label, const UString &error) {
            UString message{operation};
            message.append(" '"_ustr);
            message.append(label);
            message.append("' failed: "_ustr);
            message.append(error);
            return message;
        }
    } // namespace

/// Performs the pass usage of operation for `Renderer` using the supplied arguments.
///
/// @param pass Render-pass encoder that receives the draw commands.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraph::PassUsage RenderGraph::pass_usage_of(const RenderGraphRenderPassBuilder &pass) {
            ZoneScopedN("RenderGraph::pass_usage_of");
            PassUsage usage;
            for (const RenderGraphColorAttachmentDesc &attachment : pass.color_attachments_) {
                usage.writes.push_back(attachment.texture);
                if (attachment.load_op == RHI::LoadOp::Load) {
                    usage.reads.push_back(attachment.texture);
                }
                if (attachment.resolve_texture) {
                    usage.writes.push_back(attachment.resolve_texture);
                }
            }
            if (pass.has_depth_stencil_attachment_) {


                usage.writes.push_back(pass.depth_stencil_attachment_.texture);
                usage.reads.push_back(pass.depth_stencil_attachment_.texture);
                if (pass.depth_stencil_attachment_.resolve_texture) {
                    usage.writes.push_back(pass.depth_stencil_attachment_.resolve_texture);
                }
            }
            for (const RenderGraphSampledTextureReadDesc &read : pass.sampled_texture_reads_) {
                usage.reads.push_back(read.texture);
            }
            for (const RenderGraphBufferAccessDesc &access : pass.buffers_) {
                if (access.read) {
                    usage.buffer_reads.push_back(access.buffer);
                }
                if (access.write) {
                    usage.buffer_writes.push_back(access.buffer);
                }
            }
            usage.always_live = pass.side_effect_ ||
                                (pass.color_attachments_.empty() && !pass.has_depth_stencil_attachment_);
            usage.shareable_reads = true;
            return usage;
        }

/// Performs the pass usage of operation for `Renderer` using the supplied arguments.
///
/// @param pass Render-pass encoder that receives the draw commands.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraph::PassUsage RenderGraph::pass_usage_of(const RenderGraphBlitDesc &pass) {
            ZoneScopedN("RenderGraph::pass_usage_of");
            PassUsage usage;
            usage.writes.push_back(pass.destination);
            usage.reads.push_back(pass.source);
            return usage;
        }

/// Performs the pass usage of operation for `Renderer` using the supplied arguments.
///
/// @param pass Render-pass encoder that receives the draw commands.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraph::PassUsage RenderGraph::pass_usage_of(const RenderGraphComputePassBuilder &pass) {
            ZoneScopedN("RenderGraph::pass_usage_of");
            PassUsage usage;
            for (RenderGraphTextureHandle read : pass.sampled_texture_reads_) {
                usage.reads.push_back(read);
            }
            for (const RenderGraphStorageTextureAccessDesc &access : pass.storage_textures_) {
                if (access.read) {
                    usage.reads.push_back(access.texture);
                }
                if (access.write) {
                    usage.writes.push_back(access.texture);
                }
            }
            for (const RenderGraphBufferAccessDesc &access : pass.buffers_) {
                if (access.read) {
                    usage.buffer_reads.push_back(access.buffer);
                }
                if (access.write) {
                    usage.buffer_writes.push_back(access.buffer);
                }
            }


            usage.always_live = pass.side_effect_ ||
                                (usage.writes.empty() && usage.buffer_writes.empty());
            return usage;
        }

/// Performs the pass usage of operation for `Renderer` using the supplied arguments.
///
/// @param pass Render-pass encoder that receives the draw commands.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraph::PassUsage RenderGraph::pass_usage_of(const RenderGraphCopyDesc &pass) {
            ZoneScopedN("RenderGraph::pass_usage_of");
            PassUsage usage;
            usage.writes.push_back(pass.destination);
            usage.reads.push_back(pass.source);
            return usage;
        }

/// Performs the usage of ordered operation for `Renderer` using the supplied arguments.
///
/// @param ordered `ordered` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraph::PassUsage RenderGraph::usage_of_ordered(const OrderedPass &ordered) const {
            ZoneScopedN("RenderGraph::usage_of_ordered");
            switch (ordered.kind) {
                case PassKind::Render: return pass_usage_of(render_passes_[ordered.index]);
                case PassKind::Blit: return pass_usage_of(blit_passes_[ordered.index]);
                case PassKind::Compute: return pass_usage_of(compute_passes_[ordered.index]);
                case PassKind::Copy: return pass_usage_of(copy_passes_[ordered.index]);
            }
            return {};
        }

RenderGraph::DeclaredPassAccess RenderGraph::declared_pass(usize declaration_index) const {
            DeclaredPassAccess out;
            if (declaration_index >= ordered_passes_.size()) return out;
            const OrderedPass &ordered = ordered_passes_[declaration_index];
            switch (ordered.kind) {
                case PassKind::Render: out.label = render_passes_[ordered.index].label_; break;
                case PassKind::Compute: out.label = compute_passes_[ordered.index].label_; break;
                case PassKind::Blit: out.label = blit_passes_[ordered.index].label; break;
                case PassKind::Copy: out.label = copy_passes_[ordered.index].label; break;
            }
            const PassUsage usage = usage_of_ordered(ordered);
            out.texture_reads = usage.reads;
            out.texture_writes = usage.writes;
            out.buffer_reads = usage.buffer_reads;
            out.buffer_writes = usage.buffer_writes;
            return out;
        }

/// Renders the requested content using the current rendering state.
///
/// @param label `label` value used by the operation.
///
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
RenderGraphRenderPassBuilder::RenderGraphRenderPassBuilder(const ustr &label) : label_(label) {}

/// Adds color attachment using the supplied arguments and current state.
///
/// @param attachment `attachment` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::add_color_attachment(const RenderGraphColorAttachmentDesc &attachment) {
            ZoneScopedN("RenderGraphRenderPassBuilder::add_color_attachment");
            color_attachments_.push_back(attachment);
            return *this;
        }

/// Sets the depth stencil attachment for this `Renderer`.
///
/// @param attachment `attachment` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::set_depth_stencil_attachment(const RenderGraphDepthStencilAttachmentDesc &attachment) {
            ZoneScopedN("RenderGraphRenderPassBuilder::set_depth_stencil_attachment");
            depth_stencil_attachment_ = attachment;
            has_depth_stencil_attachment_ = true;
            return *this;
        }

/// Adds sampled texture using the supplied arguments and current state.
///
/// @param read `read` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::add_sampled_texture(const RenderGraphSampledTextureReadDesc &read) {
            ZoneScopedN("RenderGraphRenderPassBuilder::add_sampled_texture");
            sampled_texture_reads_.push_back(read);
            return *this;
        }

/// Adds buffer using the supplied arguments and current state.
///
/// @param access `access` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::add_buffer(const RenderGraphBufferAccessDesc &access) {
            ZoneScopedN("RenderGraphRenderPassBuilder::add_buffer");
            buffers_.push_back(access);
            return *this;
        }

/// Sets the render area for this `Renderer`.
///
/// @param render_area `render_area` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function does not throw exceptions.
RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::set_render_area(const RHI::Rect2D &render_area) noexcept {
            ZoneScopedN("RenderGraphRenderPassBuilder::set_render_area");
            render_area_ = render_area;
            return *this;
        }

/// Sets the view mask for this `Renderer`.
///
/// @param view_mask `view_mask` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function does not throw exceptions.
RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::set_view_mode(RenderGraphViewMode mode) noexcept {
            view_mode_ = mode;
            return *this;
        }

RenderGraphComputePassBuilder &RenderGraphComputePassBuilder::set_view_mode(RenderGraphViewMode mode) noexcept {
            view_mode_ = mode == RenderGraphViewMode::Multiview ? RenderGraphViewMode::Shared : mode;
            return *this;
        }

RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::set_view_mask(u32 view_mask) noexcept {
            ZoneScopedN("RenderGraphRenderPassBuilder::set_view_mask");
            view_mask_ = view_mask;
            return *this;
        }

/// Sets the allow bundles for this `Renderer`.
///
/// @param allow_bundles `allow_bundles` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function does not throw exceptions.
RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::set_allow_bundles(bool allow_bundles) noexcept {
            ZoneScopedN("RenderGraphRenderPassBuilder::set_allow_bundles");
            allow_bundles_ = allow_bundles;
            return *this;
        }

/// Sets the side effect for this `Renderer`.
///
/// @param side_effect `side_effect` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function does not throw exceptions.
RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::set_side_effect(bool side_effect) noexcept {
            ZoneScopedN("RenderGraphRenderPassBuilder::set_side_effect");
            side_effect_ = side_effect;
            return *this;
        }

/// Sets the execute for this `Renderer`.
///
/// @param execute `execute` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function does not throw exceptions.
RenderGraphRenderPassBuilder &RenderGraphRenderPassBuilder::set_execute(RenderGraphExecuteFn execute) noexcept {
            ZoneScopedN("RenderGraphRenderPassBuilder::set_execute");
            execute_ = std::move(execute);
            return *this;
        }

/// Renders the requested content using the current rendering state.
///
/// @param label `label` value used by the operation.
///
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
RenderGraphComputePassBuilder::RenderGraphComputePassBuilder(const ustr &label) : label_(label) {}

/// Adds sampled texture using the supplied arguments and current state.
///
/// @param texture Texture used or affected by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
RenderGraphComputePassBuilder &RenderGraphComputePassBuilder::add_sampled_texture(RenderGraphTextureHandle texture) {
            ZoneScopedN("RenderGraphComputePassBuilder::add_sampled_texture");
            sampled_texture_reads_.push_back(texture);
            return *this;
        }

/// Adds storage texture using the supplied arguments and current state.
///
/// @param access `access` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
RenderGraphComputePassBuilder &RenderGraphComputePassBuilder::add_storage_texture(const RenderGraphStorageTextureAccessDesc &access) {
            ZoneScopedN("RenderGraphComputePassBuilder::add_storage_texture");
            storage_textures_.push_back(access);
            return *this;
        }

/// Adds buffer using the supplied arguments and current state.
///
/// @param access `access` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
RenderGraphComputePassBuilder &RenderGraphComputePassBuilder::add_buffer(const RenderGraphBufferAccessDesc &access) {
            ZoneScopedN("RenderGraphComputePassBuilder::add_buffer");
            buffers_.push_back(access);
            return *this;
        }

/// Sets the side effect for this `Renderer`.
///
/// @param side_effect `side_effect` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function does not throw exceptions.
RenderGraphComputePassBuilder &RenderGraphComputePassBuilder::set_side_effect(bool side_effect) noexcept {
            ZoneScopedN("RenderGraphComputePassBuilder::set_side_effect");
            side_effect_ = side_effect;
            return *this;
        }

RenderGraphComputePassBuilder &RenderGraphComputePassBuilder::set_raw_encoder(bool raw) noexcept {
            raw_encoder_ = raw;
            return *this;
        }

RenderGraphComputePassBuilder &RenderGraphComputePassBuilder::set_async_compute(bool async) noexcept {
            async_compute_ = async;
            return *this;
        }

RenderGraphComputeContext::RenderGraphComputeContext(RenderGraph &graph, RHI::CommandEncoder &command_encoder) noexcept
        : graph_(&graph), command_encoder_(&command_encoder), compute_pass_(nullptr) {}

/// Sets the execute for this `Renderer`.
///
/// @param execute `execute` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function does not throw exceptions.
RenderGraphComputePassBuilder &RenderGraphComputePassBuilder::set_execute(RenderGraphComputeExecuteFn execute) noexcept {
            ZoneScopedN("RenderGraphComputePassBuilder::set_execute");
            execute_ = std::move(execute);
            return *this;
        }

/// Imports texture using the supplied arguments and current state.
///
/// @param desc Description of the resource or operation to perform.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraphTextureHandle RenderGraph::import_texture(const RenderGraphImportedTextureDesc &desc) {
            ZoneScopedN("RenderGraph::import_texture");
            const u32 slot_index = static_cast<u32>(physical_slots_.size());
            physical_slots_.push_back(PhysicalSlot{
                .texture = desc.texture,
                .default_view = desc.default_view,
                .layer_views = vector<RHI::TextureViewHandle>(desc.layer_views.begin(), desc.layer_views.end()),
                .mip_states = vector<TextureState>(std::max(desc.mip_levels, 1u), TextureState{
                    .layout = desc.initial_layout,
                    .stage = desc.initial_stage,
                    .access = desc.initial_access,
                }),
                .owns_resource = false,
            });

            const RenderGraphTextureHandle handle{static_cast<u32>(textures_.size())};
            textures_.push_back(TextureRecord{
                .imported = desc,
                .is_transient = false,
                .physical_slot = slot_index,
                .format = desc.format,
                .extent = desc.extent,
                .mip_levels = std::max(desc.mip_levels, 1u),
                .samples = desc.samples,
                .usage = desc.usage,
                .final_layout = desc.final_layout,
                .final_stage = desc.final_stage,
                .final_access = desc.final_access,
                .label = UString{desc.label ? desc.label : ""},
            });
            return handle;
        }

/// Imports buffer using the supplied arguments and current state.
///
/// @param desc Description of the resource or operation to perform.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraphBufferHandle RenderGraph::import_buffer(const RenderGraphImportedBufferDesc &desc) {
            ZoneScopedN("RenderGraph::import_buffer");
            const RenderGraphBufferHandle handle{static_cast<u32>(buffers_.size())};
            buffers_.push_back(BufferRecord{
                .imported = desc,
                .stage = desc.initial_stage,
                .access = desc.initial_access,
                .label = UString{desc.label ? desc.label : ""},
            });
            return handle;
        }

/// Creates a texture from the supplied parameters.
///
/// @param desc Description of the resource or operation to perform.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraphTextureHandle RenderGraph::create_texture(const RenderGraphTextureDesc &desc) {
            ZoneScopedN("RenderGraph::create_texture");


            const RenderGraphTextureHandle handle{static_cast<u32>(textures_.size())};
            textures_.push_back(TextureRecord{
                .transient = desc,
                .is_transient = true,
                .physical_slot = ~0u,
                .format = desc.format,
                .extent = desc.extent,
                .mip_levels = std::max(desc.mip_levels, 1u),
                .samples = desc.samples,
                .usage = desc.usage,
                .final_layout = desc.final_layout,
                .final_stage = desc.final_stage,
                .final_access = desc.final_access,
                .label = UString{desc.label ? desc.label : ""},
            });
            return handle;
        }

/// Adds render pass using the supplied arguments and current state.
///
/// @param label `label` value used by the operation.
///
/// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraphRenderPassBuilder &RenderGraph::add_render_pass(const ustr &label) {
            ZoneScopedN("RenderGraph::add_render_pass");
            const u32 index = static_cast<u32>(render_passes_.size());
            render_passes_.emplace_back(label);
            ordered_passes_.push_back(OrderedPass{.kind = PassKind::Render, .index = index});
            return render_passes_.back();
        }

/// Adds blit pass using the supplied arguments and current state.
///
/// @param desc Description of the resource or operation to perform.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
void RenderGraph::add_blit_pass(const RenderGraphBlitDesc &desc) {
            ZoneScopedN("RenderGraph::add_blit_pass");
            const u32 index = static_cast<u32>(blit_passes_.size());
            blit_passes_.push_back(desc);
            ordered_passes_.push_back(OrderedPass{.kind = PassKind::Blit, .index = index});
        }

/// Adds compute pass using the supplied arguments and current state.
///
/// @param label `label` value used by the operation.
///
/// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] RenderGraphComputePassBuilder &RenderGraph::add_compute_pass(const ustr &label) {
            ZoneScopedN("RenderGraph::add_compute_pass");
            const u32 index = static_cast<u32>(compute_passes_.size());
            compute_passes_.emplace_back(label);
            ordered_passes_.push_back(OrderedPass{.kind = PassKind::Compute, .index = index});
            return compute_passes_.back();
        }

/// Adds copy pass using the supplied arguments and current state.
///
/// @param desc Description of the resource or operation to perform.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
void RenderGraph::add_copy_pass(const RenderGraphCopyDesc &desc) {
            ZoneScopedN("RenderGraph::add_copy_pass");
            const u32 index = static_cast<u32>(copy_passes_.size());
            copy_passes_.push_back(desc);
            ordered_passes_.push_back(OrderedPass{.kind = PassKind::Copy, .index = index});
        }

/// Marks output using the supplied arguments and current state.
///
/// @param texture Texture used or affected by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
void RenderGraph::mark_output(RenderGraphTextureHandle texture) {
            ZoneScopedN("RenderGraph::mark_output");
            if (!Foundation::iter(outputs_).any([texture](RenderGraphTextureHandle output) { return output == texture; })) {
                outputs_.push_back(texture);
            }
        }

/// Performs the texture access operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns the value produced by the operation.
/// @note This function does not throw exceptions.
[[nodiscard]] RenderGraphTextureAccess RenderGraph::texture_access(RenderGraphTextureHandle handle) const noexcept {
            ZoneScopedN("RenderGraph::texture_access");
            const TextureRecord *record = texture_record(handle);
            const PhysicalSlot *slot = physical_slot_for(handle);
            if (record == nullptr || slot == nullptr) {
                return {};
            }
            return RenderGraphTextureAccess{
                .texture = slot->texture,
                .default_view = slot->default_view,
                .format = record->format,
                .extent = record->extent,
                .current_layout = slot->mip_states.empty() ? RHI::TextureLayout::Undefined : slot->mip_states.front().layout,
            };
        }

[[nodiscard]] RenderGraphTextureAccess RenderGraph::texture_access(RenderGraphTextureHandle handle, u32 view_index) const noexcept {
            RenderGraphTextureAccess access = texture_access(handle);
            const PhysicalSlot *slot = physical_slot_for(handle);
            if (slot != nullptr && view_index < slot->layer_views.size() && slot->layer_views.size() == view_count_ && slot->layer_views[view_index]) {
                access.default_view = slot->layer_views[view_index];
                access.extent.depth_or_layers = 1;
            }
            return access;
        }

[[nodiscard]] RHI::Format RenderGraph::texture_format(RenderGraphTextureHandle handle) const noexcept {
            const TextureRecord *record = texture_record(handle);
            return record != nullptr ? record->format : RHI::Format::Undefined;
        }

[[nodiscard]] RHI::Extent3D RenderGraph::texture_extent(RenderGraphTextureHandle handle) const noexcept {
            const TextureRecord *record = texture_record(handle);
            return record != nullptr ? record->extent : RHI::Extent3D{};
        }

/// Performs the buffer access operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns the value produced by the operation.
/// @note This function does not throw exceptions.
[[nodiscard]] RenderGraphBufferAccess RenderGraph::buffer_access(RenderGraphBufferHandle handle) const noexcept {
            ZoneScopedN("RenderGraph::buffer_access");
            const BufferRecord *record = buffer_record(handle);
            return record != nullptr
                ? RenderGraphBufferAccess{.buffer = record->imported.buffer, .size = record->imported.size}
                : RenderGraphBufferAccess{};
        }


/// Compiles the supplied source or pipeline state.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `RenderGraphCompileErrorCode::UnknownTextureHandle`, `RenderGraphCompileErrorCode::UnknownBufferHandle`, `RenderGraphCompileErrorCode::InvalidBufferAccess`, `RenderGraphCompileErrorCode::IncompatibleTextureCopy`, `RenderGraphCompileErrorCode::MissingProducer`.
[[nodiscard]] RenderGraph::CompileResult RenderGraph::compile() const {
            ZoneScopedN("RenderGraph::compile");
            const usize pass_count = ordered_passes_.size();
            vector<PassUsage> usage(pass_count);
            for (usize i = 0; i < pass_count; ++i) {
                usage[i] = usage_of_ordered(ordered_passes_[i]);
            }

            if (CompileFailure failure = check_handles_exist(usage)) return std::unexpected(std::move(*failure));
            if (CompileFailure failure = check_copies()) return std::unexpected(std::move(*failure));
            if (CompileFailure failure = check_buffer_accesses()) return std::unexpected(std::move(*failure));

            auto depends_on = find_dependencies(usage);
            if (!depends_on) return std::unexpected(std::move(depends_on.error()));
            const vector<bool> live = find_live_passes(usage, *depends_on);
            return order_live_passes(std::move(usage), *depends_on, live);
        }

/// Checks that every texture and buffer the graph's outputs and passes mention was created or imported by this graph.
[[nodiscard]] RenderGraph::CompileFailure RenderGraph::check_handles_exist(const vector<PassUsage> &usage) const {
            for (RenderGraphTextureHandle output : outputs_) {
                if (texture_record(output) == nullptr) {
                    return RenderGraphCompileError{
                        .code = RenderGraphCompileErrorCode::UnknownTextureHandle,
                        .message = "Render graph marks a texture handle this graph never created or imported as output.",
                    };
                }
            }
            for (const PassUsage &pass : usage) {
                for (RenderGraphTextureHandle handle : pass.reads) {
                    if (texture_record(handle) == nullptr) {
                        return RenderGraphCompileError{
                            .code = RenderGraphCompileErrorCode::UnknownTextureHandle,
                            .message = "Render graph pass reads a texture handle this graph never created or imported.",
                        };
                    }
                }
                for (RenderGraphTextureHandle handle : pass.writes) {
                    if (texture_record(handle) == nullptr) {
                        return RenderGraphCompileError{
                            .code = RenderGraphCompileErrorCode::UnknownTextureHandle,
                            .message = "Render graph pass writes a texture handle this graph never created or imported.",
                        };
                    }
                }
                for (RenderGraphBufferHandle handle : pass.buffer_reads) {
                    if (buffer_record(handle) == nullptr) {
                        return RenderGraphCompileError{
                            .code = RenderGraphCompileErrorCode::UnknownBufferHandle,
                            .message = "Render graph pass reads a buffer handle this graph never imported.",
                        };
                    }
                }
                for (RenderGraphBufferHandle handle : pass.buffer_writes) {
                    if (buffer_record(handle) == nullptr) {
                        return RenderGraphCompileError{
                            .code = RenderGraphCompileErrorCode::UnknownBufferHandle,
                            .message = "Render graph pass writes a buffer handle this graph never imported.",
                        };
                    }
                }
            }
            return std::nullopt;
        }

/// Checks one declared buffer access: a non-empty range inside the imported buffer, stages and access flags present, and the read/write
/// flags agreeing with what the access flags imply.
[[nodiscard]] RenderGraph::CompileFailure RenderGraph::check_buffer_access(const RenderGraphBufferAccessDesc &access) const {
            const BufferRecord *record = buffer_record(access.buffer);
            const bool range_valid = record != nullptr && record->imported.size > 0 &&
                access.offset < record->imported.size &&
                (access.size == 0 || access.size <= record->imported.size - access.offset);
            constexpr RHI::AccessFlags read_mask =
                RHI::AccessFlags::IndirectCommandRead | RHI::AccessFlags::IndexRead |
                RHI::AccessFlags::VertexAttributeRead | RHI::AccessFlags::UniformRead |
                RHI::AccessFlags::ShaderRead | RHI::AccessFlags::ColorAttachmentRead |
                RHI::AccessFlags::DepthStencilAttachmentRead | RHI::AccessFlags::TransferRead |
                RHI::AccessFlags::HostRead | RHI::AccessFlags::AccelerationStructureRead |
                RHI::AccessFlags::MemoryRead;
            constexpr RHI::AccessFlags write_mask =
                RHI::AccessFlags::ShaderWrite | RHI::AccessFlags::ColorAttachmentWrite |
                RHI::AccessFlags::DepthStencilAttachmentWrite | RHI::AccessFlags::TransferWrite |
                RHI::AccessFlags::HostWrite | RHI::AccessFlags::AccelerationStructureWrite |
                RHI::AccessFlags::MemoryWrite;
            const bool mask_reads = (access.access & read_mask) != RHI::AccessFlags::None;
            const bool mask_writes = (access.access & write_mask) != RHI::AccessFlags::None;
            if ((!access.read && !access.write) || access.stages == RHI::PipelineStage::None ||
                access.access == RHI::AccessFlags::None || access.read != mask_reads ||
                access.write != mask_writes || !range_valid) {
                return RenderGraphCompileError{
                    .code = RenderGraphCompileErrorCode::InvalidBufferAccess,
                    .message = "Render graph pass declares an invalid buffer access or range.",
                };
            }
            return std::nullopt;
        }

/// Checks every buffer access that render and compute passes declare.
[[nodiscard]] RenderGraph::CompileFailure RenderGraph::check_buffer_accesses() const {
            for (const RenderGraphRenderPassBuilder &pass : render_passes_) {
                for (const RenderGraphBufferAccessDesc &access : pass.buffers_) {
                    if (CompileFailure failure = check_buffer_access(access)) return failure;
                }
            }
            for (const RenderGraphComputePassBuilder &pass : compute_passes_) {
                for (const RenderGraphBufferAccessDesc &access : pass.buffers_) {
                    if (CompileFailure failure = check_buffer_access(access)) return failure;
                }
            }
            return std::nullopt;
        }

/// Checks that each exact-copy pass copies between distinct textures of identical format, extent and sample count, with transfer usage.
[[nodiscard]] RenderGraph::CompileFailure RenderGraph::check_copies() const {
            for (const RenderGraphCopyDesc &copy : copy_passes_) {
                const TextureRecord *source = texture_record(copy.source);
                const TextureRecord *destination = texture_record(copy.destination);
                const bool distinct_backing = source != nullptr && destination != nullptr && copy.source != copy.destination &&
                    (source->is_transient || destination->is_transient ||
                     source->imported.texture != destination->imported.texture);
                const bool compatible = distinct_backing && source->format == destination->format &&
                    source->extent.width == destination->extent.width &&
                    source->extent.height == destination->extent.height && source->extent.depth_or_layers == 1 &&
                    destination->extent.depth_or_layers == 1 && source->mip_levels == 1 && destination->mip_levels == 1 &&
                    source->samples == destination->samples &&
                    (source->usage & RHI::TextureUsage::TransferSrc) != RHI::TextureUsage::None &&
                    (destination->usage & RHI::TextureUsage::TransferDst) != RHI::TextureUsage::None;
                if (!compatible) {
                    return RenderGraphCompileError{
                        .code = RenderGraphCompileErrorCode::IncompatibleTextureCopy,
                        .message = "Render graph exact-copy pass requires distinct single-mip/single-layer textures with identical format, extent, and sample count plus TransferSrc/TransferDst usage.",
                    };
                }
            }
            return std::nullopt;
        }

/// For each pass (in declared order) the earlier passes it must run after: whoever last wrote a texture or buffer it reads, and whoever last
/// wrote one it overwrites. Fails when a pass reads a transient texture before anything wrote it.
[[nodiscard]] expected<vector<vector<u32>>, RenderGraphCompileError> RenderGraph::find_dependencies(const vector<PassUsage> &usage) const {
            const usize pass_count = usage.size();
            vector<i64> last_writer(textures_.size(), -1);
            vector<i64> last_buffer_writer(buffers_.size(), -1);
            vector<vector<u32>> depends_on(pass_count);
            for (usize i = 0; i < pass_count; ++i) {
                for (RenderGraphTextureHandle read : usage[i].reads) {
                    if (read.index < last_writer.size() && last_writer[read.index] >= 0) {
                        depends_on[i].push_back(static_cast<u32>(last_writer[read.index]));
                        continue;
                    }
                    const TextureRecord *record = texture_record(read);
                    const bool same_pass_write = Foundation::iter(usage[i].writes).any(
                        [read](RenderGraphTextureHandle write) { return write == read; });
                    if (record != nullptr && record->is_transient && !same_pass_write) {
                        UString message{"Render graph pass reads transient texture '"_ustr};
                        message.append(record->label);
                        message.append("' before any earlier pass wrote it."_ustr);
                        return std::unexpected(RenderGraphCompileError{
                            .code = RenderGraphCompileErrorCode::MissingProducer,
                            .message = std::move(message),
                        });
                    }
                }
                for (RenderGraphTextureHandle write : usage[i].writes) {
                    if (write.index < last_writer.size() && last_writer[write.index] >= 0 &&
                        static_cast<usize>(last_writer[write.index]) != i) {
                        depends_on[i].push_back(static_cast<u32>(last_writer[write.index]));
                    }
                    if (write.index < last_writer.size()) {
                        last_writer[write.index] = static_cast<i64>(i);
                    }
                }
                for (RenderGraphBufferHandle read : usage[i].buffer_reads) {
                    if (read.index < last_buffer_writer.size() && last_buffer_writer[read.index] >= 0) {
                        depends_on[i].push_back(static_cast<u32>(last_buffer_writer[read.index]));
                    }
                }
                for (RenderGraphBufferHandle write : usage[i].buffer_writes) {
                    if (write.index < last_buffer_writer.size() && last_buffer_writer[write.index] >= 0 &&
                        static_cast<usize>(last_buffer_writer[write.index]) != i) {
                        depends_on[i].push_back(static_cast<u32>(last_buffer_writer[write.index]));
                    }
                    if (write.index < last_buffer_writer.size()) {
                        last_buffer_writer[write.index] = static_cast<i64>(i);
                    }
                }
            }
            return depends_on;
        }

/// The passes that matter: those writing a graph output or marked always-live, and everything they depend on.
[[nodiscard]] vector<bool> RenderGraph::find_live_passes(const vector<PassUsage> &usage, const vector<vector<u32>> &depends_on) const {
            const usize pass_count = usage.size();
            vector<bool> live(pass_count, false);
            vector<u32> pending;
            for (usize i = 0; i < pass_count; ++i) {
                const bool writes_output = Foundation::iter(usage[i].writes).any([this](RenderGraphTextureHandle write) {
                    return Foundation::iter(outputs_).any(
                        [write](RenderGraphTextureHandle output) { return output == write; });
                });
                if ((writes_output || usage[i].always_live) && !live[i]) {
                    live[i] = true;
                    pending.push_back(static_cast<u32>(i));
                }
            }
            while (!pending.empty()) {
                const u32 i = pending.back();
                pending.pop_back();
                for (u32 dependency : depends_on[i]) {
                    if (!live[dependency]) {
                        live[dependency] = true;
                        pending.push_back(dependency);
                    }
                }
            }
            return live;
        }

/// Orders the live passes: Kahn's algorithm that takes the lowest declared index first, so passes keep their declared order wherever
/// dependencies allow; anything left over (a cycle) is appended in declared order. Also computes each pass's level.
[[nodiscard]] RenderGraph::CompiledPlan RenderGraph::order_live_passes(vector<PassUsage> usage, const vector<vector<u32>> &depends_on,
                                                                       const vector<bool> &live) const {
            const usize pass_count = usage.size();
            vector<u32> in_degree(pass_count, 0);
            vector<vector<u32>> dependents(pass_count);
            for (usize i = 0; i < pass_count; ++i) {
                if (!live[i]) {
                    continue;
                }
                for (u32 dependency : depends_on[i]) {
                    if (live[dependency]) {
                        dependents[dependency].push_back(static_cast<u32>(i));
                        ++in_degree[i];
                    }
                }
            }

            // With async compute allowed, the passes that feed a compute pass asking for it (and those passes) are ordered ahead of the rest, so the
            // graphics passes that do not depend on the async work come after the point where it can start and can run beside it. Without a candidate
            // every pass has the same priority and the order is the declared one.
            vector<u8> late(pass_count, 0);
            if (async_compute_enabled_) {
                vector<u32> feed;
                vector<u8> in_feed(pass_count, 0);
                for (usize i = 0; i < pass_count; ++i) {
                    if (live[i] && can_run_async(ordered_passes_[i], usage[i])) {
                        in_feed[i] = 1;
                        feed.push_back(static_cast<u32>(i));
                    }
                }
                if (!feed.empty()) {
                    while (!feed.empty()) {
                        const u32 i = feed.back();
                        feed.pop_back();
                        for (u32 dependency : depends_on[i]) {
                            if (live[dependency] && !in_feed[dependency]) {
                                in_feed[dependency] = 1;
                                feed.push_back(dependency);
                            }
                        }
                    }
                    for (usize i = 0; i < pass_count; ++i) {
                        late[i] = in_feed[i] ? 0 : 1;
                    }
                }
            }
            // Heap key: priority in the high half, declared index in the low half.
            vector<u64> ready;
            const auto push_ready = [&ready, &late](u32 index) {
                ready.push_back((static_cast<u64>(late[index]) << 32) | index);
                std::push_heap(ready.begin(), ready.end(), std::greater<>());
            };
            for (usize i = 0; i < pass_count; ++i) {
                if (live[i] && in_degree[i] == 0) {
                    push_ready(static_cast<u32>(i));
                }
            }

            vector<bool> scheduled(pass_count, false);
            vector<OrderedPass> order;
            vector<u32> order_original_index;
            order.reserve(pass_count);
            order_original_index.reserve(pass_count);
            while (!ready.empty()) {
                std::pop_heap(ready.begin(), ready.end(), std::greater<>());
                const u32 i = static_cast<u32>(ready.back() & 0xffffffffu);
                ready.pop_back();
                scheduled[i] = true;
                order.push_back(ordered_passes_[i]);
                order_original_index.push_back(i);
                for (u32 dependent : dependents[i]) {
                    if (--in_degree[dependent] == 0) {
                        push_ready(dependent);
                    }
                }
            }
            for (usize i = 0; i < pass_count; ++i) {
                if (live[i] && !scheduled[i]) {
                    order.push_back(ordered_passes_[i]);
                    order_original_index.push_back(static_cast<u32>(i));
                }
            }

            vector<PassUsage> usage_by_order_position(order.size());
            for (usize i = 0; i < order.size(); ++i) {
                usage_by_order_position[i] = std::move(usage[order_original_index[i]]);
            }
            vector<u32> levels = compute_levels_from_usage(usage_by_order_position);
            return CompiledPlan{.order = std::move(order), .levels = std::move(levels)};
        }


/// Executes the requested work.
///
/// @param device Device used or affected by the operation.
/// @param encoder `encoder` value used by the operation.
/// @param timestamp_query_set `timestamp_query_set` value used by the operation.
/// @param out_pass_timings `out_pass_timings` value used by the operation.
/// @param out_cpu_pass_timings `out_cpu_pass_timings` value used by the operation.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
[[nodiscard]] Core::RendererResult RenderGraph::execute(RHI::RhiDevice &device, RHI::CommandEncoder &encoder,
                                                         RHI::QuerySetHandle timestamp_query_set,
                                                         vector<GpuPassTiming> *out_pass_timings,
                                                         vector<CpuPassTiming> *out_cpu_pass_timings) {
            ZoneScopedN("RenderGraph::execute");


            CompileResult compiled = compile();
            if (!compiled.has_value()) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    compiled.error().message.cpp_string());
            }
            const vector<OrderedPass> &execution_order = compiled->order;
            if (Core::RendererResult created = create_transient_resources(device, execution_order); !created.has_value()) {
                destroy_transient_resources(device);
                return created;
            }

            const bool timing_enabled = static_cast<bool>(timestamp_query_set) && out_pass_timings != nullptr;
            if (timing_enabled) {
                out_pass_timings->clear();
                out_pass_timings->reserve(execution_order.size());
                encoder.reset_query_set(timestamp_query_set, 0, static_cast<u32>(execution_order.size() * 2));
            }
            const bool cpu_timing_enabled = out_cpu_pass_timings != nullptr;
            if (cpu_timing_enabled) {
                out_cpu_pass_timings->clear();
                out_cpu_pass_timings->reserve(execution_order.size());
            }

            for (usize i = 0; i < execution_order.size(); ++i) {
                GpuPassTiming gpu_timing{};
                CpuPassTiming cpu_timing{};
                Core::RendererResult result =
                    execute_one_pass(encoder, execution_order[i], static_cast<u32>(i * 2), timestamp_query_set,
                                     timing_enabled, cpu_timing_enabled, timing_enabled ? &gpu_timing : nullptr,
                                     cpu_timing_enabled ? &cpu_timing : nullptr);
                if (!result.has_value()) {
                    destroy_transient_resources(device);
                    return result;
                }
                if (cpu_timing_enabled) {
                    out_cpu_pass_timings->push_back(std::move(cpu_timing));
                }
                if (timing_enabled) {
                    out_pass_timings->push_back(std::move(gpu_timing));
                }
            }

            Core::RendererResult final_transitions = transition_to_final_states(encoder);
            if (!final_transitions.has_value()) {
                destroy_transient_resources(device);
            }
            return final_transitions;
        }

/// Executes one pass.
///
/// @param encoder `encoder` value used by the operation.
/// @param ordered `ordered` value used by the operation.
/// @param begin_query_index Zero-based index of the target element or entry.
/// @param timestamp_query_set `timestamp_query_set` value used by the operation.
/// @param timing_enabled `timing_enabled` value used by the operation.
/// @param cpu_timing_enabled `cpu_timing_enabled` value used by the operation.
/// @param out_gpu_timing `out_gpu_timing` value used by the operation.
/// @param out_cpu_timing `out_cpu_timing` value used by the operation.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
vector<RenderGraph::PassExecutionInfo> RenderGraph::execution_plan() const {
    vector<PassExecutionInfo> out;
    const CompileResult compiled = compile();
    if (!compiled.has_value()) {
        return out;
    }
    const vector<u32> levels = compute_execution_levels(compiled->order);
    out.reserve(compiled->order.size());
    for (usize i = 0; i < compiled->order.size(); ++i) {
        const OrderedPass &ordered = compiled->order[i];
        UString label;
        switch (ordered.kind) {
            case PassKind::Render: label = render_passes_[ordered.index].label_; break;
            case PassKind::Compute: label = compute_passes_[ordered.index].label_; break;
            case PassKind::Blit: label = blit_passes_[ordered.index].label; break;
            case PassKind::Copy: label = copy_passes_[ordered.index].label; break;
        }
        out.push_back(PassExecutionInfo{.label = std::move(label), .level = levels[i]});
    }
    return out;
}

[[nodiscard]] Core::RendererResult RenderGraph::execute_one_pass(RHI::CommandEncoder &encoder, const OrderedPass &ordered,
                                                                   u32 begin_query_index, RHI::QuerySetHandle timestamp_query_set,
                                                                   bool timing_enabled, bool cpu_timing_enabled,
                                                                   GpuPassTiming *out_gpu_timing, CpuPassTiming *out_cpu_timing) {
            ZoneScopedN("RenderGraph::execute_one_pass");
            if (timing_enabled) {
                encoder.write_timestamp(RHI::PipelineStage::AllCommands, timestamp_query_set, begin_query_index);
            }
            const CpuClock::time_point cpu_begin = cpu_timing_enabled ? CpuClock::now() : CpuClock::time_point{};
            Core::RendererResult result = {};
            const UString *label = &render_graph_copy_label;
            switch (ordered.kind) {
                case PassKind::Render: {
                    RenderGraphRenderPassBuilder &pass = render_passes_[ordered.index];
                    label = &pass.label_;
                    result = with_debug_group(encoder, *label, [&]() {
                        return execute_render_pass(encoder, pass);
                    });
                    break;
                }
                case PassKind::Blit: {
                    const RenderGraphBlitDesc &pass = blit_passes_[ordered.index];
                    label = pass.label.empty() ? &render_graph_blit_label : &pass.label;
                    result = with_debug_group(encoder, *label, [&]() {
                        return execute_blit_pass(encoder, pass);
                    });
                    break;
                }
                case PassKind::Compute: {
                    RenderGraphComputePassBuilder &pass = compute_passes_[ordered.index];
                    label = &pass.label_;
                    result = with_debug_group(encoder, *label, [&]() {
                        return execute_compute_pass(encoder, pass);
                    });
                    break;
                }
                case PassKind::Copy: {
                    const RenderGraphCopyDesc &pass = copy_passes_[ordered.index];
                    label = pass.label.empty() ? &render_graph_copy_label : &pass.label;
                    result = with_debug_group(encoder, *label, [&]() {
                        return execute_copy_pass(encoder, pass);
                    });
                    break;
                }
            }
            if (!label->empty()) {
                ZoneText(label->data(), label->byte_size());
            }
            if (!result.has_value()) {
                return result;
            }
            if (out_cpu_timing != nullptr) {
                const f64 ms = std::chrono::duration<f64, std::milli>(CpuClock::now() - cpu_begin).count();
                *out_cpu_timing = CpuPassTiming{.label = *label, .duration_ms = ms};
            }
            if (timing_enabled) {
                const u32 end_query_index = begin_query_index + 1;
                encoder.write_timestamp(RHI::PipelineStage::AllCommands, timestamp_query_set, end_query_index);
                if (out_gpu_timing != nullptr) {
                    *out_gpu_timing = GpuPassTiming{
                        .label = *label,
                        .begin_query_index = begin_query_index,
                        .end_query_index = end_query_index,
                    };
                }
            }
            return {};
        }

/// Computes execution levels using the supplied arguments and current state.
///
/// @param execution_order `execution_order` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] vector<u32> RenderGraph::compute_execution_levels(const vector<OrderedPass> &execution_order) const {
            ZoneScopedN("RenderGraph::compute_execution_levels");
            vector<PassUsage> usage(execution_order.size());
            for (usize i = 0; i < execution_order.size(); ++i) {
                usage[i] = usage_of_ordered(execution_order[i]);
            }
            return compute_levels_from_usage(usage);
        }


/// Computes levels from usage using the supplied arguments and current state.
///
/// @param usage_by_position `usage_by_position` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] vector<u32> RenderGraph::compute_levels_from_usage(const vector<PassUsage> &usage_by_position, vector<vector<u32>> *deps) const {
            ZoneScopedN("RenderGraph::compute_levels_from_usage");
            const usize count = usage_by_position.size();
            if (deps != nullptr) {
                deps->assign(count, {});
            }
            const usize logical_key_offset = physical_slots_.size();
            // Per texture (physical slot, or logical texture when it has none): the last pass that wrote it, and the passes that have
            // only read it since. A reader waits for the writer; a writer waits for the writer and every reader since (RAW, WAW, WAR).
            // Two readers do not wait for each other.
            struct Track {
                i64 writer = -1;
                vector<i64> readers;
            };
            vector<Track> tracks(physical_slots_.size() + textures_.size());
            vector<i64> last_buffer_touch_pos(buffers_.size(), -1);
            const auto touch_key = [this, logical_key_offset](RenderGraphTextureHandle handle) -> usize {
                const TextureRecord *record = texture_record(handle);
                if (record == nullptr) {
                    return std::numeric_limits<usize>::max();
                }
                if (record->physical_slot < physical_slots_.size()) {
                    return record->physical_slot;
                }
                return logical_key_offset + handle.index;
            };
            vector<u32> level(count, 0);
            for (usize i = 0; i < count; ++i) {
                const PassUsage &usage = usage_by_position[i];
                const auto is_written = [&usage](RenderGraphTextureHandle handle) {
                    return std::find(usage.writes.begin(), usage.writes.end(), handle) != usage.writes.end();
                };
                u32 pass_level = 0;
                const auto after = [&](i64 toucher) {
                    if (toucher >= 0) {
                        pass_level = std::max(pass_level, level[static_cast<usize>(toucher)] + 1);
                        if (deps != nullptr) {
                            vector<u32> &mine = (*deps)[i];
                            if (std::find(mine.begin(), mine.end(), static_cast<u32>(toucher)) == mine.end()) {
                                mine.push_back(static_cast<u32>(toucher));
                            }
                        }
                    }
                };
                for (RenderGraphTextureHandle handle : usage.reads) {
                    const usize key = touch_key(handle);
                    if (key >= tracks.size()) {
                        continue;
                    }
                    after(tracks[key].writer);
                    if (!usage.shareable_reads || is_written(handle)) {
                        for (i64 reader : tracks[key].readers) {
                            after(reader);
                        }
                    }
                }
                for (RenderGraphTextureHandle handle : usage.writes) {
                    const usize key = touch_key(handle);
                    if (key >= tracks.size()) {
                        continue;
                    }
                    after(tracks[key].writer);
                    for (i64 reader : tracks[key].readers) {
                        after(reader);
                    }
                }
                for (const vector<RenderGraphBufferHandle> *handles : {
                         &usage.buffer_reads, &usage.buffer_writes}) {
                    for (RenderGraphBufferHandle handle : *handles) {
                        if (handle.index < last_buffer_touch_pos.size()) {
                            after(last_buffer_touch_pos[handle.index]);
                        }
                    }
                }
                level[i] = pass_level;
                for (RenderGraphTextureHandle handle : usage.reads) {
                    const usize key = touch_key(handle);
                    if (key >= tracks.size()) {
                        continue;
                    }
                    if (usage.shareable_reads && !is_written(handle)) {
                        tracks[key].readers.push_back(static_cast<i64>(i));
                    } else {
                        // A read that cannot be shared is ordered like a write.
                        tracks[key].writer = static_cast<i64>(i);
                        tracks[key].readers.clear();
                    }
                }
                for (RenderGraphTextureHandle handle : usage.writes) {
                    const usize key = touch_key(handle);
                    if (key < tracks.size()) {
                        tracks[key].writer = static_cast<i64>(i);
                        tracks[key].readers.clear();
                    }
                }
                for (const vector<RenderGraphBufferHandle> *handles : {
                         &usage.buffer_reads, &usage.buffer_writes}) {
                    for (RenderGraphBufferHandle handle : *handles) {
                        if (handle.index < last_buffer_touch_pos.size()) {
                            last_buffer_touch_pos[handle.index] = static_cast<i64>(i);
                        }
                    }
                }
            }
            return level;
        }

[[nodiscard]] bool RenderGraph::can_run_async(const OrderedPass &ordered, const PassUsage &usage) const {
            if (ordered.kind != PassKind::Compute) {
                return false;
            }
            const RenderGraphComputePassBuilder &pass = compute_passes_[ordered.index];
            if (!pass.async_compute_ || pass.raw_encoder_) {
                return false;
            }
            const auto shareable = [this](RenderGraphTextureHandle handle) {
                const TextureRecord *record = texture_record(handle);
                if (record == nullptr || !(record->is_transient || record->imported.concurrent_queues)) {
                    return false;
                }
                if (async_needs_universal_layouts_) {
                    constexpr RHI::TextureUsage attachment = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::DepthStencilAttachment;
                    if ((record->usage & attachment) != RHI::TextureUsage::None) {
                        return false;
                    }
                }
                return true;
            };
            return std::all_of(usage.reads.begin(), usage.reads.end(), shareable) &&
                   std::all_of(usage.writes.begin(), usage.writes.end(), shareable);
        }

[[nodiscard]] vector<u8> RenderGraph::plan_async_queues(const vector<OrderedPass> &order, const vector<PassUsage> &usage) const {
            const usize count = order.size();
            vector<u8> queue(count, 0);
            vector<usize> candidates;
            for (usize i = 0; i < count; ++i) {
                if (can_run_async(order[i], usage[i])) {
                    queue[i] = 1;
                    candidates.push_back(i);
                }
            }
            if (candidates.empty()) {
                return queue;
            }
            // A pass only gains from the compute queue when something on the graphics queue can run beside it: some pass that neither feeds it nor
            // needs its results. Closure of "runs after" per pass, as bit sets.
            vector<vector<u32>> deps;
            (void)compute_levels_from_usage(usage, &deps);
            const usize words = (count + 63) / 64;
            vector<vector<u64>> ancestors(count, vector<u64>(words, 0));
            for (usize i = 0; i < count; ++i) {
                for (const u32 dependency : deps[i]) {
                    ancestors[i][dependency / 64] |= u64{1} << (dependency % 64);
                    for (usize w = 0; w < words; ++w) {
                        ancestors[i][w] |= ancestors[dependency][w];
                    }
                }
            }
            const auto related = [&](usize a, usize b) {
                return ((ancestors[a][b / 64] >> (b % 64)) & 1u) != 0 || ((ancestors[b][a / 64] >> (a % 64)) & 1u) != 0;
            };
            bool any = false;
            for (const usize a : candidates) {
                bool overlaps = false;
                for (usize g = 0; g < count && !overlaps; ++g) {
                    overlaps = g != a && queue[g] == 0 && order[g].kind != PassKind::Copy && !related(a, g);
                }
                if (!overlaps) {
                    queue[a] = 2; // marked for demotion below, so every candidate is judged against the same set of graphics passes
                } else {
                    any = true;
                }
            }
            for (u8 &q : queue) {
                q = q == 1 ? u8{1} : u8{0};
            }
            if (!any) {
                std::fill(queue.begin(), queue.end(), u8{0});
            }
            return queue;
        }

/// Executes parallel.
///
/// @param device Device used or affected by the operation.
/// @param primary_encoder `primary_encoder` value used by the operation.
/// @param queue Queue used or affected by the operation.
/// @param out_command_buffers Buffer used or affected by the operation.
/// @param timestamp_query_set `timestamp_query_set` value used by the operation.
/// @param out_pass_timings `out_pass_timings` value used by the operation.
/// @param out_cpu_pass_timings `out_cpu_pass_timings` value used by the operation.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
[[nodiscard]] Core::RendererResult RenderGraph::execute_parallel(RHI::RhiDevice &device,
                                                                   unique_ptr<RHI::CommandEncoder> primary_encoder,
                                                                   RHI::QueueLane queue,
                                                                   vector<RHI::CommandBufferHandle> &out_command_buffers,
                                                                   RHI::QuerySetHandle timestamp_query_set,
                                                                   vector<GpuPassTiming> *out_pass_timings,
                                                                   vector<CpuPassTiming> *out_cpu_pass_timings,
                                                                   RenderGraphMultiQueue *multi_queue) {
            ZoneScopedN("RenderGraph::execute_parallel");
            if (multi_queue != nullptr) {
                multi_queue->submissions.clear();
                multi_queue->async_compute_passes = 0;
                multi_queue->advanced_sync = false;
            }
            // Command buffers already in the list when the call began (uploads other features recorded): they go in the frame's first submission.
            const usize prior_command_buffers = out_command_buffers.size();


            auto fail = [&](Core::RendererResult result) {
                for (RHI::CommandBufferHandle handle : out_command_buffers) {
                    device.destroy_command_buffer(handle);
                }
                out_command_buffers.clear();
                destroy_transient_resources(device);
                return result;
            };

            CompileResult compiled = [&] {
                ZoneScopedN("RenderGraph::compile");
                return compile();
            }();
            if (!compiled.has_value()) {
                return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                         compiled.error().message.cpp_string()));
            }
            const vector<OrderedPass> &execution_order = compiled->order;

            // Which passes go to the async compute queue. Not with GPU timestamps (one query pool, reset on the graphics queue), with one worker
            // (the split records per queue on the scheduler), or without somewhere to put the timeline semaphores.
            vector<u8> pass_queue;
            bool multi_active = false;
            if (multi_queue != nullptr && multi_queue->sync != nullptr && multi_queue->sync->graphics && multi_queue->sync->compute &&
                async_compute_enabled_ && execution_order.size() >= 2 && Async::Scheduler::worker_count() > 1 &&
                !(static_cast<bool>(timestamp_query_set) && out_pass_timings != nullptr)) {
                vector<PassUsage> usage(execution_order.size());
                for (usize i = 0; i < execution_order.size(); ++i) {
                    usage[i] = usage_of_ordered(execution_order[i]);
                }
                pass_queue = plan_async_queues(execution_order, usage);
                multi_active = std::any_of(pass_queue.begin(), pass_queue.end(), [](u8 q) { return q != 0; });
                if (multi_active) {
                    for (usize i = 0; i < execution_order.size(); ++i) {
                        if (pass_queue[i] == 0) {
                            continue;
                        }
                        for (const vector<RenderGraphTextureHandle> *handles : {&usage[i].reads, &usage[i].writes}) {
                            for (RenderGraphTextureHandle handle : *handles) {
                                if (TextureRecord *record = texture_record(handle); record != nullptr && record->is_transient) {
                                    record->shared_across_queues = true;
                                }
                            }
                        }
                    }
                }
            }

            Core::RendererResult created = [&] {
                ZoneScopedN("RenderGraph::create_transient_resources");
                return create_transient_resources(device, execution_order);
            }();
            if (!created.has_value()) {
                return fail(created);
            }

            const bool timing_enabled = static_cast<bool>(timestamp_query_set) && out_pass_timings != nullptr;
            const bool cpu_timing_enabled = out_cpu_pass_timings != nullptr;
            if (timing_enabled) {
                out_pass_timings->assign(execution_order.size(), GpuPassTiming{});
            }
            if (cpu_timing_enabled) {
                out_cpu_pass_timings->assign(execution_order.size(), CpuPassTiming{});
            }


            if (timing_enabled) {
                primary_encoder->reset_query_set(timestamp_query_set, 0, static_cast<u32>(execution_order.size() * 2));
            }


            if (!multi_active && (execution_order.size() < 2 || Async::Scheduler::worker_count() <= 1)) {
                {
                    ZoneScopedN("RenderGraph::execute_serial_passes");
                    for (usize i = 0; i < execution_order.size(); ++i) {
                        Core::RendererResult result = execute_one_pass(
                            *primary_encoder, execution_order[i], static_cast<u32>(i * 2), timestamp_query_set, timing_enabled,
                            cpu_timing_enabled, timing_enabled ? &(*out_pass_timings)[i] : nullptr,
                            cpu_timing_enabled ? &(*out_cpu_pass_timings)[i] : nullptr);
                        if (!result.has_value()) {
                            return fail(result);
                        }
                    }
                }
                Core::RendererResult final_transitions = transition_to_final_states(*primary_encoder);
                if (!final_transitions.has_value()) {
                    return fail(final_transitions);
                }
                auto finished = primary_encoder->finish();
                if (!finished) {
                    return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                             "execute_parallel: failed to finish command encoder."));
                }
                out_command_buffers.push_back(*finished);
                return {};
            }

            {
                auto finished_primary = primary_encoder->finish();
                if (!finished_primary) {
                    return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                             "execute_parallel: failed to finish the primary command encoder."));
                }
                out_command_buffers.push_back(*finished_primary);
            }


            // Levels, and for a split frame the hazards between passes (with the physical slots now assigned): a pass on one queue waits for the
            // passes it depends on that ran on the other.
            vector<vector<u32>> pass_dependencies;
            vector<u32> levels;
            if (multi_active) {
                vector<PassUsage> usage(execution_order.size());
                for (usize i = 0; i < execution_order.size(); ++i) {
                    usage[i] = usage_of_ordered(execution_order[i]);
                }
                levels = compute_levels_from_usage(usage, &pass_dependencies);
            } else {
                levels = compute_execution_levels(execution_order);
            }
            u32 max_level = 0;
            for (u32 l : levels) {
                max_level = std::max(max_level, l);
            }
            vector<vector<usize>> positions_by_level(static_cast<usize>(max_level) + 1);
            for (usize i = 0; i < execution_order.size(); ++i) {
                positions_by_level[levels[i]].push_back(i);
            }

            // Records the passes at `positions` (one level, one queue) into command buffers appended to `out_command_buffers`: one encoder when
            // there is a single pass, otherwise groups of passes recorded in parallel on the scheduler.
            const auto record_level = [&](const vector<usize> &positions, RHI::QueueLane lane) -> Core::RendererResult {
                if (positions.size() == 1) {
                    const usize i = positions.front();
                    auto encoder = device.create_command_encoder(RHI::CommandEncoderDesc{.queue = lane, .label = "render graph pass"});
                    if (!encoder) {
                        return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                                 "execute_parallel: failed to create command encoder."));
                    }
                    Core::RendererResult result = execute_one_pass(
                        **encoder, execution_order[i], static_cast<u32>(i * 2), timestamp_query_set, timing_enabled,
                        cpu_timing_enabled, timing_enabled ? &(*out_pass_timings)[i] : nullptr,
                        cpu_timing_enabled ? &(*out_cpu_pass_timings)[i] : nullptr);
                    if (!result.has_value()) {
                        return fail(result);
                    }
                    auto finished = (*encoder)->finish();
                    if (!finished) {
                        return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                                 "execute_parallel: failed to finish command encoder."));
                    }
                    out_command_buffers.push_back(*finished);
                    return {};
                }

                // Textures that several passes of this level only read: put them in the union of those passes' read states now, in a command
                // buffer that runs before the level's, so the passes (recorded concurrently) find them ready and change nothing.
                {
                    struct SharedRead {
                        RenderGraphTextureHandle texture{};
                        usize passes = 0;
                        usize last_pass = ~usize{0};
                        RHI::PipelineStage stages{};
                        RHI::AccessFlags access{};
                    };
                    vector<SharedRead> shared;
                    // Texture handles are dense indices, so `shared_slot[texture.index]` finds a texture's entry in O(1).
                    constexpr u32 no_slot = ~0u;
                    vector<u32> shared_slot;
                    const auto shared_entry = [&](RenderGraphTextureHandle texture) -> SharedRead * {
                        if (texture.index >= shared_slot.size() || shared_slot[texture.index] == no_slot) {
                            return nullptr;
                        }
                        return &shared[shared_slot[texture.index]];
                    };
                    for (usize i : positions) {
                        if (execution_order[i].kind != PassKind::Render) {
                            continue;
                        }
                        const RenderGraphRenderPassBuilder &pass = render_passes_[execution_order[i].index];
                        for (const RenderGraphSampledTextureReadDesc &read : pass.sampled_texture_reads_) {
                            SharedRead *entry = shared_entry(read.texture);
                            if (entry == nullptr) {
                                if (read.texture.index >= shared_slot.size()) {
                                    shared_slot.resize(read.texture.index + 1, no_slot);
                                }
                                shared_slot[read.texture.index] = static_cast<u32>(shared.size());
                                shared.push_back(SharedRead{.texture = read.texture});
                                entry = &shared.back();
                            }
                            // A pass counts once per texture however many times it samples it; passes are visited one at a time.
                            if (entry->last_pass != i) {
                                entry->last_pass = i;
                                ++entry->passes;
                            }
                            entry->stages = entry->stages | read.stages;
                            entry->access = entry->access | read.access;
                        }
                    }
                    const bool any_shared = std::any_of(shared.begin(), shared.end(), [](const SharedRead &s) { return s.passes > 1; });
                    if (any_shared) {
                        auto prologue = device.create_command_encoder(RHI::CommandEncoderDesc{.queue = lane, .label = "render graph shared reads"});
                        if (!prologue) {
                            return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                                     "execute_parallel: failed to create the shared-read command encoder."));
                        }
                        for (usize i : positions) {
                            if (execution_order[i].kind != PassKind::Render) {
                                continue;
                            }
                            for (const RenderGraphSampledTextureReadDesc &read : render_passes_[execution_order[i].index].sampled_texture_reads_) {
                                const SharedRead *entry = shared_entry(read.texture);
                                if (entry == nullptr || entry->passes < 2) {
                                    continue;
                                }
                                if (Core::RendererResult moved = transition_texture(**prologue, read.texture, RHI::TextureLayout::ShaderReadOnly,
                                                                                    entry->stages, entry->access, read.subresources);
                                    !moved.has_value()) {
                                    return fail(moved);
                                }
                            }
                        }
                        auto finished_prologue = (*prologue)->finish();
                        if (!finished_prologue) {
                            return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                                     "execute_parallel: failed to finish the shared-read command encoder."));
                        }
                        out_command_buffers.push_back(*finished_prologue);
                    }
                }

                struct LevelPassGroup {
                    Core::RendererResult status{};
                    RHI::CommandBufferHandle command_buffer{};
                    unique_ptr<RHI::CommandEncoder> encoder;
                    usize begin = 0;
                    usize end = 0;
                };


                const usize worker_count = std::max<usize>(1, Async::Scheduler::worker_count());
                const usize group_count = std::min(positions.size(), worker_count);
                vector<LevelPassGroup> groups(group_count);
                {
                    const usize base = positions.size() / group_count;
                    const usize remainder = positions.size() % group_count;
                    usize cursor = 0;
                    for (usize g = 0; g < group_count; ++g) {
                        const usize count = base + (g < remainder ? 1 : 0);
                        groups[g].begin = cursor;
                        groups[g].end = cursor + count;
                        cursor += count;
                    }
                }


                {
                    ZoneScopedN("RenderGraph::create_level_encoders");
                    for (LevelPassGroup &group : groups) {
                        auto encoder = device.create_command_encoder(
                            RHI::CommandEncoderDesc{.queue = lane, .label = "render graph pass (parallel)"});
                        if (!encoder) {
                            return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                                     "execute_parallel: failed to create command encoder."));
                        }
                        group.encoder = std::move(*encoder);
                    }
                }

                {
                    ZoneScopedN("RenderGraph::execute_level_tasks");
                    vector<Async::TaskHandle<void>> tasks;
                    tasks.reserve(groups.size());
                    for (usize g = 0; g < groups.size(); ++g) {
                        tasks.push_back(Async::Scheduler::spawn([this, &execution_order, &positions, &groups, g,
                                                                  timestamp_query_set, timing_enabled, cpu_timing_enabled,
                                                                  out_pass_timings, out_cpu_pass_timings]() {
                            LevelPassGroup &group = groups[g];
                            RHI::CommandEncoder &encoder = *group.encoder;
                            for (usize slot = group.begin; slot < group.end; ++slot) {
                                const usize i = positions[slot];
                                Core::RendererResult result = execute_one_pass(
                                    encoder, execution_order[i], static_cast<u32>(i * 2), timestamp_query_set, timing_enabled,
                                    cpu_timing_enabled, timing_enabled ? &(*out_pass_timings)[i] : nullptr,
                                    cpu_timing_enabled ? &(*out_cpu_pass_timings)[i] : nullptr);
                                if (!result.has_value()) {
                                    group.status = result;
                                    return;
                                }
                            }
                            auto finished = encoder.finish();
                            if (!finished) {
                                group.status = Core::graphics_backend_error(
                                    Core::GraphicsBackendErrorCode::OperationFailed,
                                    "execute_parallel: failed to finish command encoder: " + finished.error().message);
                                return;
                            }
                            group.command_buffer = *finished;
                        }));
                    }
                    for (const Async::TaskHandle<void> &task : tasks) {
                        task.wait();
                    }
                }

                Core::RendererResult first_error{};
                bool has_error = false;
                for (LevelPassGroup &group : groups) {
                    if (!group.status.has_value()) {
                        if (!has_error) {
                            first_error = group.status;
                            has_error = true;
                        }
                        continue;
                    }
                    out_command_buffers.push_back(group.command_buffer);
                }
                if (has_error) {
                    return fail(first_error);
                }
                return {};
            };

            // Command buffers of a split frame with the queue and level each belongs to. Level `max_level + 1` is the final transitions.
            struct RecordedBuffer {
                RHI::CommandBufferHandle command_buffer{};
                u8 queue = 0;
                u32 level = 0;
            };
            vector<RecordedBuffer> recorded;
            const usize frame_prefix = out_command_buffers.size(); // prior buffers + the primary encoder's: the frame's first submission
            constexpr RHI::QueueLane compute_lane{RHI::QueueClass::Compute, 0};

            for (u32 level = 0; level < positions_by_level.size(); ++level) {
                const vector<usize> &positions = positions_by_level[level];
                if (positions.empty()) {
                    continue;
                }
                if (!multi_active) {
                    if (Core::RendererResult result = record_level(positions, queue); !result.has_value()) {
                        return result;
                    }
                    continue;
                }
                vector<usize> per_queue[2];
                for (const usize position : positions) {
                    per_queue[pass_queue[position] != 0 ? 1 : 0].push_back(position);
                }
                for (u8 q = 0; q < 2; ++q) {
                    if (per_queue[q].empty()) {
                        continue;
                    }
                    const usize before = out_command_buffers.size();
                    if (Core::RendererResult result = record_level(per_queue[q], q == 0 ? queue : compute_lane); !result.has_value()) {
                        return result;
                    }
                    for (usize b = before; b < out_command_buffers.size(); ++b) {
                        recorded.push_back(RecordedBuffer{out_command_buffers[b], q, level});
                    }
                }
            }

            {
                ZoneScopedN("RenderGraph::transition_to_final_states");
                auto epilogue = device.create_command_encoder(RHI::CommandEncoderDesc{.queue = queue, .label = "render graph final transitions"});
                if (!epilogue) {
                    return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                             "execute_parallel: failed to create the final-transitions command encoder."));
                }
                Core::RendererResult final_transitions = transition_to_final_states(**epilogue);
                if (!final_transitions.has_value()) {
                    return fail(final_transitions);
                }
                auto finished_epilogue = (*epilogue)->finish();
                if (!finished_epilogue) {
                    return fail(Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                             "execute_parallel: failed to finish the final-transitions command encoder."));
                }
                out_command_buffers.push_back(*finished_epilogue);
                if (multi_active) {
                    recorded.push_back(RecordedBuffer{*finished_epilogue, 0, max_level + 1});
                }
            }

            if (multi_active && std::any_of(recorded.begin(), recorded.end(), [](const RecordedBuffer &r) { return r.queue != 0; })) {
                ZoneScopedN("RenderGraph::plan_queue_submissions");
                // Level numbers shifted by one: 0 is the frame's first graphics submission (uploads recorded before the graph), `max_level + 2` the final
                // transitions. A queue's command buffers are cut into chunks (one submission each) only where another queue has to wait for them or
                // they have to wait for it, so a queue's work stays in as few submissions as the dependencies allow.
                const u32 level_count = max_level + 3;
                const u32 final_level = max_level + 2;
                vector<bool> cut_before[2] = {vector<bool>(level_count, false), vector<bool>(level_count, false)};
                vector<bool> cut_after[2] = {vector<bool>(level_count, false), vector<bool>(level_count, false)};
                vector<bool> present[2] = {vector<bool>(level_count, false), vector<bool>(level_count, false)};
                struct Edge {
                    u8 src_queue, dst_queue;
                    u32 src_level, dst_level;
                };
                vector<Edge> edges;
                const auto add_edge = [&](u8 src_queue, u32 src_level, u8 dst_queue, u32 dst_level) {
                    cut_after[src_queue][src_level] = true;
                    cut_before[dst_queue][dst_level] = true;
                    edges.push_back(Edge{src_queue, dst_queue, src_level, dst_level});
                };
                present[0][0] = true;
                present[0][final_level] = true;
                for (const RecordedBuffer &buffer : recorded) {
                    present[buffer.queue][buffer.level + 1] = true;
                }
                for (usize position = 0; position < execution_order.size(); ++position) {
                    for (const u32 dependency : pass_dependencies[position]) {
                        if (pass_queue[dependency] != pass_queue[position]) {
                            add_edge(pass_queue[dependency] != 0 ? 1 : 0, levels[dependency] + 1, pass_queue[position] != 0 ? 1 : 0, levels[position] + 1);
                        }
                    }
                }
                u32 first_compute_level = level_count;
                u32 last_compute_level = 0;
                for (u32 level = 0; level < level_count; ++level) {
                    if (present[1][level]) {
                        first_compute_level = std::min(first_compute_level, level);
                        last_compute_level = level;
                    }
                }
                add_edge(0, 0, 1, first_compute_level);              // what the frame's uploads wrote is there before any compute pass reads it
                add_edge(1, last_compute_level, 0, final_level);     // the frame is not finished (the fence, the next frame) before its compute work is

                struct Chunk {
                    u8 queue = 0;
                    u32 first_level = 0;
                    u32 last_level = 0;
                    u64 signal_value = 0;
                    u64 wait_value[2] = {0, 0};
                };
                vector<Chunk> chunks;
                vector<u32> chunk_of[2] = {vector<u32>(level_count, ~0u), vector<u32>(level_count, ~0u)};
                u64 next_value[2] = {multi_queue->sync->graphics_value, multi_queue->sync->compute_value};
                for (u8 q = 0; q < 2; ++q) {
                    i64 previous = -1;
                    for (u32 level = 0; level < level_count; ++level) {
                        if (!present[q][level]) {
                            continue;
                        }
                        const bool starts = previous < 0 || cut_before[q][level] || cut_after[q][static_cast<usize>(previous)];
                        if (starts) {
                            chunks.push_back(Chunk{.queue = q, .first_level = level, .last_level = level, .signal_value = ++next_value[q]});
                        }
                        chunks.back().last_level = level;
                        chunk_of[q][level] = static_cast<u32>(chunks.size() - 1);
                        previous = level;
                    }
                }
                for (const Edge &edge : edges) {
                    Chunk &destination = chunks[chunk_of[edge.dst_queue][edge.dst_level]];
                    const Chunk &source = chunks[chunk_of[edge.src_queue][edge.src_level]];
                    destination.wait_value[edge.src_queue] = std::max(destination.wait_value[edge.src_queue], source.signal_value);
                }

                vector<u32> submit_order(chunks.size());
                for (u32 c = 0; c < chunks.size(); ++c) {
                    submit_order[c] = c;
                }
                std::stable_sort(submit_order.begin(), submit_order.end(), [&](u32 a, u32 b) {
                    return chunks[a].first_level != chunks[b].first_level ? chunks[a].first_level < chunks[b].first_level : chunks[a].queue < chunks[b].queue;
                });
                const RHI::SemaphoreHandle semaphores[2] = {multi_queue->sync->graphics, multi_queue->sync->compute};
                for (const u32 c : submit_order) {
                    const Chunk &chunk = chunks[c];
                    RenderGraphQueueSubmission submission;
                    submission.queue = chunk.queue == 0 ? RHI::QueueClass::Graphics : RHI::QueueClass::Compute;
                    if (chunk.queue == 0 && chunk.first_level == 0) {
                        submission.command_buffers.assign(out_command_buffers.begin(), out_command_buffers.begin() + static_cast<std::ptrdiff_t>(frame_prefix));
                    }
                    for (const RecordedBuffer &buffer : recorded) {
                        if (buffer.queue == chunk.queue && buffer.level + 1 >= chunk.first_level && buffer.level + 1 <= chunk.last_level) {
                            submission.command_buffers.push_back(buffer.command_buffer);
                        }
                    }
                    for (u8 q = 0; q < 2; ++q) {
                        if (chunk.wait_value[q] != 0) {
                            submission.waits.push_back(RHI::QueueSemaphoreWait{semaphores[q], chunk.wait_value[q], RHI::PipelineStage::AllCommands});
                        }
                    }
                    submission.signals.push_back(RHI::QueueSemaphoreSignal{semaphores[chunk.queue], chunk.signal_value, RHI::PipelineStage::AllCommands});
                    multi_queue->submissions.push_back(std::move(submission));
                }
                multi_queue->sync->graphics_value = next_value[0];
                multi_queue->sync->compute_value = next_value[1];
                multi_queue->advanced_sync = true;
                multi_queue->async_compute_passes = static_cast<u32>(std::count(pass_queue.begin(), pass_queue.end(), u8{1}));
            }
            return {};
        }

/// Destroys the transient resources identified by the supplied parameters.
///
/// @param device Device used or affected by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function does not throw exceptions.
void RenderGraph::destroy_transient_resources(RHI::RhiDevice &device) noexcept {
            ZoneScopedN("RenderGraph::destroy_transient_resources");


            for (PhysicalSlot &slot : physical_slots_) {
                if (!slot.owns_resource) {
                    continue;
                }
                for (const RHI::TextureViewHandle layer_view : slot.layer_views) {
                    if (layer_view) device.destroy_texture_view(layer_view);
                }
                slot.layer_views.clear();
                if (slot.default_view) {
                    device.destroy_texture_view(slot.default_view);
                }
                if (slot.texture) {
                    device.destroy_texture(slot.texture);
                }
                slot.texture = {};
                slot.default_view = {};
                slot.placed = false;
            }
            // Heaps go after the textures placed on them.
            for (const RHI::MemoryHeapHandle heap : placed_heaps_) {
                device.destroy_memory_heap(heap);
            }
            placed_heaps_.clear();
        }

[[nodiscard]] std::string RenderGraph::unsupported_on_queue(RHI::QueueClass queue) const {
            if (queue == RHI::QueueClass::Graphics) {
                return {};
            }
            if (!render_passes_.empty()) {
                return "the graph has render passes, which need the graphics queue";
            }
            if (!blit_passes_.empty()) {
                return "the graph has blit passes, which need the graphics queue (vkCmdBlitImage is not valid on compute or transfer queues); declare the node as a graphics node";
            }
            if (queue == RHI::QueueClass::Transfer && !compute_passes_.empty()) {
                return "the graph has compute passes, which need a compute-capable queue";
            }
            return {};
        }

[[nodiscard]] usize RenderGraph::placed_slot_count() const noexcept {
            return static_cast<usize>(std::count_if(physical_slots_.begin(), physical_slots_.end(), [](const PhysicalSlot &slot) { return slot.placed; }));
        }

/// Performs the take transient resources operation for `Renderer` using the supplied arguments.
///
/// @param textures Texture used or affected by the operation.
/// @param views `views` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
void RenderGraph::take_transient_resources(vector<RHI::TextureHandle> &textures,
                                      vector<RHI::TextureViewHandle> &views) {
            ZoneScopedN("RenderGraph::take_transient_resources");
            for (PhysicalSlot &slot : physical_slots_) {
                if (!slot.owns_resource) {
                    continue;
                }
                if (slot.texture) {
                    textures.push_back(slot.texture);
                }
                if (slot.default_view) {
                    views.push_back(slot.default_view);
                }
                for (const RHI::TextureViewHandle layer_view : slot.layer_views) {
                    if (layer_view) views.push_back(layer_view);
                }
                slot.layer_views.clear();
                slot.texture = {};
                slot.default_view = {};
            }
        }

/// Resets the object to its baseline state.
///
/// @return Returns the current reset value.
/// @note This function does not throw exceptions.
void RenderGraph::reset() noexcept {
            ZoneScopedN("RenderGraph::reset");
            ordered_passes_.clear();
            render_passes_.clear();
            blit_passes_.clear();
            compute_passes_.clear();
            copy_passes_.clear();
            outputs_.clear();
            textures_.clear();
            physical_slots_.clear();
            buffers_.clear();
            view_count_ = 1;
        }

/// Performs the texture record operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
/// @note Absence is represented by a null pointer rather than an exception.
/// @note This function does not throw exceptions.
[[nodiscard]] RenderGraph::TextureRecord *RenderGraph::texture_record(RenderGraphTextureHandle handle) noexcept {
            ZoneScopedN("RenderGraph::texture_record");
            if (!handle || handle.index >= textures_.size()) {
                return nullptr;
            }
            return &textures_[handle.index];
        }

/// Performs the texture record operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
/// @note Absence is represented by a null pointer rather than an exception.
/// @note This function does not throw exceptions.
[[nodiscard]] const RenderGraph::TextureRecord *RenderGraph::texture_record(RenderGraphTextureHandle handle) const noexcept {
            ZoneScopedN("RenderGraph::texture_record");
            if (!handle || handle.index >= textures_.size()) {
                return nullptr;
            }
            return &textures_[handle.index];
        }

/// Performs the buffer record operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
/// @note Absence is represented by a null pointer rather than an exception.
/// @note This function does not throw exceptions.
[[nodiscard]] RenderGraph::BufferRecord *RenderGraph::buffer_record(RenderGraphBufferHandle handle) noexcept {
            ZoneScopedN("RenderGraph::buffer_record");
            if (!handle || handle.index >= buffers_.size()) {
                return nullptr;
            }
            return &buffers_[handle.index];
        }

/// Performs the buffer record operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
/// @note Absence is represented by a null pointer rather than an exception.
/// @note This function does not throw exceptions.
[[nodiscard]] const RenderGraph::BufferRecord *RenderGraph::buffer_record(RenderGraphBufferHandle handle) const noexcept {
            ZoneScopedN("RenderGraph::buffer_record");
            if (!handle || handle.index >= buffers_.size()) {
                return nullptr;
            }
            return &buffers_[handle.index];
        }

/// Resolves the physical slot associated with the supplied key, handle, or resource.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
/// @note Absence is represented by a null pointer rather than an exception.
/// @note This function does not throw exceptions.
[[nodiscard]] RenderGraph::PhysicalSlot *RenderGraph::physical_slot_for(RenderGraphTextureHandle handle) noexcept {
            ZoneScopedN("RenderGraph::physical_slot_for");
            TextureRecord *record = texture_record(handle);
            if (record == nullptr || record->physical_slot >= physical_slots_.size()) {
                return nullptr;
            }
            return &physical_slots_[record->physical_slot];
        }

/// Resolves the physical slot associated with the supplied key, handle, or resource.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
/// @note Absence is represented by a null pointer rather than an exception.
/// @note This function does not throw exceptions.
[[nodiscard]] const RenderGraph::PhysicalSlot *RenderGraph::physical_slot_for(RenderGraphTextureHandle handle) const noexcept {
            ZoneScopedN("RenderGraph::physical_slot_for");
            const TextureRecord *record = texture_record(handle);
            if (record == nullptr || record->physical_slot >= physical_slots_.size()) {
                return nullptr;
            }
            return &physical_slots_[record->physical_slot];
        }

/// Performs the transition buffer operation for `Renderer` using the supplied arguments.
///
/// @param encoder `encoder` value used by the operation.
/// @param access `access` value used by the operation.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
[[nodiscard]] Core::RendererResult RenderGraph::transition_buffer(
            RHI::CommandEncoder &encoder, const RenderGraphBufferAccessDesc &access) {
            ZoneScopedN("RenderGraph::transition_buffer");
            BufferRecord *record = buffer_record(access.buffer);
            if (record == nullptr || !record->imported.buffer) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Render graph pass references an unknown buffer.");
            }
            if (record->stage != RHI::PipelineStage::None || record->access != RHI::AccessFlags::None) {
                const RHI::BufferBarrier barrier{
                    .buffer = record->imported.buffer,
                    .src_stage = record->stage,
                    .src_access = record->access,
                    .dst_stage = access.stages,
                    .dst_access = access.access,


                    .offset = 0,
                    .size = 0,
                };
                encoder.barrier({}, span<const RHI::BufferBarrier>{&barrier, 1}, {});
            }
            record->stage = access.stages;
            record->access = access.access;
            return {};
        }

/// Performs the transition texture operation for `Renderer` using the supplied arguments.
///
/// @param encoder `encoder` value used by the operation.
/// @param handle Handle identifying the target object or resource.
/// @param next_layout `next_layout` value used by the operation.
/// @param next_stage `next_stage` value used by the operation.
/// @param next_access `next_access` value used by the operation.
/// @param subresources `subresources` value used by the operation.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
[[nodiscard]] Core::RendererResult RenderGraph::transition_texture(RHI::CommandEncoder &encoder,
                                                              RenderGraphTextureHandle handle,
                                                              RHI::TextureLayout next_layout,
                                                              RHI::PipelineStage next_stage,
                                                              RHI::AccessFlags next_access,
                                                              RHI::TextureSubresourceRange subresources) {
            ZoneScopedN("RenderGraph::transition_texture");


            PhysicalSlot *slot = physical_slot_for(handle);
            const TextureRecord *record = texture_record(handle);
            if (slot == nullptr || record == nullptr || !slot->texture || slot->mip_states.empty()) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Render graph pass references an unknown texture.");
            }

            const u32 first_mip = subresources.base_mip_level;
            const u32 available = first_mip < record->mip_levels ? record->mip_levels - first_mip : 0u;
            const u32 mip_count = subresources.mip_level_count == RHI::all_remaining
                ? available
                : std::min(subresources.mip_level_count, available);
            if (mip_count == 0) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Render graph pass references an invalid texture mip range.");
            }

            for (u32 mip = first_mip; mip < first_mip + mip_count; ++mip) {
                TextureState &state = slot->mip_states[mip];
                if (state.layout == next_layout && state.stage == next_stage && state.access == next_access) {
                    continue;
                }
                // Read after read in the same read layout needs no barrier when the earlier barrier already covered these stages and
                // accesses (this is what lets passes that share a read-only texture be recorded in parallel: the texture is put in the
                // union of their read states before the level, and no pass then changes its state).
                if (next_layout == RHI::TextureLayout::ShaderReadOnly && state.layout == next_layout &&
                    (state.stage & next_stage) == next_stage && (state.access & next_access) == next_access) {
                    continue;
                }
                const RHI::TextureBarrier barrier{
                    .texture = slot->texture,
                    .src_stage = state.stage,
                    .src_access = state.access,
                    .dst_stage = next_stage,
                    .dst_access = next_access,
                    .old_layout = state.layout,
                    .new_layout = next_layout,
                    .range = RHI::TextureSubresourceRange{
                        .base_mip_level = mip,
                        .mip_level_count = 1,
                        .base_array_layer = subresources.base_array_layer,
                        .array_layer_count = subresources.array_layer_count,
                    },
                };
                encoder.barrier({}, {}, span<const RHI::TextureBarrier>{&barrier, 1});
                state = TextureState{.layout = next_layout, .stage = next_stage, .access = next_access};
            }
            return {};
        }

/// Executes render pass.
///
/// @param encoder `encoder` value used by the operation.
/// @param pass Render-pass encoder that receives the draw commands.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
[[nodiscard]] Core::RendererResult RenderGraph::execute_render_pass(RHI::CommandEncoder &encoder,
                                                               RenderGraphRenderPassBuilder &pass) {
            ZoneScopedN("RenderGraph::execute_render_pass");
            for (const RenderGraphBufferAccessDesc &access : pass.buffers_) {
                if (Core::RendererResult transition = transition_buffer(encoder, access); !transition.has_value()) {
                    return transition;
                }
            }
            for (const RenderGraphSampledTextureReadDesc &read : pass.sampled_texture_reads_) {
                Core::RendererResult transition = transition_texture(encoder,
                                                                     read.texture,
                                                                     RHI::TextureLayout::ShaderReadOnly,
                                                                     read.stages,
                                                                     read.access,
                                                                     read.subresources);
                if (!transition.has_value()) {
                    return transition;
                }
            }

            vector<RHI::ColorAttachment> color_attachments;
            color_attachments.reserve(pass.color_attachments_.size());

            for (const RenderGraphColorAttachmentDesc &attachment : pass.color_attachments_) {
                PhysicalSlot *slot = physical_slot_for(attachment.texture);
                if (slot == nullptr) {
                    return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "Render graph color attachment references an unknown texture.");
                }
                const RHI::AccessFlags attachment_access = attachment.load_op == RHI::LoadOp::Load
                    ? RHI::AccessFlags::ColorAttachmentRead | RHI::AccessFlags::ColorAttachmentWrite
                    : RHI::AccessFlags::ColorAttachmentWrite;
                Core::RendererResult transition = transition_texture(encoder,
                                                                     attachment.texture,
                                                                     RHI::TextureLayout::ColorAttachment,
                                                                     RHI::PipelineStage::ColorAttachmentOutput,
                                                                     attachment_access,
                                                                     attachment.subresources);
                if (!transition.has_value()) {
                    return transition;
                }
                RHI::TextureViewHandle resolve_view{};
                if (attachment.resolve_texture) {
                    PhysicalSlot *resolve_slot = physical_slot_for(attachment.resolve_texture);
                    if (resolve_slot == nullptr) {
                        return Core::graphics_backend_error(
                            Core::GraphicsBackendErrorCode::OperationFailed,
                            "Render graph color resolve references an unknown texture.");
                    }
                    transition = transition_texture(encoder,
                                                    attachment.resolve_texture,
                                                    RHI::TextureLayout::ColorAttachment,
                                                    RHI::PipelineStage::ColorAttachmentOutput,
                                                    RHI::AccessFlags::ColorAttachmentWrite,
                                                    attachment.resolve_subresources);
                    if (!transition.has_value()) {
                        return transition;
                    }
                    resolve_view = attachment.resolve_view ? attachment.resolve_view
                                                           : resolve_slot->default_view;
                }
                color_attachments.push_back(RHI::ColorAttachment{
                    .view = attachment.view ? attachment.view : slot->default_view,
                    .resolve_view = resolve_view,
                    .load_op = attachment.load_op,
                    .store_op = attachment.store_op,
                    .clear_color = attachment.clear_color,
                });
            }

            RHI::DepthStencilAttachment depth_stencil{};
            if (pass.has_depth_stencil_attachment_) {
                const RenderGraphDepthStencilAttachmentDesc &attachment = pass.depth_stencil_attachment_;
                PhysicalSlot *slot = physical_slot_for(attachment.texture);
                if (slot == nullptr) {
                    return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "Render graph depth/stencil attachment references an unknown texture.");
                }
                Core::RendererResult transition = transition_texture(encoder,
                                                                     attachment.texture,
                                                                     RHI::TextureLayout::DepthStencilAttachment,
                                                                     RHI::PipelineStage::EarlyFragmentTests | RHI::PipelineStage::LateFragmentTests,
                                                                     RHI::AccessFlags::DepthStencilAttachmentRead | RHI::AccessFlags::DepthStencilAttachmentWrite,
                                                                     attachment.subresources);
                if (!transition.has_value()) {
                    return transition;
                }
                RHI::TextureViewHandle resolve_view{};
                if (attachment.resolve_texture) {
                    PhysicalSlot *resolve_slot = physical_slot_for(attachment.resolve_texture);
                    if (resolve_slot == nullptr) {
                        return Core::graphics_backend_error(
                            Core::GraphicsBackendErrorCode::OperationFailed,
                            "Render graph depth resolve references an unknown texture.");
                    }
                    transition = transition_texture(encoder,
                                                    attachment.resolve_texture,
                                                    RHI::TextureLayout::DepthStencilAttachment,
                                                    RHI::PipelineStage::EarlyFragmentTests |
                                                        RHI::PipelineStage::LateFragmentTests,
                                                    RHI::AccessFlags::DepthStencilAttachmentWrite,
                                                    attachment.resolve_subresources);
                    if (!transition.has_value()) {
                        return transition;
                    }
                    resolve_view = attachment.resolve_view ? attachment.resolve_view
                                                           : resolve_slot->default_view;
                }
                depth_stencil = RHI::DepthStencilAttachment{
                    .view = attachment.view ? attachment.view : slot->default_view,
                    .resolve_view = resolve_view,
                    .depth_resolve_mode = attachment.depth_resolve_mode,
                    .depth_load_op = attachment.depth_load_op,
                    .depth_store_op = attachment.depth_store_op,
                    .stencil_load_op = attachment.stencil_load_op,
                    .stencil_store_op = attachment.stencil_store_op,
                    .clear_value = attachment.clear_value,
                };
            }

            // How the frame's views reach this pass: a multiview pass covers them all with its view mask (an explicit mask wins); a per-view pass runs once per
            // view, its default-view attachments swapped for the layer of that view. One view: nothing changes.
            const bool multi_view_frame = view_count_ > 1;
            const bool per_view = multi_view_frame && pass.view_mode_ == RenderGraphViewMode::PerView;
            u32 view_mask = pass.view_mask_;
            if (view_mask == 0 && multi_view_frame && pass.view_mode_ == RenderGraphViewMode::Multiview) {
                view_mask = view_count_ >= 32 ? ~0u : (1u << view_count_) - 1u;
            }
            const u32 iterations = per_view ? view_count_ : 1u;
            for (u32 view_index = 0; view_index < iterations; ++view_index) {
                vector<RHI::ColorAttachment> attachments_for_view = color_attachments;
                RHI::DepthStencilAttachment depth_for_view = depth_stencil;
                if (per_view) {
                    for (usize k = 0; k < attachments_for_view.size() && k < pass.color_attachments_.size(); ++k) {
                        const RenderGraphColorAttachmentDesc &desc = pass.color_attachments_[k];
                        if (!desc.view) {
                            if (const PhysicalSlot *slot = physical_slot_for(desc.texture); slot != nullptr && slot->layer_views.size() == view_count_ && slot->layer_views[view_index]) {
                                attachments_for_view[k].view = slot->layer_views[view_index];
                            }
                        }
                        if (desc.resolve_texture && !desc.resolve_view) {
                            if (const PhysicalSlot *slot = physical_slot_for(desc.resolve_texture); slot != nullptr && slot->layer_views.size() == view_count_ && slot->layer_views[view_index]) {
                                attachments_for_view[k].resolve_view = slot->layer_views[view_index];
                            }
                        }
                    }
                    if (pass.has_depth_stencil_attachment_) {
                        const RenderGraphDepthStencilAttachmentDesc &desc = pass.depth_stencil_attachment_;
                        if (!desc.view) {
                            if (const PhysicalSlot *slot = physical_slot_for(desc.texture); slot != nullptr && slot->layer_views.size() == view_count_ && slot->layer_views[view_index]) {
                                depth_for_view.view = slot->layer_views[view_index];
                            }
                        }
                    }
                }
                const RHI::RenderPassDesc pass_desc{
                    .color_attachments = span<const RHI::ColorAttachment>{attachments_for_view.data(), attachments_for_view.size()},
                    .depth_stencil = depth_for_view,
                    .render_area = pass.render_area_,
                    .view_mask = view_mask,
                    .allow_bundles = pass.allow_bundles_,
                    .label = pass.label_.empty() ? nullptr : pass.label_.c_str(),
                };
                auto render_pass = encoder.begin_render_pass(pass_desc);
                if (!render_pass) {
                    return Core::graphics_backend_error(
                        Core::GraphicsBackendErrorCode::OperationFailed,
                        render_graph_labeled_error("begin render graph pass"_ustr, pass.label_, render_pass.error().message));
                }

                if (pass.execute_) {
                    RenderGraphContext context{*this, encoder, **render_pass};
                    if (per_view) context.set_view(view_index);
                    Core::RendererResult result = pass.execute_(context);
                    if (!result.has_value()) {
                        (*render_pass)->end();
                        return result;
                    }
                }
                (*render_pass)->end();
            }
            return {};
        }

/// Executes blit pass.
///
/// @param encoder `encoder` value used by the operation.
/// @param pass Render-pass encoder that receives the draw commands.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
[[nodiscard]] Core::RendererResult RenderGraph::execute_blit_pass(RHI::CommandEncoder &encoder, const RenderGraphBlitDesc &pass) {
            ZoneScopedN("RenderGraph::execute_blit_pass");
            const TextureRecord *source_record = texture_record(pass.source);
            const TextureRecord *destination_record = texture_record(pass.destination);
            PhysicalSlot *source = physical_slot_for(pass.source);
            PhysicalSlot *destination = physical_slot_for(pass.destination);
            if (source_record == nullptr || destination_record == nullptr || source == nullptr || destination == nullptr) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Render graph blit pass references an unknown texture.");
            }

            Core::RendererResult src_transition = transition_texture(encoder,
                                                                     pass.source,
                                                                     RHI::TextureLayout::TransferSrc,
                                                                     RHI::PipelineStage::Transfer,
                                                                     RHI::AccessFlags::TransferRead);
            if (!src_transition.has_value()) {
                return src_transition;
            }
            Core::RendererResult dst_transition = transition_texture(encoder,
                                                                     pass.destination,
                                                                     RHI::TextureLayout::TransferDst,
                                                                     RHI::PipelineStage::Transfer,
                                                                     RHI::AccessFlags::TransferWrite);
            if (!dst_transition.has_value()) {
                return dst_transition;
            }

            const RHI::TextureBlit blit{
                .src_subresource = RHI::TextureSubresourceLayers{.mip_level = 0, .base_array_layer = 0, .array_layer_count = 1},
                .src_min = RHI::Offset3D{0, 0, 0},
                .src_max = RHI::Offset3D{static_cast<i32>(source_record->extent.width),
                                         static_cast<i32>(source_record->extent.height),
                                         static_cast<i32>(source_record->extent.depth_or_layers)},
                .dst_subresource = RHI::TextureSubresourceLayers{.mip_level = 0, .base_array_layer = 0, .array_layer_count = 1},
                .dst_min = RHI::Offset3D{0, 0, 0},
                .dst_max = RHI::Offset3D{static_cast<i32>(destination_record->extent.width),
                                         static_cast<i32>(destination_record->extent.height),
                                         static_cast<i32>(destination_record->extent.depth_or_layers)},
            };
            encoder.blit_texture(source->texture, destination->texture, blit, pass.filter);
            return {};
        }

/// Executes compute pass.
///
/// @param encoder `encoder` value used by the operation.
/// @param pass Render-pass encoder that receives the draw commands.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
[[nodiscard]] Core::RendererResult RenderGraph::execute_compute_pass(RHI::CommandEncoder &encoder,
                                                                 RenderGraphComputePassBuilder &pass) {
            ZoneScopedN("RenderGraph::execute_compute_pass");
            for (const RenderGraphBufferAccessDesc &access : pass.buffers_) {
                if (Core::RendererResult transition = transition_buffer(encoder, access); !transition.has_value()) {
                    return transition;
                }
            }
            for (RenderGraphTextureHandle read : pass.sampled_texture_reads_) {
                Core::RendererResult transition = transition_texture(encoder,
                                                                     read,
                                                                     RHI::TextureLayout::ShaderReadOnly,
                                                                     RHI::PipelineStage::ComputeShader,
                                                                     RHI::AccessFlags::ShaderRead);
                if (!transition.has_value()) {
                    return transition;
                }
            }
            for (const RenderGraphStorageTextureAccessDesc &access : pass.storage_textures_) {
                RHI::AccessFlags storage_access = RHI::AccessFlags::None;
                if (access.read) {
                    storage_access = storage_access | RHI::AccessFlags::ShaderRead;
                }
                if (access.write) {
                    storage_access = storage_access | RHI::AccessFlags::ShaderWrite;
                }
                Core::RendererResult transition = transition_texture(encoder,
                                                                     access.texture,
                                                                     RHI::TextureLayout::General,
                                                                     RHI::PipelineStage::ComputeShader,
                                                                     storage_access);
                if (!transition.has_value()) {
                    return transition;
                }
            }

            if (pass.raw_encoder_) {
                // Commands recorded outside any pass (acceleration-structure builds): the barriers above already ran.
                if (pass.execute_) {
                    RenderGraphComputeContext context{*this, encoder};
                    return pass.execute_(context);
                }
                return {};
            }
            const RHI::ComputePassDesc pass_desc{
                .label = pass.label_.empty() ? nullptr : pass.label_.c_str(),
            };
            auto compute_pass = encoder.begin_compute_pass(pass_desc);
            if (!compute_pass) {
                return Core::graphics_backend_error(
                    Core::GraphicsBackendErrorCode::OperationFailed,
                    render_graph_labeled_error("begin render graph compute pass"_ustr, pass.label_, compute_pass.error().message));
            }

            if (pass.execute_) {
                // A per-view compute pass runs once per view inside one compute pass (its dispatches are ordered, and each sees its view's layer views).
                const bool per_view = view_count_ > 1 && pass.view_mode_ == RenderGraphViewMode::PerView;
                const u32 iterations = per_view ? view_count_ : 1u;
                for (u32 view_index = 0; view_index < iterations; ++view_index) {
                    RenderGraphComputeContext context{*this, encoder, **compute_pass};
                    if (per_view) context.set_view(view_index);
                    Core::RendererResult result = pass.execute_(context);
                    if (!result.has_value()) {
                        (*compute_pass)->end();
                        return result;
                    }
                }
            }
            (*compute_pass)->end();
            return {};
        }

/// Executes copy pass.
///
/// @param encoder `encoder` value used by the operation.
/// @param pass Render-pass encoder that receives the draw commands.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
[[nodiscard]] Core::RendererResult RenderGraph::execute_copy_pass(RHI::CommandEncoder &encoder, const RenderGraphCopyDesc &pass) {
            ZoneScopedN("RenderGraph::execute_copy_pass");
            const TextureRecord *source_record = texture_record(pass.source);
            PhysicalSlot *source = physical_slot_for(pass.source);
            PhysicalSlot *destination = physical_slot_for(pass.destination);
            if (source_record == nullptr || source == nullptr || destination == nullptr) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Render graph copy pass references an unknown texture.");
            }

            Core::RendererResult src_transition = transition_texture(encoder,
                                                                     pass.source,
                                                                     RHI::TextureLayout::TransferSrc,
                                                                     RHI::PipelineStage::Transfer,
                                                                     RHI::AccessFlags::TransferRead);
            if (!src_transition.has_value()) {
                return src_transition;
            }
            Core::RendererResult dst_transition = transition_texture(encoder,
                                                                     pass.destination,
                                                                     RHI::TextureLayout::TransferDst,
                                                                     RHI::PipelineStage::Transfer,
                                                                     RHI::AccessFlags::TransferWrite);
            if (!dst_transition.has_value()) {
                return dst_transition;
            }

            const RHI::TextureCopy copy{
                .src_subresource = RHI::TextureSubresourceLayers{.mip_level = 0, .base_array_layer = 0, .array_layer_count = 1},
                .src_offset = RHI::Offset3D{0, 0, 0},
                .dst_subresource = RHI::TextureSubresourceLayers{.mip_level = 0, .base_array_layer = 0, .array_layer_count = 1},
                .dst_offset = RHI::Offset3D{0, 0, 0},
                .extent = source_record->extent,
            };
            encoder.copy_texture_to_texture(source->texture, destination->texture, copy);
            return {};
        }

/// Computes transient lifetimes using the supplied arguments and current state.
///
/// @param execution_order `execution_order` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] vector<RenderGraph::TextureLifetime> RenderGraph::compute_transient_lifetimes(const vector<OrderedPass> &execution_order) const {
            ZoneScopedN("RenderGraph::compute_transient_lifetimes");
            vector<TextureLifetime> lifetimes(textures_.size());
            for (usize order_index = 0; order_index < execution_order.size(); ++order_index) {
                const PassUsage usage = usage_of_ordered(execution_order[order_index]);
                auto mark = [&](RenderGraphTextureHandle handle) {
                    if (!handle || handle.index >= lifetimes.size()) {
                        return;
                    }
                    TextureLifetime &lifetime = lifetimes[handle.index];
                    if (lifetime.first_use < 0) {
                        lifetime.first_use = static_cast<i32>(order_index);
                    }
                    lifetime.last_use = static_cast<i32>(order_index);
                };
                for (RenderGraphTextureHandle read : usage.reads) {
                    mark(read);
                }
                for (RenderGraphTextureHandle write : usage.writes) {
                    mark(write);
                }
            }
            return lifetimes;
        }


/// Creates a transient resources from the supplied parameters.
///
/// @param device Device used or affected by the operation.
/// @param execution_order `execution_order` value used by the operation.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
[[nodiscard]] Core::RendererResult RenderGraph::create_transient_resources(RHI::RhiDevice &device,
                                                                      const vector<OrderedPass> &execution_order) {
            ZoneScopedN("RenderGraph::create_transient_resources");
            const vector<TextureLifetime> lifetimes = compute_transient_lifetimes(execution_order);

            struct PendingSlot {
                RenderGraphTextureDesc desc;
                UString label;
                /// Created shared between the graphics and compute queue families.
                bool shared = false;
            };
            vector<PendingSlot> pending;

            auto signature_matches = [](const RenderGraphTextureDesc &a, const RenderGraphTextureDesc &b) noexcept {
                return a.dimension == b.dimension && a.format == b.format && a.extent.width == b.extent.width && a.extent.height == b.extent.height &&
                       a.extent.depth_or_layers == b.extent.depth_or_layers && a.mip_levels == b.mip_levels &&
                       a.samples == b.samples && a.usage == b.usage;
            };

            struct Bucket {
                RenderGraphTextureDesc signature;
                vector<u32> members;
            };
            vector<Bucket> buckets;

            for (usize i = 0; i < textures_.size(); ++i) {
                if (!textures_[i].is_transient) {
                    continue;
                }
                if (lifetimes[i].first_use < 0) {


                    continue;
                }
                if (textures_[i].shared_across_queues) {
                    // Used on both queues: its own concurrent allocation. Sharing a slot with another texture would order their uses by plan position,
                    // which says nothing about two queues running side by side.
                    const u32 slot_index = static_cast<u32>(physical_slots_.size());
                    physical_slots_.emplace_back();
                    pending.push_back(PendingSlot{.desc = textures_[i].transient, .label = textures_[i].label, .shared = true});
                    textures_[i].physical_slot = slot_index;
                    continue;
                }
                bool placed = false;
                for (Bucket &bucket : buckets) {
                    if (signature_matches(bucket.signature, textures_[i].transient)) {
                        bucket.members.push_back(static_cast<u32>(i));
                        placed = true;
                        break;
                    }
                }
                if (!placed) {
                    buckets.push_back(Bucket{.signature = textures_[i].transient, .members = {static_cast<u32>(i)}});
                }
            }

            for (Bucket &bucket : buckets) {
                std::sort(bucket.members.begin(), bucket.members.end(), [&](u32 a, u32 b) {
                    return lifetimes[a].first_use < lifetimes[b].first_use;
                });
                vector<pair<u32, i32>> open_slots;
                for (u32 texture_index : bucket.members) {
                    const TextureLifetime &lifetime = lifetimes[texture_index];
                    i32 reused_slot = -1;
                    for (auto &open_slot : open_slots) {
                        if (open_slot.second < lifetime.first_use) {
                            reused_slot = static_cast<i32>(open_slot.first);
                            open_slot.second = lifetime.last_use;
                            break;
                        }
                    }
                    if (reused_slot >= 0) {
                        textures_[texture_index].physical_slot = static_cast<u32>(reused_slot);
                    } else {
                        const u32 slot_index = static_cast<u32>(physical_slots_.size());
                        physical_slots_.emplace_back();
                        pending.push_back(PendingSlot{.desc = textures_[texture_index].transient,
                                                      .label = textures_[texture_index].label});
                        textures_[texture_index].physical_slot = slot_index;
                        open_slots.push_back({slot_index, lifetime.last_use});
                    }
                }
            }
            const u32 first_new_slot = static_cast<u32>(physical_slots_.size() - pending.size());

            static constexpr std::array<RHI::QueueClass, 2> kGraphicsAndCompute{RHI::QueueClass::Graphics, RHI::QueueClass::Compute};
            const auto texture_desc_of = [](const PendingSlot &pending_slot) {
                return RHI::TextureDesc{
                    .dimension = pending_slot.desc.dimension,
                    .format = pending_slot.desc.format,
                    .extent = pending_slot.desc.extent,
                    .mip_levels = pending_slot.desc.mip_levels,
                    .samples = pending_slot.desc.samples,
                    .usage = pending_slot.desc.usage,
                    .concurrent_queue_classes = pending_slot.shared ? std::span<const RHI::QueueClass>{kGraphicsAndCompute} : std::span<const RHI::QueueClass>{},
                    .label = pending_slot.label.empty() ? "render graph transient texture" : pending_slot.label.c_str(),
                };
            };

            // Placed aliasing: slots whose whole use (first pass to last pass across every texture they hold) does not overlap another's share
            // one heap. A slot's span is conservative on purpose: a slot is never re-activated after another used its memory, so each slot's
            // contents are dead exactly once, at its hand-over.
            vector<RHI::MemoryHeapHandle> heap_for(pending.size());
            if (placed_aliasing_ && pending.size() > 1) {
                struct Span {
                    i32 first = std::numeric_limits<i32>::max();
                    i32 last = -1;
                };
                vector<Span> spans(pending.size());
                for (usize i = 0; i < textures_.size(); ++i) {
                    if (!textures_[i].is_transient || lifetimes[i].first_use < 0 || textures_[i].physical_slot < first_new_slot) {
                        continue;
                    }
                    Span &span = spans[textures_[i].physical_slot - first_new_slot];
                    span.first = std::min(span.first, lifetimes[i].first_use);
                    span.last = std::max(span.last, lifetimes[i].last_use);
                }
                struct HeapPlan {
                    vector<usize> slots;
                    i32 end = -1;
                };
                vector<HeapPlan> plans;
                vector<usize> order;
                for (usize p = 0; p < pending.size(); ++p) {
                    // Only slots that start with no contents to keep can have their memory handed over.
                    if (spans[p].last >= 0 && pending[p].desc.initial_layout == RHI::TextureLayout::Undefined) order.push_back(p);
                }
                std::sort(order.begin(), order.end(), [&](usize a, usize b) { return spans[a].first < spans[b].first; });
                for (const usize p : order) {
                    HeapPlan *home = nullptr;
                    for (HeapPlan &plan : plans) {
                        if (plan.end < spans[p].first) {
                            home = &plan;
                            break;
                        }
                    }
                    if (home == nullptr) home = &plans.emplace_back();
                    home->slots.push_back(p);
                    home->end = spans[p].last;
                }
                for (const HeapPlan &plan : plans) {
                    if (plan.slots.size() < 2) continue;
                    vector<RHI::TextureDesc> members;
                    members.reserve(plan.slots.size());
                    for (const usize p : plan.slots) members.push_back(texture_desc_of(pending[p]));
                    auto heap = device.create_memory_heap(span<const RHI::TextureDesc>{members.data(), members.size()}, "render graph transient heap");
                    if (!heap) continue; // the device has no placed memory (or no common memory type): these slots get their own allocations
                    placed_heaps_.push_back(*heap);
                    for (const usize p : plan.slots) heap_for[p] = *heap;
                }
            }

            for (usize p = 0; p < pending.size(); ++p) {
                PhysicalSlot &slot = physical_slots_[first_new_slot + p];
                const PendingSlot &pending_slot = pending[p];

                auto texture_handle = heap_for[p] ? device.create_placed_texture(heap_for[p], texture_desc_of(pending_slot))
                                                  : device.create_texture(texture_desc_of(pending_slot));
                if (!texture_handle && heap_for[p]) {
                    heap_for[p] = {}; // could not be placed after all: allocate it alone
                    texture_handle = device.create_texture(texture_desc_of(pending_slot));
                }
                if (!texture_handle) {
                    return Core::graphics_backend_error(
                        Core::GraphicsBackendErrorCode::OperationFailed,
                        render_graph_labeled_error("create render graph transient texture"_ustr,
                                                    pending_slot.label, texture_handle.error().message));
                }

                auto view_handle = device.create_texture_view(RHI::TextureViewDesc{
                    .texture = *texture_handle,
                    .view_type = pending_slot.desc.dimension == RHI::TextureDimension::Dim3D ? RHI::TextureViewType::View3D
                                 : pending_slot.desc.extent.depth_or_layers > 1             ? RHI::TextureViewType::View2DArray
                                                                                            : RHI::TextureViewType::View2D,
                    .label = pending_slot.label.empty() ? "render graph transient texture view" : pending_slot.label.c_str(),
                });
                if (!view_handle) {
                    device.destroy_texture(*texture_handle);
                    return Core::graphics_backend_error(
                        Core::GraphicsBackendErrorCode::OperationFailed,
                        render_graph_labeled_error("create render graph transient texture view"_ustr,
                                                    pending_slot.label, view_handle.error().message));
                }

                slot.texture = *texture_handle;
                slot.default_view = *view_handle;
                // A 2D array texture also gets one single-layer 2D view per layer, so a per-view pass sees its own layer as an ordinary 2D texture.
                slot.layer_views.clear();
                if (pending_slot.desc.dimension == RHI::TextureDimension::Dim2D && pending_slot.desc.extent.depth_or_layers > 1) {
                    for (u32 layer = 0; layer < pending_slot.desc.extent.depth_or_layers; ++layer) {
                        auto layer_view = device.create_texture_view(RHI::TextureViewDesc{
                            .texture = *texture_handle,
                            .view_type = RHI::TextureViewType::View2D,
                            .base_array_layer = layer,
                            .array_layer_count = 1,
                            .label = "render graph layer view",
                        });
                        slot.layer_views.push_back(layer_view ? *layer_view : RHI::TextureViewHandle{});
                    }
                }
                // A placed texture's memory may have been written by whatever used it before: its first transition (from Undefined) waits for
                // everything recorded earlier, and makes those writes available.
                slot.placed = static_cast<bool>(heap_for[p]);
                slot.mip_states = vector<TextureState>(std::max(pending_slot.desc.mip_levels, 1u), slot.placed
                    ? TextureState{.layout = RHI::TextureLayout::Undefined, .stage = RHI::PipelineStage::AllCommands, .access = RHI::AccessFlags::MemoryWrite}
                    : TextureState{.layout = pending_slot.desc.initial_layout, .stage = pending_slot.desc.initial_stage, .access = pending_slot.desc.initial_access});
                slot.owns_resource = true;
            }
            return {};
        }

/// Performs the transition to final states operation for `Renderer` using the supplied arguments.
///
/// @param encoder `encoder` value used by the operation.
///
/// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
[[nodiscard]] Core::RendererResult RenderGraph::transition_to_final_states(RHI::CommandEncoder &encoder) {
            ZoneScopedN("RenderGraph::transition_to_final_states");
            for (usize i = 0; i < buffers_.size(); ++i) {
                BufferRecord &record = buffers_[i];
                if (record.imported.final_stage == RHI::PipelineStage::None &&
                    record.imported.final_access == RHI::AccessFlags::None) {
                    continue;
                }
                Core::RendererResult transition = transition_buffer(
                    encoder,
                    RenderGraphBufferAccessDesc{
                        .buffer = RenderGraphBufferHandle{static_cast<u32>(i)},
                        .stages = record.imported.final_stage,
                        .access = record.imported.final_access,
                        .offset = 0,
                        .size = 0,
                    });
                if (!transition.has_value()) {
                    return transition;
                }
            }
            for (usize i = 0; i < textures_.size(); ++i) {
                TextureRecord &record = textures_[i];
                if (record.final_layout == RHI::TextureLayout::Undefined) {
                    continue;
                }


                if (record.is_transient && record.physical_slot >= physical_slots_.size()) {
                    continue;
                }
                Core::RendererResult transition = transition_texture(encoder,
                                                                     RenderGraphTextureHandle{static_cast<u32>(i)},
                                                                     record.final_layout,
                                                                     record.final_stage,
                                                                     record.final_access);
                if (!transition.has_value()) {
                    return transition;
                }
            }
            return {};
        }

/// Renders the requested content using the current rendering state.
///
/// @param graph `graph` value used by the operation.
/// @param command_encoder `command_encoder` value used by the operation.
/// @param render_pass Render-pass encoder that receives the draw commands.
///
/// @note This function does not throw exceptions.
RenderGraphContext::RenderGraphContext(RenderGraph &graph,
                                                  RHI::CommandEncoder &command_encoder,
                                                  RHI::RenderPassEncoder &render_pass) noexcept
        : graph_(&graph), command_encoder_(&command_encoder), render_pass_(&render_pass) {}

/// Returns the current or globally available command encoder value.
///
/// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
/// @note This function does not throw exceptions.
RHI::CommandEncoder &RenderGraphContext::command_encoder() const noexcept {
        ZoneScopedN("RenderGraphContext::RenderGraphContext");
        return *command_encoder_;
    }

/// Renders pass using the current rendering state.
///
/// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
/// @note This function does not throw exceptions.
RHI::RenderPassEncoder &RenderGraphContext::render_pass() const noexcept {
        ZoneScopedN("RenderGraphContext::render_pass");
        return *render_pass_;
    }

/// Performs the texture operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns the value produced by the operation.
/// @note This function does not throw exceptions.
RenderGraphTextureAccess RenderGraphContext::texture(RenderGraphTextureHandle handle) const noexcept {
        ZoneScopedN("RenderGraphContext::texture");
        if (graph_ == nullptr) return RenderGraphTextureAccess{};
        return view_index_ != ~0u ? graph_->texture_access(handle, view_index_) : graph_->texture_access(handle);
    }

/// Performs the buffer operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns the value produced by the operation.
/// @note This function does not throw exceptions.
RenderGraphBufferAccess RenderGraphContext::buffer(RenderGraphBufferHandle handle) const noexcept {
        ZoneScopedN("RenderGraphContext::buffer");
        return graph_ != nullptr ? graph_->buffer_access(handle) : RenderGraphBufferAccess{};
    }

/// Renders the requested content using the current rendering state.
///
/// @param graph `graph` value used by the operation.
/// @param command_encoder `command_encoder` value used by the operation.
/// @param compute_pass `compute_pass` value used by the operation.
///
/// @note This function does not throw exceptions.
RenderGraphComputeContext::RenderGraphComputeContext(RenderGraph &graph,
                                                  RHI::CommandEncoder &command_encoder,
                                                  RHI::ComputePassEncoder &compute_pass) noexcept
        : graph_(&graph), command_encoder_(&command_encoder), compute_pass_(&compute_pass) {}

/// Returns the current or globally available command encoder value.
///
/// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
/// @note This function does not throw exceptions.
RHI::CommandEncoder &RenderGraphComputeContext::command_encoder() const noexcept {
        ZoneScopedN("RenderGraphComputeContext::RenderGraphComputeContext");
        return *command_encoder_;
    }

/// Computes pass using the supplied arguments and current state.
///
/// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
/// @note This function does not throw exceptions.
RHI::ComputePassEncoder &RenderGraphComputeContext::compute_pass() const noexcept {
        ZoneScopedN("RenderGraphComputeContext::compute_pass");
        return *compute_pass_;
    }

/// Performs the texture operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns the value produced by the operation.
/// @note This function does not throw exceptions.
RenderGraphTextureAccess RenderGraphComputeContext::texture(RenderGraphTextureHandle handle) const noexcept {
        ZoneScopedN("RenderGraphComputeContext::texture");
        if (graph_ == nullptr) return RenderGraphTextureAccess{};
        return view_index_ != ~0u ? graph_->texture_access(handle, view_index_) : graph_->texture_access(handle);
    }

/// Performs the buffer operation for `Renderer` using the supplied arguments.
///
/// @param handle Handle identifying the target object or resource.
///
/// @return Returns the value produced by the operation.
/// @note This function does not throw exceptions.
RenderGraphBufferAccess RenderGraphComputeContext::buffer(RenderGraphBufferHandle handle) const noexcept {
        ZoneScopedN("RenderGraphComputeContext::buffer");
        return graph_ != nullptr ? graph_->buffer_access(handle) : RenderGraphBufferAccess{};
    }

} // namespace SFT::Renderer
