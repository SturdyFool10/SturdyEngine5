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
// (`hi`+`lo`, `x[0..3]` from largest to smallest). Arithmetic is below: 128/256-bit integers (+ - * shifts and comparisons), f128 and f256.

// Each wide type has constructors and implicit conversions, so a value is written the way a built-in one is:
//     u128 a = 5;                       u128 b = u128(0xFFFFFFFFu, 0u, 0u, 1u);   // words, least significant first
//     f128 x = 1.5;                     f128 y = f128(hi, lo);                    // an exact pair of doubles
//     f256 z = x;                       f256 w = f256(d0, d1, d2, d3);            // four doubles, largest first
//     f128 tenth = f128_dec(1, -1);     f256 rate = f256_dec(125, -3);            // decimal: mantissa x 10^exponent
// (`__implicit_conversion(cost)` is Slang's own modifier for a conversion that happens without a cast; the cost is what it weighs against the
// built-in conversions, which stay cheaper so that existing overloads keep winning. Integer conversions sign-extend, as in C.)

struct u128 {
    uint4 w;
    __init() { w = uint4(0u, 0u, 0u, 0u); }
    __init(uint4 words) { w = words; }
    __init(uint w0, uint w1, uint w2, uint w3) { w = uint4(w0, w1, w2, w3); }
    __implicit_conversion(450) __init(uint v) { w = uint4(v, 0u, 0u, 0u); }
    __implicit_conversion(450) __init(int v) { uint ext = v < 0 ? 0xFFFFFFFFu : 0u; w = uint4((uint)v, ext, ext, ext); }
    __implicit_conversion(450) __init(uint64_t v) { w = uint4((uint)(v & 0xFFFFFFFFu), (uint)(v >> 32), 0u, 0u); }
    __implicit_conversion(450) __init(int64_t v) {
        uint ext = v < 0 ? 0xFFFFFFFFu : 0u;
        uint64_t u = (uint64_t)v;
        w = uint4((uint)(u & 0xFFFFFFFFu), (uint)(u >> 32), ext, ext);
    }
};

struct i128 {
    uint4 w;
    __init() { w = uint4(0u, 0u, 0u, 0u); }
    __init(uint4 words) { w = words; }
    __init(uint w0, uint w1, uint w2, uint w3) { w = uint4(w0, w1, w2, w3); }
    __implicit_conversion(450) __init(uint v) { w = uint4(v, 0u, 0u, 0u); }
    __implicit_conversion(450) __init(int v) { uint ext = v < 0 ? 0xFFFFFFFFu : 0u; w = uint4((uint)v, ext, ext, ext); }
    __implicit_conversion(450) __init(uint64_t v) { w = uint4((uint)(v & 0xFFFFFFFFu), (uint)(v >> 32), 0u, 0u); }
    __implicit_conversion(450) __init(int64_t v) {
        uint ext = v < 0 ? 0xFFFFFFFFu : 0u;
        uint64_t u = (uint64_t)v;
        w = uint4((uint)(u & 0xFFFFFFFFu), (uint)(u >> 32), ext, ext);
    }
};

struct u256 {
    uint4 lo;
    uint4 hi;
    __init() { lo = uint4(0u, 0u, 0u, 0u); hi = uint4(0u, 0u, 0u, 0u); }
    __init(uint4 low_words, uint4 high_words) { lo = low_words; hi = high_words; }
    __implicit_conversion(450) __init(u128 v) { lo = v.w; hi = uint4(0u, 0u, 0u, 0u); }
    __implicit_conversion(450) __init(uint v) { lo = uint4(v, 0u, 0u, 0u); hi = uint4(0u, 0u, 0u, 0u); }
    __implicit_conversion(450) __init(int v) {
        uint ext = v < 0 ? 0xFFFFFFFFu : 0u;
        lo = uint4((uint)v, ext, ext, ext);
        hi = uint4(ext, ext, ext, ext);
    }
    __implicit_conversion(450) __init(uint64_t v) { lo = uint4((uint)(v & 0xFFFFFFFFu), (uint)(v >> 32), 0u, 0u); hi = uint4(0u, 0u, 0u, 0u); }
    __implicit_conversion(450) __init(int64_t v) {
        uint ext = v < 0 ? 0xFFFFFFFFu : 0u;
        uint64_t u = (uint64_t)v;
        lo = uint4((uint)(u & 0xFFFFFFFFu), (uint)(u >> 32), ext, ext);
        hi = uint4(ext, ext, ext, ext);
    }
};

struct i256 {
    u256 bits;
    __init() { bits = u256(); }
    __init(u256 raw_bits) { bits = raw_bits; }
    __implicit_conversion(450) __init(i128 v) {
        uint ext = (v.w.w & 0x80000000u) != 0u ? 0xFFFFFFFFu : 0u;
        bits = u256(v.w, uint4(ext, ext, ext, ext));
    }
    __implicit_conversion(450) __init(int v) { bits = u256(v); }
    __implicit_conversion(450) __init(uint v) { bits = u256(v); }
    __implicit_conversion(450) __init(int64_t v) { bits = u256(v); }
    __implicit_conversion(450) __init(uint64_t v) { bits = u256(v); }
};

struct f128 {
    double hi;
    double lo;
    __init() { hi = 0.0; lo = 0.0; }
    __init(double high, double low) { hi = high; lo = low; }
    __implicit_conversion(450) __init(double v) { hi = v; lo = 0.0; }
    __implicit_conversion(450) __init(float v) { hi = (double)v; lo = 0.0; }
    __init(int v) { hi = (double)v; lo = 0.0; }
    __init(uint v) { hi = (double)v; lo = 0.0; }
    __init(int64_t v) {
        hi = (double)v;
        // |v - hi| is at most 2^10, so the difference is exact. A hi that rounded up to exactly 2^63 has no int64 value; there the base is
        // INT64_MIN and the subtraction wraps (two's complement) to the correct small negative difference.
        int64_t base = hi >= 9223372036854775808.0 ? (-9223372036854775807ll - 1) : (int64_t)hi;
        lo = (double)(v - base);
    }
    __init(uint64_t v) {
        hi = (double)v;
        uint64_t base = hi >= 18446744073709551616.0 ? 0ull : (uint64_t)hi;
        lo = (double)(int64_t)(v - base);
    }
};

