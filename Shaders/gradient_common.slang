// Helpers shared by the gradient shaders: segment easing (incl. CSS-style midpoint hints and cubic-bezier timing), 2D value / Perlin /
// simplex noise with fractal octaves, a pixel hash for dithering, and the spread modes. The CPU twin of every function here lives in
// Renderer/src/Renderer/UI/UiGradient.hpp (`UI::Effects::Gradient`); keep the two in step (ids below are the values of the C++ enums).
//
//     import gradient_common;

// GradientEasing
static const uint GRADIENT_EASE_LINEAR = 0u;
static const uint GRADIENT_EASE_SMOOTHSTEP = 1u;
static const uint GRADIENT_EASE_SINE = 2u;
static const uint GRADIENT_EASE_CUBIC = 3u;       // ease in-out
static const uint GRADIENT_EASE_CUBIC_BEZIER = 4u; // CSS cubic-bezier(x1, y1, x2, y2)
static const uint GRADIENT_EASE_STEP = 5u;         // holds the first color until the middle of the segment
static const uint GRADIENT_EASE_CUBIC_IN = 6u;
static const uint GRADIENT_EASE_CUBIC_OUT = 7u;

// GradientSpread
static const uint GRADIENT_SPREAD_PAD = 0u;
static const uint GRADIENT_SPREAD_REPEAT = 1u;
static const uint GRADIENT_SPREAD_REFLECT = 2u;

// GradientNoiseKind
static const uint GRADIENT_NOISE_NONE = 0u;
static const uint GRADIENT_NOISE_VALUE = 1u;
static const uint GRADIENT_NOISE_PERLIN = 2u;
static const uint GRADIENT_NOISE_SIMPLEX = 3u;

float gradientSpread(float t, uint spread) {
    if (spread == GRADIENT_SPREAD_REPEAT) {
        return t - floor(t);
    }
    if (spread == GRADIENT_SPREAD_REFLECT) {
        float wrapped = t - 2.0 * floor(t * 0.5); // 0..2
        return 1.0 - abs(wrapped - 1.0);
    }
    return t;
}

// CSS-style transition hint: the color halfway between two stops sits at `midpoint` (0..1, 0.5 = no change) of the segment.
float gradientMidpoint(float t, float midpoint) {
    float m = clamp(midpoint, 1.0e-3, 1.0 - 1.0e-3);
    if (abs(m - 0.5) < 1.0e-4) {
        return t;
    }
    return pow(saturate(t), log(0.5) / log(m));
}

float gradientBezierSample(float s, float a, float b) {
    float inv = 1.0 - s;
    return 3.0 * inv * inv * s * a + 3.0 * inv * s * s * b + s * s * s;
}

float gradientBezierSlope(float s, float a, float b) {
    float inv = 1.0 - s;
    return 3.0 * inv * inv * a + 6.0 * inv * s * (b - a) + 3.0 * s * s * (1.0 - b);
}

// CSS cubic-bezier timing function: solve x(s) = t for s (Newton, then bisection as the safety net), return y(s).
float gradientCubicBezier(float t, float4 p) {
    float x = saturate(t);
    float s = x;
    for (int i = 0; i < 6; ++i) {
        float err = gradientBezierSample(s, p.x, p.z) - x;
        float slope = gradientBezierSlope(s, p.x, p.z);
        if (abs(slope) < 1.0e-5) {
            break;
        }
        s = saturate(s - err / slope);
    }
    float lo = 0.0;
    float hi = 1.0;
    if (abs(gradientBezierSample(s, p.x, p.z) - x) > 1.0e-4) {
        s = x;
        for (int i = 0; i < 24; ++i) {
            if (gradientBezierSample(s, p.x, p.z) < x) {
                lo = s;
            } else {
                hi = s;
            }
            s = 0.5 * (lo + hi);
        }
    }
    return gradientBezierSample(s, p.y, p.w);
}

float gradientEase(float t, uint easing, float4 bezier) {
    t = saturate(t);
    if (easing == GRADIENT_EASE_SMOOTHSTEP) {
        return t * t * (3.0 - 2.0 * t);
    }
    if (easing == GRADIENT_EASE_SINE) {
        return 0.5 - 0.5 * cos(3.14159265359 * t);
    }
    if (easing == GRADIENT_EASE_CUBIC) {
        return t < 0.5 ? 4.0 * t * t * t : 1.0 - 4.0 * (1.0 - t) * (1.0 - t) * (1.0 - t);
    }
    if (easing == GRADIENT_EASE_CUBIC_BEZIER) {
        return gradientCubicBezier(t, bezier);
    }
    if (easing == GRADIENT_EASE_STEP) {
        return t < 0.5 ? 0.0 : 1.0;
    }
    if (easing == GRADIENT_EASE_CUBIC_IN) {
        return t * t * t;
    }
    if (easing == GRADIENT_EASE_CUBIC_OUT) {
        float inv = 1.0 - t;
        return 1.0 - inv * inv * inv;
    }
    return t;
}

