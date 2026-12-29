#pragma once

/// @file
/// @brief Trigonometry of binary angles (Angle) and fixed-point values.
///
/// Two implementations, chosen by the CMake option **NOVA_TRIG_STD**.
///
/// **ON (default): the standard library, in float.** The fixed-point values are converted to float
/// and go through `std::sin`, `std::cos`, `std::atan2`, `std::asin` and `std::acos`. Errors are those of
/// float: ~6·10⁻⁸ in a sine, ~10⁻⁷ of an angle's size, and more in acos and asin near ±1 (acos cannot
/// tell angles below ~0.02° from 0). The quadrant and the octant still come from the angle's bits, so
/// multiples of 90° and the symmetries of sin and cos are exact. The standard library does not
/// promise the same bits on every platform. Constant evaluation takes the integer version (the
/// standard functions are not constexpr), so it may differ from run time in the low bits.
///
/// **OFF: integer arithmetic**, described below: the same inputs give the same bits on every compiler
/// and platform, with no dependency on the standard library's `sin` or `atan2`.
/// - **sin / cos:** the quadrant and the octant come from the angle's high bits (multiples of 90°
///   are exact, and sin(a) is cos(90° − a) bit for bit). Inside the octant, a Taylor polynomial
///   of degree 13–14 in Q1.63 is accurate to ~10⁻¹⁴, then rounded to `Unit` (Q1.30): the result is
///   the nearest Q1.30 value to the true one, but for a few angles within 10⁻¹⁴ of a halfway point.
/// - **atan2 / atan / asin / acos:** CORDIC on 61-bit integers, accumulated in 2⁻⁴⁰ of a turn and
///   rounded to an Angle (2⁻³² of a turn): within one step of the true angle. The point is reduced
///   to the first octant first, so the axes and the diagonals are exact.
///
/// The constants (π/2 and the CORDIC table) were computed with exact integer arithmetic.
///
/// Speed: the 128-bit products and divisions use the compiler's own (`unsigned __int128`, or the
/// MSVC x64 intrinsics) and the integer square root starts from a double estimate; each is exact,
/// so the portable versions (taken in constant evaluation, tested against these) give the same bits.

#include "nova/math/Scalar.h"

#include <bit>
#include <cmath>
#include <type_traits>

#ifndef NOVA_TRIG_STD
#define NOVA_TRIG_STD 1
#endif

#if defined(_MSC_VER) && defined(_M_X64) && !defined(__clang__)
#include <intrin.h>
#define NOVA_TRIG_MSVC_X64 1
#else
#define NOVA_TRIG_MSVC_X64 0
#endif

