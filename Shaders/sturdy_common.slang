// Shared Slang utility library for Sturdy shaders.
//
// Usage from any shader under project_root/Shaders/*:
//     import sturdy_common;
//
// This module is dependency-free and contains small GPU-friendly helpers that Slang can inline into the
// importing shader. Prefer branch-light arithmetic and native intrinsics here; avoid global resources or
// engine-specific bindings so API users can import it safely.

// -------------------------------------------------------------------------------------------------
// Constants
// -------------------------------------------------------------------------------------------------

static const float SFT_PI = 3.14159265358979323846;
static const float SFT_HALF_PI = 1.57079632679489661923;
static const float SFT_INV_PI = 0.31830988618379067154;
static const float SFT_INV_TWO_PI = 0.15915494309189533577;
static const float SFT_EPSILON = 1.0e-6;

// -------------------------------------------------------------------------------------------------
// Foundation scalar types
//
// Same names as SFT::Foundation (Foundation/Types.hpp, Wide.hpp) so a struct shared with the CPU reads the same on both sides. The 8/16/64-bit
// types need the matching device capabilities (Int64, Int8/16 storage); an alias costs nothing until a shader uses it, so importing this module
// never pulls them in. WGSL has no 64-bit or 8-bit types, so shaders that target it must stay on i32/u32/f32.
// -------------------------------------------------------------------------------------------------

typealias i8 = int8_t;
typealias i16 = int16_t;
typealias i32 = int;
typealias i64 = int64_t;

typealias u8 = uint8_t;
typealias u16 = uint16_t;
typealias u32 = uint;
typealias u64 = uint64_t;

typealias f16 = half;
typealias f32 = float;
typealias f64 = double;

/// Host `usize`/`isize` are 64-bit.
typealias usize = uint64_t;
typealias isize = int64_t;

/// Host `b8`: one byte holding 0 or 1. Slang's `bool` is not a storage type (4 bytes in buffers), so the byte is kept as `u8`.
typealias b8 = uint8_t;
b8 b8_from(bool value) { return value ? (b8)1 : (b8)0; }
bool b8_value(b8 value) { return value != (b8)0; }

// Wide integers and floats: stored as little-endian 32-bit words (word 0 is the lowest), which is the byte layout of the host's
// `u128`/`i128`/`u256`/`i256`, so a buffer can be shared as-is. `f128` and `f256` are the host's double-double / quad-double expansions
// (`hi`+`lo`, `x[0..3]` from largest to smallest). Only storage and conversion are provided; arithmetic on them is not implemented in shaders.

struct u128 {
    uint4 w;
};

struct i128 {
    uint4 w;
};

struct u256 {
    uint4 lo;
    uint4 hi;
};

struct i256 {
    u256 bits;
};

struct f128 {
    double hi;
    double lo;
};

struct f256 {
    double x[4];
};

u128 u128_from(uint64_t value) {
    u128 r;
    r.w = uint4((uint)(value & 0xFFFFFFFFu), (uint)(value >> 32), 0u, 0u);
    return r;
}

/// The low 64 bits.
uint64_t u128_low64(u128 value) { return (uint64_t)value.w.x | ((uint64_t)value.w.y << 32); }

i128 i128_from(int64_t value) {
    // Sign-extend into the upper words.
    uint ext = value < 0 ? 0xFFFFFFFFu : 0u;
    i128 r;
    r.w = uint4((uint)((uint64_t)value & 0xFFFFFFFFu), (uint)((uint64_t)value >> 32), ext, ext);
    return r;
}

int64_t i128_low64(i128 value) { return (int64_t)((uint64_t)value.w.x | ((uint64_t)value.w.y << 32)); }

u256 u256_from(u128 value) {
    u256 r;
    r.lo = value.w;
    r.hi = uint4(0u, 0u, 0u, 0u);
    return r;
}

u256 u256_from(uint64_t value) { return u256_from(u128_from(value)); }

f128 f128_from(double value) {
    f128 r;
    r.hi = value;
    r.lo = 0.0;
    return r;
}

/// Rounded sum of the two halves.
double f128_to_f64(f128 value) { return value.hi + value.lo; }

f256 f256_from(double value) {
    f256 r;
    r.x[0] = value;
    r.x[1] = 0.0;
    r.x[2] = 0.0;
    r.x[3] = 0.0;
    return r;
}

double f256_to_f64(f256 value) { return (value.x[3] + value.x[2]) + (value.x[1] + value.x[0]); }

f256 f256_from(f128 value) {
    f256 r;
    r.x[0] = value.hi;
    r.x[1] = value.lo;
    r.x[2] = 0.0;
    r.x[3] = 0.0;
    return r;
}

/// Rounds the four-term expansion to two terms. Compute in f128 and widen the result back with `f256_from`.
f128 f256_to_f128(f256 value) {
    f128 r;
    double s = value.x[0] + value.x[1];
    double v = s - value.x[0];
    double e = (value.x[0] - (s - v)) + (value.x[1] - v);
    e += value.x[2] + value.x[3];
    r.hi = s + e;
    r.lo = e - (r.hi - s);
    return r;
}

// -------------------------------------------------------------------------------------------------
// Half precision through plain 32-bit words
//
// The host `f16` is IEEE binary16. A `half` buffer needs the 16-bit storage feature; these read and write the same 2 bytes through a `u32`
// instead (two halves per word, the first in the low bits, as they sit in memory), so they work on every device and in every target.
// -------------------------------------------------------------------------------------------------

float2 unpack_f16x2(uint packed) { return float2(f16tof32(packed & 0xFFFFu), f16tof32(packed >> 16)); }

uint pack_f16x2(float2 value) { return f32tof16(value.x) | (f32tof16(value.y) << 16); }

/// One half from its 16 bits (the low 16 bits of `bits`).
float f16_bits_to_f32(uint bits) { return f16tof32(bits & 0xFFFFu); }

/// The 16 bits of the half nearest to `value`.
uint f32_to_f16_bits(float value) { return f32tof16(value); }

// -------------------------------------------------------------------------------------------------
// 64-bit integers through 32-bit words (for devices without Int64, and for WGSL)
// -------------------------------------------------------------------------------------------------

/// {low word, high word}: the two words of a host `u64`/`i64` in memory order.
typealias U64Words = uint2;

/// The 64-bit value in these words. Needs Int64.
uint64_t u64_from_words(uint2 words) { return (uint64_t)words.x | ((uint64_t)words.y << 32); }

/// The words of a 64-bit value. Needs Int64.
uint2 u64_words(uint64_t value) { return uint2((uint)(value & 0xFFFFFFFFu), (uint)(value >> 32)); }

// -------------------------------------------------------------------------------------------------
// Wide integer arithmetic (u128, i128, u256, i256)
//
// 32-bit math only, so it runs on any device and target. Results wrap modulo 2^128 / 2^256 like the host's `u128`/`i128`/`u256`/`i256`.
// Operators (+ - * & | ^ ~ << >> == != < <= > >=) work on `u128`, `i128` and `u256`; `i256` has the same + - & | ^ ~ comparisons through its
// `bits`. `*` and shifts exist for 128-bit; 256-bit has add/subtract/compare/bitwise. There is no divide (use f64 or f128 where a
// quotient is wanted). Signed shifts: `>>` on `i128` is arithmetic.
// -------------------------------------------------------------------------------------------------

/// The 64-bit product of two 32-bit values as {low, high}.
uint2 mulWide32(uint a, uint b) {
    uint a0 = a & 0xFFFFu;
    uint a1 = a >> 16;
    uint b0 = b & 0xFFFFu;
    uint b1 = b >> 16;
    uint p00 = a0 * b0;
    uint p01 = a0 * b1;
    uint p10 = a1 * b0;
    uint p11 = a1 * b1;
    uint mid = (p00 >> 16) + (p01 & 0xFFFFu) + (p10 & 0xFFFFu);
    uint lo = (p00 & 0xFFFFu) | (mid << 16);
    uint hi = p11 + (p01 >> 16) + (p10 >> 16) + (mid >> 16);
    return uint2(lo, hi);
}

uint4 addWords(uint4 a, uint4 b, uint carryIn, out uint carryOut) {
    uint4 r;
    uint carry = carryIn;
    [ForceUnroll]
    for (int i = 0; i < 4; i++) {
        uint s = a[i] + b[i];
        uint c1 = s < a[i] ? 1u : 0u;
        uint s2 = s + carry;
        uint c2 = s2 < s ? 1u : 0u;
        r[i] = s2;
        carry = c1 | c2;
    }
    carryOut = carry;
    return r;
}

uint4 subWords(uint4 a, uint4 b, uint borrowIn, out uint borrowOut) {
    uint4 r;
    uint borrow = borrowIn;
    [ForceUnroll]
    for (int i = 0; i < 4; i++) {
        uint d = a[i] - b[i];
        uint b1 = a[i] < b[i] ? 1u : 0u;
        uint d2 = d - borrow;
        uint b2 = d < borrow ? 1u : 0u;
        r[i] = d2;
        borrow = b1 | b2;
    }
    borrowOut = borrow;
    return r;
}