// -------------------------------------------------------------------------------------------------
// Noise
// -------------------------------------------------------------------------------------------------

uint gradientHash(uint x) {
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

uint gradientHash2(int2 cell, uint seed) {
    return gradientHash(uint(cell.x) * 0x9e3779b1u ^ gradientHash(uint(cell.y) * 0x85ebca6bu ^ seed));
}

float gradientUnitHash(int2 cell, uint seed) {
    return float(gradientHash2(cell, seed) & 0xFFFFFFu) / 16777215.0;
}

float gradientFade(float t) {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

// Value noise in -1..1.
float gradientValueNoise(float2 p, uint seed) {
    int2 cell = int2(floor(p));
    float2 f = p - float2(cell);
    float2 w = float2(gradientFade(f.x), gradientFade(f.y));
    float a = gradientUnitHash(cell, seed);
    float b = gradientUnitHash(cell + int2(1, 0), seed);
    float c = gradientUnitHash(cell + int2(0, 1), seed);
    float d = gradientUnitHash(cell + int2(1, 1), seed);
    return lerp(lerp(a, b, w.x), lerp(c, d, w.x), w.y) * 2.0 - 1.0;
}

float2 gradientGradientVector(int2 cell, uint seed) {
    float angle = gradientUnitHash(cell, seed) * 6.28318530718;
    return float2(cos(angle), sin(angle));
}

// Perlin gradient noise, roughly -1..1.
float gradientPerlinNoise(float2 p, uint seed) {
    int2 cell = int2(floor(p));
    float2 f = p - float2(cell);
    float2 w = float2(gradientFade(f.x), gradientFade(f.y));
    float a = dot(gradientGradientVector(cell, seed), f);
    float b = dot(gradientGradientVector(cell + int2(1, 0), seed), f - float2(1.0, 0.0));
    float c = dot(gradientGradientVector(cell + int2(0, 1), seed), f - float2(0.0, 1.0));
    float d = dot(gradientGradientVector(cell + int2(1, 1), seed), f - float2(1.0, 1.0));
    return lerp(lerp(a, b, w.x), lerp(c, d, w.x), w.y) * 1.41421356237;
}

// 2D simplex noise, roughly -1..1.
float gradientSimplexNoise(float2 p, uint seed) {
    const float F2 = 0.36602540378;
    const float G2 = 0.21132486540;
    float s = (p.x + p.y) * F2;
    int2 cell = int2(floor(p + s));
    float t = float(cell.x + cell.y) * G2;
    float2 p0 = p - (float2(cell) - t);
    int2 corner = p0.x > p0.y ? int2(1, 0) : int2(0, 1);
    float2 p1 = p0 - float2(corner) + G2;
    float2 p2 = p0 - 1.0 + 2.0 * G2;
    float sum = 0.0;
    float r0 = 0.5 - dot(p0, p0);
    if (r0 > 0.0) {
        r0 *= r0;
        sum += r0 * r0 * dot(gradientGradientVector(cell, seed), p0);
    }
    float r1 = 0.5 - dot(p1, p1);
    if (r1 > 0.0) {
        r1 *= r1;
        sum += r1 * r1 * dot(gradientGradientVector(cell + corner, seed), p1);
    }
    float r2 = 0.5 - dot(p2, p2);
    if (r2 > 0.0) {
        r2 *= r2;
        sum += r2 * r2 * dot(gradientGradientVector(cell + int2(1, 1), seed), p2);
    }
    return sum * 70.0;
}

float gradientNoiseOctave(float2 p, uint kind, uint seed) {
    if (kind == GRADIENT_NOISE_VALUE) {
        return gradientValueNoise(p, seed);
    }
    if (kind == GRADIENT_NOISE_PERLIN) {
        return gradientPerlinNoise(p, seed);
    }
    return gradientSimplexNoise(p, seed);
}

// Fractal noise, -1..1: `octaves` layers, each at twice the frequency and half the weight.
float gradientNoise(float2 p, uint kind, uint octaves, uint seed) {
    float sum = 0.0;
    float weight = 1.0;
    float total = 0.0;
    for (uint i = 0u; i < max(octaves, 1u); ++i) {
        sum += weight * gradientNoiseOctave(p, kind, seed + i * 101u);
        total += weight;
        p = p * 2.0 + float2(17.3, 9.1);
        weight *= 0.5;
    }
    return sum / total;
}