struct f256 {
    double x[4];
    __init() { x[0] = 0.0; x[1] = 0.0; x[2] = 0.0; x[3] = 0.0; }
    __init(double d0, double d1, double d2, double d3) { x[0] = d0; x[1] = d1; x[2] = d2; x[3] = d3; }
    __implicit_conversion(450) __init(f128 v) { x[0] = v.hi; x[1] = v.lo; x[2] = 0.0; x[3] = 0.0; }
    __implicit_conversion(450) __init(double v) { x[0] = v; x[1] = 0.0; x[2] = 0.0; x[3] = 0.0; }
    __implicit_conversion(450) __init(float v) { x[0] = (double)v; x[1] = 0.0; x[2] = 0.0; x[3] = 0.0; }
    __init(int v) { x[0] = (double)v; x[1] = 0.0; x[2] = 0.0; x[3] = 0.0; }
    __init(uint v) { x[0] = (double)v; x[1] = 0.0; x[2] = 0.0; x[3] = 0.0; }
    __init(int64_t v) { f128 t = f128(v); x[0] = t.hi; x[1] = t.lo; x[2] = 0.0; x[3] = 0.0; }
    __init(uint64_t v) { f128 t = f128(v); x[0] = t.hi; x[1] = t.lo; x[2] = 0.0; x[3] = 0.0; }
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
// Numeric constants
//
// Mathematical constants come in four precisions with the same name and a suffix: `SFT_PI` (float, f32), `SFT_PI_F64` (double), `SFT_PI_F128`
// (the host's double-double: `f128(hi, lo)`) and `SFT_PI_F256` (the host's quad-double: `f256(d0, d1, d2, d3)`, largest first). Each is the constant rounded
// correctly to that precision (computed to 140 digits, then split), so `f128_to_f64(SFT_PI_F128)` is `SFT_PI_F64`. The f64/f128/f256 ones need
// Float64. Limits and sizes follow for every integer and float type, then physical constants, powers and units.
// -------------------------------------------------------------------------------------------------

// ---- mathematical constants (f32 / f64 / f128 / f256) ----

// SFT_PI (float) is declared at the top of this file.
static const double SFT_PI_F64 = 3.141592653589793lf;
static const f128 SFT_PI_F128 = f128(3.141592653589793lf, 1.2246467991473532e-16lf);
static const f256 SFT_PI_F256 = f256(3.141592653589793lf, 1.2246467991473532e-16lf, -2.9947698097183397e-33lf, 1.1124542208633653e-49lf);
static const float SFT_TAU = 6.2831855;
static const double SFT_TAU_F64 = 6.283185307179586lf;
static const f128 SFT_TAU_F128 = f128(6.283185307179586lf, 2.4492935982947064e-16lf);
static const f256 SFT_TAU_F256 = f256(6.283185307179586lf, 2.4492935982947064e-16lf, -5.989539619436679e-33lf, 2.2249084417267306e-49lf);
// SFT_HALF_PI (float) is declared at the top of this file.
static const double SFT_HALF_PI_F64 = 1.5707963267948966lf;
static const f128 SFT_HALF_PI_F128 = f128(1.5707963267948966lf, 6.123233995736766e-17lf);
static const f256 SFT_HALF_PI_F256 = f256(1.5707963267948966lf, 6.123233995736766e-17lf, -1.4973849048591698e-33lf, 5.562271104316826e-50lf);
static const float SFT_THIRD_PI = 1.0471976;
static const double SFT_THIRD_PI_F64 = 1.0471975511965979lf;
static const f128 SFT_THIRD_PI_F128 = f128(1.0471975511965979lf, -1.072081766451091e-16lf);
static const f256 SFT_THIRD_PI_F256 = f256(1.0471975511965979lf, -1.072081766451091e-16lf, -9.982566032394464e-34lf, -7.6956153601821505e-50lf);
static const float SFT_QUARTER_PI = 0.7853982;
static const double SFT_QUARTER_PI_F64 = 0.7853981633974483lf;
static const f128 SFT_QUARTER_PI_F128 = f128(0.7853981633974483lf, 3.061616997868383e-17lf);
static const f256 SFT_QUARTER_PI_F256 = f256(0.7853981633974483lf, 3.061616997868383e-17lf, -7.486924524295849e-34lf, 2.781135552158413e-50lf);
static const float SFT_SIXTH_PI = 0.5235988;
static const double SFT_SIXTH_PI_F64 = 0.5235987755982989lf;
static const f128 SFT_SIXTH_PI_F128 = f128(0.5235987755982989lf, -5.360408832255455e-17lf);
static const f256 SFT_SIXTH_PI_F256 = f256(0.5235987755982989lf, -5.360408832255455e-17lf, -4.991283016197232e-34lf, -3.8478076800910752e-50lf);
static const float SFT_PI_SQUARED = 9.869604;
static const double SFT_PI_SQUARED_F64 = 9.869604401089358lf;
static const f128 SFT_PI_SQUARED_F128 = f128(9.869604401089358lf, 6.265295508739711e-16lf);
static const f256 SFT_PI_SQUARED_F256 = f256(9.869604401089358lf, 6.265295508739711e-16lf, 3.730017701459809e-32lf, -1.3336037774250844e-48lf);
// SFT_INV_PI (float) is declared at the top of this file.
static const double SFT_INV_PI_F64 = 0.3183098861837907lf;
static const f128 SFT_INV_PI_F128 = f128(0.3183098861837907lf, -1.9678676675182486e-17lf);
static const f256 SFT_INV_PI_F256 = f256(0.3183098861837907lf, -1.9678676675182486e-17lf, -1.0721436282893004e-33lf, 8.053563926594112e-50lf);
// SFT_INV_TWO_PI (float) is declared at the top of this file.
static const double SFT_INV_TWO_PI_F64 = 0.15915494309189535lf;
static const f128 SFT_INV_TWO_PI_F128 = f128(0.15915494309189535lf, -9.839338337591243e-18lf);
static const f256 SFT_INV_TWO_PI_F256 = f256(0.15915494309189535lf, -9.839338337591243e-18lf, -5.360718141446502e-34lf, 4.026781963297056e-50lf);
static const float SFT_TWO_OVER_PI = 0.63661975;
static const double SFT_TWO_OVER_PI_F64 = 0.6366197723675814lf;
static const f128 SFT_TWO_OVER_PI_F128 = f128(0.6366197723675814lf, -3.935735335036497e-17lf);
static const f256 SFT_TWO_OVER_PI_F256 = f256(0.6366197723675814lf, -3.935735335036497e-17lf, -2.1442872565786008e-33lf, 1.6107127853188224e-49lf);
static const float SFT_SQRT_PI = 1.7724539;
static const double SFT_SQRT_PI_F64 = 1.772453850905516lf;
static const f128 SFT_SQRT_PI_F128 = f128(1.772453850905516lf, -7.666586499825799e-17lf);
static const f256 SFT_SQRT_PI_F256 = f256(1.772453850905516lf, -7.666586499825799e-17lf, -1.3058334907945429e-33lf, -2.6110142087827155e-50lf);
static const float SFT_INV_SQRT_PI = 0.5641896;
static const double SFT_INV_SQRT_PI_F64 = 0.5641895835477563lf;
static const f128 SFT_INV_SQRT_PI_F128 = f128(0.5641895835477563lf, 7.66772980658294e-18lf);
static const f256 SFT_INV_SQRT_PI_F256 = f256(0.5641895835477563lf, 7.66772980658294e-18lf, -2.382842298346843e-34lf, -1.0038973308276315e-50lf);
static const float SFT_TWO_OVER_SQRT_PI = 1.1283792;
static const double SFT_TWO_OVER_SQRT_PI_F64 = 1.1283791670955126lf;
static const f128 SFT_TWO_OVER_SQRT_PI_F128 = f128(1.1283791670955126lf, 1.533545961316588e-17lf);
static const f256 SFT_TWO_OVER_SQRT_PI_F256 = f256(1.1283791670955126lf, 1.533545961316588e-17lf, -4.765684596693686e-34lf, -2.007794661655263e-50lf);
static const float SFT_SQRT_TWO_PI = 2.5066283;
static const double SFT_SQRT_TWO_PI_F64 = 2.5066282746310007lf;
static const f128 SFT_SQRT_TWO_PI_F128 = f128(2.5066282746310007lf, -1.8328579980459167e-16lf);
static const f256 SFT_SQRT_TWO_PI_F256 = f256(2.5066282746310007lf, -1.8328579980459167e-16lf, -7.345337700682643e-33lf, 5.880128511846697e-50lf);
static const float SFT_INV_SQRT_TWO_PI = 0.3989423;
static const double SFT_INV_SQRT_TWO_PI_F64 = 0.3989422804014327lf;
static const f128 SFT_INV_SQRT_TWO_PI_F128 = f128(0.3989422804014327lf, -2.49232720227773e-17lf);
static const f256 SFT_INV_SQRT_TWO_PI_F256 = f256(0.3989422804014327lf, -2.49232720227773e-17lf, -3.424925447729621e-34lf, 3.080222938252878e-51lf);
static const float SFT_LN_PI = 1.1447299;
static const double SFT_LN_PI_F64 = 1.1447298858494002lf;
static const f128 SFT_LN_PI_F128 = f128(1.1447298858494002lf, 1.0265951162707826e-17lf);
static const f256 SFT_LN_PI_F256 = f256(1.1447298858494002lf, 1.0265951162707826e-17lf, -1.3722612652165766e-34lf, 1.054882475902641e-50lf);
static const float SFT_DEG_TO_RAD = 0.017453292;
static const double SFT_DEG_TO_RAD_F64 = 0.017453292519943295lf;
static const f128 SFT_DEG_TO_RAD_F128 = f128(0.017453292519943295lf, 2.9486522708701687e-19lf);
static const f256 SFT_DEG_TO_RAD_F256 = f256(0.017453292519943295lf, 2.9486522708701687e-19lf, -1.3427726813345382e-35lf, 1.4287195201881262e-52lf);
static const float SFT_RAD_TO_DEG = 57.29578;
static const double SFT_RAD_TO_DEG_F64 = 57.29577951308232lf;
static const f128 SFT_RAD_TO_DEG_F128 = f128(57.29577951308232lf, -1.9878495670576283e-15lf);
static const f256 SFT_RAD_TO_DEG_F256 = f256(57.29577951308232lf, -1.9878495670576283e-15lf, -1.6833394980391744e-31lf, -5.5659577936984464e-49lf);
static const float SFT_E = 2.7182817;
static const double SFT_E_F64 = 2.718281828459045lf;
static const f128 SFT_E_F128 = f128(2.718281828459045lf, 1.4456468917292502e-16lf);
static const f256 SFT_E_F256 = f256(2.718281828459045lf, 1.4456468917292502e-16lf, -2.1277171080381768e-33lf, 1.5156301598412191e-49lf);
static const float SFT_INV_E = 0.36787945;
static const double SFT_INV_E_F64 = 0.36787944117144233lf;
static const f128 SFT_INV_E_F128 = f128(0.36787944117144233lf, -1.2428753672788363e-17lf);
static const f256 SFT_INV_E_F256 = f256(0.36787944117144233lf, -1.2428753672788363e-17lf, -5.830044851072742e-34lf, -2.8267977849017436e-50lf);
static const float SFT_E_SQUARED = 7.389056;
static const double SFT_E_SQUARED_F64 = 7.38905609893065lf;
static const f128 SFT_E_SQUARED_F128 = f128(7.38905609893065lf, -1.7971139497839148e-16lf);
static const f256 SFT_E_SQUARED_F256 = f256(7.38905609893065lf, -1.7971139497839148e-16lf, 8.268430555139957e-33lf, -5.224368093147543e-49lf);
static const float SFT_LN2 = 0.6931472;
static const double SFT_LN2_F64 = 0.6931471805599453lf;
static const f128 SFT_LN2_F128 = f128(0.6931471805599453lf, 2.3190468138462996e-17lf);
static const f256 SFT_LN2_F256 = f256(0.6931471805599453lf, 2.3190468138462996e-17lf, 5.707708438416212e-34lf, -3.5824322106018114e-50lf);
static const float SFT_LN10 = 2.3025851;
static const double SFT_LN10_F64 = 2.302585092994046lf;
static const f128 SFT_LN10_F128 = f128(2.302585092994046lf, -2.1707562233822494e-16lf);
static const f256 SFT_LN10_F256 = f256(2.302585092994046lf, -2.1707562233822494e-16lf, -9.984262454465777e-33lf, -4.023357454450206e-49lf);
static const float SFT_LOG2E = 1.442695;
static const double SFT_LOG2E_F64 = 1.4426950408889634lf;
static const f128 SFT_LOG2E_F128 = f128(1.4426950408889634lf, 2.0355273740931033e-17lf);
static const f256 SFT_LOG2E_F256 = f256(1.4426950408889634lf, 2.0355273740931033e-17lf, -1.0614659956117258e-33lf, -1.3836716780181402e-50lf);
static const float SFT_LOG10E = 0.4342945;
static const double SFT_LOG10E_F64 = 0.4342944819032518lf;
static const f128 SFT_LOG10E_F128 = f128(0.4342944819032518lf, 1.098319650216765e-17lf);
static const f256 SFT_LOG10E_F256 = f256(0.4342944819032518lf, 1.098319650216765e-17lf, 3.717181233110959e-34lf, 7.734484346504299e-51lf);
static const float SFT_LOG2_10 = 3.321928;
static const double SFT_LOG2_10_F64 = 3.321928094887362lf;
static const f128 SFT_LOG2_10_F128 = f128(3.321928094887362lf, 1.661617516973592e-16lf);
static const f256 SFT_LOG2_10_F256 = f256(3.321928094887362lf, 1.661617516973592e-16lf, 1.2215512178458181e-32lf, 5.9551189702782496e-49lf);
static const float SFT_LOG10_2 = 0.30103;
static const double SFT_LOG10_2_F64 = 0.3010299956639812lf;
static const f128 SFT_LOG10_2_F128 = f128(0.3010299956639812lf, -2.8037281277851704e-18lf);
static const f256 SFT_LOG10_2_F256 = f256(0.3010299956639812lf, -2.8037281277851704e-18lf, 5.471948402314639e-35lf, 5.1051389831070925e-51lf);
static const float SFT_SQRT2 = 1.4142135;
static const double SFT_SQRT2_F64 = 1.4142135623730951lf;
static const f128 SFT_SQRT2_F128 = f128(1.4142135623730951lf, -9.667293313452913e-17lf);
static const f256 SFT_SQRT2_F256 = f256(1.4142135623730951lf, -9.667293313452913e-17lf, 4.1386753086994136e-33lf, 4.935546991468351e-50lf);
static const float SFT_INV_SQRT2 = 0.70710677;
static const double SFT_INV_SQRT2_F64 = 0.7071067811865476lf;
static const f128 SFT_INV_SQRT2_F128 = f128(0.7071067811865476lf, -4.833646656726457e-17lf);
static const f256 SFT_INV_SQRT2_F256 = f256(0.7071067811865476lf, -4.833646656726457e-17lf, 2.0693376543497068e-33lf, 2.4677734957341755e-50lf);
static const float SFT_SQRT3 = 1.7320508;
static const double SFT_SQRT3_F64 = 1.7320508075688772lf;
static const f128 SFT_SQRT3_F128 = f128(1.7320508075688772lf, 1.0035084221806903e-16lf);
static const f256 SFT_SQRT3_F256 = f256(1.7320508075688772lf, 1.0035084221806903e-16lf, -1.4959542475733896e-33lf, 5.306147563296169e-50lf);
static const float SFT_INV_SQRT3 = 0.57735026;
static const double SFT_INV_SQRT3_F64 = 0.5773502691896257lf;
static const f128 SFT_INV_SQRT3_F128 = f128(0.5773502691896257lf, 3.3450280739356345e-17lf);
static const f256 SFT_INV_SQRT3_F256 = f256(0.5773502691896257lf, 3.3450280739356345e-17lf, -2.552976689870848e-33lf, -1.5336978290157996e-49lf);
static const float SFT_SQRT5 = 2.236068;
static const double SFT_SQRT5_F64 = 2.23606797749979lf;
static const f128 SFT_SQRT5_F128 = f128(2.23606797749979lf, -1.0864230407365012e-16lf);
static const f256 SFT_SQRT5_F256 = f256(2.23606797749979lf, -1.0864230407365012e-16lf, 5.308650416763131e-33lf, -6.609983995004216e-50lf);
static const float SFT_CBRT2 = 1.2599211;
static const double SFT_CBRT2_F64 = 1.2599210498948732lf;
static const f128 SFT_CBRT2_F128 = f128(1.2599210498948732lf, -2.589933375300507e-17lf);
static const f256 SFT_CBRT2_F256 = f256(1.2599210498948732lf, -2.589933375300507e-17lf, 9.727808156156372e-34lf, 5.932267471174278e-50lf);
static const float SFT_CBRT3 = 1.4422495;
static const double SFT_CBRT3_F64 = 1.4422495703074083lf;
static const f128 SFT_CBRT3_F128 = f128(1.4422495703074083lf, 8.054912676113687e-17lf);
static const f256 SFT_CBRT3_F256 = f256(1.4422495703074083lf, 8.054912676113687e-17lf, -2.618247242901536e-33lf, -2.824357315193686e-50lf);
static const float SFT_PHI = 1.618034;
static const double SFT_PHI_F64 = 1.618033988749895lf;
static const f128 SFT_PHI_F128 = f128(1.618033988749895lf, -5.432115203682506e-17lf);
static const f256 SFT_PHI_F256 = f256(1.618033988749895lf, -5.432115203682506e-17lf, 2.6543252083815655e-33lf, -3.304991997502108e-50lf);
static const float SFT_INV_PHI = 0.618034;
static const double SFT_INV_PHI_F64 = 0.6180339887498949lf;
static const f128 SFT_INV_PHI_F128 = f128(0.6180339887498949lf, -5.432115203682506e-17lf);
static const f256 SFT_INV_PHI_F256 = f256(0.6180339887498949lf, -5.432115203682506e-17lf, 2.6543252083815655e-33lf, -3.304991997502108e-50lf);
static const float SFT_SILVER_RATIO = 2.4142137;
static const double SFT_SILVER_RATIO_F64 = 2.414213562373095lf;
static const f128 SFT_SILVER_RATIO_F128 = f128(2.414213562373095lf, 1.2537167179050217e-16lf);
static const f256 SFT_SILVER_RATIO_F256 = f256(2.414213562373095lf, 1.2537167179050217e-16lf, 4.1386753086994136e-33lf, 4.935546991468351e-50lf);
static const float SFT_PLASTIC_NUMBER = 1.324718;
static const double SFT_PLASTIC_NUMBER_F64 = 1.324717957244746lf;
static const f128 SFT_PLASTIC_NUMBER_F128 = f128(1.324717957244746lf, -3.2304241313675826e-17lf);
static const f256 SFT_PLASTIC_NUMBER_F256 = f256(1.324717957244746lf, -3.2304241313675826e-17lf, 2.311704227906357e-34lf, -8.071257363116441e-51lf);
static const float SFT_GOLDEN_ANGLE = 2.3999631;
static const double SFT_GOLDEN_ANGLE_F64 = 2.3999632297286535lf;
static const f128 SFT_GOLDEN_ANGLE_F128 = f128(2.3999632297286535lf, -1.7986148318969644e-16lf);
static const f256 SFT_GOLDEN_ANGLE_F256 = f256(2.3999632297286535lf, -1.7986148318969644e-16lf, 1.048200800813463e-32lf, -2.3783512340443562e-49lf);
static const float SFT_R2_ALPHA1 = 0.7548777;
static const double SFT_R2_ALPHA1_F64 = 0.7548776662466927lf;
static const f128 SFT_R2_ALPHA1_F128 = f128(0.7548776662466927lf, 3.552187509647825e-17lf);
static const f256 SFT_R2_ALPHA1_F256 = f256(0.7548776662466927lf, 3.552187509647825e-17lf, -1.647352089620258e-33lf, 6.6565687768311175e-50lf);
static const float SFT_R2_ALPHA2 = 0.5698403;
static const double SFT_R2_ALPHA2_F64 = 0.5698402909980532lf;
static const f128 SFT_R2_ALPHA2_F128 = f128(0.5698402909980532lf, 4.3196186052361575e-17lf);
static const f256 SFT_R2_ALPHA2_F256 = f256(0.5698402909980532lf, 4.3196186052361575e-17lf, 1.8785225124108937e-33lf, 1.0891525591522646e-50lf);
static const float SFT_EULER_GAMMA = 0.5772157;
static const double SFT_EULER_GAMMA_F64 = 0.5772156649015329lf;
static const f128 SFT_EULER_GAMMA_F128 = f128(0.5772156649015329lf, -4.942915152430645e-18lf);
static const f256 SFT_EULER_GAMMA_F256 = f256(0.5772156649015329lf, -4.942915152430645e-18lf, -2.322111740706957e-34lf, 1.7004947433810964e-50lf);
static const float SFT_CATALAN = 0.9159656;
static const double SFT_CATALAN_F64 = 0.915965594177219lf;
static const f128 SFT_CATALAN_F128 = f128(0.915965594177219lf, 3.747558421514984e-18lf);
static const f256 SFT_CATALAN_F256 = f256(0.915965594177219lf, 3.747558421514984e-18lf, -2.2812159066741463e-34lf, 4.7086394050266475e-51lf);
static const float SFT_APERY = 1.2020569;
static const double SFT_APERY_F64 = 1.2020569031595942lf;
static const f128 SFT_APERY_F128 = f128(1.2020569031595942lf, 4.875891010379532e-17lf);
static const f256 SFT_APERY_F256 = f256(1.2020569031595942lf, 4.875891010379532e-17lf, -2.985864108294299e-33lf, -3.0535799842450755e-50lf);
static const float SFT_ONE_THIRD = 0.33333334;
static const double SFT_ONE_THIRD_F64 = 0.3333333333333333lf;
static const f128 SFT_ONE_THIRD_F128 = f128(0.3333333333333333lf, 1.850371707708594e-17lf);
static const f256 SFT_ONE_THIRD_F256 = f256(0.3333333333333333lf, 1.850371707708594e-17lf, 1.0271626370065257e-33lf, 5.701898048196684e-50lf);
static const float SFT_TWO_THIRDS = 0.6666667;
static const double SFT_TWO_THIRDS_F64 = 0.6666666666666666lf;
static const f128 SFT_TWO_THIRDS_F128 = f128(0.6666666666666666lf, 3.700743415417188e-17lf);
static const f256 SFT_TWO_THIRDS_F256 = f256(0.6666666666666666lf, 3.700743415417188e-17lf, 2.0543252740130515e-33lf, 1.1403796096393367e-49lf);
static const float SFT_ONE_SIXTH = 0.16666667;
static const double SFT_ONE_SIXTH_F64 = 0.16666666666666666lf;
static const f128 SFT_ONE_SIXTH_F128 = f128(0.16666666666666666lf, 9.25185853854297e-18lf);
static const f256 SFT_ONE_SIXTH_F256 = f256(0.16666666666666666lf, 9.25185853854297e-18lf, 5.135813185032629e-34lf, 2.850949024098342e-50lf);

// ---- float types: limits and layout ----
// MANTISSA_BITS counts the hidden bit; DIGITS10 is the decimal digits that always survive a round trip; MAX_DIGITS10 the digits that always
// reproduce the value. f16 limits are floats (the type itself needs the half feature). f128/f256 are the host's double-double and quad-double.

static const float SFT_F16_MAX = 65504.0;
static const float SFT_F16_MIN_NORMAL = 6.103515625e-05;      // 2^-14
static const float SFT_F16_DENORM_MIN = 5.960464477539063e-08; // 2^-24
static const float SFT_F16_EPSILON = 0.0009765625;            // 2^-10
static const int SFT_F16_MANTISSA_BITS = 11;
static const int SFT_F16_DIGITS10 = 3;
static const int SFT_F16_MAX_DIGITS10 = 5;
static const int SFT_F16_MIN_EXPONENT10 = -4;
static const int SFT_F16_MAX_EXPONENT10 = 4;

static const float SFT_F32_MAX = 3.4028234663852886e+38;
static const float SFT_F32_MIN_NORMAL = 1.1754943508222875e-38;  // 2^-126
static const float SFT_F32_DENORM_MIN = 1.401298464324817e-45;   // 2^-149
static const float SFT_F32_EPSILON = 1.1920928955078125e-07;     // 2^-23
static const int SFT_F32_MANTISSA_BITS = 24;
static const int SFT_F32_DIGITS10 = 6;
static const int SFT_F32_MAX_DIGITS10 = 9;
static const int SFT_F32_MIN_EXPONENT10 = -37;
static const int SFT_F32_MAX_EXPONENT10 = 38;

static const double SFT_F64_MAX = 1.7976931348623157e+308lf;
static const double SFT_F64_MIN_NORMAL = 2.2250738585072014e-308lf; // 2^-1022
static const double SFT_F64_DENORM_MIN = 5e-324lf;                  // 2^-1074
static const double SFT_F64_EPSILON = 2.220446049250313e-16lf;      // 2^-52
static const int SFT_F64_MANTISSA_BITS = 53;
static const int SFT_F64_DIGITS10 = 15;
static const int SFT_F64_MAX_DIGITS10 = 17;
static const int SFT_F64_MIN_EXPONENT10 = -307;
static const int SFT_F64_MAX_EXPONENT10 = 308;

static const f128 SFT_F128_MAX = f128(1.7976931348623157e+308lf, 9.979201547673599e+291lf);
static const f128 SFT_F128_MIN_NORMAL = f128(2.0041683600089728e-292lf, 0.0lf);
static const f128 SFT_F128_DENORM_MIN = f128(5e-324lf, 0.0lf);
static const f128 SFT_F128_EPSILON = f128(4.930380657631324e-32lf, 0.0lf); // 2^-104
static const int SFT_F128_MANTISSA_BITS = 106;
static const int SFT_F128_DIGITS10 = 31;
static const int SFT_F128_MAX_DIGITS10 = 33;
static const int SFT_F128_MIN_EXPONENT10 = -291;
static const int SFT_F128_MAX_EXPONENT10 = 308;

static const f256 SFT_F256_MAX = f256(1.7976931348623157e+308lf, 9.979201547673599e+291lf, 5.539569662801113e+275lf, 3.0750788930784049e+259lf);
static const f256 SFT_F256_MIN_NORMAL = f256(1.6259745436952323e-260lf, 0.0lf, 0.0lf, 0.0lf);
static const f256 SFT_F256_DENORM_MIN = f256(5e-324lf, 0.0lf, 0.0lf, 0.0lf);
static const f256 SFT_F256_EPSILON = f256(1.9446922743316068e-63lf, 0.0lf, 0.0lf, 0.0lf); // 2^-209
static const int SFT_F256_MANTISSA_BITS = 212;
static const int SFT_F256_DIGITS10 = 63;
static const int SFT_F256_MAX_DIGITS10 = 66;
static const int SFT_F256_MIN_EXPONENT10 = -259;
static const int SFT_F256_MAX_EXPONENT10 = 308;

// Infinity and NaN, from their bit patterns (a literal cannot spell them).
static const float SFT_INF = asfloat(0x7F800000u);
static const float SFT_NEG_INF = asfloat(0xFF800000u);
static const float SFT_NAN = asfloat(0x7FC00000u);
static const double SFT_INF_F64 = asdouble(0u, 0x7FF00000u);
static const double SFT_NEG_INF_F64 = asdouble(0u, 0xFFF00000u);
static const double SFT_NAN_F64 = asdouble(0u, 0x7FF80000u);

// ---- integer types: limits and layout ----
// Types of 32 bits or fewer are `int`/`uint`; 64-bit ones are `int64_t`/`uint64_t` (Int64); 128 and 256 bit ones are the word structs above,
// words least significant first. `_BITS` is the width; `_DIGITS10` the decimal digits that always fit (`_MAX_DIGITS` all the digits of the max).

static const int SFT_I8_MIN = -128;
static const int SFT_I8_MAX = 127;
static const uint SFT_U8_MAX = 255u;
static const int SFT_I16_MIN = -32768;
static const int SFT_I16_MAX = 32767;
static const uint SFT_U16_MAX = 65535u;
static const int SFT_I32_MIN = -2147483647 - 1;
static const int SFT_I32_MAX = 2147483647;
static const uint SFT_U32_MAX = 4294967295u;
static const int64_t SFT_I64_MIN = -9223372036854775807ll - 1;
static const int64_t SFT_I64_MAX = 9223372036854775807ll;
static const uint64_t SFT_U64_MAX = 18446744073709551615ull;
static const u128 SFT_U128_MAX = u128(uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu));
static const i128 SFT_I128_MAX = i128(uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x7FFFFFFFu));
static const i128 SFT_I128_MIN = i128(uint4(0u, 0u, 0u, 0x80000000u));
static const u256 SFT_U256_MAX = u256(uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu), uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu));
static const i256 SFT_I256_MAX = i256(u256(uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu), uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x7FFFFFFFu)));
static const i256 SFT_I256_MIN = i256(u256(uint4(0u, 0u, 0u, 0u), uint4(0u, 0u, 0u, 0x80000000u)));
static const u128 SFT_U128_ZERO = u128(uint4(0u, 0u, 0u, 0u));
static const u128 SFT_U128_ONE = u128(uint4(1u, 0u, 0u, 0u));
static const u256 SFT_U256_ZERO = u256(uint4(0u, 0u, 0u, 0u), uint4(0u, 0u, 0u, 0u));
static const u256 SFT_U256_ONE = u256(uint4(1u, 0u, 0u, 0u), uint4(0u, 0u, 0u, 0u));

