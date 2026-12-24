#pragma once

// The vocabulary of the node render graph (plans/render-graph-v2.md): ids, pins, resource declarations, the property bag nodes are configured with,
// and diagnostics. Pure data; nothing here touches a GPU, so everything built on it compiles and tests without a device.

#include <Foundation/Foundation.hpp>

#include <array>
#include <bit>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <RHI/RHI.hpp>

namespace SFT::Renderer::Graph {

    /// Index + generation: stays valid across edits of the definition and is never reused for another node.
    struct NodeId {
        u32 index = ~0u;
        u32 generation = 0;
        [[nodiscard]] constexpr explicit operator bool() const noexcept { return index != ~0u; }
        [[nodiscard]] friend constexpr bool operator==(NodeId, NodeId) noexcept = default;
        [[nodiscard]] friend constexpr auto operator<=>(NodeId, NodeId) noexcept = default;
    };

    struct EdgeId {
        u32 index = ~0u;
        u32 generation = 0;
        [[nodiscard]] constexpr explicit operator bool() const noexcept { return index != ~0u; }
        [[nodiscard]] friend constexpr bool operator==(EdgeId, EdgeId) noexcept = default;
    };

    // ---- hashing ---------------------------------------------------------------------------------------------------------------------

    [[nodiscard]] constexpr u64 hash_combine(u64 seed, u64 value) noexcept {
        // splitmix-style mix; order dependent.
        value += 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2);
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
        return seed ^ (value ^ (value >> 31));
    }

    [[nodiscard]] constexpr u64 hash_string(std::string_view text) noexcept {
        u64 h = 1469598103934665603ull;
        for (const char c : text) {
            h = (h ^ static_cast<u8>(c)) * 1099511628211ull;
        }
        return h;
    }

    /// The same hash over a `UString`'s UTF-8 bytes (so it matches the `string_view` overload for the same text).
    template <std::same_as<UString> T>
    [[nodiscard]] inline u64 hash_string(const T &text) noexcept {
        return hash_string(text.cpp_string_view());
    }

    // ---- property bag ----------------------------------------------------------------------------------------------------------------

    using PropertyValue = std::variant<bool, i64, f64, UString, std::vector<f64>>;

    /// A node's configuration: named values of a few plain kinds. Ordered, so it hashes and serializes deterministically.
    class PropertyBag {
      public:
        PropertyBag() = default;
        PropertyBag(std::initializer_list<std::pair<const UString, PropertyValue>> values) : values_(values) {}

        PropertyBag &set(UString key, PropertyValue value) {
            values_[std::move(key)] = std::move(value);
            return *this;
        }
        bool erase(const ustr &key) { return values_.erase(UString{key}) != 0; }
        [[nodiscard]] bool contains(const ustr &key) const { return values_.contains(UString{key}); }
        [[nodiscard]] const PropertyValue *find(const ustr &key) const {
            const auto it = values_.find(UString{key});
            return it == values_.end() ? nullptr : &it->second;
        }
        [[nodiscard]] bool get_bool(const ustr &key, bool fallback = false) const {
            const PropertyValue *v = find(key);
            return v != nullptr && std::holds_alternative<bool>(*v) ? std::get<bool>(*v) : fallback;
        }
        [[nodiscard]] i64 get_int(const ustr &key, i64 fallback = 0) const {
            const PropertyValue *v = find(key);
            if (v == nullptr) return fallback;
            if (std::holds_alternative<i64>(*v)) return std::get<i64>(*v);
            if (std::holds_alternative<f64>(*v)) return static_cast<i64>(std::get<f64>(*v));
            return fallback;
        }
        [[nodiscard]] f64 get_float(const ustr &key, f64 fallback = 0.0) const {
            const PropertyValue *v = find(key);
            if (v == nullptr) return fallback;
            if (std::holds_alternative<f64>(*v)) return std::get<f64>(*v);
            if (std::holds_alternative<i64>(*v)) return static_cast<f64>(std::get<i64>(*v));
            return fallback;
        }
        [[nodiscard]] UString get_string(const ustr &key, UString fallback = {}) const {
            const PropertyValue *v = find(key);
            return v != nullptr && std::holds_alternative<UString>(*v) ? std::get<UString>(*v) : std::move(fallback);
        }
        [[nodiscard]] const std::map<UString, PropertyValue> &values() const noexcept { return values_; }
        [[nodiscard]] bool empty() const noexcept { return values_.empty(); }
        [[nodiscard]] u64 hash() const noexcept {
            u64 h = 0x1234567;
            for (const auto &[key, value] : values_) {
                h = hash_combine(h, hash_string(key.cpp_string_view()));
                h = hash_combine(h, value.index());
                std::visit(
                    [&](const auto &v) {
                        using T = std::decay_t<decltype(v)>;
                        if constexpr (std::is_same_v<T, bool>) h = hash_combine(h, v ? 1u : 0u);
                        else if constexpr (std::is_same_v<T, i64>) h = hash_combine(h, static_cast<u64>(v));
                        else if constexpr (std::is_same_v<T, f64>) h = hash_combine(h, std::bit_cast<u64>(v));
                        else if constexpr (std::is_same_v<T, UString>) h = hash_combine(h, hash_string(v.cpp_string_view()));
                        else for (const f64 x : v) h = hash_combine(h, std::bit_cast<u64>(x));
                    },
                    value);
            }
            return h;
        }
        [[nodiscard]] friend bool operator==(const PropertyBag &, const PropertyBag &) = default;

      private:
        std::map<UString, PropertyValue> values_;
    };

    // ---- resources -------------------------------------------------------------------------------------------------------------------

    enum class ResourceKind : u8 {
        Texture,
        Buffer,
        AccelerationStructure,
        /// A small CPU-side value or token that only carries ordering/dependency (no GPU memory).
        Value,
        /// An application-defined resource; `ResourceDesc::type` names it.
        Custom,
    };

    /// How long a resource's contents must survive.
    enum class Lifetime : u8 {
        /// Lives from its producer's first use to its last consumer's last use; memory may be shared with others.
        Transient,
        /// Kept across executions until released explicitly (history, simulation state, caches).
        Persistent,
        /// Owned by the application: imported, or exported out of the graph. The graph never destroys it.
        External,
    };

    enum class AliasPolicy : u8 { Allowed, Forbidden };

    struct TextureResource {
        RHI::TextureDimension dimension = RHI::TextureDimension::Dim2D;
        RHI::Format format = RHI::Format::Undefined;
        RHI::Extent3D extent{1, 1, 1};
        u32 mip_levels = 1;
        /// Array layers (6 per cube). For `Dim3D` the depth is `extent.depth_or_layers`.
        u32 layers = 1;
        RHI::SampleCount samples = RHI::SampleCount::X1;
        RHI::TextureUsage usage = RHI::TextureUsage::Sampled;
        /// When set, the extent is `scale` times the named size source's extent (see `GraphSizes`), so one change of resolution resizes every
        /// resource tied to it without touching the definition.
        UString size_source;
        f32 size_scale = 1.0f;
        [[nodiscard]] friend bool operator==(const TextureResource &a, const TextureResource &b) noexcept {
            return a.dimension == b.dimension && a.format == b.format && a.extent.width == b.extent.width && a.extent.height == b.extent.height &&
                   a.extent.depth_or_layers == b.extent.depth_or_layers && a.mip_levels == b.mip_levels && a.layers == b.layers && a.samples == b.samples &&
                   a.usage == b.usage && a.size_source == b.size_source && a.size_scale == b.size_scale;
        }
    };

    struct BufferResource {
        u64 size = 0;
        RHI::BufferUsage usage = RHI::BufferUsage::Storage;
        bool host_readable = false;
        [[nodiscard]] friend bool operator==(const BufferResource &, const BufferResource &) = default;
    };

    /// What an output pin produces. `type` is the open type name connections are checked by ("texture", "buffer", "acceleration_structure",
    /// "value", or anything an application registers).
    struct ResourceDesc {
        ResourceKind kind = ResourceKind::Texture;
        UString type = "texture";
        TextureResource texture{};
        BufferResource buffer{};
        /// Size of a `Custom` resource, for the allocator and the alias planner. For an acceleration structure: its storage size.
        u64 custom_bytes = 0;
        /// Acceleration structures: false = bottom level (geometry), true = top level (instances).
        bool top_level = false;
        /// Nothing is allocated for it: the producing node creates the resource itself while it executes and binds it with
        /// `LoweringContext::bind_texture` / `bind_buffer` (an engine frame feature publishes its own textures this way).
        bool late_bound = false;
        Lifetime lifetime = Lifetime::Transient;
        AliasPolicy alias = AliasPolicy::Allowed;
        /// Names a pool (and its budget) in the render-target pool; empty means the default pool.
        UString pool;
        /// How many past executions of this resource's producer a temporal edge may read (the graph keeps `history_depth + 1` copies).
        u32 history_depth = 0;
        UString label;

        [[nodiscard]] static ResourceDesc texture_2d(RHI::Format format, u32 width, u32 height, RHI::TextureUsage usage = RHI::TextureUsage::Sampled | RHI::TextureUsage::ColorAttachment) {
            ResourceDesc d;
            d.kind = ResourceKind::Texture;
            d.type = "texture";
            d.texture.format = format;
            d.texture.extent = RHI::Extent3D{width, height, 1};
            d.texture.usage = usage;
            return d;
        }
        [[nodiscard]] static ResourceDesc storage_buffer(u64 size, RHI::BufferUsage usage = RHI::BufferUsage::Storage) {
            ResourceDesc d;
            d.kind = ResourceKind::Buffer;
            d.type = "buffer";
            d.buffer.size = size;
            d.buffer.usage = usage;
            return d;
        }
        /// A ray-tracing acceleration structure of `size` bytes (see `rt.blas_build` / `rt.tlas_build` and `acceleration_structure_size`).
        [[nodiscard]] static ResourceDesc acceleration_structure(bool top_level, u64 size) {
            ResourceDesc d;
            d.kind = ResourceKind::AccelerationStructure;
            d.type = "acceleration_structure";
            d.custom_bytes = size;
            d.top_level = top_level;
            d.alias = AliasPolicy::Forbidden;
            return d;
        }
        [[nodiscard]] static ResourceDesc value() {
            ResourceDesc d;
            d.kind = ResourceKind::Value;
            d.type = "value";
            d.alias = AliasPolicy::Forbidden;
            return d;
        }

        /// Estimated GPU bytes (exact for plain formats; block-compressed formats use their block size).
        [[nodiscard]] u64 estimated_bytes() const noexcept;
        /// Everything that decides whether an allocation can serve this description (not the label or pool).
        [[nodiscard]] u64 hash() const noexcept;
        /// True when `other` may take the memory of this resource: same kind, and for textures an identical layout.
        [[nodiscard]] bool alias_compatible(const ResourceDesc &other) const noexcept;
        [[nodiscard]] friend bool operator==(const ResourceDesc &, const ResourceDesc &) = default;
    };

    // ---- pins ------------------------------------------------------------------------------------------------------------------------

    enum class PinDirection : u8 { Input, Output };

    /// How a node touches a resource through a pin. Backend neutral; the lowering maps each to the pipeline stage + access + layout it needs.
    enum class AccessKind : u8 {
        SampledRead,
        StorageRead,
        StorageWrite,
        StorageReadWrite,
        ColorAttachmentWrite,
        DepthAttachmentWrite,
        DepthAttachmentRead,
        TransferRead,
        TransferWrite,
        IndirectRead,
        VertexIndexRead,
        UniformRead,
        AccelerationStructureRead,
        AccelerationStructureBuild,
        Present,
        HostRead,
        /// A pure ordering/value dependency; touches no GPU memory.
        Token,
    };

    [[nodiscard]] constexpr bool access_writes(AccessKind kind) noexcept {
        switch (kind) {
            case AccessKind::StorageWrite:
            case AccessKind::StorageReadWrite:
            case AccessKind::ColorAttachmentWrite:
            case AccessKind::DepthAttachmentWrite:
            case AccessKind::TransferWrite:
            case AccessKind::AccelerationStructureBuild:
                return true;
            default:
                return false;
        }
    }

    /// Accesses of the same layout class need no layout transition between them (read-after-read is free inside a class).
    [[nodiscard]] constexpr u32 access_layout_class(AccessKind kind) noexcept {
        switch (kind) {
            case AccessKind::SampledRead:
            case AccessKind::DepthAttachmentRead: return 1;
            case AccessKind::StorageRead:
            case AccessKind::StorageWrite:
            case AccessKind::StorageReadWrite: return 2;
            case AccessKind::ColorAttachmentWrite: return 3;
            case AccessKind::DepthAttachmentWrite: return 4;
            case AccessKind::TransferRead: return 5;
            case AccessKind::TransferWrite: return 6;
            case AccessKind::Present: return 7;
            default: return 0;
        }
    }

    struct PinDecl {
        UString name;
        PinDirection direction = PinDirection::Input;
        /// The connection type; an input also accepts the names in `accepts`.
        UString type = "texture";
        std::vector<UString> accepts;
        /// An optional input may stay unconnected (the node asks `is_connected`); a required one is a validation error when unconnected.
        bool optional = false;
        /// An input that takes any number of connections (a list of textures).
        bool multi = false;
        AccessKind access = AccessKind::SampledRead;
        /// Output only: what is produced.
        ResourceDesc resource{};
        /// Output only: names an input pin of the same node whose resource this output updates in place (a new version of the same allocation).
        UString in_place_of;
        /// In a frame host: the frame's blackboard name this pin stands for ("sturdy.render.gbuffer-albedo"). Before a node runs, its connected
        /// input pins publish their texture/buffer under their semantic; after it ran, its output pins do (or, for late-bound outputs, are bound
        /// to what the node published). That is how engine passes and your own nodes exchange the frame's textures through ordinary connections.
        UString semantic;
        /// Output only: the application can take this resource out of the graph (export). It keeps the node alive.
        bool exported = false;
        /// Input only: requirements on the connected resource beyond its type (usage flags the producer must declare).
        RHI::TextureUsage required_texture_usage = RHI::TextureUsage::None;
        RHI::BufferUsage required_buffer_usage = RHI::BufferUsage::None;
    };

    // ---- node declaration ------------------------------------------------------------------------------------------------------------

    enum class NodeKind : u8 {
        Graphics,
        Compute,
        Transfer,
        RayTracing,
        /// CPU-only work (uploads, preparation); needs no queue.
        Cpu,
    };

    enum class QueueHint : u8 {
        /// The compiler decides.
        Any,
        Graphics,
        Compute,
        /// A compute node that is a good candidate for the async-compute queue.
        AsyncCompute,
        Transfer,
    };

    /// What happens when a pipeline this node needs is not ready (or does not exist yet). Explicit because consumers may depend on the output.
    enum class MissingShaderPolicy : u8 {
        /// Do not run the node this execution; dependents that need its output are skipped too.
        Skip,
        /// Run the node with `fallback_pipeline` in place of the missing one.
        UseFallback,
        /// Run with the last ready variant of the same logical shader, if any (else behaves like Skip).
        UsePrevious,
        /// Do not run the node; its outputs keep whatever they last held, and dependents run.
        PreserveOutput,
        /// Do not run the node; its outputs are cleared to `clear_value`, and dependents run.
        ClearOutput,
        /// Leave the node out of this execution without invalidating dependents' plans; reconsidered next execution.
        Defer,
    };

    /// What happens when the node itself fails (shader failure, allocation failure, an error from `execute`).
    enum class FailurePolicy : u8 {
        /// The whole execution fails.
        FailExecution,
        /// The node and the nodes that need its output are skipped; everything else runs.
        SkipNode,
        /// As SkipNode, but dependents with the output as an optional input still run.
        OptionalEffect,
    };

    /// Identifies a pipeline the service builds (see PipelineService). `hash` covers every input that decides compatibility.
    struct PipelineKey {
        u64 hash = 0;
        UString label;
        [[nodiscard]] friend bool operator==(const PipelineKey &a, const PipelineKey &b) noexcept { return a.hash == b.hash; }
    };

    struct PipelineRequirement {
        PipelineKey key;
        /// Used when the node's policy is `UseFallback`.
        PipelineKey fallback;
        /// Same logical shader across variants, for `UsePrevious`.
        UString logical_name;
    };

    struct NodeDecl {
        std::vector<PinDecl> pins;
        NodeKind kind = NodeKind::Graphics;
        QueueHint queue = QueueHint::Any;
        /// When true the queue hint must be honoured or compilation reports an error (otherwise it is a preference).
        bool queue_required = false;
        /// Keeps the node alive even when nothing reads its outputs (presentation, a readback, a debug draw).
        bool side_effect = false;
        MissingShaderPolicy missing_shader = MissingShaderPolicy::Skip;
        FailurePolicy failure = FailurePolicy::FailExecution;
        std::array<f32, 4> clear_value{0, 0, 0, 0};
        std::vector<PipelineRequirement> pipelines;
        /// Backend capabilities the node needs ("ray_tracing", "mesh_shaders", ...); unsupported ones invalidate the node.
        std::vector<UString> required_features;

        [[nodiscard]] const PinDecl *find_pin(const ustr &name, PinDirection direction) const noexcept {
            for (const PinDecl &pin : pins) {
                if (pin.direction == direction && pin.name == name) return &pin;
            }
            return nullptr;
        }
        [[nodiscard]] u64 signature_hash() const noexcept;
    };

    // ---- diagnostics -----------------------------------------------------------------------------------------------------------------

    enum class Severity : u8 { Info, Warning, Error };

    struct Diagnostic {
        Severity severity = Severity::Error;
        /// Stable machine-readable code ("cycle", "missing-input", "type-mismatch", ...).
        UString code;
        /// The node path (flattened subgraph paths use '/'); empty for graph-wide diagnostics.
        UString node;
        UString pin;
        UString message;
    };

    struct GraphError {
        enum class Code : u8 {
            UnknownNodeType,
            UnknownNode,
            UnknownPin,
            DuplicateName,
            DirectionMismatch,
            TypeMismatch,
            InputAlreadyConnected,
            UnknownEdge,
            InvalidArgument,
            Stale,
        };
        Code code = Code::InvalidArgument;
        UString message;
    };

} // namespace SFT::Renderer::Graph
