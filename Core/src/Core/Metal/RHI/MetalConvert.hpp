#pragma once

// Objective-C++ only: converts RHI vocabulary to Metal's. Included from Metal*.mm files, never from plain C++.
//
// Experimental and uncompiled: see plans/metal-backend.md.

#include <Core/Metal/RHI/MetalApple.hpp>

#include <Foundation/Foundation.hpp>

#include <RHI/RHI.hpp>

namespace SFT::Core::Metal {

    namespace rhi = ::SFT::RHI;
    using rhi::format_has_depth;
    using rhi::format_has_stencil;

    /// Vertex buffers share Metal's single buffer argument table with shader resources, so they are bound from the top of the table
    /// downwards (slot 0 -> index 30) where reflected resource slots, which count up from 0, will not reach them.
    inline constexpr u32 vertex_buffer_table_top = 30;

    /// The largest `setBytes` payload Metal accepts; larger push-constant blocks are not representable.
    inline constexpr u32 max_inline_bytes = 4096;

    [[nodiscard]] inline MTLPixelFormat to_mtl_format(rhi::Format format, bool depth24_supported = false) noexcept {
        using F = rhi::Format;
        switch (format) {
            case F::Undefined: return MTLPixelFormatInvalid;
            case F::R8Unorm: return MTLPixelFormatR8Unorm;
            case F::R8Snorm: return MTLPixelFormatR8Snorm;
            case F::R8Uint: return MTLPixelFormatR8Uint;
            case F::R8Sint: return MTLPixelFormatR8Sint;
            case F::RG8Unorm: return MTLPixelFormatRG8Unorm;
            case F::RG8Snorm: return MTLPixelFormatRG8Snorm;
            case F::RG8Uint: return MTLPixelFormatRG8Uint;
            case F::RG8Sint: return MTLPixelFormatRG8Sint;
            case F::RGBA8Unorm: return MTLPixelFormatRGBA8Unorm;
            case F::RGBA8UnormSrgb: return MTLPixelFormatRGBA8Unorm_sRGB;
            case F::RGBA8Snorm: return MTLPixelFormatRGBA8Snorm;
            case F::RGBA8Uint: return MTLPixelFormatRGBA8Uint;
            case F::RGBA8Sint: return MTLPixelFormatRGBA8Sint;
            case F::BGRA8Unorm: return MTLPixelFormatBGRA8Unorm;
            case F::BGRA8UnormSrgb: return MTLPixelFormatBGRA8Unorm_sRGB;
            case F::RGB10A2Unorm: return MTLPixelFormatRGB10A2Unorm;
            case F::RG11B10Float: return MTLPixelFormatRG11B10Float;
            case F::R16Uint: return MTLPixelFormatR16Uint;
            case F::R16Sint: return MTLPixelFormatR16Sint;
            case F::R16Float: return MTLPixelFormatR16Float;
            case F::RG16Uint: return MTLPixelFormatRG16Uint;
            case F::RG16Sint: return MTLPixelFormatRG16Sint;
            case F::RG16Float: return MTLPixelFormatRG16Float;
            case F::RGBA16Uint: return MTLPixelFormatRGBA16Uint;
            case F::RGBA16Sint: return MTLPixelFormatRGBA16Sint;
            case F::RGBA16Float: return MTLPixelFormatRGBA16Float;
            case F::R32Uint: return MTLPixelFormatR32Uint;
            case F::R32Sint: return MTLPixelFormatR32Sint;
            case F::R32Float: return MTLPixelFormatR32Float;
            case F::RG32Uint: return MTLPixelFormatRG32Uint;
            case F::RG32Sint: return MTLPixelFormatRG32Sint;
            case F::RG32Float: return MTLPixelFormatRG32Float;
            case F::RGBA32Uint: return MTLPixelFormatRGBA32Uint;
            case F::RGBA32Sint: return MTLPixelFormatRGBA32Sint;
            case F::RGBA32Float: return MTLPixelFormatRGBA32Float;
            case F::D16Unorm: return MTLPixelFormatDepth16Unorm;
            // Apple silicon has no 24-bit depth; a 32-bit float depth with 8 bits of stencil stands in for it.
            case F::D24UnormS8Uint: return depth24_supported ? MTLPixelFormatDepth24Unorm_Stencil8 : MTLPixelFormatDepth32Float_Stencil8;
            case F::D32Float: return MTLPixelFormatDepth32Float;
            case F::D32FloatS8Uint: return MTLPixelFormatDepth32Float_Stencil8;
            case F::BC1Unorm: return MTLPixelFormatBC1_RGBA;
            case F::BC1UnormSrgb: return MTLPixelFormatBC1_RGBA_sRGB;
            case F::BC3Unorm: return MTLPixelFormatBC3_RGBA;
            case F::BC3UnormSrgb: return MTLPixelFormatBC3_RGBA_sRGB;
            case F::BC4Unorm: return MTLPixelFormatBC4_RUnorm;
            case F::BC5Unorm: return MTLPixelFormatBC5_RGUnorm;
            case F::BC7Unorm: return MTLPixelFormatBC7_RGBAUnorm;
            case F::BC7UnormSrgb: return MTLPixelFormatBC7_RGBAUnorm_sRGB;
        }
        return MTLPixelFormatInvalid;
    }