static const int SFT_I8_BITS = 8;
static const int SFT_I8_DIGITS10 = 2;
static const int SFT_I8_MAX_DIGITS = 3;
static const int SFT_U8_BITS = 8;
static const int SFT_U8_DIGITS10 = 2;
static const int SFT_U8_MAX_DIGITS = 3;
static const int SFT_I16_BITS = 16;
static const int SFT_I16_DIGITS10 = 4;
static const int SFT_I16_MAX_DIGITS = 5;
static const int SFT_U16_BITS = 16;
static const int SFT_U16_DIGITS10 = 4;
static const int SFT_U16_MAX_DIGITS = 5;
static const int SFT_I32_BITS = 32;
static const int SFT_I32_DIGITS10 = 9;
static const int SFT_I32_MAX_DIGITS = 10;
static const int SFT_U32_BITS = 32;
static const int SFT_U32_DIGITS10 = 9;
static const int SFT_U32_MAX_DIGITS = 10;
static const int SFT_I64_BITS = 64;
static const int SFT_I64_DIGITS10 = 18;
static const int SFT_I64_MAX_DIGITS = 19;
static const int SFT_U64_BITS = 64;
static const int SFT_U64_DIGITS10 = 19;
static const int SFT_U64_MAX_DIGITS = 20;
static const int SFT_I128_BITS = 128;
static const int SFT_I128_DIGITS10 = 38;
static const int SFT_I128_MAX_DIGITS = 39;
static const int SFT_U128_BITS = 128;
static const int SFT_U128_DIGITS10 = 38;
static const int SFT_U128_MAX_DIGITS = 39;
static const int SFT_I256_BITS = 256;
static const int SFT_I256_DIGITS10 = 76;
static const int SFT_I256_MAX_DIGITS = 77;
static const int SFT_U256_BITS = 256;
static const int SFT_U256_DIGITS10 = 77;
static const int SFT_U256_MAX_DIGITS = 78;

