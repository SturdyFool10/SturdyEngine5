// Instanced rect/border/image quad rendering for Sturdy.UI (UI/UiQuadPipeline.hpp).
//
// Vertex-pulled, same idiom as Shaders/text_sdf.slang: no vertex buffer, six vertices per instance
// built from SV_VertexID/SV_InstanceID. Every instance in one draw call shares the same texture (a
// 1x1 white pixel for plain rects, or a real image texture) — batching by (active scissor, and texture
// unless SFT_UI_BINDLESS puts them all in one array) happens on the CPU side (UI::UiRenderer::prepare()), keeping a whole UI frame a small,
// constant number of draw calls regardless of widget count.
//
// Rounding/borders use a signed-distance rounded-box test (Inigo Quilez's formula, adapted to this
// engine's per-corner radius ordering and top-left-origin/Y-down pixel space) rather than baking
// separate triangle geometry per corner, so a single quad shape handles every corner-radius/border
// combination Clay can produce.

import sturdy_common;

// The packed per-quad record the pipeline uploads: field order must byte-match UiQuadInstanceGpu in
// UI/UiQuad.hpp exactly. Radii, widths and colors are half floats (two per uint), which is plenty for
// pixel sizes and for 0..1 color with HDR headroom, and takes the record from 112 to 72 bytes.
// `kindAndTexture` carries the quad kind in the low byte and, when textures are bound as an array
// (SFT_UI_BINDLESS), the texture's index in that array in the upper 24 bits.
struct UiQuadInstance {
    float2 position;
    float2 size;
    uint2 cornerRadiusHalf; // topLeft, topRight | bottomLeft, bottomRight
    uint2 borderWidthHalf;  // left, right | top, bottom
    uint2 fillColorHalf;    // r, g | b, a
    uint2 borderColorHalf;
    float2 uvMin;
    float2 uvMax;
    uint kindAndTexture; // kind: 0 = rect (solid and/or bordered), 1 = image (also SVG-sourced), 2 = image sampled nearest-neighbor
    uint cornerShapeCodes; // one CSS corner-shape byte per corner (top left in the low byte, then top right, bottom left, bottom right);
                           // 0 = round. Also keeps the record a multiple of 8 bytes, the stride a structured buffer of float2/uint2 members has
};

// Half to float by hand: f16tof32 makes the compiler declare the Float16/Int16 SPIR-V capabilities, which a device
// without those features does not allow, and nothing here needs more than the arithmetic below.
float halfToFloat(uint h) {
    uint exponent = (h >> 10u) & 0x1Fu;
    uint mantissa = h & 0x3FFu;
    float magnitude = exponent == 0u
        ? float(mantissa) * 5.9604644775390625e-8 // subnormal (and zero): mantissa * 2^-24
        : asfloat(((exponent + 112u) << 23u) | (mantissa << 13u)); // also carries infinity and NaN through
    return (h & 0x8000u) != 0u ? -magnitude : magnitude;
}

float4 unpackHalf4(uint2 packed) {
    return float4(halfToFloat(packed.x & 0xFFFFu), halfToFloat(packed.x >> 16u),
                  halfToFloat(packed.y & 0xFFFFu), halfToFloat(packed.y >> 16u));
}

struct UiViewConstants {
    float2 viewportSize;
    // Explicit base into `instances` for the current batch — see text_sdf.slang's identical
    // `instanceIndexBase` field for why this isn't left to SV_InstanceID/first_instance alone.
    uint instanceIndexBase;
    uint padding;
};

#ifdef SFT_EMULATE_PUSH_CONSTANTS

// WebGPU has no push constants at all, so on that target the same block is carried as an

// ordinary uniform buffer in the reserved set the WebGPU backend binds a per-draw slice of

// (see WebGpuCommandEncoder.cpp). Note the layout rule changes with it: a push-constant

// block is packed std430-style, a uniform buffer std140, so a struct whose members would

// pad differently between the two must be laid out to agree under both.

[[vk::binding(0, 3)]] ConstantBuffer<UiViewConstants> viewConstants;

#else

[[push_constant]] ConstantBuffer<UiViewConstants> viewConstants;

