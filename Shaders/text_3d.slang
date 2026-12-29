// 3D text (Renderer/Text3D.hpp): glyph quads placed in the world, shaded from the same SDF / MSDF / colour atlas the UI uses.
//
// Vertex-pulled like text_sdf.slang: no vertex buffer, six vertices per instance, one instance per glyph. Where text_sdf.slang positions a
// quad in pixels, a `Glyph3dInstance` carries the quad's lower-left corner and its two edge vectors in *world space*, so a glyph can sit on
// any surface, face any direction or turn to face the camera. The CPU decides per glyph whether it reads from the SDF or the MSDF atlas from
// how big the glyph is on screen (a single-channel field smooths the corners of a big glyph into waves; the multi-channel one keeps them
// sharp), and a batch holds glyphs of one format and one atlas tile, so the fragment stage branches only on `formatKind`.
//
// Depth: like debug lines, this is drawn over the finished frame, which has no depth attachment of its own. With SFT_TEXT3D_DEPTH = 1 the
// fragment compares its depth with the scene's depth buffer and drops hidden pixels, so text is occluded by geometry in front of it.

import sturdy_common;

#ifndef SFT_TEXT3D_DEPTH
#define SFT_TEXT3D_DEPTH 0
#endif

// Must match `Glyph3dGpu` in Renderer/Text3D.cpp (96 bytes, six float4s: no padding surprises under std430 or std140).
struct Glyph3dInstance {
    float3 origin;       // world position of the quad's lower-left corner
    float distancePixelRange; // distance band width in atlas texels
    float3 right;        // world vector along the quad's bottom edge (its full width)
    float formatKind;    // 0 SDF, 1 MSDF, 2 colour
    float3 up;           // world vector along the quad's left edge (its full height)
    float stemDarkeningPx;
    float4 uvRect;       // xy = uv at the lower-left corner, zw = uv at the upper-right corner
    float4 color;
    float3 shear;        // synthetic italic: how far the top edge leans along `right`, in world units
    float padding;
};

struct Text3dConstants {
    float4x4 viewProjection;
    float2 viewportSize;
    // Explicit base into `glyphs` for this batch; SV_InstanceID's treatment of a base instance is not portable across backends.
    uint instanceIndexBase;
    uint padding;
};

#ifdef SFT_EMULATE_PUSH_CONSTANTS
[[vk::binding(0, 3)]] ConstantBuffer<Text3dConstants> textConstants;
#else
[[push_constant]] ConstantBuffer<Text3dConstants> textConstants;
#endif

StructuredBuffer<Glyph3dInstance> glyphs;
Texture2D<float4> atlasTexture;
SamplerState atlasSampler;
#if SFT_TEXT3D_DEPTH
DepthTexture2D sceneDepth;
#endif

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    float formatKind : TEXCOORD1;
    float distancePixelRange : TEXCOORD2;
    float stemDarkeningPx : TEXCOORD3;
};

static const float2 kQuadCorners[6] = {
    float2(0.0, 0.0), float2(1.0, 0.0), float2(0.0, 1.0),
    float2(1.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0),
};

[shader("vertex")]
VertexOutput vertexMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) {
    Glyph3dInstance glyph = glyphs[textConstants.instanceIndexBase + instanceId];
    float2 corner = kQuadCorners[vertexId % 6];

    float3 world = glyph.origin + corner.x * glyph.right + corner.y * glyph.up + glyph.shear * (corner.y - 0.5);

    VertexOutput output;
    output.position = mul(float4(world, 1.0), textConstants.viewProjection);
    // The atlas is stored top row first; the quad's corner.y = 1 is its top edge, so v runs the other way.
    output.uv = lerp(glyph.uvRect.xy, glyph.uvRect.zw, float2(corner.x, 1.0 - corner.y));
    output.color = glyph.color;
    output.formatKind = glyph.formatKind;
    output.distancePixelRange = glyph.distancePixelRange;
    output.stemDarkeningPx = glyph.stemDarkeningPx;
    return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target {
    // Sample and derivative first, before any branch: both need uniform control flow (WGSL checks it), and `formatKind` varies per glyph.
    float4 atlasSample = atlasTexture.Sample(atlasSampler, input.uv);
    float2 uvDerivatives = fwidth(input.uv);

    float coverage;
    float3 rgb = input.color.rgb;
    float alpha = input.color.a;
    if (input.formatKind > 1.5) {
        // Colour glyph (emoji): the atlas cell is the finished picture; only its alpha takes the instance's.
        rgb = atlasSample.rgb;
        coverage = atlasSample.a;
    } else {
        float signedDistance = input.formatKind > 0.5 ? median3(atlasSample.rgb) : atlasSample.r;
        // msdfgen's reference reconstruction: the distance band in atlas texels, converted to screen pixels by the local uv derivatives, so
        // the edge stays one pixel wide however the quad is rotated, tilted or scaled in 3D.
        uint atlasWidth;
        uint atlasHeight;
        atlasTexture.GetDimensions(atlasWidth, atlasHeight);
        float2 unitRange = input.distancePixelRange / float2(atlasWidth, atlasHeight);
        float2 screenTexelSpan = 1.0 / max(uvDerivatives, float2(SFT_EPSILON));
        float screenPxRange = max(0.5, 0.5 * dot(unitRange, screenTexelSpan));
        float screenPxDistance = screenPxRange * (signedDistance - 0.5);
        coverage = clamp01(screenPxDistance + 0.5 + input.stemDarkeningPx);
    }

#if SFT_TEXT3D_DEPTH
    uint depthWidth, depthHeight;
    sceneDepth.GetDimensions(depthWidth, depthHeight);
    float2 uvScreen = input.position.xy / textConstants.viewportSize;
    int2 texel = clamp(int2(uvScreen * float2(depthWidth, depthHeight)), int2(0, 0), int2(int(depthWidth) - 1, int(depthHeight) - 1));
    float sceneZ = sceneDepth.Load(int3(texel, 0));
    // Small relative bias so text lying on a surface (a sign painted on a wall) does not z-fight with it.
    if (input.position.z > sceneZ * 1.0005 + 2.0e-5) {
        discard;
    }
#endif

    return float4(rgb, alpha * coverage);
}