// ---- physical constants (SI; the defined ones are exact, the measured ones CODATA 2018/2022 values) ----
// Floats and doubles: `SFT_SPEED_OF_LIGHT` and `SFT_SPEED_OF_LIGHT_F64`.

static const float SFT_SPEED_OF_LIGHT = 2.9979245e+08;  // m/s, exact
static const double SFT_SPEED_OF_LIGHT_F64 = 299792458.0lf;
static const float SFT_PLANCK = 6.62607e-34;  // J s, exact
static const double SFT_PLANCK_F64 = 6.62607015e-34lf;
static const float SFT_PLANCK_REDUCED = 1.0545718e-34;  // h / 2pi
static const double SFT_PLANCK_REDUCED_F64 = 1.0545718176461565e-34lf;
static const float SFT_BOLTZMANN = 1.380649e-23;  // J/K, exact
static const double SFT_BOLTZMANN_F64 = 1.380649e-23lf;
static const float SFT_AVOGADRO = 6.0221406e+23;  // 1/mol, exact
static const double SFT_AVOGADRO_F64 = 6.02214076e+23lf;
static const float SFT_ELEMENTARY_CHARGE = 1.6021766e-19;  // C, exact
static const double SFT_ELEMENTARY_CHARGE_F64 = 1.602176634e-19lf;
static const float SFT_GAS_CONSTANT = 8.314463;  // J/(mol K), exact (N_A k_B)
static const double SFT_GAS_CONSTANT_F64 = 8.314462618153241lf;
static const float SFT_STEFAN_BOLTZMANN = 5.6703744e-08;  // W/(m^2 K^4)
static const double SFT_STEFAN_BOLTZMANN_F64 = 5.670374419184429e-08lf;
static const float SFT_WIEN_DISPLACEMENT = 0.002897772;  // m K
static const double SFT_WIEN_DISPLACEMENT_F64 = 0.002897771955lf;
static const float SFT_GRAVITATIONAL_CONSTANT = 6.6743e-11;  // m^3/(kg s^2)
static const double SFT_GRAVITATIONAL_CONSTANT_F64 = 6.6743e-11lf;
static const float SFT_STANDARD_GRAVITY = 9.80665;  // m/s^2, exact
static const double SFT_STANDARD_GRAVITY_F64 = 9.80665lf;
static const float SFT_VACUUM_PERMITTIVITY = 8.854188e-12;  // F/m
static const double SFT_VACUUM_PERMITTIVITY_F64 = 8.8541878128e-12lf;
static const float SFT_VACUUM_PERMEABILITY = 1.256637e-06;  // N/A^2
static const double SFT_VACUUM_PERMEABILITY_F64 = 1.25663706212e-06lf;
static const float SFT_ELECTRON_MASS = 9.109383e-31;  // kg
static const double SFT_ELECTRON_MASS_F64 = 9.1093837015e-31lf;
static const float SFT_PROTON_MASS = 1.672622e-27;  // kg
static const double SFT_PROTON_MASS_F64 = 1.67262192369e-27lf;
static const float SFT_ATOMIC_MASS_UNIT = 1.6605391e-27;  // kg
static const double SFT_ATOMIC_MASS_UNIT_F64 = 1.6605390666e-27lf;
static const float SFT_FINE_STRUCTURE = 0.0072973524;  // dimensionless
static const double SFT_FINE_STRUCTURE_F64 = 0.0072973525693lf;
static const float SFT_ASTRONOMICAL_UNIT = 1.4959786e+11;  // m, exact
static const double SFT_ASTRONOMICAL_UNIT_F64 = 149597870700.0lf;
static const float SFT_EARTH_RADIUS_EQUATORIAL = 6378137.0;  // m, WGS 84
static const double SFT_EARTH_RADIUS_EQUATORIAL_F64 = 6378137.0lf;
static const float SFT_EARTH_RADIUS_POLAR = 6356752.5;  // m, WGS 84
static const double SFT_EARTH_RADIUS_POLAR_F64 = 6356752.314245lf;
static const float SFT_EARTH_RADIUS_MEAN = 6371009.0;  // m
static const double SFT_EARTH_RADIUS_MEAN_F64 = 6371008.8lf;
static const float SFT_EARTH_MASS = 5.9722e+24;  // kg
static const double SFT_EARTH_MASS_F64 = 5.9722e+24lf;
static const float SFT_SOLAR_RADIUS = 6.957e+08;  // m, nominal
static const double SFT_SOLAR_RADIUS_F64 = 695700000.0lf;
static const float SFT_SOLAR_LUMINOSITY = 3.828e+26;  // W, nominal
static const double SFT_SOLAR_LUMINOSITY_F64 = 3.828e+26lf;
static const float SFT_SOLAR_CONSTANT = 1361.0;  // W/m^2 at 1 AU, nominal
static const double SFT_SOLAR_CONSTANT_F64 = 1361.0lf;
static const float SFT_SPEED_OF_SOUND_AIR_20C = 343.0;  // m/s, dry air at 20 C
static const double SFT_SPEED_OF_SOUND_AIR_20C_F64 = 343.0lf;

