/// C ABI for node types written in a foreign language: a describe callback declares the pins, an execute callback declares passes against them, and the
/// passes' record callbacks receive the engine's own RHI encoders as ordinary C handles, so the whole RHI C API is available inside a node.
///
/// Handles minted here (declaration, configuration, execute context, record context) are scoped to the callback that receives them: a `ScopedHandle` is
/// revoked when the callback returns, so a stale one reports `STURDY_ERROR_HANDLE_EXPIRED` instead of touching freed state.

#include <Foundation/Foundation.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <Renderer/Graph/Definition.hpp>
#include <Renderer/Graph/EngineFeatures.hpp>
#include <Renderer/Graph/Lowering.hpp>
#include <Renderer/RenderGraph.hpp>

#include <FFI/AbiSupport.hpp>
#include <FFI/RenderGraphNodes.hpp>

namespace {

    namespace G = SFT::Renderer::Graph;
    namespace R = SFT::Renderer;
    namespace RHI = SFT::RHI;

    using SFT::Ffi::HandleKind;
    using SFT::Ffi::ScopedHandle;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::resolve_handle;
    using SFT::Ffi::set_error;

    [[nodiscard]] SturdyResult invalid(const char *what) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, what); }

    struct DeclBox {
        G::NodeDecl *decl = nullptr;
    };
    struct ExecBox {
        G::ExecuteContext *context = nullptr;
        G::LoweringContext *lowering = nullptr;
        const SFT::Ffi::ScopedHandle *config = nullptr;
    };
    struct RecordBox {
        G::LoweringContext *lowering = nullptr;
        std::function<R::RenderGraphTextureAccess(R::RenderGraphTextureHandle)> texture;
        std::function<R::RenderGraphBufferAccess(R::RenderGraphBufferHandle)> buffer;
    };

    template <class T, class Handle>
    [[nodiscard]] SturdyResult resolve_box(Handle handle, HandleKind kind, T **out) noexcept {
        void *pointer = nullptr;
        const SturdyResult result = resolve_handle(handle.token, kind, &pointer);
        if (result == STURDY_OK) *out = static_cast<T *>(pointer);
        return result;
    }

    [[nodiscard]] SturdyResult config_of(SturdyNodeConfig config, const G::PropertyBag **out) noexcept {
        return resolve_box(config, HandleKind::NodeConfig, out);
    }

    // ---- enum translation: explicit, so a value this build does not know is an error rather than a cast ----

    [[nodiscard]] bool to_native(SturdyNodeKind kind, G::NodeKind *out) noexcept {
        switch (kind) {
        case STURDY_NODE_KIND_GRAPHICS: *out = G::NodeKind::Graphics; return true;
        case STURDY_NODE_KIND_COMPUTE: *out = G::NodeKind::Compute; return true;
        case STURDY_NODE_KIND_TRANSFER: *out = G::NodeKind::Transfer; return true;
        case STURDY_NODE_KIND_RAY_TRACING: *out = G::NodeKind::RayTracing; return true;
        case STURDY_NODE_KIND_CPU: *out = G::NodeKind::Cpu; return true;
        default: return false;
        }
    }

    [[nodiscard]] bool to_native(SturdyNodeQueue queue, G::QueueHint *out) noexcept {
        switch (queue) {
        case STURDY_NODE_QUEUE_ANY: *out = G::QueueHint::Any; return true;
        case STURDY_NODE_QUEUE_GRAPHICS: *out = G::QueueHint::Graphics; return true;
        case STURDY_NODE_QUEUE_COMPUTE: *out = G::QueueHint::Compute; return true;
        case STURDY_NODE_QUEUE_ASYNC_COMPUTE: *out = G::QueueHint::AsyncCompute; return true;
        case STURDY_NODE_QUEUE_TRANSFER: *out = G::QueueHint::Transfer; return true;
        default: return false;
        }
    }

    [[nodiscard]] bool to_native(SturdyNodePinAccess access, G::AccessKind *out) noexcept {
        static constexpr G::AccessKind table[] = {
            G::AccessKind::SampledRead,       G::AccessKind::StorageRead,           G::AccessKind::StorageWrite,         G::AccessKind::StorageReadWrite,
            G::AccessKind::ColorAttachmentWrite, G::AccessKind::DepthAttachmentWrite, G::AccessKind::DepthAttachmentRead, G::AccessKind::TransferRead,
            G::AccessKind::TransferWrite,     G::AccessKind::IndirectRead,          G::AccessKind::VertexIndexRead,      G::AccessKind::UniformRead,
            G::AccessKind::AccelerationStructureRead, G::AccessKind::AccelerationStructureBuild, G::AccessKind::Present, G::AccessKind::HostRead,
            G::AccessKind::Token};
        if (static_cast<unsigned>(access) >= sizeof(table) / sizeof(table[0])) return false;
        *out = table[static_cast<unsigned>(access)];
        return true;
    }

    [[nodiscard]] bool to_native(SturdyNodeMissingShaderPolicy policy, G::MissingShaderPolicy *out) noexcept {
        switch (policy) {
        case STURDY_NODE_MISSING_SHADER_SKIP: *out = G::MissingShaderPolicy::Skip; return true;
        case STURDY_NODE_MISSING_SHADER_USE_FALLBACK: *out = G::MissingShaderPolicy::UseFallback; return true;
        case STURDY_NODE_MISSING_SHADER_USE_PREVIOUS: *out = G::MissingShaderPolicy::UsePrevious; return true;
        case STURDY_NODE_MISSING_SHADER_PRESERVE_OUTPUT: *out = G::MissingShaderPolicy::PreserveOutput; return true;
        case STURDY_NODE_MISSING_SHADER_CLEAR_OUTPUT: *out = G::MissingShaderPolicy::ClearOutput; return true;
        case STURDY_NODE_MISSING_SHADER_DEFER: *out = G::MissingShaderPolicy::Defer; return true;
        default: return false;
        }
    }

    [[nodiscard]] bool to_native(SturdyNodeFailurePolicy policy, G::FailurePolicy *out) noexcept {
        switch (policy) {
        case STURDY_NODE_FAILURE_FAIL_EXECUTION: *out = G::FailurePolicy::FailExecution; return true;
        case STURDY_NODE_FAILURE_SKIP_NODE: *out = G::FailurePolicy::SkipNode; return true;
        case STURDY_NODE_FAILURE_OPTIONAL_EFFECT: *out = G::FailurePolicy::OptionalEffect; return true;
        default: return false;
        }
    }

    // ---- the node type ----

    /// Keeps a foreign `user` pointer alive for as long as anything that can still call back with it holds the returned pointer, then hands it to `release`.
    [[nodiscard]] std::shared_ptr<void> hold_user(void *user, SturdyNodeUserRelease release) {
        return std::shared_ptr<void>(user, [release](void *pointer) {
            if (release != nullptr) release(pointer);
        });
    }

    class ForeignNodeType final : public G::NodeType {
      public:
        ForeignNodeType(std::string name, const SturdyNodeTypeDesc &desc, bool frame_node)
            : name_(std::move(name)), describe_(desc.describe), execute_(desc.execute), user_holder_(hold_user(desc.user, desc.release)), user_(desc.user), frame_node_(frame_node) {}

        [[nodiscard]] std::string_view name() const noexcept override { return name_; }

        void describe(G::NodeDecl &decl, const G::PropertyBag &config) const override {
            if (describe_ != nullptr) {
                DeclBox box{&decl};
                const ScopedHandle decl_handle{HandleKind::NodeDecl, &box};
                const ScopedHandle config_handle{HandleKind::NodeConfig, const_cast<G::PropertyBag *>(&config)};
                describe_(SturdyNodeDecl{decl_handle.token()}, SturdyNodeConfig{config_handle.token()}, user_);
            }
            if (frame_node_ && (decl.find_pin("sequence_in", G::PinDirection::Input) == nullptr || decl.find_pin("sequence_out", G::PinDirection::Output) == nullptr)) {
                G::add_sequence_pins(decl);
            }
        }

        G::NodeResult execute(G::ExecuteContext &context) const override {
            if (execute_ == nullptr) return {};
            auto *lowering = context.backend_as<G::LoweringContext>();
            if (lowering == nullptr) return std::unexpected(G::NodeError{G::NodeError::Code::Unsupported, "a foreign node needs the render graph lowering to record passes"});
            const ScopedHandle config_handle{HandleKind::NodeConfig, const_cast<G::PropertyBag *>(context.config)};
            ExecBox box{&context, lowering, &config_handle};
            const ScopedHandle context_handle{HandleKind::NodeContext, &box};
            const SturdyResult result = execute_(SturdyNodeContext{context_handle.token()}, user_);
            if (result != STURDY_OK) {
                return std::unexpected(G::NodeError{G::NodeError::Code::Failed, "the foreign execute callback of '" + name_ + "' returned error " + std::to_string(static_cast<int>(result))});
            }
            return {};
        }

      private:
        std::string name_;
        SturdyNodeDescribeCallback describe_;
        SturdyNodeExecuteCallback execute_;
        std::shared_ptr<void> user_holder_; // releases the foreign user data when the last node/snapshot using this type is gone
        void *user_;
        bool frame_node_;
    };

    [[nodiscard]] SturdyResult exec_of(SturdyNodeContext context, ExecBox **out) noexcept { return resolve_box(context, HandleKind::NodeContext, out); }

    [[nodiscard]] R::RenderGraphTextureHandle graph_texture(SturdyNodeTexture texture) noexcept { return R::RenderGraphTextureHandle{texture.index}; }
    [[nodiscard]] R::RenderGraphBufferHandle graph_buffer(SturdyNodeBuffer buffer) noexcept { return R::RenderGraphBufferHandle{buffer.index}; }

    [[nodiscard]] SFT::UString label_of(const char *label, const char *fallback) { return SFT::UString::from_c_str(label != nullptr && label[0] != '\0' ? label : fallback); }

    /// Maps what a record callback returned onto the graph's result type.
    [[nodiscard]] SFT::Core::RendererResult record_result(SturdyResult result, const char *what) {
        if (result == STURDY_OK) return {};
        return SFT::Core::graphics_backend_error(SFT::Core::GraphicsBackendErrorCode::OperationFailed,
                                                 std::string("the foreign ") + what + " record callback returned error " + std::to_string(static_cast<int>(result)));
    }

    template <class Access>
    void declare_buffers(Access &builder, const SturdyNodeBufferAccess *buffers, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) {
            const SturdyNodeBufferAccess &b = buffers[i];
            builder.add_buffer(R::RenderGraphBufferAccessDesc{.buffer = graph_buffer(b.buffer),
                                                              .stages = static_cast<RHI::PipelineStage>(b.stages),
                                                              .access = static_cast<RHI::AccessFlags>(b.access),
                                                              .offset = b.offset,
                                                              .size = b.size,
                                                              .read = b.read != STURDY_FALSE,
                                                              .write = b.write != STURDY_FALSE});
        }
    }

} // namespace