#endif
StructuredBuffer<UiQuadInstance> instances;
#ifndef SFT_UI_BINDLESS
Texture2D<float4> quadTexture;
#endif
SamplerState quadSampler;
// Point-filtered twin of quadSampler for images drawn with UI::ImageSampling::Nearest (pixel art).
SamplerState quadSamplerNearest;
#ifdef SFT_UI_BINDLESS
// Every texture the frame draws, indexed by the quad's own texture index. Declared last because the
// variable-count binding of a descriptor set has to be its highest. Index 0 is the white pixel plain rects sample.
Texture2D<float4> quadTextures[];
#endif

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float2 localPixelPos : TEXCOORD1; // pixel offset from the quad's top-left, for the SDF test
    nointerpolation float2 halfSize : TEXCOORD2;
    nointerpolation float4 cornerRadius : TEXCOORD3;
    nointerpolation float4 cornerShapeK : TEXCOORD7; // uiCornerShapeK() per corner, same order as cornerRadius
    nointerpolation float4 borderWidth : TEXCOORD4;
    nointerpolation float4 fillColor : COLOR0;
    nointerpolation float4 borderColor : COLOR1;
    nointerpolation float kind : TEXCOORD5;
    nointerpolation uint textureIndex : TEXCOORD6;
};

[shader("vertex")]
VertexOutput vertexMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) {
    UiQuadInstance inst = instances[viewConstants.instanceIndexBase + instanceId];
    float2 corner = uiQuadCorner(vertexId);
    float2 localPixelPos = corner * inst.size;
    float2 pixelPos = inst.position + localPixelPos;
    float2 pixelUv = pixelPos * safeRcp(viewConstants.viewportSize);

    VertexOutput output;
    output.position = float4(uvToNdc(pixelUv), 0.0, 1.0);
    output.uv = lerp(inst.uvMin, inst.uvMax, corner);
    output.localPixelPos = localPixelPos;
    output.halfSize = inst.size * 0.5;
    output.cornerRadius = unpackHalf4(inst.cornerRadiusHalf);
    output.cornerShapeK = float4(uiCornerShapeK(inst.cornerShapeCodes & 0xFFu), uiCornerShapeK((inst.cornerShapeCodes >> 8u) & 0xFFu),
                                 uiCornerShapeK((inst.cornerShapeCodes >> 16u) & 0xFFu), uiCornerShapeK(inst.cornerShapeCodes >> 24u));
    output.borderWidth = unpackHalf4(inst.borderWidthHalf);
    output.fillColor = unpackHalf4(inst.fillColorHalf);
    output.borderColor = unpackHalf4(inst.borderColorHalf);
    output.kind = float(inst.kindAndTexture & 0xFFu);
    output.textureIndex = inst.kindAndTexture >> 8u;
    return output;
}

// roundedBoxSDF() now lives in sturdy_common.slang (shared with UI::Context::custom_element()
// shaders that need the same rounded-corner mask — see its own doc comment there).