// ---- powers, sizes, time ----

static const uint SFT_BITS_PER_BYTE = 8u;
static const uint SFT_KIB = 1024u;
static const uint SFT_MIB = 1048576u;
static const uint SFT_GIB = 1073741824u;
static const uint64_t SFT_TIB = 1099511627776ull;
static const uint64_t SFT_PIB = 1125899906842624ull;
static const uint64_t SFT_EIB = 1152921504606846976ull;
static const double SFT_KILO = 1e3lf;
static const double SFT_MEGA = 1e6lf;
static const double SFT_GIGA = 1e9lf;
static const double SFT_TERA = 1e12lf;
static const double SFT_PETA = 1e15lf;
static const double SFT_EXA = 1e18lf;
static const double SFT_ZETTA = 1e21lf;
static const double SFT_YOTTA = 1e24lf;
static const double SFT_RONNA = 1e27lf;
static const double SFT_QUETTA = 1e30lf;
static const double SFT_MILLI = 1e-3lf;
static const double SFT_MICRO = 1e-6lf;
static const double SFT_NANO = 1e-9lf;
static const double SFT_PICO = 1e-12lf;
static const double SFT_FEMTO = 1e-15lf;
static const double SFT_ATTO = 1e-18lf;
static const double SFT_ZEPTO = 1e-21lf;
static const double SFT_YOCTO = 1e-24lf;
static const double SFT_RONTO = 1e-27lf;
static const double SFT_QUECTO = 1e-30lf;
static const uint SFT_SECONDS_PER_MINUTE = 60u;
static const uint SFT_SECONDS_PER_HOUR = 3600u;
static const uint SFT_SECONDS_PER_DAY = 86400u;
static const uint SFT_SECONDS_PER_WEEK = 604800u;
static const uint SFT_SECONDS_PER_JULIAN_YEAR = 31557600u; // 365.25 days
static const float SFT_MILLISECONDS_PER_SECOND = 1000.0;
static const float SFT_DEGREES_PER_TURN = 360.0;
static const float SFT_DEGREES_PER_STRAIGHT_ANGLE = 180.0;
static const float SFT_ARCMINUTES_PER_DEGREE = 60.0;
static const float SFT_ARCSECONDS_PER_DEGREE = 3600.0;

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

