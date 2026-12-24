// Distance-to-the-edge field for shaped gradients (UI::Effects::Gradient::shaped in UI/UiGradient.hpp), by jump flooding.
//
// Every pixel ends up holding (x, y, valid, 0): the pixel-center position of the nearest *boundary* pixel (an element pixel whose alpha
// is at least one half and that has a neighbor below one half, or the edge of the group's image), valid = 1 once any seed reached it.
// The gradient pass then reads `length(pixel - seed)` as the distance inward from the element's edge.
//
//   mode 0 (seed pass):  source = the group's content, premultiplied RGBA; writes the boundary pixels
//   mode 1 (flood pass): source = the previous pass's field; looks at the 3x3 neighbors `step` pixels away
//
// Parameters (16 bytes): (mode, step, 0, 0). The target is RGBA32Float at the group's pixel size.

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

struct FloodParameters {
    UiEffectConstants frame;
    float4 control;
};

#ifdef SFT_EMULATE_PUSH_CONSTANTS
// WebGPU has no push constants, so on that target the same block is an ordinary uniform buffer in the reserved set 3 that the backend binds a slice of
// per draw (see ReflectionBinding.hpp). Its members are all 16-byte vectors after UiEffectConstants, so std140 and std430 lay it out the same.
[[vk::binding(0, 3)]] ConstantBuffer<FloodParameters> parameters;
#else
[[push_constant]] ConstantBuffer<FloodParameters> parameters;
#endif

Texture2D<float4> sourceTexture;
SamplerState sourceSampler;

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target {
    int2 extent = int2(parameters.frame.targetSize);
    int2 pixel = clamp(int2(input.uv * parameters.frame.targetSize), int2(0, 0), extent - int2(1, 1));
    float2 center = float2(pixel) + 0.5;

    if (parameters.control.x < 0.5) {
        bool inside = sourceTexture.Load(int3(pixel, 0)).a >= 0.5;
        if (!inside) {
            return float4(0.0, 0.0, 0.0, 0.0);
        }
        bool boundary = false;
        int2 offsets[4] = {int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1)};
        for (int i = 0; i < 4; ++i) {
            int2 neighbor = pixel + offsets[i];
            if (neighbor.x < 0 || neighbor.y < 0 || neighbor.x >= extent.x || neighbor.y >= extent.y) {
                boundary = true;
            } else if (sourceTexture.Load(int3(neighbor, 0)).a < 0.5) {
                boundary = true;
            }
        }
        return boundary ? float4(center, 1.0, 0.0) : float4(0.0, 0.0, 0.0, 0.0);
    }

    int jump = max(int(parameters.control.y + 0.5), 1);
    float4 best = sourceTexture.Load(int3(pixel, 0));
    float bestDistance = best.z > 0.5 ? length(center - best.xy) : 1.0e30;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            int2 neighbor = pixel + int2(dx, dy) * jump;
            if ((dx == 0 && dy == 0) || neighbor.x < 0 || neighbor.y < 0 || neighbor.x >= extent.x || neighbor.y >= extent.y) {
                continue;
            }
            float4 candidate = sourceTexture.Load(int3(neighbor, 0));
            if (candidate.z > 0.5) {
                float away = length(center - candidate.xy);
                if (away < bestDistance) {
                    bestDistance = away;
                    best = candidate;
                }
            }
        }
    }
    return best.z > 0.5 ? float4(best.xy, 1.0, 0.0) : float4(0.0, 0.0, 0.0, 0.0);
}