    /// Bytes per texel for an uncompressed format, or per 4x4 block for a block-compressed one.
    [[nodiscard]] inline u32 format_block_bytes(rhi::Format format) noexcept {
        using F = rhi::Format;
        switch (format) {
            case F::R8Unorm: case F::R8Snorm: case F::R8Uint: case F::R8Sint: return 1;
            case F::RG8Unorm: case F::RG8Snorm: case F::RG8Uint: case F::RG8Sint: case F::R16Uint: case F::R16Sint: case F::R16Float:
            case F::D16Unorm: return 2;
            case F::RGBA8Unorm: case F::RGBA8UnormSrgb: case F::RGBA8Snorm: case F::RGBA8Uint: case F::RGBA8Sint: case F::BGRA8Unorm:
            case F::BGRA8UnormSrgb: case F::RGB10A2Unorm: case F::RG11B10Float: case F::RG16Uint: case F::RG16Sint: case F::RG16Float:
            case F::R32Uint: case F::R32Sint: case F::R32Float: case F::D32Float: case F::D24UnormS8Uint: return 4;
            case F::RGBA16Uint: case F::RGBA16Sint: case F::RGBA16Float: case F::RG32Uint: case F::RG32Sint: case F::RG32Float:
            case F::D32FloatS8Uint: case F::BC1Unorm: case F::BC1UnormSrgb: case F::BC4Unorm: return 8;
            case F::RGBA32Uint: case F::RGBA32Sint: case F::RGBA32Float: case F::BC3Unorm: case F::BC3UnormSrgb: case F::BC5Unorm:
            case F::BC7Unorm: case F::BC7UnormSrgb: return 16;
            case F::Undefined: break;
        }
        return 4;
    }

    [[nodiscard]] inline MTLVertexFormat to_mtl_vertex_format(rhi::VertexFormat format) noexcept {
        using V = rhi::VertexFormat;
        switch (format) {
            case V::Float32: return MTLVertexFormatFloat;
            case V::Float32x2: return MTLVertexFormatFloat2;
            case V::Float32x3: return MTLVertexFormatFloat3;
            case V::Float32x4: return MTLVertexFormatFloat4;
            case V::Uint32: return MTLVertexFormatUInt;
            case V::Uint32x2: return MTLVertexFormatUInt2;
            case V::Uint32x3: return MTLVertexFormatUInt3;
            case V::Uint32x4: return MTLVertexFormatUInt4;
            case V::Sint32: return MTLVertexFormatInt;
            case V::Sint32x2: return MTLVertexFormatInt2;
            case V::Sint32x3: return MTLVertexFormatInt3;
            case V::Sint32x4: return MTLVertexFormatInt4;
            case V::Uint8x4Unorm: return MTLVertexFormatUChar4Normalized;
            case V::Sint8x4Norm: return MTLVertexFormatChar4Normalized;
            case V::Uint16x2Unorm: return MTLVertexFormatUShort2Normalized;
            case V::Uint16x4Unorm: return MTLVertexFormatUShort4Normalized;
            case V::Float16x2: return MTLVertexFormatHalf2;
            case V::Float16x4: return MTLVertexFormatHalf4;
        }
        return MTLVertexFormatFloat4;
    }

