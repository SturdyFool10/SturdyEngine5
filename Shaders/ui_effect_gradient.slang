// A gradient fill for UI effect groups (UI::Effects::Gradient / linear_gradient / radial_gradient / conic_gradient in UI/UiGradient.hpp).
// The widget's own drawing (any opaque background, including its rounded or bevelled corner shape) is only the *mask*: the gradient
// replaces its color wherever the widget is drawn, so a gradient fills exactly the shape the element has. With the alpha-only flag the
// element keeps its own colors and only its alpha is multiplied by the gradient's alpha (a feathered edge, a fade-out).
//
// Colors are mixed with CSS color interpolation (color_spaces.slang). Every transition between two stops has its own space and hue
// method (and easing and midpoint), so a gradient can run through oklch for one stretch and plain sRGB for the next.
//
// Everything that does not fit the 80-byte parameter block is in `effectData` (UiEffectPass::storage), a `float4` array:
//   stops (stopCount of them, 3 registers each, starting at 0):
//       [3i+0] color: linear sRGB, straight alpha
//       [3i+1] (position, asfloat(transition), midpoint, 0)   transition = space | hue << 8 | easing << 16; for the transition to stop i+1
//       [3i+2] cubic-bezier control points (x1, y1, x2, y2) for easing GRADIENT_EASE_CUBIC_BEZIER
//   nodes (nodeCount of them, starting at register 3 * stopCount):
//       Bilinear / Barycentric / Freeform: 2 registers: [color] [x, y, 0, 0]  (x, y in 0..1 across the element)
//       Mesh: 4 registers: [color] [x, y, 0, 0] [tangent along columns: dx, dy, 0, 0] [tangent along rows: dx, dy, 0, 0]
//
// Parameters (80 bytes):
//   header = (kind | spread << 8, flags, stopCount, nodeCount)
//   a, b, c = geometry, per kind (below)
//   noise  = (scale, amplitude, seed, dither)
//   flags: bits 0-1 noise kind, 2-5 noise octaves, 6 noise warps the coordinates (else the gradient position), 7 alpha only,
//          8 linear with two explicit points, 16-23 interpolation space and 24-31 hue method for the point-based kinds
//
// Kinds (a / b / c):
//   0 Linear            a.z angle in radians (0 = left to right, clockwise, y is down); two-point: b = (x0, y0, x1, y1) in 0..1
//   1 LinearReflected   as Linear, but the start is the center line and the gradient mirrors outward to both sides
//   2 Radial            a = (cx, cy, radius as a fraction of the longer side)
//   3 Elliptical        a = (cx, cy, rx, ry as fractions of width and height), c.x rotation
//   4 Conic             a = (cx, cy, start angle)
//   5 Diamond           as Elliptical, L1 distance
//   6 Square            as Elliptical, L-infinity distance
//   7 SpiralCw, 8 SpiralCcw   a = (cx, cy, radius per turn as a fraction of the longer side), c.x start angle
//   9 Bilinear (4 nodes: top left, top right, bottom left, bottom right), 10 Barycentric (3 nodes), 11 Freeform (a.x power, a.y epsilon)
//   12 Mesh (a = (rows, columns)),  13 Shaped (a.x reach in pixels, 0 = the inscribed radius; the distance field is extraTexture0)

import sturdy_common;
import color_spaces;
import gradient_common;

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

struct GradientParameters {
    UiEffectConstants frame;
    uint4 header;
    float4 a;
    float4 b;
    float4 noise;
    float4 c;
};

#ifdef SFT_EMULATE_PUSH_CONSTANTS
// WebGPU has no push constants, so on that target the same block is an ordinary uniform buffer in the reserved set 3 that the backend binds a slice of
// per draw (see ReflectionBinding.hpp). Its members are all 16-byte vectors after UiEffectConstants, so std140 and std430 lay it out the same.
[[vk::binding(0, 3)]] ConstantBuffer<GradientParameters> parameters;
#else
[[push_constant]] ConstantBuffer<GradientParameters> parameters;
#endif

Texture2D<float4> sourceTexture;
Texture2D<float4> extraTexture0; // Shaped: the distance field; otherwise the group content again (a pass binds the same inputs always)
SamplerState sourceSampler;
StructuredBuffer<float4> effectData;