/// -1, 0 or +1: how `a` compares to `b` as unsigned 128-bit numbers.
int compareWords(uint4 a, uint4 b) {
    [ForceUnroll]
    for (int i = 3; i >= 0; i--) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

uint4 shlWords(uint4 w, uint n) {
    if (n >= 128u)
        return uint4(0u, 0u, 0u, 0u);
    int s = (int)(n >> 5);
    uint b = n & 31u;
    uint4 r;
    [ForceUnroll]
    for (int i = 0; i < 4; i++) {
        int src = i - s;
        uint cur = src >= 0 ? w[src] : 0u;
        uint prev = src >= 1 ? w[src - 1] : 0u;
        r[i] = b == 0u ? cur : ((cur << b) | (prev >> (32u - b)));
    }
    return r;
}

/// Logical shift right; `fill` (0 or 0xFFFFFFFF) is shifted in, so `i128` can reuse it as an arithmetic shift.
uint4 shrWords(uint4 w, uint n, uint fill) {
    if (n >= 128u)
        return uint4(fill, fill, fill, fill);
    int s = (int)(n >> 5);
    uint b = n & 31u;
    uint4 r;
    [ForceUnroll]
    for (int i = 0; i < 4; i++) {
        int src = i + s;
        uint cur = src <= 3 ? w[src] : fill;
        uint next = src + 1 <= 3 ? w[src + 1] : fill;
        r[i] = b == 0u ? cur : ((cur >> b) | (next << (32u - b)));
    }
    return r;
}

/// The low 128 bits of `a * b`.
uint4 mulWords(uint4 a, uint4 b) {
    uint r[4] = { 0u, 0u, 0u, 0u };
    [ForceUnroll]
    for (int i = 0; i < 4; i++) {
        uint carry = 0u;
        [ForceUnroll]
        for (int j = 0; i + j < 4; j++) {
            uint2 p = mulWide32(a[i], b[j]);
            uint s = r[i + j] + p.x;
            uint c = s < p.x ? 1u : 0u;
            uint s2 = s + carry;
            c += s2 < s ? 1u : 0u;
            r[i + j] = s2;
            carry = p.y + c;
        }
    }
    return uint4(r[0], r[1], r[2], r[3]);
}

// ---- u128 ----

u128 operator+(u128 a, u128 b) { uint c; u128 r; r.w = addWords(a.w, b.w, 0u, c); return r; }
u128 operator-(u128 a, u128 b) { uint c; u128 r; r.w = subWords(a.w, b.w, 0u, c); return r; }
u128 operator*(u128 a, u128 b) { u128 r; r.w = mulWords(a.w, b.w); return r; }
u128 operator-(u128 a) { u128 z; z.w = uint4(0u, 0u, 0u, 0u); return z - a; }
u128 operator&(u128 a, u128 b) { u128 r; r.w = a.w & b.w; return r; }
u128 operator|(u128 a, u128 b) { u128 r; r.w = a.w | b.w; return r; }
u128 operator^(u128 a, u128 b) { u128 r; r.w = a.w ^ b.w; return r; }
u128 operator~(u128 a) { u128 r; r.w = ~a.w; return r; }
u128 operator<<(u128 a, uint n) { u128 r; r.w = shlWords(a.w, n); return r; }
u128 operator>>(u128 a, uint n) { u128 r; r.w = shrWords(a.w, n, 0u); return r; }
bool operator==(u128 a, u128 b) { return all(a.w == b.w); }
bool operator!=(u128 a, u128 b) { return any(a.w != b.w); }
bool operator<(u128 a, u128 b) { return compareWords(a.w, b.w) < 0; }
bool operator<=(u128 a, u128 b) { return compareWords(a.w, b.w) <= 0; }
bool operator>(u128 a, u128 b) { return compareWords(a.w, b.w) > 0; }
bool operator>=(u128 a, u128 b) { return compareWords(a.w, b.w) >= 0; }

/// Nearest-below double of the value (the sum is rounded once per limb; exact up to 2^53).
double u128_to_f64(u128 value) {
    return ((double)value.w.w * 4294967296.0 + (double)value.w.z) * 18446744073709551616.0 +
           ((double)value.w.y * 4294967296.0 + (double)value.w.x);
}

/// Truncates toward zero; negative and NaN give 0, too-large gives 2^128 - 1.
u128 u128_from_f64(double value) {
    u128 r;
    if (!(value >= 1.0)) {
        r.w = uint4(0u, 0u, 0u, 0u);
        return r;
    }
    double two64 = (double)18446744073709551616.0;
    if (value >= two64 * two64) { // 2^128
        r.w = uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);
        return r;
    }
    double v = floor(value);
    uint3 hiWords;
    double scale = 79228162514264337593543950336.0; // 2^96
    [ForceUnroll]
    for (int i = 3; i >= 1; i--) {
        double q = floor(v / scale);
        r.w[i] = (uint)q;
        v -= q * scale;
        scale *= 2.3283064365386963e-10; // 2^-32
    }
    r.w[0] = (uint)v;
    return r;
}

// ---- i128 (two's complement, same words as u128) ----

u128 asU128(i128 a) { u128 r; r.w = a.w; return r; }
i128 asI128(u128 a) { i128 r; r.w = a.w; return r; }

i128 operator+(i128 a, i128 b) { return asI128(asU128(a) + asU128(b)); }
i128 operator-(i128 a, i128 b) { return asI128(asU128(a) - asU128(b)); }
i128 operator*(i128 a, i128 b) { return asI128(asU128(a) * asU128(b)); }
i128 operator-(i128 a) { return asI128(-asU128(a)); }
i128 operator&(i128 a, i128 b) { return asI128(asU128(a) & asU128(b)); }
i128 operator|(i128 a, i128 b) { return asI128(asU128(a) | asU128(b)); }
i128 operator^(i128 a, i128 b) { return asI128(asU128(a) ^ asU128(b)); }
i128 operator~(i128 a) { return asI128(~asU128(a)); }
i128 operator<<(i128 a, uint n) { return asI128(asU128(a) << n); }
/// Arithmetic shift: the sign fills in from the left.
i128 operator>>(i128 a, uint n) {
    i128 r;
    r.w = shrWords(a.w, n, (a.w.w & 0x80000000u) != 0u ? 0xFFFFFFFFu : 0u);
    return r;
}
bool operator==(i128 a, i128 b) { return all(a.w == b.w); }
bool operator!=(i128 a, i128 b) { return any(a.w != b.w); }

/// Compares as signed: flipping the top bit turns the signed order into the unsigned one.
int compareSigned(i128 a, i128 b) {
    uint4 x = a.w;
    uint4 y = b.w;
    x.w ^= 0x80000000u;
    y.w ^= 0x80000000u;
    return compareWords(x, y);
}
bool operator<(i128 a, i128 b) { return compareSigned(a, b) < 0; }
bool operator<=(i128 a, i128 b) { return compareSigned(a, b) <= 0; }
bool operator>(i128 a, i128 b) { return compareSigned(a, b) > 0; }
bool operator>=(i128 a, i128 b) { return compareSigned(a, b) >= 0; }

double i128_to_f64(i128 value) {
    if ((value.w.w & 0x80000000u) != 0u)
        return -u128_to_f64(-asU128(value));
    return u128_to_f64(asU128(value));
}

// ---- u256 / i256 ----

u256 operator+(u256 a, u256 b) {
    uint c;
    u256 r;
    r.lo = addWords(a.lo, b.lo, 0u, c);
    uint c2;
    r.hi = addWords(a.hi, b.hi, c, c2);
    return r;
}
u256 operator-(u256 a, u256 b) {
    uint c;
    u256 r;
    r.lo = subWords(a.lo, b.lo, 0u, c);
    uint c2;
    r.hi = subWords(a.hi, b.hi, c, c2);
    return r;
}
u256 operator-(u256 a) { u256 z; z.lo = uint4(0u, 0u, 0u, 0u); z.hi = z.lo; return z - a; }
u256 operator&(u256 a, u256 b) { u256 r; r.lo = a.lo & b.lo; r.hi = a.hi & b.hi; return r; }
u256 operator|(u256 a, u256 b) { u256 r; r.lo = a.lo | b.lo; r.hi = a.hi | b.hi; return r; }
u256 operator^(u256 a, u256 b) { u256 r; r.lo = a.lo ^ b.lo; r.hi = a.hi ^ b.hi; return r; }
u256 operator~(u256 a) { u256 r; r.lo = ~a.lo; r.hi = ~a.hi; return r; }
bool operator==(u256 a, u256 b) { return all(a.lo == b.lo) && all(a.hi == b.hi); }
bool operator!=(u256 a, u256 b) { return !(a == b); }
int compareU256(u256 a, u256 b) {
    int h = compareWords(a.hi, b.hi);
    return h != 0 ? h : compareWords(a.lo, b.lo);
}
bool operator<(u256 a, u256 b) { return compareU256(a, b) < 0; }
bool operator<=(u256 a, u256 b) { return compareU256(a, b) <= 0; }
bool operator>(u256 a, u256 b) { return compareU256(a, b) > 0; }
bool operator>=(u256 a, u256 b) { return compareU256(a, b) >= 0; }