namespace nova {

namespace detail {

// 128-bit helpers: the compiler's own (unsigned __int128, or the MSVC x64 intrinsics) where there is
// one, else a portable version. Every path gives the same exact integer result.

/// @brief High 64 bits of the 128-bit product a·b.
constexpr u64 mulHi64(u64 a, u64 b) {
#if defined(__SIZEOF_INT128__)
    return static_cast<u64>((static_cast<unsigned __int128>(a) * b) >> 64);
#else
#if NOVA_TRIG_MSVC_X64
    if (!std::is_constant_evaluated()) return __umulh(a, b);
#endif
    const u64 aL = a & 0xFFFFFFFFu, aH = a >> 32, bL = b & 0xFFFFFFFFu, bH = b >> 32;
    const u64 ll = aL * bL, lh = aL * bH, hl = aH * bL, hh = aH * bH;
    const u64 mid = (ll >> 32) + (lh & 0xFFFFFFFFu) + (hl & 0xFFFFFFFFu);
    return hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
#endif
}
/// @brief ⌊a·2^shift / b⌋ for a < 2⁶³, b > 0, 0 < shift < 64; the quotient must fit in 64 bits.
constexpr u64 divShifted(u64 a, int shift, u64 b) {
#if defined(__SIZEOF_INT128__)
    return static_cast<u64>((static_cast<unsigned __int128>(a) << shift) / b);
#else
#if NOVA_TRIG_MSVC_X64
    if (!std::is_constant_evaluated()) {
        u64 rem;
        return _udiv128(a >> (64 - shift), a << shift, b, &rem);
    }
#endif
    u64 q = a / b, r = a % b; // long division, a bit at a time
    for (int i = 0; i < shift; ++i) {
        r <<= 1, q <<= 1;
        if (r >= b) r -= b, q |= 1;
    }
    return q;
#endif
}
/// @brief a·b in Q1.63 (both in [0, 2)), truncated.
constexpr u64 mulQ63(u64 a, u64 b) {
    const u64 hi = mulHi64(a, b), lo = a * b; // product = hi·2⁶⁴ + lo; >> 63
    return (hi << 1) | (lo >> 63);
}

constexpr u64 kOneQ63 = u64(1) << 63;
constexpr u64 kHalfPiQ63 = 0xC90FDAA22168C235u; ///< π/2 in Q1.63, rounded.
constexpr u64 recipQ63(u64 d) { return (kOneQ63 + d / 2) / d; } ///< 1/d in Q1.63, rounded.

/// @brief 1/((2k)(2k+1)) and 1/((2k−1)(2k)), the factors of the nested sin and cos series, deepest first.
inline constexpr u64 kSinFactors[] = {recipQ63(12 * 13), recipQ63(10 * 11), recipQ63(8 * 9),
                                      recipQ63(6 * 7),   recipQ63(4 * 5),   recipQ63(2 * 3)};
inline constexpr u64 kCosFactors[] = {recipQ63(13 * 14), recipQ63(11 * 12), recipQ63(9 * 10), recipQ63(7 * 8),
                                      recipQ63(5 * 6),   recipQ63(3 * 4),   recipQ63(1 * 2)};

/// @brief Radians² of an angle of the first octant, `x` in [0, 2²⁹] quarter turns × 2⁻³⁰, and
///        the radians themselves, in Q1.63.
constexpr u64 octantRadiansQ63(u32 x, u64& z2) {
    const u64 z = mulQ63(static_cast<u64>(x) << 33, kHalfPiQ63); // [0, π/4]
    z2 = mulQ63(z, z);
    return z;
}
/// @brief sin z = z (1 − z²/(2·3) (1 − z²/(4·5) (…))), through z¹³; every factor is in [0, 1].
constexpr u64 sinSeriesQ63(u64 z, u64 z2) {
    u64 r = kOneQ63;
    for (u64 f : kSinFactors) r = kOneQ63 - mulQ63(mulQ63(z2, r), f);
    return mulQ63(z, r);
}
/// @brief cos z = 1 − z²/(1·2) (1 − z²/(3·4) (…)), through z¹⁴. 1/2 is exact: cos 0 is exactly 1.
constexpr u64 cosSeriesQ63(u64 z2) {
    u64 r = kOneQ63;
    for (u64 f : kCosFactors) r = kOneQ63 - mulQ63(mulQ63(z2, r), f);
    return r;
}
#if NOVA_TRIG_STD
/// @brief Radians of `x` quarter turns × 2⁻³⁰, for the standard library.
inline f32 octantRadians(u32 x) { return static_cast<f32>(static_cast<f64>(x) * (3.14159265358979323846 / 2147483648.0)); }
/// @brief A float in [0, 1] in Q1.63 (through Q2.62: 1.0 would not fit a signed Q1.63).
inline u64 q63OfFloat(f32 v) { return static_cast<u64>(static_cast<i64>(v * 4611686018427387904.0f)) << 1; }
/// @brief The angle of a float in radians. Divided in float by the float 2π: the rounding of π cancels,
///        and the float π, π/2 and π/4 give exactly 180°, 90° and 45°.
inline Angle angleOfFloat(f32 radians) { return Angle::fromTurns(radians / 6.28318530717958647692f); }
/// @brief A raw fixed-point value as float.
inline f32 floatOfRaw(i64 raw, int f) { return static_cast<f32>(fromRawValue(raw, static_cast<unsigned>(f))); }
/// @brief atan2 of two floats; (0, 0) gives 0 whatever the signs of the zeros (std::atan2 gives ±π for x = −0).
inline Angle atan2F(f32 y, f32 x) { return y == 0.0f && x == 0.0f ? Angle() : angleOfFloat(std::atan2(y, x)); }
#endif

/// @brief sin of an angle of the first octant, `x` in [0, 2²⁹], in Q1.63.
constexpr u64 sinOctantQ63(u32 x) {
#if NOVA_TRIG_STD
    if (!std::is_constant_evaluated()) // 45° itself takes the cosine: in float the two may differ in the last bit
        return q63OfFloat(x == (u32(1) << 29) ? std::cos(octantRadians(x)) : std::sin(octantRadians(x)));
#endif
    u64 z2 = 0;
    const u64 z = octantRadiansQ63(x, z2);
    return sinSeriesQ63(z, z2);
}
/// @brief cos of an angle of the first octant, `x` in [0, 2²⁹], in Q1.63.
constexpr u64 cosOctantQ63(u32 x) {
#if NOVA_TRIG_STD
    if (!std::is_constant_evaluated()) return q63OfFloat(std::cos(octantRadians(x)));
#endif
    u64 z2 = 0;
    octantRadiansQ63(x, z2);
    return cosSeriesQ63(z2);
}
/// @brief sin and cos of an angle of the first octant, `x` in [0, 2²⁹], in Q1.63.
constexpr void sinCosOctantQ63(u32 x, u64& s, u64& c) {
#if NOVA_TRIG_STD
    if (!std::is_constant_evaluated()) {
        s = sinOctantQ63(x);
        c = cosOctantQ63(x);
        return;
    }
#endif
    u64 z2 = 0;
    const u64 z = octantRadiansQ63(x, z2);
    s = sinSeriesQ63(z, z2);
    c = cosSeriesQ63(z2);
}

/// @brief sin and cos of any angle, signed, in Q2.62 (exact at multiples of 90° and 45° apart).
constexpr void sinCosQ62(Angle a, i64& s, i64& c) {
    const u32 quadrant = a.raw() >> 30;
    const u32 x = a.raw() & 0x3FFFFFFFu; // [0, 2³⁰): a quarter turn
    u64 so, co;
    if (x <= (u32(1) << 29)) {
        sinCosOctantQ63(x, so, co);
    } else { // sin(90° − y) = cos y: the second octant mirrors the first
        sinCosOctantQ63((u32(1) << 30) - x, co, so);
    }
    const i64 s0 = static_cast<i64>((so + 1) >> 1), c0 = static_cast<i64>((co + 1) >> 1);
    switch (quadrant) {
        case 0: s = s0, c = c0; break;
        case 1: s = c0, c = -s0; break;
        case 2: s = -s0, c = -c0; break;
        default: s = -c0, c = s0; break;
    }
}

/// @brief n·2^bits / d rounded to nearest (ties away from zero), d > 0, |n| < 2⁶³, bits < 63; the
///        quotient must fit in 62 bits.
constexpr i64 divShiftRound(i64 n, i64 d, int bits) {
    const bool neg = n < 0;
    const u64 a = neg ? 0 - static_cast<u64>(n) : static_cast<u64>(n);
    const u64 q = (divShifted(a, bits + 1, static_cast<u64>(d)) + 1) >> 1; // one bit more, for the rounding
    return neg ? -static_cast<i64>(q) : static_cast<i64>(q);
}

/// @brief sin of any angle, signed, in Q2.62: the same bits as sinCosQ62(), one series instead of two.
constexpr i64 sinQ62(Angle a) {
    const u32 quadrant = a.raw() >> 30;
    u32 x = a.raw() & 0x3FFFFFFFu;
    if (quadrant & 1) x = (u32(1) << 30) - x; // quadrants 1 and 3 read the quarter backwards
    // The first octant takes the sine series; the second mirrors it: cos(90° − x). The octant
    // boundary (45°) goes the way sinCosQ62() takes it, which reads the quarter forwards.
    // (x = 2³⁰ is 90° itself: the cosine of 0 is 1, exactly.)
    const bool mirrored = (quadrant & 1) ? x >= (u32(1) << 29) : x > (u32(1) << 29);
    const i64 v = static_cast<i64>(((mirrored ? cosOctantQ63((u32(1) << 30) - x) : sinOctantQ63(x)) + 1) >> 1);
    return quadrant >= 2 ? -v : v;
}

/// @brief A Q2.62 value rounded to Unit (Q1.30), ties away from zero: −v gives exactly the opposite of v.
constexpr Unit unitFromQ62(i64 v) {
    const i64 r = ((v < 0 ? -v : v) + (i64(1) << 31)) >> 32;
    return fromRaw<Unit>(static_cast<i32>(v < 0 ? -r : r));
}

/// @brief atan(2⁻ⁱ) in 2⁻⁴⁰ of a turn, rounded (i = 0 is exactly 1/8 turn).
inline constexpr i64 kCordicAtan[] = {
    137438953472, 81134951838, 42869480287, 21761217566, 10922836750, 5466743129, 2734038620, 1367102738,
    683561799,    341782203,   170891265,   85445653,    42722829,    21361415,   10680707,   5340354,
    2670177,      1335088,     667544,      333772,      166886,      83443,      41722,      20861,
    10430,        5215,        2608,        1304,        652,         326,        163,        81,
    41,           20,          10,          5,           3,           1};

constexpr int bitLength(u64 v) { return static_cast<int>(std::bit_width(v)); }
constexpr u64 shiftBy(u64 v, int shift) { // left for shift > 0, right otherwise (0 past 63)
    return shift >= 0 ? v << shift : shift <= -64 ? 0 : v >> -shift;
}

/// @brief Angle of the point (y·2^−fy, x·2^−fx): any two fixed-point values, the scales apart.
constexpr Angle atan2Raw(i64 y, int fy, i64 x, int fx) {
#if NOVA_TRIG_STD
    if (!std::is_constant_evaluated()) return atan2F(floatOfRaw(y, fy), floatOfRaw(x, fx));
#endif
    const bool yNeg = y < 0, xNeg = x < 0;
    u64 ay = yNeg ? 0 - static_cast<u64>(y) : static_cast<u64>(y);
    u64 ax = xNeg ? 0 - static_cast<u64>(x) : static_cast<u64>(x);
    if (ay == 0 && ax == 0) return Angle();
    // The same scale for both, the larger at 61 bits (room for the CORDIC gain of 1.65 and √2).
    const int ey = ay ? bitLength(ay) - fy : INT32_MIN, ex = ax ? bitLength(ax) - fx : INT32_MIN;
    const int top = ey > ex ? ey : ex;
    ay = ay ? shiftBy(ay, 61 - top - fy) : 0;
    ax = ax ? shiftBy(ax, 61 - top - fx) : 0;
    // First octant: 0 ≤ y ≤ x.
    const bool swapped = ay > ax;
    if (swapped) {
        const u64 t = ay;
        ay = ax, ax = t;
    }
    u32 angle; // in the octant, [0, 2²⁹]
    if (ay == ax) {
        angle = u32(1) << 29;
    } else {
        i64 cx = static_cast<i64>(ax), cy = static_cast<i64>(ay), z = 0;
        for (int i = 0; i < static_cast<int>(sizeof(kCordicAtan) / sizeof(kCordicAtan[0])); ++i) {
            // Turn towards y = 0: clockwise while y ≥ 0. Without branches (they would be random):
            // m is 0 or −1, and (v ^ m) − m is v or −v.
            const i64 m = cy >> 63, dx = cy >> i, dy = cx >> i;
            cx += (dx ^ m) - m;
            cy -= (dy ^ m) - m;
            z += (kCordicAtan[i] ^ m) - m;
        }
        angle = z <= 0 ? 0 : static_cast<u32>((z + 128) >> 8);
    }
    if (swapped) angle = (u32(1) << 30) - angle;
    if (xNeg) angle = (u32(1) << 31) - angle;
    if (yNeg) angle = 0u - angle;
    return Angle::fromRaw(angle);
}

/// @brief ⌊√v⌉: the integer square root, rounded to the nearest, for v ≤ 2⁶².
constexpr u64 isqrtRound(u64 v) {
    u64 r = 0;
    if (std::is_constant_evaluated()) {
        u64 bit = u64(1) << 62, n = v;
        while (bit > n) bit >>= 2;
        while (bit) { // digit by digit
            if (n >= r + bit) {
                n -= r + bit;
                r = (r >> 1) + bit;
            } else {
                r >>= 1;
            }
            bit >>= 2;
        }
    } else {
        // An estimate in double, then corrected to the exact floor: the result does not depend
        // on how the estimate was rounded.
        r = static_cast<u64>(std::sqrt(static_cast<f64>(v)));
        while (r * r > v) --r;
        while ((r + 1) * (r + 1) <= v) ++r;
    }
    return v - r * r > r ? r + 1 : r; // past r + ½ when v − r² exceeds r
}

/// @brief asin (`cosine` false) or acos of raw·2^−f, clamped to [−1, 1].
constexpr Angle asinAcosRaw(i64 raw, int f, bool cosine) {
#if NOVA_TRIG_STD
    if (!std::is_constant_evaluated()) {
        const f32 v = floatOfRaw(raw, f), clamped = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
        return angleOfFloat(cosine ? std::acos(clamped) : std::asin(clamped));
    }
#endif
    if (f > 31) raw >>= (f - 31), f = 31; // v² must fit in 64 bits
    const u64 one = u64(1) << f, a = raw < 0 ? 0 - static_cast<u64>(raw) : static_cast<u64>(raw);
    if (a >= one) {
        if (cosine) return raw < 0 ? Angle::half() : Angle();
        return raw < 0 ? Angle::fromRaw(3u << 30) : Angle::quarter();
    }
    const i64 c = static_cast<i64>(isqrtRound((one - a) * (one + a))); // √(1 − v²), same scale
    return cosine ? atan2Raw(c, f, raw, f) : atan2Raw(raw, f, c, f);
}

/// @brief A double as raw·2^−f (exact: 53 bits of mantissa); infinities as a huge power of two.
inline void rawOfDouble(f64 v, i64& raw, int& f) {
    if (!(v == v) || v == 0.0) {
        raw = 0, f = 0;
    } else if (std::isinf(v)) {
        raw = v < 0 ? -1 : 1, f = -100000;
    } else {
        int e;
        const f64 m = std::frexp(v, &e); // |m| in [0.5, 1), exact
        raw = static_cast<i64>(std::ldexp(m, 53));
        f = 53 - e;
    }
}

/// @brief atan2 of two doubles: in float, or in exact integer arithmetic from their bits.
inline Angle atan2D(f64 y, f64 x) {
#if NOVA_TRIG_STD
    return atan2F(static_cast<f32>(y), static_cast<f32>(x));
#else
    i64 ry, rx;
    int fy, fx;
    rawOfDouble(y, ry, fy);
    rawOfDouble(x, rx, fx);
    return atan2Raw(ry, fy, rx, fx);
#endif
}
/// @brief asin of a double (clamped to [−1, 1]); √(1 − v²) as (1 − |v|)(1 + |v|), exact enough at ±1.
inline Angle asinD(f64 v) {
    if (!(v == v)) return Angle();
    if (v >= 1.0) return Angle::quarter();
    if (v <= -1.0) return Angle::fromRaw(3u << 30);
#if NOVA_TRIG_STD
    return angleOfFloat(std::asin(static_cast<f32>(v)));
#else
    const f64 a = std::abs(v);
    return atan2D(v, std::sqrt((1.0 - a) * (1.0 + a)));
#endif
}

} // namespace detail

/// @brief Sine.
constexpr Unit sin(Angle a) {
    i64 s = 0, c = 0;
    detail::sinCosQ62(a, s, c);
    return detail::unitFromQ62(s);
}
/// @brief Cosine.
constexpr Unit cos(Angle a) {
    i64 s = 0, c = 0;
    detail::sinCosQ62(a, s, c);
    return detail::unitFromQ62(c);
}
/// @brief Sine and cosine together.
constexpr void sinCos(Angle a, Unit& s, Unit& c) {
    i64 sr = 0, cr = 0;
    detail::sinCosQ62(a, sr, cr);
    s = detail::unitFromQ62(sr);
    c = detail::unitFromQ62(cr);
}
/// @brief Tangent, as a float (unbounded near ±90°: convert it to the format it stands for, e.g.
///        `Length(h * tan(a))`). One IEEE division of the Q2.62 sine and cosine: the same bits
///        everywhere. ±90° gives ±infinity.
inline f32 tan(Angle a) {
    i64 s = 0, c = 0;
    detail::sinCosQ62(a, s, c);
    return static_cast<f32>(static_cast<f64>(s) / static_cast<f64>(c));
}
/// @brief Arc sine of `v` (clamped to [−1, 1]), in [−90°, 90°].
template <typename T, std::enable_if_t<isFixed<T>, int> = 0>
constexpr Angle asin(T v) {
    return detail::asinAcosRaw(static_cast<i64>(v.raw_value()), int(fractionBits<T>), false);
}
/// @brief Arc cosine of `v` (clamped to [−1, 1]), in [0°, 180°] (180° reads as −180° signed).
template <typename T, std::enable_if_t<isFixed<T>, int> = 0>
constexpr Angle acos(T v) {
    return detail::asinAcosRaw(static_cast<i64>(v.raw_value()), int(fractionBits<T>), true);
}
/// @brief Arc tangent of any Fixed value, in (−90°, 90°).
template <typename T, std::enable_if_t<isFixed<T>, int> = 0>
constexpr Angle atan(T v) {
    return detail::atan2Raw(static_cast<i64>(v.raw_value()), int(fractionBits<T>), 1, 0);
}
/// @brief Angle of the point (x, y) from the +X axis (any format, both the same or not).
template <typename Y, typename X, std::enable_if_t<isFixed<Y> && isFixed<X>, int> = 0>
constexpr Angle atan2(Y y, X x) {
    return detail::atan2Raw(static_cast<i64>(y.raw_value()), int(fractionBits<Y>), static_cast<i64>(x.raw_value()),
                            int(fractionBits<X>));
}

/// @brief Square root of a non-negative value (fpm, exact rounding; negative gives 0).
template <typename T, std::enable_if_t<isFixed<T> && (storageBits<T> <= 32), int> = 0>
inline T sqrt(T v) {
    if (v.raw_value() <= 0) return zero<T>();
    return T(fpm::sqrt(v.base()));
}

} // namespace nova