    [[nodiscard]] inline MTLCompareFunction to_mtl_compare(rhi::CompareOp op) noexcept {
        switch (op) {
            case rhi::CompareOp::Never: return MTLCompareFunctionNever;
            case rhi::CompareOp::Less: return MTLCompareFunctionLess;
            case rhi::CompareOp::Equal: return MTLCompareFunctionEqual;
            case rhi::CompareOp::LessEqual: return MTLCompareFunctionLessEqual;
            case rhi::CompareOp::Greater: return MTLCompareFunctionGreater;
            case rhi::CompareOp::NotEqual: return MTLCompareFunctionNotEqual;
            case rhi::CompareOp::GreaterEqual: return MTLCompareFunctionGreaterEqual;
            case rhi::CompareOp::Always: return MTLCompareFunctionAlways;
        }
        return MTLCompareFunctionAlways;
    }

    [[nodiscard]] inline MTLStencilOperation to_mtl_stencil_op(rhi::StencilOp op) noexcept {
        switch (op) {
            case rhi::StencilOp::Keep: return MTLStencilOperationKeep;
            case rhi::StencilOp::Zero: return MTLStencilOperationZero;
            case rhi::StencilOp::Replace: return MTLStencilOperationReplace;
            case rhi::StencilOp::IncrementClamp: return MTLStencilOperationIncrementClamp;
            case rhi::StencilOp::DecrementClamp: return MTLStencilOperationDecrementClamp;
            case rhi::StencilOp::Invert: return MTLStencilOperationInvert;
            case rhi::StencilOp::IncrementWrap: return MTLStencilOperationIncrementWrap;
            case rhi::StencilOp::DecrementWrap: return MTLStencilOperationDecrementWrap;
        }
        return MTLStencilOperationKeep;
    }

    [[nodiscard]] inline MTLBlendFactor to_mtl_blend_factor(rhi::BlendFactor factor) noexcept {
        switch (factor) {
            case rhi::BlendFactor::Zero: return MTLBlendFactorZero;
            case rhi::BlendFactor::One: return MTLBlendFactorOne;
            case rhi::BlendFactor::SrcColor: return MTLBlendFactorSourceColor;
            case rhi::BlendFactor::OneMinusSrcColor: return MTLBlendFactorOneMinusSourceColor;
            case rhi::BlendFactor::DstColor: return MTLBlendFactorDestinationColor;
            case rhi::BlendFactor::OneMinusDstColor: return MTLBlendFactorOneMinusDestinationColor;
            case rhi::BlendFactor::SrcAlpha: return MTLBlendFactorSourceAlpha;
            case rhi::BlendFactor::OneMinusSrcAlpha: return MTLBlendFactorOneMinusSourceAlpha;
            case rhi::BlendFactor::DstAlpha: return MTLBlendFactorDestinationAlpha;
            case rhi::BlendFactor::OneMinusDstAlpha: return MTLBlendFactorOneMinusDestinationAlpha;
            case rhi::BlendFactor::ConstantColor: return MTLBlendFactorBlendColor;
            case rhi::BlendFactor::OneMinusConstantColor: return MTLBlendFactorOneMinusBlendColor;
            case rhi::BlendFactor::SrcAlphaSaturated: return MTLBlendFactorSourceAlphaSaturated;
        }
        return MTLBlendFactorOne;
    }

    [[nodiscard]] inline MTLBlendOperation to_mtl_blend_op(rhi::BlendOp op) noexcept {
        switch (op) {
            case rhi::BlendOp::Add: return MTLBlendOperationAdd;
            case rhi::BlendOp::Subtract: return MTLBlendOperationSubtract;
            case rhi::BlendOp::ReverseSubtract: return MTLBlendOperationReverseSubtract;
            case rhi::BlendOp::Min: return MTLBlendOperationMin;
            case rhi::BlendOp::Max: return MTLBlendOperationMax;
        }
        return MTLBlendOperationAdd;
    }

    [[nodiscard]] inline MTLColorWriteMask to_mtl_write_mask(rhi::ColorWriteMask mask) noexcept {
        MTLColorWriteMask out = MTLColorWriteMaskNone;
        if (rhi::has_any(mask, rhi::ColorWriteMask::Red)) out |= MTLColorWriteMaskRed;
        if (rhi::has_any(mask, rhi::ColorWriteMask::Green)) out |= MTLColorWriteMaskGreen;
        if (rhi::has_any(mask, rhi::ColorWriteMask::Blue)) out |= MTLColorWriteMaskBlue;
        if (rhi::has_any(mask, rhi::ColorWriteMask::Alpha)) out |= MTLColorWriteMaskAlpha;
        return out;
    }