i256 operator+(i256 a, i256 b) { i256 r; r.bits = a.bits + b.bits; return r; }
i256 operator-(i256 a, i256 b) { i256 r; r.bits = a.bits - b.bits; return r; }
i256 operator-(i256 a) { i256 r; r.bits = -a.bits; return r; }
i256 operator&(i256 a, i256 b) { i256 r; r.bits = a.bits & b.bits; return r; }
i256 operator|(i256 a, i256 b) { i256 r; r.bits = a.bits | b.bits; return r; }
i256 operator^(i256 a, i256 b) { i256 r; r.bits = a.bits ^ b.bits; return r; }
i256 operator~(i256 a) { i256 r; r.bits = ~a.bits; return r; }
bool operator==(i256 a, i256 b) { return a.bits == b.bits; }
bool operator!=(i256 a, i256 b) { return a.bits != b.bits; }
int compareI256(i256 a, i256 b) {
    u256 x = a.bits;
    u256 y = b.bits;
    x.hi.w ^= 0x80000000u;
    y.hi.w ^= 0x80000000u;
    return compareU256(x, y);
}
bool operator<(i256 a, i256 b) { return compareI256(a, b) < 0; }
bool operator<=(i256 a, i256 b) { return compareI256(a, b) <= 0; }
bool operator>(i256 a, i256 b) { return compareI256(a, b) > 0; }
bool operator>=(i256 a, i256 b) { return compareI256(a, b) >= 0; }

// -------------------------------------------------------------------------------------------------
// f128 (double-double) arithmetic
//
// A value is `hi + lo` with |lo| <= half an ulp of `hi`, about 106 bits of precision (the host `f128`). Needs Float64 and a correct `fma`.
// Do not compile shaders that use these with fast-math style options that reassociate: the error terms are exactly what that removes.
// -------------------------------------------------------------------------------------------------

f128 f128_pair(double hi, double lo) { f128 r; r.hi = hi; r.lo = lo; return r; }

/// Exact sum of two doubles as {sum, error}.
f128 twoSum(double a, double b) {
    double s = a + b;
    double v = s - a;
    return f128_pair(s, (a - (s - v)) + (b - v));
}

/// Same, when |a| >= |b|.
f128 quickTwoSum(double a, double b) {
    double s = a + b;
    return f128_pair(s, b - (s - a));
}

/// Exact product of two doubles as {product, error}.
f128 twoProd(double a, double b) {
    double p = a * b;
    return f128_pair(p, fma(a, b, -p));
}

f128 operator-(f128 a) { return f128_pair(-a.hi, -a.lo); }

f128 operator+(f128 a, f128 b) {
    f128 s = twoSum(a.hi, b.hi);
    f128 t = twoSum(a.lo, b.lo);
    s.lo += t.hi;
    s = quickTwoSum(s.hi, s.lo);
    s.lo += t.lo;
    return quickTwoSum(s.hi, s.lo);
}

f128 operator-(f128 a, f128 b) { return a + (-b); }

f128 operator*(f128 a, f128 b) {
    f128 p = twoProd(a.hi, b.hi);
    p.lo += a.hi * b.lo + a.lo * b.hi;
    return quickTwoSum(p.hi, p.lo);
}

f128 operator/(f128 a, f128 b) {
    double q1 = a.hi / b.hi;
    f128 r = a - f128_from(q1) * b;
    double q2 = r.hi / b.hi;
    r = r - f128_from(q2) * b;
    double q3 = r.hi / b.hi;
    f128 q = quickTwoSum(q1, q2);
    return q + f128_from(q3);
}

bool operator==(f128 a, f128 b) { return a.hi == b.hi && a.lo == b.lo; }
bool operator!=(f128 a, f128 b) { return !(a == b); }
bool operator<(f128 a, f128 b) { return a.hi < b.hi || (a.hi == b.hi && a.lo < b.lo); }
bool operator<=(f128 a, f128 b) { return a.hi < b.hi || (a.hi == b.hi && a.lo <= b.lo); }
bool operator>(f128 a, f128 b) { return b < a; }
bool operator>=(f128 a, f128 b) { return b <= a; }

f128 abs(f128 a) { return a.hi < 0.0 ? -a : a; }

f128 sqrt(f128 a) {
    if (a.hi <= 0.0)
        return f128_from(0.0);
    double x = rsqrt(a.hi);
    double ax = a.hi * x;
    f128 diff = a - twoProd(ax, ax);
    return twoSum(ax, diff.hi * (x * 0.5));
}

// A 256-bit float has no arithmetic of its own here: convert with `f256_to_f128`, compute, and widen the result with `f256_from`.

// -------------------------------------------------------------------------------------------------
// Small shared types
// -------------------------------------------------------------------------------------------------

struct SurfaceBasis {
    float3 normal;
    float3 tangent;
    float3 bitangent;
};



// -------------------------------------------------------------------------------------------------
// Scalar/vector math helpers
// -------------------------------------------------------------------------------------------------

float square(float v) { return v * v; }
float2 square(float2 v) { return v * v; }
float3 square(float3 v) { return v * v; }
float4 square(float4 v) { return v * v; }

float pow2(float v) { return v * v; }
float pow3(float v) { return v * v * v; }
float pow4(float v) { float v2 = v * v; return v2 * v2; }
float pow5(float v) { float v2 = v * v; return v2 * v2 * v; }

float clamp01(float v) { return saturate(v); }
float2 clamp01(float2 v) { return saturate(v); }
float3 clamp01(float3 v) { return saturate(v); }
float4 clamp01(float4 v) { return saturate(v); }

float signNotZero(float v) { return v >= 0.0 ? 1.0 : -1.0; }
float2 signNotZero(float2 v) { return float2(signNotZero(v.x), signNotZero(v.y)); }
float3 signNotZero(float3 v) { return float3(signNotZero(v.x), signNotZero(v.y), signNotZero(v.z)); }

float safeRcp(float v) {
    return signNotZero(v) / max(abs(v), SFT_EPSILON);
}

float2 safeRcp(float2 v) {
    return signNotZero(v) / max(abs(v), SFT_EPSILON);
}

float3 safeRcp(float3 v) {
    return signNotZero(v) / max(abs(v), SFT_EPSILON);
}

float4 safeRcp(float4 v) {
    float4 s = float4(signNotZero(v.x), signNotZero(v.y), signNotZero(v.z), signNotZero(v.w));
    return s / max(abs(v), SFT_EPSILON);
}

float safeDiv(float numerator, float denominator) {
    return numerator * safeRcp(denominator);
}

float remap(float value, float inputMin, float inputMax, float outputMin, float outputMax) {
    return outputMin + (value - inputMin) * (outputMax - outputMin) * safeRcp(inputMax - inputMin);
}

float remap01(float value, float inputMin, float inputMax) {
    return saturate((value - inputMin) * safeRcp(inputMax - inputMin));
}

float2 safeNormalize(float2 v) {
    return v * rsqrt(max(dot(v, v), SFT_EPSILON));
}

float3 safeNormalize(float3 v) {
    return v * rsqrt(max(dot(v, v), SFT_EPSILON));
}

float4 safeNormalize(float4 v) {
    return v * rsqrt(max(dot(v, v), SFT_EPSILON));
}

float3 safeNormalizeOr(float3 v, float3 fallback) {
    float len2 = dot(v, v);
    return len2 > SFT_EPSILON ? v * rsqrt(len2) : fallback;
}

float max3(float3 v) { return max(max(v.x, v.y), v.z); }
float min3(float3 v) { return min(min(v.x, v.y), v.z); }

// The middle of three values (not the mean) — MSDF text sampling collapses a 3-channel distance
// field to one scalar this way (msdfgen's own reference reconstruction), which is what keeps MSDF
// antialiasing free of color fringing: the median is a distance value, never a per-channel color.
float median3(float3 v) { return max(min(v.x, v.y), min(max(v.x, v.y), v.z)); }