// The antialiasing width of shapedBoxSDF() without derivatives. For an exact distance field fwidth(d) = |dd/dx| + |dd/dy| is the L1 norm of
// the field's unit gradient: 1 along a straight edge and (|q.x| + |q.y|) / |q| around a corner centered at the point whose offset is q. That
// is what fwidth() measured here, but it can be had inside a divergent branch, where a derivative is undefined (HLSL, SPIR-V) or rejected
// (WGSL), which is what lets the fragment stage below skip the distance field for interior pixels.
float shapedBoxSoftness(float2 centerPos, float2 halfSize, float4 cornerRadius) {
    bool left = centerPos.x <= 0.0;
    bool top = centerPos.y <= 0.0;
    float radius = left ? (top ? cornerRadius.x : cornerRadius.z) : (top ? cornerRadius.y : cornerRadius.w);
    radius = max(min(radius, min(halfSize.x, halfSize.y)), 0.0);
    float2 e = max(abs(centerPos) - halfSize + radius, 0.0);
    float len = length(e);
    return len > 1.0e-4 ? (e.x + e.y) / len : 1.0;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target {
    // Derivatives are taken here, in control flow every invocation of the quad shares. Image quads sample with them (SampleGrad is the
    // same sample as an implicit-LOD Sample with these derivatives) from inside the branch below: an implicit-LOD sample in a branch on a
    // fragment input is rejected by WGSL's uniformity analysis even when the input is flat, and an explicit gradient is not.
    float2 uvDx = ddx(input.uv);
    float2 uvDy = ddy(input.uv);

    // Only image quads read a texture. A plain rect, most of the screen area of a typical UI, has none and used to pay for two bindless
    // samples per pixel anyway.
    float4 sampled = float4(0.0, 0.0, 0.0, 0.0);
    [branch]
    if (input.kind > 0.5) {
#ifdef SFT_UI_BINDLESS
        Texture2D<float4> quadTexture = quadTextures[NonUniformResourceIndex(input.textureIndex)];
#endif
        // One sample with the filter the kind asks for, not both filters and a select.
        if (input.kind > 1.5 && input.kind < 2.5) {
            sampled = quadTexture.SampleGrad(quadSamplerNearest, input.uv, uvDx, uvDy);
        } else {
            sampled = quadTexture.SampleGrad(quadSampler, input.uv, uvDx, uvDy);
        }
    }

    float2 centerPos = input.localPixelPos - input.halfSize;
    float maxRadius = max(max(input.cornerRadius.x, input.cornerRadius.y), max(input.cornerRadius.z, input.cornerRadius.w));
    float maxBorder = max(max(input.borderWidth.x, input.borderWidth.y), max(input.borderWidth.z, input.borderWidth.w));

    // Interior pixels: further from every edge than the corner radius, the border and the antialiasing ramp together, so the shape's
    // coverage there is exactly 1 and no border color shows. They skip the distance fields (the bulk of this shader's arithmetic)
    // entirely; nothing in the branch below takes a derivative.
    float2 interiorHalf = input.halfSize - (maxRadius + maxBorder + 2.0);
    bool interior = interiorHalf.x > 0.0 && interiorHalf.y > 0.0 && abs(centerPos.x) < interiorHalf.x && abs(centerPos.y) < interiorHalf.y;

    float outerAlpha = 1.0;
    float borderWeight = 0.0;
    float edgeSoftness = 1.0;
    [branch]
    if (!interior) {
        float outerDist = shapedBoxSDF(centerPos, input.halfSize, input.cornerRadius, input.cornerShapeK);
        edgeSoftness = max(shapedBoxSoftness(centerPos, input.halfSize, input.cornerRadius), SFT_EPSILON);
        outerAlpha = clamp01(0.5 - outerDist / edgeSoftness);
        if (input.kind < 0.5 && maxBorder > 0.0) {
            float2 innerHalfSize = input.halfSize - float2(
                (input.borderWidth.x + input.borderWidth.y) * 0.5,
                (input.borderWidth.z + input.borderWidth.w) * 0.5);
            float2 innerCenter = centerPos - float2(
                (input.borderWidth.x - input.borderWidth.y) * 0.5,
                (input.borderWidth.z - input.borderWidth.w) * 0.5);
            float4 innerRadius = max(input.cornerRadius - maxBorder, 0.0);
            float innerDist = shapedBoxSDF(innerCenter, max(innerHalfSize, 0.0), innerRadius, input.cornerShapeK);
            borderWeight = clamp01(0.5 + innerDist / edgeSoftness);
        }
    }

    float4 color = input.fillColor;
    if (input.kind > 0.5) {
        // Image (UI::Context::image(), also every UI::Context::svg()-drawn icon — an SVG-sourced
        // texture is rasterized to plain RGBA8 ahead of time by Engine::UiSvgCache, so it's
        // indistinguishable from any other image by the time it reaches this shader).
        // Clay_ImageRenderData's default tint is (0,0,0,0), meaning "untinted" (see its own doc
        // comment) — only multiply-tint when the caller actually set a tint color. The tint's alpha scales the
        // image's opacity (fade a thumbnail in, dim a disabled icon).
        float4 tint = input.fillColor.a > 0.0 ? input.fillColor : float4(1.0, 1.0, 1.0, 1.0);
        // Kind 3 (a UI effect group's result) is premultiplied: the pipeline blends straight alpha, so un-premultiply here.
        // Kind 4 is the same image written out premultiplied (additive and multiply blends want that), so it is left as it is and the
        // opacity scales the color with the alpha.
        bool premultipliedOut = input.kind > 3.5;
        float3 sampledRgb = (input.kind > 2.5 && !premultipliedOut) ? sampled.rgb / max(sampled.a, 1.0e-5) : sampled.rgb;
        color = float4(sampledRgb * tint.rgb * (premultipliedOut ? tint.a : 1.0), sampled.a * tint.a);
    } else if (maxBorder > 0.0) {
        color = lerp(input.fillColor, input.borderColor, borderWeight);
    }

    return float4(color.rgb * (input.kind > 3.5 ? outerAlpha : 1.0), color.a * outerAlpha);
}
