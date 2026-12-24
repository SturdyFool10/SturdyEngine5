// Captures the part of the render target that lies behind an effect group (what UiEffectInputKind::Backdrop reads).
//
// Parameters (16 bytes): area = (region origin x, y, target width, height), all in surface pixels. The output is the region's pixels
// copied from the target, opaque.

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

struct BackdropParameters {
    UiEffectConstants frame;
    float4 area;
};

#ifdef SFT_EMULATE_PUSH_CONSTANTS
// WebGPU has no push constants, so on that target the same block is an ordinary uniform buffer in the reserved set 3 that the backend binds a slice of
// per draw (see ReflectionBinding.hpp). Its members are all 16-byte vectors after UiEffectConstants, so std140 and std430 lay it out the same.
[[vk::binding(0, 3)]] ConstantBuffer<BackdropParameters> parameters;
#else
[[push_constant]] ConstantBuffer<BackdropParameters> parameters;
#endif

Texture2D<float4> sourceTexture;
SamplerState sourceSampler;

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target {
    float2 pixel = parameters.area.xy + input.uv * parameters.frame.contentSize;
    float4 color = sourceTexture.SampleLevel(sourceSampler, pixel / max(parameters.area.zw, float2(1.0, 1.0)), 0.0);
    return float4(color.rgb, 1.0);
}