static const uint KIND_LINEAR = 0u;
static const uint KIND_LINEAR_REFLECTED = 1u;
static const uint KIND_RADIAL = 2u;
static const uint KIND_ELLIPTICAL = 3u;
static const uint KIND_CONIC = 4u;
static const uint KIND_DIAMOND = 5u;
static const uint KIND_SQUARE = 6u;
static const uint KIND_SPIRAL_CW = 7u;
static const uint KIND_SPIRAL_CCW = 8u;
static const uint KIND_BILINEAR = 9u;
static const uint KIND_BARYCENTRIC = 10u;
static const uint KIND_FREEFORM = 11u;
static const uint KIND_MESH = 12u;
static const uint KIND_SHAPED = 13u;

static const float TAU = 6.28318530718;

float2 rotate2(float2 v, float angle) {
    float s = sin(angle);
    float c = cos(angle);
    return float2(c * v.x - s * v.y, s * v.x + c * v.y);
}

// ---- the color ramp between stops ---------------------------------------------------------------

float4 stopColor(uint i) { return effectData[3u * i]; }
float stopPosition(uint i) { return effectData[3u * i + 1u].x; }

float4 evaluateRamp(float t, uint stopCount) {
    if (stopCount == 0u) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    if (stopCount == 1u || t <= stopPosition(0u)) {
        return stopColor(0u);
    }
    if (t >= stopPosition(stopCount - 1u)) {
        return stopColor(stopCount - 1u);
    }
    // The last stop whose position is <= t (so a hard stop, two stops at one position, switches exactly there).
    uint lo = 0u;
    uint hi = stopCount - 1u;
    while (hi - lo > 1u) {
        uint mid = (lo + hi) >> 1u;
        if (stopPosition(mid) <= t) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    float4 info = effectData[3u * lo + 1u];
    uint transition = asuint(info.y);
    uint space = transition & 0xFFu;
    uint hue = (transition >> 8u) & 0xFFu;
    uint easing = (transition >> 16u) & 0xFFu;
    float span = max(stopPosition(lo + 1u) - info.x, 1.0e-5);
    float local = saturate((t - info.x) / span);
    local = gradientEase(gradientMidpoint(local, info.z), easing, effectData[3u * lo + 2u]);
    return cssMix(stopColor(lo), stopColor(lo + 1u), local, CSS_SRGB_LINEAR, space, hue, CSS_SRGB_LINEAR);
}

// ---- point-based kinds ----------------------------------------------------------------------------

float4 nodeColor(uint base, uint stride, uint i) { return effectData[base + stride * i]; }
float2 nodePosition(uint base, uint stride, uint i) { return effectData[base + stride * i + 1u].xy; }

float4 mixIn(float4 x, float4 y, float t, uint space, uint hue) {
    return cssMix(x, y, t, CSS_SRGB_LINEAR, space, hue, CSS_SRGB_LINEAR);
}

float4 evaluateBilinear(float2 unit, uint base, uint space, uint hue) {
    float2 uv = saturate(unit);
    float4 top = mixIn(nodeColor(base, 2u, 0u), nodeColor(base, 2u, 1u), uv.x, space, hue);
    float4 bottom = mixIn(nodeColor(base, 2u, 2u), nodeColor(base, 2u, 3u), uv.x, space, hue);
    return mixIn(top, bottom, uv.y, space, hue);
}

float4 evaluateBarycentric(float2 unit, uint base, uint space, uint hue) {
    float2 p0 = nodePosition(base, 2u, 0u);
    float2 p1 = nodePosition(base, 2u, 1u);
    float2 p2 = nodePosition(base, 2u, 2u);
    float2 v0 = p1 - p0;
    float2 v1 = p2 - p0;
    float2 v2 = unit - p0;
    float denom = v0.x * v1.y - v1.x * v0.y;
    float3 w = float3(1.0, 0.0, 0.0);
    if (abs(denom) > 1.0e-9) {
        float l1 = (v2.x * v1.y - v1.x * v2.y) / denom;
        float l2 = (v0.x * v2.y - v2.x * v0.y) / denom;
        w = float3(1.0 - l1 - l2, l1, l2);
    }
    w = max(w, float3(0.0, 0.0, 0.0)); // outside the triangle the nearest edge's blend continues
    float sum = w.x + w.y + w.z;
    w = sum > 1.0e-9 ? w / sum : float3(1.0, 0.0, 0.0);
    float4 c01 = mixIn(nodeColor(base, 2u, 0u), nodeColor(base, 2u, 1u), (w.x + w.y) > 1.0e-9 ? w.y / (w.x + w.y) : 0.0, space, hue);
    return mixIn(c01, nodeColor(base, 2u, 2u), w.z, space, hue);
}

float4 evaluateFreeform(float2 unit, float2 size, uint base, uint count, float power, float epsilon, uint space, uint hue) {
    float scale = max(max(size.x, size.y), 1.0);
    float4 color = nodeColor(base, 2u, 0u);
    float total = 0.0;
    for (uint i = 0u; i < count; ++i) {
        float away = length((unit - nodePosition(base, 2u, i)) * size) / scale;
        float weight = 1.0 / (pow(max(away, 1.0e-6), power) + epsilon);
        total += weight;
        if (i > 0u) {
            // A running weighted mean: exact in a rectangular space, and the usual progressive blend in a polar one.
            color = mixIn(color, nodeColor(base, 2u, i), weight / total, space, hue);
        }
    }
    return color;
}

// ---- mesh: bicubic Hermite patches with zero twist -------------------------------------------------

struct PatchCorners {
    float2 p[4];  // 00, 01 (next column), 10 (next row), 11
    float2 tu[4]; // tangents along the columns
    float2 tv[4]; // tangents along the rows
};

float4 hermiteBasis(float s) {
    float s2 = s * s;
    float s3 = s2 * s;
    return float4(2.0 * s3 - 3.0 * s2 + 1.0, s3 - 2.0 * s2 + s, -2.0 * s3 + 3.0 * s2, s3 - s2); // h00, h10, h01, h11
}

float4 hermiteDerivative(float s) {
    float s2 = s * s;
    return float4(6.0 * s2 - 6.0 * s, 3.0 * s2 - 4.0 * s + 1.0, -6.0 * s2 + 6.0 * s, 3.0 * s2 - 2.0 * s);
}

void patchSurface(PatchCorners corners, float2 uv, out float2 position, out float2 dU, out float2 dV) {
    float4 hu = hermiteBasis(uv.x);
    float4 hv = hermiteBasis(uv.y);
    float4 du = hermiteDerivative(uv.x);
    float4 dv = hermiteDerivative(uv.y);
    // Corner (i, j): i along the columns (u), j along the rows (v); the index into the arrays is 2 * j + i.
    float2 pos = float2(0.0, 0.0);
    float2 pu = float2(0.0, 0.0);
    float2 pv = float2(0.0, 0.0);
    for (uint j = 0u; j < 2u; ++j) {
        for (uint i = 0u; i < 2u; ++i) {
            uint k = 2u * j + i;
            float up = i == 0u ? hu.x : hu.z;
            float ut = i == 0u ? hu.y : hu.w;
            float vp = j == 0u ? hv.x : hv.z;
            float vt = j == 0u ? hv.y : hv.w;
            float dup = i == 0u ? du.x : du.z;
            float dut = i == 0u ? du.y : du.w;
            float dvp = j == 0u ? dv.x : dv.z;
            float dvt = j == 0u ? dv.y : dv.w;
            pos += up * vp * corners.p[k] + ut * vp * corners.tu[k] + up * vt * corners.tv[k];
            pu += dup * vp * corners.p[k] + dut * vp * corners.tu[k] + dup * vt * corners.tv[k];
            pv += up * dvp * corners.p[k] + ut * dvp * corners.tu[k] + up * dvt * corners.tv[k];
        }
    }
    position = pos;
    dU = pu;
    dV = pv;
}

PatchCorners loadPatch(uint base, uint rows, uint cols, uint row, uint col) {
    PatchCorners corners;
    for (uint j = 0u; j < 2u; ++j) {
        for (uint i = 0u; i < 2u; ++i) {
            uint node = (row + j) * cols + (col + i);
            uint at = base + 4u * node;
            uint k = 2u * j + i;
            corners.p[k] = effectData[at + 1u].xy;
            corners.tu[k] = effectData[at + 2u].xy;
            corners.tv[k] = effectData[at + 3u].xy;
        }
    }
    return corners;
}

float4 evaluateMesh(float2 unit, uint base, uint rows, uint cols, uint space, uint hue) {
    if (rows < 2u || cols < 2u) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    int guessRow = clamp(int(floor(unit.y * float(rows - 1u))), 0, int(rows) - 2);
    int guessCol = clamp(int(floor(unit.x * float(cols - 1u))), 0, int(cols) - 2);
    int bestRow = guessRow;
    int bestCol = guessCol;
    float2 bestUv = float2(0.5, 0.5);
    float bestError = 1.0e30;
    // The cell containing the point is normally the regular-grid guess or a neighbor of it when the mesh is warped: solve the patch
    // equations by Newton's method in each and keep the one that lands inside its cell.
    for (int dr = -1; dr <= 1; ++dr) {
        for (int dc = -1; dc <= 1; ++dc) {
            int row = guessRow + dr;
            int col = guessCol + dc;
            if (row < 0 || col < 0 || row > int(rows) - 2 || col > int(cols) - 2) {
                continue;
            }
            PatchCorners corners = loadPatch(base, rows, cols, uint(row), uint(col));
            float2 uv = float2(0.5, 0.5);
            float2 position;
            float2 dU;
            float2 dV;
            for (int iteration = 0; iteration < 8; ++iteration) {
                patchSurface(corners, uv, position, dU, dV);
                float2 error = position - unit;
                float det = dU.x * dV.y - dV.x * dU.y;
                if (abs(det) < 1.0e-12) {
                    break;
                }
                float2 newtonStep = float2((error.x * dV.y - dV.x * error.y) / det, (dU.x * error.y - error.x * dU.y) / det);
                uv = clamp(uv - newtonStep, float2(-0.5, -0.5), float2(1.5, 1.5));
            }
            patchSurface(corners, uv, position, dU, dV);
            float outside = max(max(-uv.x, uv.x - 1.0), max(-uv.y, uv.y - 1.0));
            float score = length(position - unit) + max(outside, 0.0);
            if (score < bestError) {
                bestError = score;
                bestRow = row;
                bestCol = col;
                bestUv = uv;
            }
        }
    }
    float2 uv = saturate(bestUv);
    uint i00 = uint(bestRow) * cols + uint(bestCol);
    float4 top = mixIn(effectData[base + 4u * i00], effectData[base + 4u * (i00 + 1u)], uv.x, space, hue);
    float4 bottom = mixIn(effectData[base + 4u * (i00 + cols)], effectData[base + 4u * (i00 + cols + 1u)], uv.x, space, hue);
    return mixIn(top, bottom, uv.y, space, hue);
}

// ---- entry point ------------------------------------------------------------------------------------

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target {
    float4 content = sourceTexture.SampleLevel(sourceSampler, input.uv, 0.0);
    float2 size = max(parameters.frame.groupSize, float2(1.0, 1.0));
    float2 contentPixel = input.uv * parameters.frame.contentSize;
    float2 local = contentPixel - parameters.frame.groupOrigin; // pixels from the element's top-left

    uint kind = parameters.header.x & 0xFFu;
    uint spread = (parameters.header.x >> 8u) & 0xFFu;
    uint flags = parameters.header.y;
    uint stopCount = parameters.header.z;
    uint nodeCount = parameters.header.w;
    uint noiseKind = flags & 3u;
    uint noiseOctaves = (flags >> 2u) & 15u;
    bool warpCoordinates = (flags & (1u << 6u)) != 0u;
    bool alphaOnly = (flags & (1u << 7u)) != 0u;
    bool twoPoint = (flags & (1u << 8u)) != 0u;
    uint pointSpace = (flags >> 16u) & 0xFFu;
    uint pointHue = (flags >> 24u) & 0xFFu;
    uint seed = uint(parameters.noise.z);

    float shortSide = min(size.x, size.y);
    float noiseValue = 0.0;
    if (noiseKind != GRADIENT_NOISE_NONE) {
        float2 noisePoint = local / max(shortSide, 1.0) * parameters.noise.x;
        if (warpCoordinates) {
            float2 offset = float2(gradientNoise(noisePoint, noiseKind, noiseOctaves, seed),
                                   gradientNoise(noisePoint + float2(31.7, 11.3), noiseKind, noiseOctaves, seed));
            local += offset * parameters.noise.y * shortSide;
        } else {
            noiseValue = gradientNoise(noisePoint, noiseKind, noiseOctaves, seed) * parameters.noise.y;
        }
    }
    float2 unit = local / size;

    float4 color = float4(0.0, 0.0, 0.0, 0.0);
    uint nodeBase = 3u * stopCount;
    if (kind == KIND_BILINEAR) {
        color = evaluateBilinear(unit, nodeBase, pointSpace, pointHue);
    } else if (kind == KIND_BARYCENTRIC) {
        color = evaluateBarycentric(unit, nodeBase, pointSpace, pointHue);
    } else if (kind == KIND_FREEFORM) {
        color = evaluateFreeform(unit, size, nodeBase, nodeCount, parameters.a.x, parameters.a.y, pointSpace, pointHue);
    } else if (kind == KIND_MESH) {
        color = evaluateMesh(unit, nodeBase, uint(parameters.a.x + 0.5), uint(parameters.a.y + 0.5), pointSpace, pointHue);
    } else {
        float t = 0.0;
        if (kind == KIND_LINEAR || kind == KIND_LINEAR_REFLECTED) {
            if (twoPoint) {
                float2 start = parameters.b.xy * size;
                float2 along = parameters.b.zw * size - start;
                float s = dot(local - start, along) / max(dot(along, along), 1.0e-6);
                t = kind == KIND_LINEAR_REFLECTED ? abs(s) : s;
            } else {
                float2 direction = float2(cos(parameters.a.z), sin(parameters.a.z));
                float lengthAlong = max(abs(dot(size, direction)), 1.0e-3); // CSS gradient line: the projection of the box on the direction
                float s = dot(local - size * 0.5, direction) / lengthAlong + 0.5;
                t = kind == KIND_LINEAR_REFLECTED ? 2.0 * abs(s - 0.5) : s;
            }
        } else if (kind == KIND_SHAPED) {
            int2 pixel = clamp(int2(contentPixel), int2(0, 0), int2(parameters.frame.contentSize) - int2(1, 1));
            float4 field = extraTexture0.Load(int3(pixel, 0));
            float reach = parameters.a.x > 0.0 ? parameters.a.x : max(shortSide * 0.5, 1.0);
            t = field.z > 0.5 ? length(contentPixel - field.xy) / reach : 0.0;
        } else {
            float2 offset = (unit - parameters.a.xy) * size;
            if (kind == KIND_RADIAL) {
                t = length(offset) / max(parameters.a.z * max(size.x, size.y), 1.0e-3);
            } else if (kind == KIND_ELLIPTICAL || kind == KIND_DIAMOND || kind == KIND_SQUARE) {
                float2 o = rotate2(offset, -parameters.c.x) / max(float2(parameters.a.z, parameters.a.w) * size, float2(1.0e-3, 1.0e-3));
                if (kind == KIND_ELLIPTICAL) {
                    t = length(o);
                } else if (kind == KIND_DIAMOND) {
                    t = abs(o.x) + abs(o.y);
                } else {
                    t = max(abs(o.x), abs(o.y));
                }
            } else if (kind == KIND_CONIC) {
                float turn = (atan2(offset.y, offset.x) - parameters.a.z) / TAU;
                t = turn - floor(turn);
            } else { // spiral
                float turn = (atan2(offset.y, offset.x) - parameters.c.x) / TAU;
                float phase = turn - floor(turn);
                float radial = length(offset) / max(parameters.a.z * max(size.x, size.y), 1.0e-3);
                t = kind == KIND_SPIRAL_CW ? radial - phase : radial + phase;
            }
        }
        t = gradientSpread(t + noiseValue, spread);
        color = evaluateRamp(t, stopCount);
    }

    float dither = parameters.noise.w;
    if (dither > 0.0) {
        float h = gradientUnitHash(int2(contentPixel), seed ^ 0x5bd1e995u) - 0.5;
        color.rgb += h * dither * (1.0 / 255.0);
    }

    if (alphaOnly) {
        return content * saturate(color.a);
    }
    return float4(color.rgb * color.a, color.a) * content.a;
}