// -------------------------------------------------------------------------------------------------
// f256 (quad-double) arithmetic
//
// A value is four doubles, largest first, that do not overlap: about 212 bits, 63 decimal digits (the host `f256`). Sums and products are built
// from exact expansion arithmetic (Shewchuk's grow-expansion over `twoSum`/`twoProd`) and rounded to four dense components, so they are
// correct to within a few units of the last component. Division is long division on the same. They cost a few hundred operations each: use them for
// constants, reference values and error terms, not per-pixel work. Needs Float64 and a correct `fma`; do not compile with options that reassociate.
// -------------------------------------------------------------------------------------------------

/// Adds `b` exactly into the expansion `e[0..n)` (components of increasing size that do not overlap); returns the new length.
int expansionGrow(inout double e[44], int n, double b) {
    double q = b;
    for (int i = 0; i < n; i++) {
        f128 s = twoSum(q, e[i]);
        e[i] = s.lo;
        q = s.hi;
    }
    e[n] = q;
    return n + 1;
}

/// Rounds the expansion to four dense components, largest first: each is the sum of what is left, taken out of the expansion exactly before the
/// next is read (the expansion's own components can be sparse, a few bits each, so its four largest would hold far fewer than 212 bits).
f256 expansionToF256(inout double e[44], int n) {
    f256 r;
    for (int k = 0; k < 4; k++) {
        double s = 0.0;
        for (int i = 0; i < n; i++)
            s += e[i]; // smallest first
        r.x[k] = s;
        n = expansionGrow(e, n, -s);
    }
    return r;
}