// -------------------------------------------------------------------------------------------------
// NDC <-> texture/screen UV
// -------------------------------------------------------------------------------------------------
//
// Every manual conversion between clip-space NDC.xy and a top-left-origin, Y-down UV/pixel space
// (fullscreen-triangle vertex shaders, pixel-space UI, Hi-Z occlusion, shadow-atlas sampling, ray
// reconstruction from a screen UV) MUST go through these two functions rather than reimplementing
// `* 0.5 + 0.5` / `* 2.0 - 1.0` inline — clip space is Y up (RHI::Viewport's own doc comment) while
// every UV/pixel space in this engine is Y down, so the Y term needs a sign flip nothing else in the
// mapping needs, and an inline reimplementation is exactly how that flip gets silently dropped.
float2 ndcToUv(float2 ndc) {
    return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

// The G-buffer's motion vector (gbuffer_geometry.slang: (currentNdc - previousNdc) * 0.5) is in NDC's Y-up
// orientation; as a UV delta its Y flips. Where the pixel was last frame: `uv - motionToUvDelta(motion)`.
float2 motionToUvDelta(float2 motion) {
    return float2(motion.x, -motion.y);
}

float2 uvToNdc(float2 uv) {
    return float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
}

// -------------------------------------------------------------------------------------------------
// Fullscreen triangle helpers
// -------------------------------------------------------------------------------------------------

float2 fullscreenTriangleUv(uint vertexId) {
    return float2((vertexId << 1) & 2, vertexId & 2);
}

// Classic attribute-less fullscreen triangle: uv sweeps (0,0),(2,0),(0,2) so the primitive covers the
// whole [-1,1] clip rect with the screen inside its first quadrant.
float4 fullscreenTrianglePosition(float2 uv) {
    return float4(uvToNdc(uv), 0.0, 1.0);
}

// The fixed first 48 bytes of every UI effect pass's push-constant block (UI::UiEffectConstants in UI/UiEffect.hpp, written by the
// renderer; the pass's own parameters follow). Declare it as the first member of the shader's `[[push_constant]]` struct, then
// pad the parameters to whole 16-byte registers so the reflected size is exactly 48 + the parameter bytes the effect supplies.
struct UiEffectConstants {
    float2 targetSize;  // the pass's own render target, in pixels
    float2 contentSize; // the group's content image, in pixels (what a GroupContent input is)
    float2 groupOrigin; // where the group's element sits on the UI surface, in surface pixels
    float2 groupSize;   // the element's size, in surface pixels
    uint passIndex;     // this pass's index within the effect
    uint frameIndex;    // frames the effect has been drawn, for animation
    float2 _pad;
};

// -------------------------------------------------------------------------------------------------
// Pixel-space UI quad helpers
// -------------------------------------------------------------------------------------------------

// The unit-quad corner (0..1 in both axes) for vertex `vertexId % 6` of a two-triangle quad — shared
// by every Sturdy.UI pipeline that vertex-pulls a quad per instance/draw (Shaders/ui_quad.slang, and
// any Sturdy.UI::Context::custom_element() shader — see UI/src/UI/CustomElement.hpp).
float2 uiQuadCorner(uint vertexId) {
    static const float2 corners[6] = {
        float2(0.0, 0.0), float2(1.0, 0.0), float2(0.0, 1.0),
        float2(1.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0),
    };
    return corners[vertexId % 6];
}

// Pixel space (top-left origin, Y down — Clay's own convention) -> clip space, for a quad at
// `pixelPos` sized `pixelSize` within a `viewportSize`-sized target. Same base mapping
// Shaders/ui_quad.slang's own vertexMain uses. A custom UI element shader
// (UI::Context::custom_element()) calls this from its own vertexMain, given the UiElementConstants
// prefix every such shader's push-constant struct is required to start with.
float4 uiQuadClipPosition(uint vertexId, float2 pixelPos, float2 pixelSize, float2 viewportSize) {
    float2 localPixelPos = uiQuadCorner(vertexId) * pixelSize;
    float2 pixelUv = (pixelPos + localPixelPos) * safeRcp(viewportSize);
    return float4(uvToNdc(pixelUv), 0.0, 1.0);
}

// Pixel space -> clip space for one polyline segment's capsule quad, the stroke-geometry
// counterpart of uiQuadClipPosition() above — same vertex-pulled six-verts-per-instance idiom, same
// corner-expansion math as Shaders/ui_stroke.slang's own vertexMain (kept in sync with it by hand;
// this is the version a Sturdy.UI::Context::stroke_custom() shader calls from its own vertexMain,
// given the CustomStrokeElementConstants prefix such a shader's push-constant struct is required to
// start with — see UI/CustomElement.hpp's own doc comment). Writes the same `localPos`/`segEnd`
// outputs ui_stroke.slang's fragmentMain feeds into capsuleSDF(), so a custom fragment shader can
// reuse that exact AA edge test if it wants the built-in capsule shape with a different color/effect,
// or ignore them entirely for a wholly custom look.
float4 uiStrokeSegmentClipPosition(uint vertexId, float2 p0, float2 p1, float halfWidth, float featherPx,
                                   float2 viewportSize, out float2 localPos, out float2 segEnd) {
    float segLength = length(p1 - p0);
    float2 segDir = segLength > 0.0001 ? (p1 - p0) / segLength : float2(1.0, 0.0);
    float2 segNormal = float2(-segDir.y, segDir.x);
    float radius = halfWidth + max(featherPx, 0.0);

    float2 corner = uiQuadCorner(vertexId);
    float alongLocal = lerp(-radius, segLength + radius, corner.x);
    float acrossLocal = lerp(-radius, radius, corner.y);
    localPos = segDir * alongLocal + segNormal * acrossLocal;
    segEnd = segDir * segLength;

    float2 pixelPos = p0 + localPos;
    float2 pixelUv = pixelPos * safeRcp(viewportSize);
    return float4(uvToNdc(pixelUv), 0.0, 1.0);
}

// Signed distance to a per-corner rounded box, `centerPos` relative to the box center (Y down,
// matching this engine's pixel-space convention) and `halfSize` the box's half-extent, `cornerRadius`
// = (topLeft, topRight, bottomLeft, bottomRight). Negative inside the shape, positive outside, zero
// on the boundary — feed the result through fwidth()-based antialiasing (see Shaders/ui_quad.slang's
// own fragmentMain) for a smooth edge. Shared by ui_quad.slang's own rect/border rendering and any
// Sturdy.UI::Context::custom_element() shader that wants its fill to respect the same corner radius
// as the plain-quad element it's replacing (e.g. Shaders/ui_color_picker_sv_plane.slang) — a raw
// custom_element() draw is otherwise always sharp-cornered regardless of the surrounding
// ElementDecl::corner_radius, since Clay routes a CUSTOM render command around the ordinary
// rect/border pipeline entirely (see CustomElement.hpp's own doc comment).
float roundedBoxSDF(float2 centerPos, float2 halfSize, float4 cornerRadius) {
    bool left = centerPos.x <= 0.0;
    bool top = centerPos.y <= 0.0;
    float radius = left ? (top ? cornerRadius.x : cornerRadius.z) : (top ? cornerRadius.y : cornerRadius.w);
    radius = min(radius, min(halfSize.x, halfSize.y));
    float2 q = abs(centerPos) - halfSize + radius;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - radius;
}

// The CSS `corner-shape` parameter k of one corner, from the byte UI::encode_corner_shape (UI/Style.hpp) writes: the corner
// profile is the superellipse |x|^n + |y|^n = 1 with n = 2^k. 0 and 190 are round (k = 1); 253 and above is "square"
// (k -> +inf, returned as +1000) and 1 and below is "notch" (k -> -inf, -1000); everything between is 2/pi * atan(k) in 126 steps
// around bevel (k = 0) at 127. Keep in step with decode_corner_shape_k in UI/Style.hpp.
float uiCornerShapeK(uint code) {
    if (code == 0u || code == 190u) {
        return 1.0;
    }
    if (code >= 253u) {
        return 1000.0;
    }
    if (code <= 1u) {
        return -1000.0;
    }
    float t = (float(code) - 127.0) / 126.0;
    return tan(t * 1.57079632679);
}

// Approximate signed distance (in the units of the corner square, so multiply by the radius) from a point p >= 0 to the
// convex superellipse |x|^n + |y|^n = 1: first-order, (f - 1) / |grad f| with f the n-norm of p. It is exact for the circle
// (n = 2) and the bevel (n = 1) and well behaved in between and beyond, which is all an antialiased edge needs. `n` at or above
// 16 is treated as a square corner (Chebyshev distance): the shape is indistinguishable and 2^n would overflow.
float superellipseCornerSDF(float2 p, float n) {
    if (n >= 16.0) {
        return max(p.x, p.y) - 1.0;
    }
    float2 safeP = clamp(p, 1.0e-4, 4.0);
    float2 pn = pow(safeP, float2(n, n));
    float f = pow(pn.x + pn.y, 1.0 / n);
    float2 grad = (pn / safeP) * pow(f, 1.0 - n);
    return (f - 1.0) / max(length(grad), 1.0e-4);
}

// roundedBoxSDF with a per-corner profile (CSS `corner-shape`): `cornerK` holds uiCornerShapeK() for the corners in the same
// order as `cornerRadius` (top left, top right, bottom left, bottom right). With every k = 1 this is exactly roundedBoxSDF.
//
// In corner-square coordinates a = (|p| - halfSize + r) / r the box corner is at (1,1) and the square spans [0,1]^2.
//   k >= 0  convex: the corner is cut by the superellipse of exponent n = 2^k, centered on a = 0 (n = 2 round, 1 bevel, big square).
//   k <  0  concave: the corner square is carved out by the superellipse of exponent 2^-k centered on the box corner (a = (1,1)),
//           i.e. the convex profile mirrored through the square: k = -1 is a circular scoop, k -> -inf a square notch.
float shapedBoxSDF(float2 centerPos, float2 halfSize, float4 cornerRadius, float4 cornerK) {
    bool left = centerPos.x <= 0.0;
    bool top = centerPos.y <= 0.0;
    float radius = left ? (top ? cornerRadius.x : cornerRadius.z) : (top ? cornerRadius.y : cornerRadius.w);
    float k = left ? (top ? cornerK.x : cornerK.z) : (top ? cornerK.y : cornerK.w);
    radius = min(radius, min(halfSize.x, halfSize.y));

    float2 edge = abs(centerPos) - halfSize;
    float boxDist = min(max(edge.x, edge.y), 0.0) + length(max(edge, 0.0));
    if (radius <= 0.0) {
        return boxDist;
    }
    float2 q = edge + radius;
    if (k >= 0.0) {
        if (q.x > 0.0 && q.y > 0.0) {
            return superellipseCornerSDF(q / radius, exp2(min(k, 4.0))) * radius;
        }
        return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - radius;
    }
    float2 mirrored = abs(float2(1.0, 1.0) - q / radius);
    float cutDist = -superellipseCornerSDF(mirrored, exp2(min(-k, 4.0))) * radius;
    return max(boxDist, cutDist);
}

// Signed distance to a capsule (the line segment `a`-`b` thickened by `radius`, with round ends) —
// same Y-down pixel-space convention as roundedBoxSDF, same negative-inside/positive-outside/zero-on-
// boundary contract, meant to feed the same fwidth()-based antialiasing. A capsule's round ends double
// as both a stroke's line caps and, since two capsules sharing an endpoint already overlap seamlessly,
// its round joins too — see Shaders/ui_stroke.slang's own doc comment.
float capsuleSDF(float2 p, float2 a, float2 b, float radius) {
    float2 pa = p - a;
    float2 ba = b - a;
    float h = clamp01(dot(pa, ba) * safeRcp(dot(ba, ba)));
    return length(pa - ba * h) - radius;
}

// Signed distance to a filled annular sector ("pie slice", optionally donut-holed via `innerRadius`),
// spanning `[startAngle, endAngle]` radians measured the same way atan2(p.y, p.x) would (angle 0 =
// +X axis, increasing toward +Y — clockwise in this engine's Y-down pixel space). `endAngle` must be
// >= `startAngle`, and the span `endAngle - startAngle` must be under 2*PI (a full annulus/disc has no
// angular boundary to speak of, so this isn't meant to draw one). Same antialiasing contract as
// roundedBoxSDF/capsuleSDF.
//
// Derived from Inigo Quilez's sdPie (https://iquilezles.org/articles/distfunctions2d/, which assumes a
// wedge symmetric around +Y) via a basis change that maps this wedge's own bisector direction onto
// that +Y-symmetric frame — verified algebraically: substituting p = (cos(mid), sin(mid)) (the
// bisector direction itself) into the rotation below yields exactly (0, 1) before sdPie's own
// (separately well-tested) math ever runs.
float sectorSDF(float2 p, float innerRadius, float outerRadius, float startAngle, float endAngle) {
    float mid = (startAngle + endAngle) * 0.5;
    float halfAperture = (endAngle - startAngle) * 0.5;
    float sinMid = sin(mid);
    float cosMid = cos(mid);
    float2 q = float2(p.x * sinMid - p.y * cosMid, p.x * cosMid + p.y * sinMid);
    q.x = abs(q.x);

    float2 c = float2(sin(halfAperture), cos(halfAperture));
    float outerDist = length(q) - outerRadius;
    float armDist = length(q - c * clamp(dot(q, c), 0.0, outerRadius));
    float pieDist = max(outerDist, armDist * sign(c.y * q.x - c.x * q.y));

    return max(pieDist, innerRadius - length(p));
}

// -------------------------------------------------------------------------------------------------
// Color and tonemapping
// -------------------------------------------------------------------------------------------------

float luminance(float3 linearRgb) {
    return dot(linearRgb, float3(0.2126, 0.7152, 0.0722));
}

// Hue in degrees (wrapped to any range), saturation/value in 0..1 — matches
// UI::ColorPicker::Detail::picker_hsv_to_srgb() exactly (ColorPicker.hpp), so a per-pixel gradient
// shader driven by this reproduces the identical mapping the picker's own numeric state uses.
float3 hsvToRgb(float hue, float saturation, float value) {
    hue = fmod(hue, 360.0);
    if (hue < 0.0) hue += 360.0;
    saturation = clamp01(saturation);
    value = clamp01(value);
    float chroma = value * saturation;
    float sector = hue / 60.0;
    float x = chroma * (1.0 - abs(fmod(sector, 2.0) - 1.0));
    float3 rgb;
    if (sector < 1.0) rgb = float3(chroma, x, 0.0);
    else if (sector < 2.0) rgb = float3(x, chroma, 0.0);
    else if (sector < 3.0) rgb = float3(0.0, chroma, x);
    else if (sector < 4.0) rgb = float3(0.0, x, chroma);
    else if (sector < 5.0) rgb = float3(x, 0.0, chroma);
    else rgb = float3(chroma, 0.0, x);
    return rgb + (value - chroma);
}

float3 reinhardTonemap(float3 hdr) {
    return hdr / (hdr + 1.0);
}

float3 exposureTonemap(float3 hdr, float exposure) {
    // Equivalent to 1 - exp(-hdr * exposure), using exp2 for cheaper target code on many GPUs.
    return 1.0 - exp2(-hdr * exposure * 1.4426950408889634);
}

float3 acesFittedTonemap(float3 hdr) {
    // Narkowicz ACES fit: compact, branchless, and good enough for real-time previews. Not one of
    // the engine's facilitated tonemap operators (see Engine::ToneMappingOperator) — kept here only
    // as a helper for anyone who wants to wire ACES up by hand.
    float3 x = max(hdr, 0.0);
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// SMPTE ST 2084 (PQ) forward OETF. `nits` is absolute display luminance in cd/m^2; the result is
// the normalized [0,1] code value an HDR10 (RHI::ColorSpace::Hdr10St2084) swapchain expects the
// shader to have already encoded — Vulkan applies no fixed-function PQ curve the way an *Srgb
// swapchain format applies sRGB automatically, so every HDR-output tonemap operator must call this
// itself before writing its final color.
float3 pqEncode(float3 nits) {
    static const float PQ_M1 = 0.1593017578125;
    static const float PQ_M2 = 78.84375;
    static const float PQ_C1 = 0.8359375;
    static const float PQ_C2 = 18.8515625;
    static const float PQ_C3 = 18.6875;
    static const float PQ_MAX_NITS = 10000.0;

    float3 y = saturate(nits / PQ_MAX_NITS);
    float3 yM1 = pow(y, PQ_M1);
    return pow((PQ_C1 + PQ_C2 * yM1) / (1.0 + PQ_C3 * yM1), PQ_M2);
}

// scRGB's fixed reference white, by definition (Microsoft's scRGB spec / RHI::ColorSpace::ScrgbLinear's
// own doc comment): a value of 1.0 in an extended-linear-sRGB target always means 80 cd/m^2, regardless
// of what nits an app treats as "paper white" for its own exposure/tonemap purposes. `nits` is absolute
// display luminance, same convention pqEncode() above takes; unlike PQ this is a pure linear scale, no
// curve — the OS/compositor is the one that maps this float target to the real display's capability.
float3 scrgbEncode(float3 nits) {
    static const float SCRGB_REFERENCE_WHITE_NITS = 80.0;
    return nits / SCRGB_REFERENCE_WHITE_NITS;
}

// ITU-R BT.2100 Hybrid Log-Gamma (HLG / ARIB STD-B67). `nits` is absolute display luminance, same
// convention pqEncode()/scrgbEncode() above take. Unlike PQ, HLG carries no HDR metadata at all —
// RHI::ColorSpace::Hdr10Hlg's own doc comment — its OETF plus a nominal-peak-referenced OOTF is the
// whole signal; a compliant receiver needs nothing else to reproduce it.
//
// BT.2100's real pipeline is scene-linear -> OOTF -> display-linear, and the OOTF
// (F_D = L_W * Y_S^(gamma-1) * E, gamma=1.2 at the L_W=1000 cd/m^2 nominal peak) couples all three
// channels through scene luma Y_S rather than acting per-channel — solving that exactly for content
// that's already display-referred (as `nits` here is, having already been through this engine's own
// tonemap operator) means inverting a 3D system. This uses the common real-time simplification
// instead: treat `nits` as if it already were display-linear light against the 1000-nit nominal
// peak, and invert the OOTF as a flat per-channel power curve (dropping the luma-coupling term) to
// recover the scene-linear E the OETF below expects — matches how other real-time HLG output paths
// approximate this pipeline; not a certified-exact BT.2100 Annex 2 implementation.
float3 hlgEncode(float3 nits) {
    static const float HLG_NOMINAL_PEAK_NITS = 1000.0;
    static const float HLG_SYSTEM_GAMMA = 1.2;
    static const float HLG_A = 0.17883277;
    static const float HLG_B = 0.28466892; // 1 - 4*HLG_A
    static const float HLG_C = 0.55991073; // 0.5 - HLG_A * ln(4*HLG_A)

    float3 sceneLinear = saturate(nits / HLG_NOMINAL_PEAK_NITS);
    float3 e = pow(sceneLinear, 1.0 / HLG_SYSTEM_GAMMA);

    float3 lowBranch = sqrt(3.0 * e);
    float3 highBranch = HLG_A * log(max(12.0 * e - HLG_B, SFT_EPSILON)) + HLG_C;
    float3 useHighBranch = step(1.0 / 12.0, e);
    return lerp(lowBranch, highBranch, useHighBranch);
}

// Linear BT.709/sRGB primaries -> linear BT.2020. HDR presentation shaders apply this once after
// all scene/UI compositing so blending remains linear while the tagged output uses BT.2020 primaries.
float3 linearSrgbToLinearBt2020(float3 color) {
    static const float3x3 SRGB_TO_BT2020 = float3x3(
        0.6274040, 0.3292820, 0.0433136,
        0.0690970, 0.9195400, 0.0113612,
        0.0163916, 0.0880132, 0.8955950);
    return max(mul(SRGB_TO_BT2020, color), 0.0);
}

float linearToSrgbChannel(float linearValue) {
    return linearValue <= 0.0031308
        ? linearValue * 12.92
        : 1.055 * pow(max(linearValue, 0.0), 1.0 / 2.4) - 0.055;
}

float3 linearToSrgb(float3 linearRgb) {
    return float3(
        linearToSrgbChannel(linearRgb.r),
        linearToSrgbChannel(linearRgb.g),
        linearToSrgbChannel(linearRgb.b));
}

float srgbToLinearChannel(float srgbValue) {
    return srgbValue <= 0.04045
        ? srgbValue / 12.92
        : pow(max((srgbValue + 0.055) / 1.055, 0.0), 2.4);
}

float3 srgbToLinear(float3 srgb) {
    return float3(
        srgbToLinearChannel(srgb.r),
        srgbToLinearChannel(srgb.g),
        srgbToLinearChannel(srgb.b));
}

// -------------------------------------------------------------------------------------------------
// Color-space structs and conversions
// -------------------------------------------------------------------------------------------------

static const float SFT_COLOR_EPSILON = 1.0e-10;
static const float SFT_DEGREES_PER_RADIAN = 57.2957795130823208768;
static const float SFT_RADIANS_PER_DEGREE = 0.01745329251994329577;

struct LinearColor { float r; float g; float b; float a; };
struct SrgbColor { float r; float g; float b; float a; };
struct XyzColor { float x; float y; float z; float alpha; };
struct AdobeRgbColor { float r; float g; float b; float a; };
struct DisplayP3Color { float r; float g; float b; float a; };
struct Rec2020Color { float r; float g; float b; float a; };
struct HslColor { float h; float s; float l; float a; };
struct HsvColor { float h; float s; float v; float a; };
struct HwbColor { float h; float w; float b; float a; };
struct LabColor { float l; float a; float b; float alpha; };
struct LchColor { float l; float c; float h; float a; };
struct LuvColor { float l; float u; float v; float alpha; };
struct OklabColor { float l; float a; float b; float alpha; };
struct OklchColor { float l; float c; float h; float alpha; };

LinearColor makeLinearColor(float r, float g, float b, float a) {
    LinearColor c; c.r = r; c.g = g; c.b = b; c.a = a; return c;
}

float3 linearColorRgb(LinearColor c) { return float3(c.r, c.g, c.b); }
LinearColor linearColorFromRgb(float3 rgb, float alpha) { return makeLinearColor(rgb.r, rgb.g, rgb.b, alpha); }
float colorWrapDegrees(float h) { float w = fmod(h, 360.0); return w < 0.0 ? w + 360.0 : w; }

XyzColor linearColorToXyz(LinearColor c) {
    XyzColor outColor;
    outColor.x = 0.4124 * c.r + 0.3576 * c.g + 0.1805 * c.b;
    outColor.y = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
    outColor.z = 0.0193 * c.r + 0.1192 * c.g + 0.9505 * c.b;
    outColor.alpha = c.a;
    return outColor;
}

LinearColor xyzToLinearColor(XyzColor c) {
    return makeLinearColor(
        3.2406 * c.x - 1.5372 * c.y - 0.4986 * c.z,
        -0.9689 * c.x + 1.8758 * c.y + 0.0415 * c.z,
        0.0557 * c.x - 0.2040 * c.y + 1.0570 * c.z,
        c.alpha);
}

SrgbColor linearColorToSrgbColor(LinearColor c) {
    SrgbColor outColor;
    outColor.r = linearToSrgbChannel(c.r);
    outColor.g = linearToSrgbChannel(c.g);
    outColor.b = linearToSrgbChannel(c.b);
    outColor.a = c.a;
    return outColor;
}

LinearColor srgbColorToLinearColor(SrgbColor c) {
    return makeLinearColor(srgbToLinearChannel(c.r), srgbToLinearChannel(c.g), srgbToLinearChannel(c.b), c.a);
}

AdobeRgbColor linearColorToAdobeRgb(LinearColor c) {
    XyzColor xyz = linearColorToXyz(c);
    float rl = 2.04159 * xyz.x - 0.56501 * xyz.y - 0.34473 * xyz.z;
    float gl = -0.96924 * xyz.x + 1.87597 * xyz.y + 0.04156 * xyz.z;
    float bl = 0.01344 * xyz.x - 0.11836 * xyz.y + 1.01517 * xyz.z;
    AdobeRgbColor outColor;
    outColor.r = abs(rl) < SFT_COLOR_EPSILON ? 0.0 : pow(rl, 256.0 / 563.0);
    outColor.g = abs(gl) < SFT_COLOR_EPSILON ? 0.0 : pow(gl, 256.0 / 563.0);
    outColor.b = abs(bl) < SFT_COLOR_EPSILON ? 0.0 : pow(bl, 256.0 / 563.0);
    outColor.a = c.a;
    return outColor;
}

LinearColor adobeRgbToLinearColor(AdobeRgbColor c) {
    float rl = abs(c.r) < SFT_COLOR_EPSILON ? 0.0 : pow(c.r, 563.0 / 256.0);
    float gl = abs(c.g) < SFT_COLOR_EPSILON ? 0.0 : pow(c.g, 563.0 / 256.0);
    float bl = abs(c.b) < SFT_COLOR_EPSILON ? 0.0 : pow(c.b, 563.0 / 256.0);
    XyzColor xyz;
    xyz.x = 0.57667 * rl + 0.18556 * gl + 0.18823 * bl;
    xyz.y = 0.29734 * rl + 0.62736 * gl + 0.07529 * bl;
    xyz.z = 0.02703 * rl + 0.07069 * gl + 0.99134 * bl;
    xyz.alpha = c.a;
    return xyzToLinearColor(xyz);
}

DisplayP3Color linearColorToDisplayP3(LinearColor c) {
    XyzColor xyz = linearColorToXyz(c);
    float rl = 1.2249 * xyz.x - 0.2247 * xyz.y - 0.0040 * xyz.z;
    float gl = -0.0420 * xyz.x + 1.0419 * xyz.y + 0.0001 * xyz.z;
    float bl = -0.0776 * xyz.y + 0.9398 * xyz.z;
    DisplayP3Color outColor;
    outColor.r = linearToSrgbChannel(rl);
    outColor.g = linearToSrgbChannel(gl);
    outColor.b = linearToSrgbChannel(bl);
    outColor.a = c.a;
    return outColor;
}

LinearColor displayP3ToLinearColor(DisplayP3Color c) {
    float rl = srgbToLinearChannel(c.r);
    float gl = srgbToLinearChannel(c.g);
    float bl = srgbToLinearChannel(c.b);
    XyzColor xyz;
    xyz.x = 0.486569 * rl + 0.265673 * gl + 0.198187 * bl;
    xyz.y = 0.228973 * rl + 0.691752 * gl + 0.0792749 * bl;
    xyz.z = 0.0451143 * gl + 1.04379 * bl;
    xyz.alpha = c.a;
    return xyzToLinearColor(xyz);
}

Rec2020Color linearColorToRec2020(LinearColor c) {
    XyzColor xyz = linearColorToXyz(c);
    float rl = 1.7166634 * xyz.x - 0.3556733 * xyz.y - 0.2533681 * xyz.z;
    float gl = -0.6666738 * xyz.x + 1.6164557 * xyz.y + 0.0157683 * xyz.z;
    float bl = 0.0176425 * xyz.x - 0.0427769 * xyz.y + 0.9422433 * xyz.z;
    Rec2020Color outColor;
    outColor.r = pow(saturate(rl), 1.0 / 2.4);
    outColor.g = pow(saturate(gl), 1.0 / 2.4);
    outColor.b = pow(saturate(bl), 1.0 / 2.4);
    outColor.a = c.a;
    return outColor;
}

LinearColor rec2020ToLinearColor(Rec2020Color c) {
    float rl = pow(saturate(c.r), 2.4);
    float gl = pow(saturate(c.g), 2.4);
    float bl = pow(saturate(c.b), 2.4);
    float x = 0.636958 * rl + 0.144617 * gl + 0.168881 * bl;
    float y = 0.2627 * rl + 0.678 * gl + 0.0593 * bl;
    float z = 0.028073 * gl + 1.060985 * bl;
    return makeLinearColor(3.240969 * x - 1.537383 * y - 0.498611 * z,
                           -0.969244 * x + 1.875968 * y + 0.041555 * z,
                           0.05563 * x - 0.203977 * y + 1.056972 * z,
                           c.a);
}

float hslHueToRgb(float p, float q, float t) {
    if (t < 0.0) t += 1.0;
    if (t > 1.0) t -= 1.0;
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

LinearColor hslToLinearColor(HslColor c) {
    float h = c.h / 360.0;
    float q = c.l < 0.5 ? c.l * (1.0 + c.s) : c.l + c.s - c.l * c.s;
    float p = 2.0 * c.l - q;
    return makeLinearColor(hslHueToRgb(p, q, h + 1.0 / 3.0), hslHueToRgb(p, q, h), hslHueToRgb(p, q, h - 1.0 / 3.0), c.a);
}

HslColor linearColorToHsl(LinearColor c) {
    float maxc = max(max(c.r, c.g), c.b);
    float minc = min(min(c.r, c.g), c.b);
    float l = (maxc + minc) * 0.5;
    float d = maxc - minc;
    HslColor outColor; outColor.h = 0.0; outColor.s = 0.0; outColor.l = l; outColor.a = c.a;
    if (maxc != minc && abs(d) >= SFT_COLOR_EPSILON) {
        outColor.s = l > 0.5 ? d / (2.0 - maxc - minc) : d / (maxc + minc);
        float h = maxc == c.r ? ((c.g - c.b) / d + (c.g < c.b ? 6.0 : 0.0)) / 6.0
                : maxc == c.g ? ((c.b - c.r) / d + 2.0) / 6.0
                : ((c.r - c.g) / d + 4.0) / 6.0;
        outColor.h = h * 360.0;
    }
    return outColor;
}

LinearColor hsvToLinearColor(HsvColor c) {
    float h = c.h / 60.0;
    int i = int(floor(h));
    float f = h - float(i);
    float p = c.v * (1.0 - c.s);
    float q = c.v * (1.0 - c.s * f);
    float t = c.v * (1.0 - c.s * (1.0 - f));
    int sector = ((i % 6) + 6) % 6;
    if (sector == 0) return makeLinearColor(c.v, t, p, c.a);
    if (sector == 1) return makeLinearColor(q, c.v, p, c.a);
    if (sector == 2) return makeLinearColor(p, c.v, t, c.a);
    if (sector == 3) return makeLinearColor(p, q, c.v, c.a);
    if (sector == 4) return makeLinearColor(t, p, c.v, c.a);
    return makeLinearColor(c.v, p, q, c.a);
}

HsvColor linearColorToHsv(LinearColor c) {
    float maxc = max(max(c.r, c.g), c.b);
    float minc = min(min(c.r, c.g), c.b);
    float d = maxc - minc;
    HsvColor outColor; outColor.h = 0.0; outColor.s = maxc != 0.0 ? d / maxc : 0.0; outColor.v = maxc; outColor.a = c.a;
    if (d != 0.0) {
        float h = maxc == c.r ? fmod((c.g - c.b) / d, 6.0)
                : maxc == c.g ? ((c.b - c.r) / d) + 2.0
                : ((c.r - c.g) / d) + 4.0;
        outColor.h = h * 60.0;
        if (outColor.h < 0.0) outColor.h += 360.0;
    }
    return outColor;
}

LinearColor hwbToLinearColor(HwbColor c) {
    float w = saturate(c.w);
    float bl = saturate(c.b);
    float sum = w + bl;
    if (sum >= 1.0) {
        float gray = w / max(abs(sum), SFT_COLOR_EPSILON);
        return makeLinearColor(gray, gray, gray, c.a);
    }
    float v = 1.0 - bl;
    float s = v > SFT_COLOR_EPSILON ? 1.0 - w / v : 0.0;
    HsvColor hsv; hsv.h = c.h; hsv.s = s; hsv.v = v; hsv.a = c.a;
    return hsvToLinearColor(hsv);
}

HwbColor linearColorToHwb(LinearColor c) {
    HsvColor hsv = linearColorToHsv(c);
    HwbColor outColor; outColor.h = hsv.h; outColor.w = min(min(c.r, c.g), c.b); outColor.b = 1.0 - max(max(c.r, c.g), c.b); outColor.a = c.a; return outColor;
}

float labF(float t) {
    float eps = pow(6.0 / 29.0, 3.0);
    float k = (1.0 / 3.0) * pow(29.0 / 6.0, 2.0);
    return t > eps ? (abs(t) < SFT_COLOR_EPSILON ? 0.0 : pow(t, 1.0 / 3.0)) : k * t + 4.0 / 29.0;
}

float labFInv(float u) {
    float eps = 6.0 / 29.0;
    float k = 3.0 * pow(6.0 / 29.0, 2.0);
    return u > eps ? (abs(u) < SFT_COLOR_EPSILON ? 0.0 : u * u * u) : k * (u - 4.0 / 29.0);
}

LabColor linearColorToLab(LinearColor c) {
    XyzColor xyz = linearColorToXyz(c);
    float fx = labF(xyz.x / 0.95047);
    float fy = labF(xyz.y);
    float fz = labF(xyz.z / 1.08883);
    LabColor outColor; outColor.l = 116.0 * fy - 16.0; outColor.a = 500.0 * (fx - fy); outColor.b = 200.0 * (fy - fz); outColor.alpha = c.a; return outColor;
}

LinearColor labToLinearColor(LabColor c) {
    float fy = (c.l + 16.0) / 116.0;
    XyzColor xyz; xyz.x = 0.95047 * labFInv(fy + c.a / 500.0); xyz.y = labFInv(fy); xyz.z = 1.08883 * labFInv(fy - c.b / 200.0); xyz.alpha = c.alpha; return xyzToLinearColor(xyz);
}

LchColor linearColorToLch(LinearColor c) {
    LabColor lab = linearColorToLab(c);
    float chroma = sqrt(lab.a * lab.a + lab.b * lab.b);
    LchColor outColor; outColor.l = lab.l; outColor.c = chroma; outColor.h = abs(chroma) < SFT_COLOR_EPSILON ? 0.0 : colorWrapDegrees(atan2(lab.b, lab.a) * SFT_DEGREES_PER_RADIAN); outColor.a = lab.alpha; return outColor;
}

LinearColor lchToLinearColor(LchColor c) {
    float chroma = abs(c.c) < SFT_COLOR_EPSILON ? 0.0 : c.c;
    float h = c.h * SFT_RADIANS_PER_DEGREE;
    LabColor lab; lab.l = c.l; lab.a = chroma * cos(h); lab.b = chroma * sin(h); lab.alpha = c.a; return labToLinearColor(lab);
}

float luvUPrime(float x, float y, float z) { float d = x + 15.0 * y + 3.0 * z; return abs(d) < SFT_COLOR_EPSILON ? 0.0 : 4.0 * x / d; }
float luvVPrime(float x, float y, float z) { float d = x + 15.0 * y + 3.0 * z; return abs(d) < SFT_COLOR_EPSILON ? 0.0 : 9.0 * y / d; }

LuvColor linearColorToLuv(LinearColor c) {
    XyzColor xyz = linearColorToXyz(c);
    float l = xyz.y > 0.008856 ? 116.0 * pow(xyz.y, 1.0 / 3.0) - 16.0 : 903.3 * xyz.y;
    float un = luvUPrime(0.95047, 1.0, 1.08883);
    float vn = luvVPrime(0.95047, 1.0, 1.08883);
    LuvColor outColor; outColor.l = l; outColor.u = 13.0 * l * (luvUPrime(xyz.x, xyz.y, xyz.z) - un); outColor.v = 13.0 * l * (luvVPrime(xyz.x, xyz.y, xyz.z) - vn); outColor.alpha = c.a; return outColor;
}

LinearColor luvToLinearColor(LuvColor c) {
    float upRef = luvUPrime(0.95047, 1.0, 1.08883);
    float vpRef = luvVPrime(0.95047, 1.0, 1.08883);
    float yr = c.l > 8.0 ? pow((c.l + 16.0) / 116.0, 3.0) : c.l / 903.3;
    float up = abs(c.l) < SFT_COLOR_EPSILON ? upRef : c.u / (13.0 * c.l) + upRef;
    float vp = abs(c.l) < SFT_COLOR_EPSILON ? vpRef : c.v / (13.0 * c.l) + vpRef;
    float d = max(abs(4.0 * vp), SFT_COLOR_EPSILON);
    XyzColor xyz; xyz.x = yr * 9.0 * up / d; xyz.y = yr; xyz.z = yr * (12.0 - 3.0 * up - 20.0 * vp) / d; xyz.alpha = c.alpha; return xyzToLinearColor(xyz);
}

OklabColor linearColorToOklab(LinearColor c) {
    float3 rgb = saturate(linearColorRgb(c));
    float l = 0.4122214708 * rgb.r + 0.5363325363 * rgb.g + 0.0514459929 * rgb.b;
    float m = 0.2119034982 * rgb.r + 0.6806995451 * rgb.g + 0.1073969566 * rgb.b;
    float s = 0.0883024619 * rgb.r + 0.2817188376 * rgb.g + 0.6299787005 * rgb.b;
    float ll = abs(l) < SFT_COLOR_EPSILON ? 0.0 : pow(l, 1.0 / 3.0);
    float mm = abs(m) < SFT_COLOR_EPSILON ? 0.0 : pow(m, 1.0 / 3.0);
    float ss = abs(s) < SFT_COLOR_EPSILON ? 0.0 : pow(s, 1.0 / 3.0);
    OklabColor outColor; outColor.l = saturate(0.2104542553 * ll + 0.7936177850 * mm - 0.0040720468 * ss); outColor.a = clamp(1.9779984951 * ll - 2.4285922050 * mm + 0.4505937099 * ss, -0.5, 0.5); outColor.b = clamp(0.0259040371 * ll + 0.7827717662 * mm - 0.8086757660 * ss, -0.5, 0.5); outColor.alpha = saturate(c.a); return outColor;
}

LinearColor oklabToLinearColor(OklabColor c) {
    float l = c.l + 0.3963377774 * c.a + 0.2158037573 * c.b;
    float m = c.l - 0.1055613458 * c.a - 0.0638541728 * c.b;
    float s = c.l - 0.0894841775 * c.a - 1.2914855480 * c.b;
    float l3 = abs(l) < SFT_COLOR_EPSILON ? 0.0 : l * l * l;
    float m3 = abs(m) < SFT_COLOR_EPSILON ? 0.0 : m * m * m;
    float s3 = abs(s) < SFT_COLOR_EPSILON ? 0.0 : s * s * s;
    return makeLinearColor(saturate(4.0767416621 * l3 - 3.3077115913 * m3 + 0.2309699292 * s3), saturate(-1.2684380046 * l3 + 2.6097574011 * m3 - 0.3413193965 * s3), saturate(0.0041960863 * l3 - 0.7034186147 * m3 + 1.7076147010 * s3), saturate(c.alpha));
}

OklchColor linearColorToOklch(LinearColor c) {
    OklabColor lab = linearColorToOklab(c);
    float chroma = sqrt(lab.a * lab.a + lab.b * lab.b);
    OklchColor outColor; outColor.l = lab.l; outColor.c = chroma; outColor.h = abs(chroma) < SFT_COLOR_EPSILON ? 0.0 : colorWrapDegrees(atan2(lab.b, lab.a) * SFT_DEGREES_PER_RADIAN); outColor.alpha = lab.alpha; return outColor;
}

LinearColor oklchToLinearColor(OklchColor c) {
    float chroma = abs(c.c) < SFT_COLOR_EPSILON ? 0.0 : c.c;
    float h = c.h * SFT_RADIANS_PER_DEGREE;
    OklabColor lab; lab.l = c.l; lab.a = chroma * cos(h); lab.b = chroma * sin(h); lab.alpha = c.alpha; return oklabToLinearColor(lab);
}

// -------------------------------------------------------------------------------------------------
// Frustum culling
// -------------------------------------------------------------------------------------------------

// Six inward-facing clip planes (ax + by + cz + d >= 0 for a point inside), packed one per row —
// row i is (a, b, c, d). GPU-side counterpart of Renderer::Frustum/frustum_from_view_projection
// (Culling.hpp) — same Gribb/Hartmann extraction, same left/right/bottom/top/near/far order, kept
// numerically identical so a GPU cull pass and its CPU fallback never disagree on borderline cases.
float4x4 extractFrustumPlanesLeftRightBottomTop(float4x4 viewProjection) {
    float4 r0 = float4(viewProjection[0][0], viewProjection[1][0], viewProjection[2][0], viewProjection[3][0]);
    float4 r1 = float4(viewProjection[0][1], viewProjection[1][1], viewProjection[2][1], viewProjection[3][1]);
    float4 r3 = float4(viewProjection[0][3], viewProjection[1][3], viewProjection[2][3], viewProjection[3][3]);
    float4 left = r3 + r0;
    float4 right = r3 - r0;
    float4 bottom = r3 + r1;
    float4 top = r3 - r1;
    return float4x4(left, right, bottom, top);
}

float4x4 extractFrustumPlanesNearFar(float4x4 viewProjection) {
    float4 r2 = float4(viewProjection[0][2], viewProjection[1][2], viewProjection[2][2], viewProjection[3][2]);
    float4 r3 = float4(viewProjection[0][3], viewProjection[1][3], viewProjection[2][3], viewProjection[3][3]);
    float4 near = r3 + r2;
    float4 far = r3 - r2;
    return float4x4(near, far, float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0));
}

bool frustumPlaneIntersectsSphere(float4 plane, float3 center, float radius) {
    float3 normal = plane.xyz;
    float invLength = rsqrt(max(dot(normal, normal), SFT_EPSILON));
    return dot(normal * invLength, center) + plane.w * invLength >= -radius;
}

// Conservative sphere-vs-frustum test, matching Renderer::frustum_intersects_sphere's contract
// exactly (false only when the sphere is fully outside at least one plane).
bool frustumIntersectsSphere(float4x4 viewProjection, float3 center, float radius) {
    float4x4 leftRightBottomTop = extractFrustumPlanesLeftRightBottomTop(viewProjection);
    float4x4 nearFar = extractFrustumPlanesNearFar(viewProjection);
    if (!frustumPlaneIntersectsSphere(leftRightBottomTop[0], center, radius)) return false;
    if (!frustumPlaneIntersectsSphere(leftRightBottomTop[1], center, radius)) return false;
    if (!frustumPlaneIntersectsSphere(leftRightBottomTop[2], center, radius)) return false;
    if (!frustumPlaneIntersectsSphere(leftRightBottomTop[3], center, radius)) return false;
    if (!frustumPlaneIntersectsSphere(nearFar[0], center, radius)) return false;
    if (!frustumPlaneIntersectsSphere(nearFar[1], center, radius)) return false;
    return true;
}

// -------------------------------------------------------------------------------------------------
// Normal packing and geometric helpers
// -------------------------------------------------------------------------------------------------

float3 encodeUnitVectorUnorm(float3 unitVector) {
    return unitVector * 0.5 + 0.5;
}

float3 decodeUnitVectorUnorm(float3 encoded) {
    return encoded * 2.0 - 1.0;
}

float2 encodeOctahedralNormal(float3 normal) {
    normal *= safeRcp(abs(normal.x) + abs(normal.y) + abs(normal.z));
    float2 wrapped = (1.0 - abs(normal.yx)) * signNotZero(normal.xy);
    float2 oct = normal.z >= 0.0 ? normal.xy : wrapped;
    return oct * 0.5 + 0.5;
}

float3 decodeOctahedralNormal(float2 encoded) {
    float2 f = encoded * 2.0 - 1.0;
    float3 normal = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    float t = saturate(-normal.z);
    normal.x += normal.x >= 0.0 ? -t : t;
    normal.y += normal.y >= 0.0 ? -t : t;
    return safeNormalize(normal);
}

SurfaceBasis makeSurfaceBasis(float3 normal) {
    float3 n = safeNormalize(normal);
    float s = n.z >= 0.0 ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float b = n.x * n.y * a;

    SurfaceBasis basis;
    basis.normal = n;
    basis.tangent = float3(1.0 + s * n.x * n.x * a, s * b, -s * n.x);
    basis.bitangent = float3(b, s + n.y * n.y * a, -n.y);
    return basis;
}

// Dielectric F0 (specular reflectance at normal incidence) from index of refraction. It returns a
// scalar because a bare-dielectric F0 is achromatic; glTF's default ior=1.5 reproduces the fixed
// 0.04 constant most PBR material encodings use.
float dielectricF0FromIor(float ior) {
    float f = (ior - 1.0) * safeRcp(ior + 1.0);
    return f * f;
}