namespace SFT::Ffi {

    std::shared_ptr<const Renderer::Graph::NodeType> make_foreign_node_type(std::string name, const SturdyNodeTypeDesc &desc, bool frame_node) {
        return std::make_shared<ForeignNodeType>(std::move(name), desc, frame_node);
    }

} // namespace SFT::Ffi

extern "C" {

// ---- declaration ----

SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_kind(SturdyNodeDecl decl, SturdyNodeKind kind) {
    return guarded([&]() -> SturdyResult {
        DeclBox *box = nullptr;
        if (const SturdyResult r = resolve_box(decl, HandleKind::NodeDecl, &box); r != STURDY_OK) return r;
        return to_native(kind, &box->decl->kind) ? STURDY_OK : invalid("unknown node kind");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_queue(SturdyNodeDecl decl, SturdyNodeQueue queue, SturdyBool required) {
    return guarded([&]() -> SturdyResult {
        DeclBox *box = nullptr;
        if (const SturdyResult r = resolve_box(decl, HandleKind::NodeDecl, &box); r != STURDY_OK) return r;
        if (!to_native(queue, &box->decl->queue)) return invalid("unknown queue hint");
        box->decl->queue_required = required != STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_side_effect(SturdyNodeDecl decl, SturdyBool side_effect) {
    return guarded([&]() -> SturdyResult {
        DeclBox *box = nullptr;
        if (const SturdyResult r = resolve_box(decl, HandleKind::NodeDecl, &box); r != STURDY_OK) return r;
        box->decl->side_effect = side_effect != STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_failure_policy(SturdyNodeDecl decl, SturdyNodeFailurePolicy policy) {
    return guarded([&]() -> SturdyResult {
        DeclBox *box = nullptr;
        if (const SturdyResult r = resolve_box(decl, HandleKind::NodeDecl, &box); r != STURDY_OK) return r;
        return to_native(policy, &box->decl->failure) ? STURDY_OK : invalid("unknown failure policy");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_missing_shader_policy(SturdyNodeDecl decl, SturdyNodeMissingShaderPolicy policy) {
    return guarded([&]() -> SturdyResult {
        DeclBox *box = nullptr;
        if (const SturdyResult r = resolve_box(decl, HandleKind::NodeDecl, &box); r != STURDY_OK) return r;
        return to_native(policy, &box->decl->missing_shader) ? STURDY_OK : invalid("unknown missing shader policy");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_decl_add_required_feature(SturdyNodeDecl decl, const char *feature) {
    return guarded([&]() -> SturdyResult {
        DeclBox *box = nullptr;
        if (const SturdyResult r = resolve_box(decl, HandleKind::NodeDecl, &box); r != STURDY_OK) return r;
        if (feature == nullptr || feature[0] == '\0') return invalid("feature must not be empty");
        box->decl->required_features.emplace_back(feature);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_decl_add_pin(SturdyNodeDecl decl, const SturdyNodePinDesc *pin) {
    return guarded([&]() -> SturdyResult {
        DeclBox *box = nullptr;
        if (const SturdyResult r = resolve_box(decl, HandleKind::NodeDecl, &box); r != STURDY_OK) return r;
        if (pin == nullptr) return invalid("pin must not be null");
        if (pin->struct_size < sizeof(SturdyNodePinDesc)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "pin->struct_size is too small");
        if (pin->name == nullptr || pin->name[0] == '\0') return invalid("a pin needs a name");
        if (box->decl->find_pin(pin->name, pin->direction == STURDY_NODE_PIN_OUTPUT ? G::PinDirection::Output : G::PinDirection::Input) != nullptr) {
            return invalid("the node already has a pin with that name and direction");
        }
        if (pin->direction != STURDY_NODE_PIN_INPUT && pin->direction != STURDY_NODE_PIN_OUTPUT) return invalid("unknown pin direction");

        G::PinDecl native;
        native.name = pin->name;
        native.direction = pin->direction == STURDY_NODE_PIN_OUTPUT ? G::PinDirection::Output : G::PinDirection::Input;
        if (!to_native(pin->access, &native.access)) return invalid("unknown pin access");
        native.optional = pin->optional != STURDY_FALSE;
        native.multi = pin->multi != STURDY_FALSE;
        native.exported = pin->exported != STURDY_FALSE;
        if (pin->semantic != nullptr) native.semantic = pin->semantic;
        if (pin->in_place_of != nullptr) native.in_place_of = pin->in_place_of;

        G::ResourceDesc resource;
        switch (pin->resource_kind) {
        case STURDY_NODE_RESOURCE_TEXTURE:
            resource.kind = G::ResourceKind::Texture;
            resource.type = "texture";
            resource.texture.format = static_cast<RHI::Format>(pin->format);
            resource.texture.extent = RHI::Extent3D{pin->width == 0 ? 1u : pin->width, pin->height == 0 ? 1u : pin->height, pin->depth_or_layers == 0 ? 1u : pin->depth_or_layers};
            resource.texture.mip_levels = pin->mip_levels == 0 ? 1u : pin->mip_levels;
            resource.texture.usage = static_cast<RHI::TextureUsage>(pin->texture_usage);
            break;
        case STURDY_NODE_RESOURCE_BUFFER:
            resource.kind = G::ResourceKind::Buffer;
            resource.type = "buffer";
            resource.buffer.size = pin->buffer_size;
            resource.buffer.usage = static_cast<RHI::BufferUsage>(pin->buffer_usage);
            break;
        case STURDY_NODE_RESOURCE_ACCELERATION_STRUCTURE:
            resource = G::ResourceDesc::acceleration_structure(pin->top_level != STURDY_FALSE, pin->buffer_size);
            break;
        case STURDY_NODE_RESOURCE_VALUE: resource = G::ResourceDesc::value(); break;
        default: return invalid("unknown resource kind");
        }
        if (pin->type != nullptr && pin->type[0] != '\0') resource.type = pin->type;
        resource.lifetime = pin->lifetime == STURDY_NODE_LIFETIME_PERSISTENT ? G::Lifetime::Persistent : G::Lifetime::Transient;
        if (pin->alias_forbidden != STURDY_FALSE) resource.alias = G::AliasPolicy::Forbidden;
        resource.late_bound = pin->late_bound != STURDY_FALSE;
        resource.history_depth = pin->history_depth;
        native.type = resource.type;
        if (native.direction == G::PinDirection::Output) native.resource = std::move(resource);
        box->decl->pins.push_back(std::move(native));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_decl_add_sequence_pins(SturdyNodeDecl decl) {
    return guarded([&]() -> SturdyResult {
        DeclBox *box = nullptr;
        if (const SturdyResult r = resolve_box(decl, HandleKind::NodeDecl, &box); r != STURDY_OK) return r;
        if (box->decl->find_pin("sequence_in", G::PinDirection::Input) != nullptr || box->decl->find_pin("sequence_out", G::PinDirection::Output) != nullptr) {
            return invalid("the node already declares sequence pins");
        }
        G::add_sequence_pins(*box->decl);
        return STURDY_OK;
    });
}

// ---- properties ----

SturdyResult STURDY_ABI_CALL sturdy_node_config_has(SturdyNodeConfig config, const char *key, SturdyBool *out_has) {
    return guarded([&]() -> SturdyResult {
        const G::PropertyBag *bag = nullptr;
        if (const SturdyResult r = config_of(config, &bag); r != STURDY_OK) return r;
        if (key == nullptr || out_has == nullptr) return invalid("key and the output pointer must not be null");
        *out_has = bag->find(key) != nullptr ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_config_bool(SturdyNodeConfig config, const char *key, SturdyBool fallback, SturdyBool *out_value) {
    return guarded([&]() -> SturdyResult {
        const G::PropertyBag *bag = nullptr;
        if (const SturdyResult r = config_of(config, &bag); r != STURDY_OK) return r;
        if (key == nullptr || out_value == nullptr) return invalid("key and the output pointer must not be null");
        *out_value = bag->get_bool(key, fallback != STURDY_FALSE) ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_config_int(SturdyNodeConfig config, const char *key, int64_t fallback, int64_t *out_value) {
    return guarded([&]() -> SturdyResult {
        const G::PropertyBag *bag = nullptr;
        if (const SturdyResult r = config_of(config, &bag); r != STURDY_OK) return r;
        if (key == nullptr || out_value == nullptr) return invalid("key and the output pointer must not be null");
        *out_value = static_cast<int64_t>(bag->get_int(key, static_cast<SFT::i64>(fallback)));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_config_double(SturdyNodeConfig config, const char *key, double fallback, double *out_value) {
    return guarded([&]() -> SturdyResult {
        const G::PropertyBag *bag = nullptr;
        if (const SturdyResult r = config_of(config, &bag); r != STURDY_OK) return r;
        if (key == nullptr || out_value == nullptr) return invalid("key and the output pointer must not be null");
        *out_value = bag->get_float(key, fallback);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_config_string(SturdyNodeConfig config, const char *key, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const G::PropertyBag *bag = nullptr;
        if (const SturdyResult r = config_of(config, &bag); r != STURDY_OK) return r;
        if (key == nullptr) return invalid("key must not be null");
        return copy_string_out(bag->get_string(key), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_config_doubles(SturdyNodeConfig config, const char *key, double *out_values, size_t capacity, size_t *out_count) {
    return guarded([&]() -> SturdyResult {
        const G::PropertyBag *bag = nullptr;
        if (const SturdyResult r = config_of(config, &bag); r != STURDY_OK) return r;
        if (key == nullptr || out_count == nullptr) return invalid("key and out_count must not be null");
        *out_count = 0;
        const G::PropertyValue *value = bag->find(key);
        if (value == nullptr || !std::holds_alternative<std::vector<SFT::f64>>(*value)) return STURDY_OK;
        const auto &numbers = std::get<std::vector<SFT::f64>>(*value);
        *out_count = numbers.size();
        if (out_values != nullptr) {
            for (size_t i = 0; i < numbers.size() && i < capacity; ++i) out_values[i] = numbers[i];
        }
        return STURDY_OK;
    });
}

// ---- execute ----

SturdyResult STURDY_ABI_CALL sturdy_node_context_config(SturdyNodeContext context, SturdyNodeConfig *out_config) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        if (out_config == nullptr) return invalid("out_config must not be null");
        out_config->token = box->config->token();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_context_path(SturdyNodeContext context, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        return copy_string_out(box->context->node_path, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_context_execution_index(SturdyNodeContext context, uint64_t *out_index) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        if (out_index == nullptr) return invalid("out_index must not be null");
        *out_index = box->context->execution_index;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_context_frame_index(SturdyNodeContext context, uint64_t *out_index) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        if (out_index == nullptr) return invalid("out_index must not be null");
        *out_index = box->context->frame_index;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_pin_connected(SturdyNodeContext context, const char *pin, SturdyBool *out_connected) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        if (pin == nullptr || out_connected == nullptr) return invalid("pin and the output pointer must not be null");
        *out_connected = box->context->is_connected(pin) ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_pin_texture(SturdyNodeContext context, const char *pin, SturdyNodeTexture *out_texture) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        if (pin == nullptr || out_texture == nullptr) return invalid("pin and the output pointer must not be null");
        const R::RenderGraphTextureHandle texture = box->lowering->texture(*box->context, pin);
        if (!texture) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the pin is not connected or is not backed by a texture");
        out_texture->index = texture.index;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_pin_buffer(SturdyNodeContext context, const char *pin, SturdyNodeBuffer *out_buffer) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        if (pin == nullptr || out_buffer == nullptr) return invalid("pin and the output pointer must not be null");
        const R::RenderGraphBufferHandle buffer = box->lowering->buffer(*box->context, pin);
        if (!buffer) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the pin is not connected or is not backed by a buffer");
        out_buffer->index = buffer.index;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_add_compute_pass(SturdyNodeContext context, const SturdyNodeComputePassDesc *desc, SturdyNodeComputeRecordCallback record, void *user,
                                                          SturdyNodeUserRelease release) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        if (desc == nullptr || record == nullptr) return invalid("desc and record must not be null");
        if (desc->struct_size < sizeof(SturdyNodeComputePassDesc)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "desc->struct_size is too small");
        if ((desc->sampled_textures == nullptr && desc->sampled_texture_count != 0) || (desc->storage_textures == nullptr && desc->storage_texture_count != 0) ||
            (desc->buffers == nullptr && desc->buffer_count != 0)) {
            return invalid("an access list with a count must not be null");
        }
        G::LoweringContext *lowering = box->lowering;
        const SFT::UString label = label_of(desc->label, "foreign compute pass"); // the graph takes a view of it, so it must be a named value
        auto &builder = lowering->graph.add_compute_pass(label);
        for (uint32_t i = 0; i < desc->sampled_texture_count; ++i) builder.add_sampled_texture(graph_texture(desc->sampled_textures[i]));
        for (uint32_t i = 0; i < desc->storage_texture_count; ++i) {
            builder.add_storage_texture(R::RenderGraphStorageTextureAccessDesc{.texture = graph_texture(desc->storage_textures[i].texture),
                                                                              .read = desc->storage_textures[i].read != STURDY_FALSE,
                                                                              .write = desc->storage_textures[i].write != STURDY_FALSE});
        }
        declare_buffers(builder, desc->buffers, desc->buffer_count);
        const bool raw = desc->raw_encoder != STURDY_FALSE;
        if (raw) builder.set_raw_encoder();
        if (desc->side_effect != STURDY_FALSE) builder.set_side_effect();
        // From here the pass cannot fail to be declared: the engine owns `user` until the graph that holds this callback is destroyed.
        builder.set_execute([lowering, record, user, raw, holder = hold_user(user, release)](R::RenderGraphComputeContext &cc) -> SFT::Core::RendererResult {
            RecordBox rb;
            rb.lowering = lowering;
            rb.texture = [&cc](R::RenderGraphTextureHandle h) { return cc.texture(h); };
            rb.buffer = [&cc](R::RenderGraphBufferHandle h) { return cc.buffer(h); };
            const ScopedHandle record_handle{HandleKind::NodeRecord, &rb};
            const ScopedHandle encoder_handle{HandleKind::CommandEncoder, &cc.command_encoder()};
            SturdyComputePassEncoder pass{0};
            std::unique_ptr<ScopedHandle> pass_handle;
            if (!raw) {
                pass_handle = std::make_unique<ScopedHandle>(HandleKind::ComputePassEncoder, &cc.compute_pass());
                pass.token = pass_handle->token();
            }
            return record_result(record(SturdyNodeRecord{record_handle.token()}, SturdyCommandEncoder{encoder_handle.token()}, pass, user), "compute");
        });
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_add_render_pass(SturdyNodeContext context, const SturdyNodeRenderPassDesc *desc, SturdyNodeRenderRecordCallback record, void *user,
                                                         SturdyNodeUserRelease release) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        if (desc == nullptr || record == nullptr) return invalid("desc and record must not be null");
        if (desc->struct_size < sizeof(SturdyNodeRenderPassDesc)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "desc->struct_size is too small");
        if ((desc->color_attachments == nullptr && desc->color_attachment_count != 0) || (desc->sampled_textures == nullptr && desc->sampled_texture_count != 0) ||
            (desc->buffers == nullptr && desc->buffer_count != 0)) {
            return invalid("an attachment or access list with a count must not be null");
        }
        if (desc->color_attachment_count == 0 && desc->depth_attachment == nullptr) return invalid("a render pass needs at least one attachment");
        G::LoweringContext *lowering = box->lowering;
        const SFT::UString label = label_of(desc->label, "foreign render pass");
        auto &builder = lowering->graph.add_render_pass(label);
        for (uint32_t i = 0; i < desc->color_attachment_count; ++i) {
            const SturdyNodeColorAttachment &c = desc->color_attachments[i];
            builder.add_color_attachment(R::RenderGraphColorAttachmentDesc{.texture = graph_texture(c.texture),
                                                                          .load_op = static_cast<RHI::LoadOp>(c.load_op),
                                                                          .store_op = static_cast<RHI::StoreOp>(c.store_op),
                                                                          .clear_color = RHI::ClearColor{c.clear_color[0], c.clear_color[1], c.clear_color[2], c.clear_color[3]}});
        }
        if (desc->depth_attachment != nullptr) {
            const SturdyNodeDepthAttachment &d = *desc->depth_attachment;
            R::RenderGraphDepthStencilAttachmentDesc depth{};
            depth.texture = graph_texture(d.texture);
            depth.depth_load_op = static_cast<RHI::LoadOp>(d.load_op);
            depth.depth_store_op = static_cast<RHI::StoreOp>(d.store_op);
            depth.clear_value.depth = d.clear_depth;
            depth.clear_value.stencil = d.clear_stencil;
            builder.set_depth_stencil_attachment(depth);
        }
        for (uint32_t i = 0; i < desc->sampled_texture_count; ++i) {
            builder.add_sampled_texture(R::RenderGraphSampledTextureReadDesc{.texture = graph_texture(desc->sampled_textures[i])});
        }
        declare_buffers(builder, desc->buffers, desc->buffer_count);
        builder.set_render_area(RHI::Rect2D{.x = desc->render_area_x, .y = desc->render_area_y, .width = desc->render_area_width, .height = desc->render_area_height});
        builder.set_execute([lowering, record, user, holder = hold_user(user, release)](R::RenderGraphContext &rc) -> SFT::Core::RendererResult {
            RecordBox rb;
            rb.lowering = lowering;
            rb.texture = [&rc](R::RenderGraphTextureHandle h) { return rc.texture(h); };
            rb.buffer = [&rc](R::RenderGraphBufferHandle h) { return rc.buffer(h); };
            const ScopedHandle record_handle{HandleKind::NodeRecord, &rb};
            const ScopedHandle pass_handle{HandleKind::RenderPassEncoder, &rc.render_pass()};
            return record_result(record(SturdyNodeRecord{record_handle.token()}, SturdyRenderPassEncoder{pass_handle.token()}, user), "render");
        });
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_add_copy_pass(SturdyNodeContext context, const char *label, SturdyNodeTexture source, SturdyNodeTexture destination) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        box->lowering->graph.add_copy_pass(R::RenderGraphCopyDesc{.source = graph_texture(source), .destination = graph_texture(destination), .label = label_of(label, "foreign copy")});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_add_blit_pass(SturdyNodeContext context, const char *label, SturdyNodeTexture source, SturdyNodeTexture destination,
                                                       SturdyBool linear_filter) {
    return guarded([&]() -> SturdyResult {
        ExecBox *box = nullptr;
        if (const SturdyResult r = exec_of(context, &box); r != STURDY_OK) return r;
        box->lowering->graph.add_blit_pass(R::RenderGraphBlitDesc{.source = graph_texture(source),
                                                                  .destination = graph_texture(destination),
                                                                  .filter = linear_filter != STURDY_FALSE ? RHI::Filter::Linear : RHI::Filter::Nearest,
                                                                  .label = label_of(label, "foreign blit")});
        return STURDY_OK;
    });
}

// ---- record ----

SturdyResult STURDY_ABI_CALL sturdy_node_record_texture(SturdyNodeRecord record, SturdyNodeTexture texture, SturdyTexture *out_texture, SturdyTextureView *out_view) {
    return guarded([&]() -> SturdyResult {
        RecordBox *box = nullptr;
        if (const SturdyResult r = resolve_box(record, HandleKind::NodeRecord, &box); r != STURDY_OK) return r;
        if (out_texture == nullptr) return invalid("out_texture must not be null");
        const R::RenderGraphTextureAccess access = box->texture(graph_texture(texture));
        if (!access.texture) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the graph texture has no allocation (was it declared in this pass?)");
        out_texture->id = access.texture.value;
        if (out_view != nullptr) out_view->id = access.default_view.value;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_record_buffer(SturdyNodeRecord record, SturdyNodeBuffer buffer, SturdyBuffer *out_buffer) {
    return guarded([&]() -> SturdyResult {
        RecordBox *box = nullptr;
        if (const SturdyResult r = resolve_box(record, HandleKind::NodeRecord, &box); r != STURDY_OK) return r;
        if (out_buffer == nullptr) return invalid("out_buffer must not be null");
        const R::RenderGraphBufferAccess access = box->buffer(graph_buffer(buffer));
        if (!access) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the graph buffer has no allocation (was it declared in this pass?)");
        out_buffer->id = access.buffer.value;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_node_record_adopt_bind_group(SturdyNodeRecord record, SturdyBindGroup bind_group) {
    return guarded([&]() -> SturdyResult {
        RecordBox *box = nullptr;
        if (const SturdyResult r = resolve_box(record, HandleKind::NodeRecord, &box); r != STURDY_OK) return r;
        if (bind_group.id == 0) return invalid("bind_group must be a valid handle");
        box->lowering->adopt(RHI::BindGroupHandle{bind_group.id});
        return STURDY_OK;
    });
}

} // extern "C"
