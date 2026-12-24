// One axis of a Gaussian blur, for UI effect groups (UI/UiEffect.hpp). A blur is two passes of this shader, horizontal then vertical,
// each reading the previous result: build the effect with a pass whose parameters say (1, 0) and a second that reads its output and
// says (0, 1). Sizes are in the source's texels; `UI::Effects::blur` runs the passes on a mip level of the content so that the sigma the
// shader sees stays small, however wide the blur is.
//
// Parameters (16 bytes): `blur.xy` is the direction of one tap in source texels (1,0 or 0,1), `blur.z` the Gaussian sigma in source
// texels, `blur.w` how far apart consecutive taps are (1 = every texel, which is exact; larger reaches further for the same cost but
// samples fewer texels, so keep it at 1 unless the sigma is far beyond what a mip level can hold).
//
// The kernel is the real Gaussian out to three sigma (up to 64 taps a side): neighboring texel pairs are merged into one bilinear tap,
// placed so the hardware filter returns exactly their weighted sum, so the cost is about one sample per two texels rather than one per
// texel, and the weights come from a running product (one exp() per fragment, not per tap). (The old shader took a fixed thirteen taps spread over the width, which skipped texels and banded
// at any sigma above about two.)
//
// The content is premultiplied, so averaging it is already correct: no alpha weighting is needed.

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

struct BlurParameters {
    UiEffectConstants frame;
    float4 blur;
};

#ifdef SFT_EMULATE_PUSH_CONSTANTS
// WebGPU has no push constants, so on that target the same block is an ordinary uniform buffer in the reserved set 3 that the backend binds a slice of
// per draw (see ReflectionBinding.hpp). Its members are all 16-byte vectors after UiEffectConstants, so std140 and std430 lay it out the same.
[[vk::binding(0, 3)]] ConstantBuffer<BlurParameters> parameters;
#else
[[push_constant]] ConstantBuffer<BlurParameters> parameters;
#endif

Texture2D<float4> sourceTexture;
SamplerState sourceSampler;

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target {
    uint width;
    uint height;
    sourceTexture.GetDimensions(width, height);
    float2 texel = 1.0 / float2(max(width, 1u), max(height, 1u));
    float stride = max(parameters.blur.w, 1.0);
    // Everything below is in tap units (one tap = `stride` texels), so the weight of tap i is exp(-i^2 / (2 s^2)) with s = sigma / stride.
    float s = max(parameters.blur.z, 0.01) / stride;

    // How many taps a side the kernel reaches: three sigma. Uniform across the draw (push constants), so the loop is uniform control flow.
    int radius = clamp(int(ceil(3.0 * s)), 1, 64);

    // The weights come from a running product instead of an exp() per tap (GPU Gems 3, "incremental Gaussian"): with r = exp(-1/(2 s^2)),
    // w(i) = r^(i^2), so w(i+1) = w(i) * r^(2i+1), and that ratio itself grows by a factor r^2 each step. One exp() per fragment, then
    // two multiplies per tap.
    float r = exp(-0.5 / (s * s));
    float ratio = r;
    float growth = r * r;
    float weightAtTap = 1.0;

    float4 sum = sourceTexture.SampleLevel(sourceSampler, input.uv, 0.0);
    float weightSum = 1.0;
    float2 direction = parameters.blur.xy * stride * texel;
    for (int k = 1; k <= radius; k += 2) {
        weightAtTap *= ratio;
        ratio *= growth;
        float weightA = weightAtTap;
        float weightB = 0.0;
        if (k + 1 <= radius) {
            weightAtTap *= ratio;
            ratio *= growth;
            weightB = weightAtTap;
        }
        // One bilinear fetch between the two texels, weighted so it returns weightA * texelA + weightB * texelB.
        float weight = weightA + weightB;
        float along = (float(k) * weightA + float(k + 1) * weightB) / weight;
        float2 shift = direction * along;
        sum += (sourceTexture.SampleLevel(sourceSampler, input.uv + shift, 0.0) +
                sourceTexture.SampleLevel(sourceSampler, input.uv - shift, 0.0)) * weight;
        weightSum += 2.0 * weight;
    }
    return sum / weightSum;
}
