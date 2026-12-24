// Bloom for UI effect groups (UI::Effects::bloom in UI/UiEffectLibrary.hpp): the engine's own bloom (Shaders/fullscreen_bloom.slang: Call of Duty:
// Advanced Warfare's 13-tap downsample pyramid, a Karis-weighted first step, 3x3 tent reconstruction with a scatter mix) made of ordinary UI effect
// passes, so it runs on what an element and everything in it drew, off-screen, and not on the whole frame. That is what makes it a *per-pixel* bloom of
// part of the interface: the element is the thing that blooms (there is no brightness threshold to pick it out unless one is asked for), and every
// pixel of it lights the pixels around it in its own color, gradients and all.
//
// One file, four fragment entry points, run in this order by the effect UI::Effects::bloom builds:
//   prefilterMain   reads the group's content, writes level 0 of the pyramid (half size): a Karis-weighted 13-tap, and the soft threshold if one is set.
//   downsampleMain  reads the level above, writes the next (half size again): the 13-tap kernel.
//   upsampleMain    reads the coarser level that has been reconstructed (`sourceTexture`) and the level of its own size from the downsample (`extraTexture0`),
//                   writes coarse * scatter + fine * (1 - scatter) with the coarse one through the tent kernel: the same mix as the engine's upsample.
//   compositeMain   reads the group's content (`sourceTexture`) and the finished bloom (`extraTexture0`) and writes content + bloom * intensity.
// The content is premultiplied, and so is everything here: the blur carries alpha with the color, so the halo is a translucent light of its own color,
// and the result is laid over the interface with ordinary premultiplied blending.
//
// Parameters (32 bytes, two registers):
//   a.x threshold  a.y soft knee  a.z scatter  a.w intensity
//   b.x halo only (1: the composite writes the halo without the element; 0: the element and its halo)   b.y, b.z, b.w  unused (zero)
// A threshold of 0 (the default) is no threshold: everything the element drew is bloomed, the way the engine's own bloom is at threshold 0.

import sturdy_common;

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VertexOutput vertexMain(uint vertexId : SV_VertexID) {
    VertexOutput output;
    output.uv = fullscreenTriangleUv(vertexId);
    output.position = fullscreenTrianglePosition(output.uv);
    return output;
}

struct BloomParameters {
    UiEffectConstants frame;
    float4 a;
    float4 b;
};

#ifdef SFT_EMULATE_PUSH_CONSTANTS
// WebGPU has no push constants, so on that target the same block is an ordinary uniform buffer in the reserved set 3 that the backend binds a slice of
// per draw (see ReflectionBinding.hpp). Its members are all 16-byte vectors after UiEffectConstants, so std140 and std430 lay it out the same.
[[vk::binding(0, 3)]] ConstantBuffer<BloomParameters> parameters;
#else
[[push_constant]] ConstantBuffer<BloomParameters> parameters;
#endif

Texture2D<float4> sourceTexture;
Texture2D<float4> extraTexture0;
SamplerState sourceSampler;

float2 texelOf(Texture2D<float4> image) {
    uint width;
    uint height;
    image.GetDimensions(width, height);
    return 1.0 / float2(max(width, 1u), max(height, 1u));
}

// The source sampled `offset` texels away (in the units of the source's own texels, doubled the way the 13-tap kernel spreads them).
float4 tap(float2 uv, float2 offset, float2 texel) {
    return sourceTexture.SampleLevel(sourceSampler, uv + offset * texel, 0.0);
}