f256 operator-(f256 a) { return f256(-a.x[0], -a.x[1], -a.x[2], -a.x[3]); }

f256 operator+(f256 a, f256 b) {
    double e[44];
    int n = 0;
    for (int i = 3; i >= 0; i--)
        n = expansionGrow(e, n, a.x[i]);
    for (int i = 3; i >= 0; i--)
        n = expansionGrow(e, n, b.x[i]);
    return expansionToF256(e, n);
}

f256 operator-(f256 a, f256 b) { return a + (-b); }

/// `a * b` for a double `b`.
f256 f256_mul_f64(f256 a, double b) {
    double e[44];
    int n = 0;
    for (int i = 3; i >= 0; i--) {
        f128 p = twoProd(a.x[i], b);
        n = expansionGrow(e, n, p.lo);
        n = expansionGrow(e, n, p.hi);
    }
    return expansionToF256(e, n);
}

f256 operator*(f256 a, f256 b) {
    double e[44];
    int n = 0;
    // Products of components i and j are about 2^(-53 (i + j)) of the whole; those with i + j > 4 are below the last component and dropped.
    for (int s = 4; s >= 0; s--) {
        for (int i = 0; i <= s; i++) {
            int j = s - i;
            if (i > 3 || j > 3)
                continue;
            f128 p = twoProd(a.x[i], b.x[j]);
            n = expansionGrow(e, n, p.lo);
            n = expansionGrow(e, n, p.hi);
        }
    }
    return expansionToF256(e, n);
}

