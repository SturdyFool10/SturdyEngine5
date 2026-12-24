#include <Renderer/Graph/Types.hpp>

namespace SFT::Renderer::Graph {

    namespace {

        /// Bytes per texel (a 4x4 block-compressed format is reported per texel: BC1/BC4 are half a byte).
        [[nodiscard]] f64 bytes_per_texel(RHI::Format format) noexcept {
            using F = RHI::Format;
            switch (format) {
                case F::R8Unorm: case F::R8Snorm: case F::R8Uint: case F::R8Sint: return 1.0;
                case F::RG8Unorm: case F::RG8Snorm: case F::RG8Uint: case F::RG8Sint: return 2.0;
                case F::R16Uint: case F::R16Sint: case F::R16Float: case F::D16Unorm: return 2.0;
                case F::RG16Uint: case F::RG16Sint: case F::RG16Float: return 4.0;
                case F::RGBA16Uint: case F::RGBA16Sint: case F::RGBA16Float: return 8.0;
                case F::R32Uint: case F::R32Sint: case F::R32Float: return 4.0;
                case F::RG32Uint: case F::RG32Sint: case F::RG32Float: return 8.0;
                case F::RGBA32Uint: case F::RGBA32Sint: case F::RGBA32Float: return 16.0;
                case F::D24UnormS8Uint: case F::D32Float: return 4.0;
                case F::D32FloatS8Uint: return 8.0;
                case F::BC1Unorm: case F::BC1UnormSrgb: case F::BC4Unorm: return 0.5;
                case F::BC3Unorm: case F::BC3UnormSrgb: case F::BC5Unorm: case F::BC7Unorm: case F::BC7UnormSrgb: return 1.0;
                case F::Undefined: return 0.0;
                default: return 4.0; // the 32-bit packed formats (RGBA8, BGRA8, RGB10A2, RG11B10)
            }
        }

    } // namespace

    u64 ResourceDesc::estimated_bytes() const noexcept {
        switch (kind) {
            case ResourceKind::Texture: {
                const TextureResource &t = texture;
                f64 total = 0.0;
                u32 w = std::max(1u, t.extent.width);
                u32 h = std::max(1u, t.extent.height);
                u32 d = t.dimension == RHI::TextureDimension::Dim3D ? std::max(1u, t.extent.depth_or_layers) : 1u;
                const u32 layers = t.dimension == RHI::TextureDimension::Dim3D ? 1u : std::max(1u, t.layers);
                for (u32 mip = 0; mip < std::max(1u, t.mip_levels); ++mip) {
                    total += static_cast<f64>(w) * h * d;
                    w = std::max(1u, w / 2);
                    h = std::max(1u, h / 2);
                    d = std::max(1u, d / 2);
                }
                total *= bytes_per_texel(t.format) * layers * static_cast<f64>(static_cast<u32>(t.samples));
                return static_cast<u64>(total);
            }
            case ResourceKind::Buffer: return buffer.size;
            case ResourceKind::AccelerationStructure:
            case ResourceKind::Custom: return custom_bytes != 0 ? custom_bytes : buffer.size;
            case ResourceKind::Value: return 0;
        }
        return 0;
    }

    u64 ResourceDesc::hash() const noexcept {
        u64 h = hash_combine(static_cast<u64>(kind), hash_string(type));
        h = hash_combine(h, static_cast<u64>(texture.dimension));
        h = hash_combine(h, static_cast<u64>(texture.format));
        h = hash_combine(h, texture.extent.width);
        h = hash_combine(h, texture.extent.height);
        h = hash_combine(h, texture.extent.depth_or_layers);
        h = hash_combine(h, texture.mip_levels);
        h = hash_combine(h, texture.layers);
        h = hash_combine(h, static_cast<u64>(texture.samples));
        h = hash_combine(h, static_cast<u64>(texture.usage));
        h = hash_combine(h, hash_string(texture.size_source));
        h = hash_combine(h, std::bit_cast<u32>(texture.size_scale));
        h = hash_combine(h, buffer.size);
        h = hash_combine(h, static_cast<u64>(buffer.usage));
        h = hash_combine(h, buffer.host_readable ? 1u : 0u);
        h = hash_combine(h, custom_bytes);
        h = hash_combine(h, top_level ? 1u : 0u);
        h = hash_combine(h, late_bound ? 1u : 0u);
        h = hash_combine(h, static_cast<u64>(lifetime));
        h = hash_combine(h, static_cast<u64>(alias));
        h = hash_combine(h, history_depth);
        return h;
    }

    bool ResourceDesc::alias_compatible(const ResourceDesc &other) const noexcept {
        if (alias != AliasPolicy::Allowed || other.alias != AliasPolicy::Allowed) return false;
        if (lifetime != Lifetime::Transient || other.lifetime != Lifetime::Transient) return false;
        if (history_depth != 0 || other.history_depth != 0) return false;
        if (kind != other.kind || type != other.type || pool != other.pool) return false;
        switch (kind) {
            case ResourceKind::Texture: return texture == other.texture;
            case ResourceKind::Buffer: return buffer == other.buffer;
            case ResourceKind::Custom:
            case ResourceKind::AccelerationStructure: return custom_bytes == other.custom_bytes && buffer == other.buffer;
            case ResourceKind::Value: return false;
        }
        return false;
    }

    u64 NodeDecl::signature_hash() const noexcept {
        u64 h = hash_combine(static_cast<u64>(kind), static_cast<u64>(queue));
        h = hash_combine(h, queue_required ? 1u : 0u);
        h = hash_combine(h, side_effect ? 1u : 0u);
        h = hash_combine(h, static_cast<u64>(missing_shader));
        h = hash_combine(h, static_cast<u64>(failure));
        for (const f32 c : clear_value) h = hash_combine(h, std::bit_cast<u32>(c));
        for (const PinDecl &pin : pins) {
            h = hash_combine(h, hash_string(pin.name));
            h = hash_combine(h, static_cast<u64>(pin.direction));
            h = hash_combine(h, hash_string(pin.type));
            for (const UString &a : pin.accepts) h = hash_combine(h, hash_string(a.cpp_string_view()));
            h = hash_combine(h, pin.optional ? 1u : 0u);
            h = hash_combine(h, pin.multi ? 1u : 0u);
            h = hash_combine(h, static_cast<u64>(pin.access));
            h = hash_combine(h, pin.resource.hash());
            h = hash_combine(h, hash_string(pin.in_place_of));
            h = hash_combine(h, hash_string(pin.semantic));
            h = hash_combine(h, pin.exported ? 1u : 0u);
            h = hash_combine(h, static_cast<u64>(pin.required_texture_usage));
            h = hash_combine(h, static_cast<u64>(pin.required_buffer_usage));
        }
        for (const PipelineRequirement &p : pipelines) {
            h = hash_combine(h, p.key.hash);
            h = hash_combine(h, p.fallback.hash);
            h = hash_combine(h, hash_string(p.logical_name));
        }
        for (const UString &f : required_features) h = hash_combine(h, hash_string(f.cpp_string_view()));
        return h;
    }

} // namespace SFT::Renderer::Graph