float4 softThreshold(float4 color) {
    float threshold = parameters.a.x;
    if (threshold <= 0.0) {
        return color;
    }
    float brightness = max(color.r, max(color.g, color.b));
    if (brightness <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float knee = threshold * parameters.a.y;
    if (knee <= 0.0) {
        return color * (max(brightness - threshold, 0.0) / brightness);
    }
    float soft = clamp(brightness - threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee);
    return color * (max(brightness - threshold, soft) / brightness);
}

float karisWeight(float4 color) {
    float luma = dot(max(color.rgb, 0.0), float3(0.2126, 0.7152, 0.0722));
    return rcp(1.0 + luma);
}

// CoD:AW's 13-tap kernel: four overlapping 2x2 quads (1/32 per sample) and an inner 2x2 quad (1/8 per sample), each averaged by the bilinear filter.
float4 sample13Tap(float2 uv, float2 texel) {
    float4 a = tap(uv, float2(-2.0, -2.0), texel);
    float4 b = tap(uv, float2( 0.0, -2.0), texel);
    float4 c = tap(uv, float2( 2.0, -2.0), texel);
    float4 d = tap(uv, float2(-2.0,  0.0), texel);
    float4 e = tap(uv, float2( 0.0,  0.0), texel);
    float4 f = tap(uv, float2( 2.0,  0.0), texel);
    float4 g = tap(uv, float2(-2.0,  2.0), texel);
    float4 h = tap(uv, float2( 0.0,  2.0), texel);
    float4 i = tap(uv, float2( 2.0,  2.0), texel);
    float4 j = tap(uv, float2(-1.0, -1.0), texel);
    float4 k = tap(uv, float2( 1.0, -1.0), texel);
    float4 l = tap(uv, float2(-1.0,  1.0), texel);
    float4 m = tap(uv, float2( 1.0,  1.0), texel);

    float4 color = (j + k + l + m) * 0.125;
    color += (a + b + d + e) * 0.03125;
    color += (b + c + e + f) * 0.03125;
    color += (d + e + g + h) * 0.03125;
    color += (e + f + h + i) * 0.03125;
    return max(color, 0.0);
}

// The first, full-size step: the same five groups, each weighted by 1 / (1 + luma) so one very bright pixel cannot flicker the whole halo, and divided by the
// weights that were used so a flat area keeps exactly its color.
float4 sample13TapKaris(float2 uv, float2 texel) {
    float4 a = tap(uv, float2(-2.0, -2.0), texel);
    float4 b = tap(uv, float2( 0.0, -2.0), texel);
    float4 c = tap(uv, float2( 2.0, -2.0), texel);
    float4 d = tap(uv, float2(-2.0,  0.0), texel);
    float4 e = tap(uv, float2( 0.0,  0.0), texel);
    float4 f = tap(uv, float2( 2.0,  0.0), texel);
    float4 g = tap(uv, float2(-2.0,  2.0), texel);
    float4 h = tap(uv, float2( 0.0,  2.0), texel);
    float4 i = tap(uv, float2( 2.0,  2.0), texel);
    float4 j = tap(uv, float2(-1.0, -1.0), texel);
    float4 k = tap(uv, float2( 1.0, -1.0), texel);
    float4 l = tap(uv, float2(-1.0,  1.0), texel);
    float4 m = tap(uv, float2( 1.0,  1.0), texel);

    float4 group0 = (a + b + d + e) * 0.25;
    float4 group1 = (b + c + e + f) * 0.25;
    float4 group2 = (d + e + g + h) * 0.25;
    float4 group3 = (e + f + h + i) * 0.25;
    float4 group4 = (j + k + l + m) * 0.25;

    float weight0 = 0.125 * karisWeight(group0);
    float weight1 = 0.125 * karisWeight(group1);
    float weight2 = 0.125 * karisWeight(group2);
    float weight3 = 0.125 * karisWeight(group3);
    float weight4 = 0.5 * karisWeight(group4);
    float4 numerator = group0 * weight0 + group1 * weight1 + group2 * weight2 + group3 * weight3 + group4 * weight4;
    float denominator = weight0 + weight1 + weight2 + weight3 + weight4;
    return max(numerator / max(denominator, 1.0e-6), 0.0);
}

[shader("fragment")]
float4 prefilterMain(VertexOutput input) : SV_Target {
    return softThreshold(sample13TapKaris(input.uv, texelOf(sourceTexture)));
}

[shader("fragment")]
float4 downsampleMain(VertexOutput input) : SV_Target {
    return sample13Tap(input.uv, texelOf(sourceTexture));
}

// Four bilinear samples half a texel out expand exactly to the normalized 3x3 tent kernel (center 4/16, sides 2/16, corners 1/16).
[shader("fragment")]
float4 upsampleMain(VertexOutput input) : SV_Target {
    float2 texel = texelOf(sourceTexture);
    float4 coarse = tap(input.uv, float2(-0.5, -0.5), texel);
    coarse += tap(input.uv, float2( 0.5, -0.5), texel);
    coarse += tap(input.uv, float2(-0.5,  0.5), texel);
    coarse += tap(input.uv, float2( 0.5,  0.5), texel);
    coarse *= 0.25;
    float4 fine = extraTexture0.SampleLevel(sourceSampler, input.uv, 0.0);
    float scatter = clamp(parameters.a.z, 0.0, 1.0);
    return coarse * scatter + fine * (1.0 - scatter);
}

[shader("fragment")]
float4 compositeMain(VertexOutput input) : SV_Target {
    float4 content = sourceTexture.SampleLevel(sourceSampler, input.uv, 0.0);
    float4 bloom = extraTexture0.SampleLevel(sourceSampler, input.uv, 0.0);
    // b.x set: only the halo is written (the element is drawn elsewhere, and this is laid over the interface as light).
    float4 lit = (parameters.b.x > 0.5 ? float4(0.0, 0.0, 0.0, 0.0) : content) + bloom * max(parameters.a.w, 0.0);
    lit.a = saturate(lit.a);
    return lit;
}