f256 operator/(f256 a, f256 b) {
    double q[5];
    f256 r = a;
    for (int i = 0; i < 5; i++) {
        q[i] = r.x[0] / b.x[0];
        r = r - f256_mul_f64(b, q[i]);
    }
    double e[44];
    int n = 0;
    for (int i = 4; i >= 0; i--)
        n = expansionGrow(e, n, q[i]);
    return expansionToF256(e, n);
}

bool operator==(f256 a, f256 b) { return (a - b).x[0] == 0.0; }
bool operator!=(f256 a, f256 b) { return (a - b).x[0] != 0.0; }
bool operator<(f256 a, f256 b) { return (a - b).x[0] < 0.0; }
bool operator<=(f256 a, f256 b) { return (a - b).x[0] <= 0.0; }
bool operator>(f256 a, f256 b) { return (a - b).x[0] > 0.0; }
bool operator>=(f256 a, f256 b) { return (a - b).x[0] >= 0.0; }

f256 abs(f256 a) { return a.x[0] < 0.0 ? -a : a; }

f256 sqrt(f256 a) {
    if (a.x[0] <= 0.0)
        return f256(0.0);
    f256 x = f256(sqrt(a.x[0]));
    f256 half = f256(0.5);
    for (int i = 0; i < 3; i++)
        x = (x + a / x) * half; // Newton: 53 -> 106 -> 212 correct bits
    return x;
}

// -------------------------------------------------------------------------------------------------
// Decimal values
//
// A decimal number such as 0.1 is not a double, so `f128 tenth = 0.1;` holds the double nearest 0.1 and is wrong from the 17th digit. These build the
// value from its digits instead: `f128_dec(mantissa, exponent)` is mantissa x 10^exponent, exact to the type's precision. `f128_dec(1, -1)` is 0.1,
// `f256_dec(602214076, 15)` is 6.02214076e23. The mantissa is a 64-bit integer (18 digits); for a longer decimal, `tools/wide_literal.py` writes the
// constructor form with every digit.
// -------------------------------------------------------------------------------------------------

/// 10^n for n >= 0 (exact up to 10^31 in f128, 10^91 in f256).
f128 f128_pow10(int n) {
    f128 result = f128(1.0);
    f128 base = f128(10.0);
    for (int e = n; e > 0; e >>= 1) {
        if ((e & 1) != 0)
            result = result * base;
        base = base * base;
    }
    return result;
}

f256 f256_pow10(int n) {
    f256 result = f256(1.0);
    f256 base = f256(10.0);
    for (int e = n; e > 0; e >>= 1) {
        if ((e & 1) != 0)
            result = result * base;
        base = base * base;
    }
    return result;
}

f128 f128_dec(int64_t mantissa, int exponent10) {
    f128 m = f128(mantissa);
    return exponent10 >= 0 ? m * f128_pow10(exponent10) : m / f128_pow10(-exponent10);
}

f256 f256_dec(int64_t mantissa, int exponent10) {
    f256 m = f256(mantissa);
    return exponent10 >= 0 ? m * f256_pow10(exponent10) : m / f256_pow10(-exponent10);
}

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