    [[nodiscard]] inline MTLPrimitiveType to_mtl_primitive(rhi::PrimitiveTopology topology) noexcept {
        switch (topology) {
            case rhi::PrimitiveTopology::PointList: return MTLPrimitiveTypePoint;
            case rhi::PrimitiveTopology::LineList: return MTLPrimitiveTypeLine;
            case rhi::PrimitiveTopology::LineStrip: return MTLPrimitiveTypeLineStrip;
            case rhi::PrimitiveTopology::TriangleList: return MTLPrimitiveTypeTriangle;
            case rhi::PrimitiveTopology::TriangleStrip: return MTLPrimitiveTypeTriangleStrip;
        }
        return MTLPrimitiveTypeTriangle;
    }

    [[nodiscard]] inline MTLPrimitiveTopologyClass to_mtl_topology_class(rhi::PrimitiveTopology topology) noexcept {
        switch (topology) {
            case rhi::PrimitiveTopology::PointList: return MTLPrimitiveTopologyClassPoint;
            case rhi::PrimitiveTopology::LineList:
            case rhi::PrimitiveTopology::LineStrip: return MTLPrimitiveTopologyClassLine;
            case rhi::PrimitiveTopology::TriangleList:
            case rhi::PrimitiveTopology::TriangleStrip: return MTLPrimitiveTopologyClassTriangle;
        }
        return MTLPrimitiveTopologyClassTriangle;
    }

    [[nodiscard]] inline MTLSamplerAddressMode to_mtl_address(rhi::AddressMode mode) noexcept {
        switch (mode) {
            case rhi::AddressMode::Repeat: return MTLSamplerAddressModeRepeat;
            case rhi::AddressMode::MirroredRepeat: return MTLSamplerAddressModeMirrorRepeat;
            case rhi::AddressMode::ClampToEdge: return MTLSamplerAddressModeClampToEdge;
            case rhi::AddressMode::ClampToBorder: return MTLSamplerAddressModeClampToBorderColor;
        }
        return MTLSamplerAddressModeRepeat;
    }

    [[nodiscard]] inline MTLSamplerMinMagFilter to_mtl_filter(rhi::Filter filter) noexcept {
        return filter == rhi::Filter::Nearest ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
    }

    [[nodiscard]] inline MTLTextureType to_mtl_view_type(rhi::TextureViewType type, bool multisampled) noexcept {
        switch (type) {
            case rhi::TextureViewType::View1D: return MTLTextureType1D;
            case rhi::TextureViewType::View2D: return multisampled ? MTLTextureType2DMultisample : MTLTextureType2D;
            case rhi::TextureViewType::View2DArray: return multisampled ? MTLTextureType2DMultisampleArray : MTLTextureType2DArray;
            case rhi::TextureViewType::ViewCube: return MTLTextureTypeCube;
            case rhi::TextureViewType::ViewCubeArray: return MTLTextureTypeCubeArray;
            case rhi::TextureViewType::View3D: return MTLTextureType3D;
        }
        return MTLTextureType2D;
    }

    [[nodiscard]] inline MTLLoadAction to_mtl_load(rhi::LoadOp op) noexcept {
        switch (op) {
            case rhi::LoadOp::Load: return MTLLoadActionLoad;
            case rhi::LoadOp::Clear: return MTLLoadActionClear;
            case rhi::LoadOp::DontCare: return MTLLoadActionDontCare;
        }
        return MTLLoadActionLoad;
    }

    [[nodiscard]] inline MTLIndexType to_mtl_index(rhi::IndexFormat format) noexcept {
        return format == rhi::IndexFormat::Uint16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
    }

    [[nodiscard]] inline MTLStoreAction to_mtl_store(rhi::StoreOp op, bool resolve) noexcept {
        if (resolve) {
            return op == rhi::StoreOp::Store ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionMultisampleResolve;
        }
        return op == rhi::StoreOp::Store ? MTLStoreActionStore : MTLStoreActionDontCare;
    }

} // namespace SFT::Core::Metal
