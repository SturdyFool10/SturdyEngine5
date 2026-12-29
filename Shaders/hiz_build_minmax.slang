// Builds Hi-Z mips 1..N with one max-reduction sample per texel instead of four point loads (hiz_build.slang is the portable version this replaces on
// devices with sampler min/max reduction; mip 0, from the depth buffer, stays in hiz_build_from_depth.slang).
//
// The sampler is linear with reduction mode Max and clamps to the edge. Sampling at the corner shared by a 2x2 block of the previous mip (source
// coordinate 2 * destPixel + 1, in texels) makes the filter's footprint exactly that block, and the reduction returns its largest texel, which is what
// the four loads computed: the farthest already-covered depth, the invariant Renderer::record_instance_cull's occlusion test depends on (see
// hiz_build.slang). Past the right and bottom edges of an odd-sized source the clamp repeats the edge texel, as the explicit min() on the load
// coordinates did.
//
// A separate file from hiz_build.slang for the same reason hiz_build_from_depth.slang is: Slang's parameter reflection lists every module-scope
// global for every entry point, and this variant has a sampler binding the portable one must not have.

import sturdy_common;

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

struct HiZBuildConstants {
    uint2 sourceExtent;
};

#ifdef SFT_EMULATE_PUSH_CONSTANTS
[[vk::binding(0, 3)]] ConstantBuffer<HiZBuildConstants> hiz;
#else
[[push_constant]] ConstantBuffer<HiZBuildConstants> hiz;
#endif

[shader("vertex")]
VertexOutput vertexMain(uint vertexId : SV_VertexID) {
    VertexOutput output;
    output.uv = float2((vertexId << 1) & 2, vertexId & 2);
    output.position = fullscreenTrianglePosition(output.uv);
    return output;
}

Texture2D<float> source;
SamplerState maxSampler;

[shader("fragment")]
float4 reduceMinMaxMain(VertexOutput input) : SV_Target {
    int2 destPixel = int2(input.position.xy);
    float2 corner = float2(destPixel * 2 + int2(1, 1));
    float2 uv = corner / float2(hiz.sourceExtent);
    return float4(source.SampleLevel(maxSampler, uv, 0), 0.0, 0.0, 0.0);
}
