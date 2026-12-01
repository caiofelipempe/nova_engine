// Trigonometry of binary angles (nova/math/Trig.h). Run: ctest --preset ... or NovaTrigTests.exe
#include <nova/math/Trig.h>

#include <bit>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>

using namespace nova;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const char* expr, const char* file, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("  FAILED: %s (%s:%d)\n", expr, file, line);
    }
}
#define CHECK(x) check((x), #x, __FILE__, __LINE__)

const Unit kOne = Unit(1), kZero = Unit(0);
constexpr u64 kTrigHash = 0x171d2a8b557dae28ull; // recorded: see sameBitsEverywhere()

void quarterTurns() {
    // Exact at every multiple of 90°: the quadrant comes from the bits, not from π.
    CHECK(sin(Angle()) == kZero && cos(Angle()) == kOne);
    CHECK(sin(Angle::quarter()) == kOne && cos(Angle::quarter()) == kZero);
    CHECK(sin(Angle::half()) == kZero && cos(Angle::half()) == -kOne);
    CHECK(sin(Angle::fromDegrees(270)) == -kOne && cos(Angle::fromDegrees(270)) == kZero);
    CHECK(sin(Angle::fromDegrees(-90)) == -kOne);
    // Known values.
    CHECK(std::abs(toDouble(sin(Angle::fromDegrees(30))) - 0.5) < 1e-9);
    CHECK(std::abs(toDouble(cos(Angle::fromDegrees(60))) - 0.5) < 1e-9);
    CHECK(std::abs(tan(Angle::fromDegrees(45)) - 1.0f) < 1e-6f); // a float
    CHECK(std::isinf(tan(Angle::quarter())) && tan(Angle::quarter()) > 0.0f); // +inf, not −inf
    CHECK(std::isinf(tan(Angle::fromDegrees(-90))) && tan(Angle::fromDegrees(-90)) < 0.0f);
    Unit s, c;
    sinCos(Angle::fromDegrees(45), s, c);
    CHECK(s == c && std::abs(toDouble(s) - std::sqrt(0.5)) < 1e-9);
}

void againstStd() {
    // Within one step of Q1.30 of the standard library, everywhere on the circle.
    std::mt19937 rng(11);
    bool close = true, unit = true;
    for (int i = 0; i < 100000; ++i) {
        const Angle a = Angle::fromRaw(static_cast<u32>(rng()));
        const f64 r = a.radians();
        const f64 s = toDouble(sin(a)), c = toDouble(cos(a));
        close &= std::abs(s - std::sin(r)) <= std::ldexp(1.0, -30) && std::abs(c - std::cos(r)) <= std::ldexp(1.0, -30);
        unit &= std::abs(s * s + c * c - 1.0) < 1e-8;
    }
    CHECK(close && unit);
}

void inverses() {
    CHECK(asin(kOne) == Angle::quarter() && asin(-kOne) == Angle::fromDegrees(-90) && asin(kZero) == Angle());
    CHECK(acos(kOne) == Angle() && acos(kZero) == Angle::quarter() && acos(-kOne) == Angle::half());
    CHECK(asin(Unit(1.5)) == Angle::quarter()); // clamped
    CHECK(atan2(Length(1), Length(0)) == Angle::quarter() && atan2(Length(0), Length(-1)) == Angle::half());
    CHECK(atan2(Length(-1), Length(-1)) == Angle::fromDegrees(-135) && atan(Unit(1)) == Angle::fromDegrees(45));
    CHECK(atan2(Speed(2), Length(2)) == Angle::fromDegrees(45)); // any formats
    // Round trips: an angle → sine and cosine → atan2 comes back within a few steps of Q1.30.
    std::mt19937 rng(5);
    bool back = true;
    for (int i = 0; i < 100000; ++i) {
        const Angle a = Angle::fromRaw(static_cast<u32>(rng()));
        const Angle b = atan2(sin(a), cos(a));
        back &= std::abs((b - a).signedRaw()) <= 8; // 2⁻³⁰ of a unit circle ≈ 6 steps of 2⁻³² turn
    }
    CHECK(back);
}

void nearestStep() {
    // The polynomial is accurate to ~1e-14: sin and cos are the nearest Q1.30 value to the true
    // one (long double where it is wider; one step of slack where it is only double).
    std::mt19937 rng(23);
    int off = 0;
    for (int i = 0; i < 200000; ++i) {
        const Angle a = Angle::fromRaw(static_cast<u32>(rng()));
        const long double r = static_cast<long double>(a.raw()) * (6.283185307179586476925286766559L / 4294967296.0L);
        const i64 s = std::llround(std::sin(r) * 1073741824.0L), c = std::llround(std::cos(r) * 1073741824.0L);
        off += (sin(a).raw_value() != s) + (cos(a).raw_value() != c);
        CHECK(std::abs(sin(a).raw_value() - s) <= 1 && std::abs(cos(a).raw_value() - c) <= 1);
    }
    CHECK(off < 20); // only where the reference itself sits on a halfway point
}

void symmetries() {
    // Exact, from the bits: sin(−a) = −sin(a), sin(a) = cos(90° − a), sin(a + 180°) = −sin(a).
    std::mt19937 rng(17);
    bool odd = true, mirror = true, half = true;
    for (int i = 0; i < 100000; ++i) {
        const Angle a = Angle::fromRaw(static_cast<u32>(rng()));
        odd &= sin(-a) == -sin(a) && cos(-a) == cos(a);
        mirror &= sin(a) == cos(Angle::quarter() - a);
        half &= sin(a + Angle::half()) == -sin(a) && cos(a + Angle::half()) == -cos(a);
    }
    CHECK(odd && mirror && half);
    // sinQ62 (one series, for slerp) gives the bits of sinCosQ62, also at every octant boundary.
    bool sameSine = true;
    auto sameAt = [&sameSine](u32 raw) {
        i64 s, c;
        detail::sinCosQ62(Angle::fromRaw(raw), s, c);
        sameSine &= detail::sinQ62(Angle::fromRaw(raw)) == s;
    };
    for (u32 k = 0; k < 8; ++k)
        for (u32 d : {0u, 1u, 2u, 0xFFFFFFFFu, 0xFFFFFFFEu}) sameAt((k << 29) + d);
    for (int i = 0; i < 100000; ++i) sameAt(static_cast<u32>(rng()));
    CHECK(sameSine);
    // The diagonals and the axes of atan2 are exact, in every format.
    CHECK(atan2(Unit(0.5), Unit(0.5)) == Angle::fromDegrees(45) && atan2(Length(-3), Length(3)) == Angle::fromDegrees(-45));
    CHECK(atan2(Length(0), Length(5)) == Angle() && atan2(Length(-5), Length(0)) == Angle::fromDegrees(-90));
    CHECK(atan2(Length(0), Length(0)) == Angle());
    CHECK(atan2(GlobalLength(1e9), GlobalLength(1e9)) == Angle::fromDegrees(45)); // 64-bit storage
}

void inversesAgainstStd() {
    // atan2 within a step of the standard library for points of any size and two formats apart.
    std::mt19937 rng(29);
    std::uniform_real_distribution<f64> u(-1.0, 1.0);
    bool close = true;
    for (int i = 0; i < 100000; ++i) {
        const f64 y = u(rng) * std::ldexp(1.0, static_cast<int>(rng() % 20) - 10), x = u(rng) * 4000.0;
        const Length ly = toFixed<Length>(y);
        const GlobalLength gx = toFixed<GlobalLength>(x);
        const Angle ref = Angle::fromRadians(std::atan2(toDouble(ly), toDouble(gx)));
        close &= std::abs((atan2(ly, gx) - ref).signedRaw()) <= 1;
        const Unit v = toFixed<Unit>(u(rng));
        close &= std::abs((asin(v) - Angle::fromRadians(std::asin(toDouble(v)))).signedRaw()) <= 2;
        close &= std::abs((acos(v) - Angle::fromRadians(std::acos(toDouble(v)))).signedRaw()) <= 2;
    }
    CHECK(close);
    // From doubles, exact from their bits (Euler angles, look-at).
    CHECK(detail::atan2D(1.0, -1.0) == Angle::fromDegrees(135) && detail::asinD(1.5) == Angle::quarter());
    CHECK(detail::atan2D(1e-300, 1e300) == Angle() && detail::atan2D(1e300, 1e-300) == Angle::quarter());
    CHECK(std::abs((detail::asinD(0.999999999) - Angle::fromRadians(std::asin(0.999999999))).signedRaw()) <= 1);
}

void sameBitsEverywhere() {
    // A hash of the results over fixed inputs, recorded once: any compiler, platform or build that
    // gives a different bit fails here.
    u64 h = 1469598103934665603ull;
    auto mix = [&h](u64 v) { h = (h ^ v) * 1099511628211ull; };
    u32 a = 0x9E3779B9u;
    for (int i = 0; i < 4096; ++i) {
        a = a * 1664525u + 1013904223u;
        const Angle ang = Angle::fromRaw(a);
        mix(static_cast<u32>(sin(ang).raw_value()));
        mix(static_cast<u32>(cos(ang).raw_value()));
        mix(atan2(sin(ang), cos(ang)).raw());
        const Unit v = fromRaw<Unit>(static_cast<i32>(a >> 1) - (1 << 30));
        mix(asin(v).raw());
        mix(acos(v).raw());
        mix(std::bit_cast<u32>(tan(ang)));
        // From doubles (toEuler, lookAt): any size, through their bits.
        const f64 y = std::ldexp(static_cast<f64>(static_cast<i32>(a)), static_cast<int>(a % 61) - 30);
        const f64 x = static_cast<f64>(static_cast<i32>(a * 2654435761u)) / 3.0;
        mix(detail::atan2D(y, x).raw());
        mix(detail::asinD(static_cast<f64>(static_cast<i32>(a)) / 2147483648.0).raw());
    }
    std::printf("  trig hash: %016llx\n", static_cast<unsigned long long>(h));
    CHECK(h == kTrigHash);
}

// The constexpr path (portable 128-bit helpers, digit-by-digit square root) against the runtime one
// (compiler intrinsics, a corrected double estimate): the same bits.
constexpr u64 portableHash(bool) {
    u64 h = 1469598103934665603ull;
    u32 a = 0x12345678u;
    for (int i = 0; i < 48; ++i) { // the compiler limits constexpr steps
        a = a * 1664525u + 1013904223u;
        const Angle ang = Angle::fromRaw(a);
        const Unit v = fromRaw<Unit>(static_cast<i32>(a >> 1) - (1 << 30));
        h = (h ^ static_cast<u32>(sin(ang).raw_value())) * 1099511628211ull;
        h = (h ^ static_cast<u32>(cos(ang).raw_value())) * 1099511628211ull;
        h = (h ^ atan2(sin(ang), cos(ang)).raw()) * 1099511628211ull;
        h = (h ^ asin(v).raw()) * 1099511628211ull;
        h = (h ^ acos(v).raw()) * 1099511628211ull;
        h = (h ^ static_cast<u64>(detail::divShiftRound(static_cast<i64>(a) << 20, (i64(a) | 1) << 22, 30))) * 1099511628211ull;
        h = (h ^ detail::isqrtRound((static_cast<u64>(a) << 30) | a)) * 1099511628211ull;
    }
    return h;
}

void portablePath() {
    constexpr u64 atCompileTime = portableHash(true);
    volatile bool runtime = true; // not a constant: the runtime path
    CHECK(portableHash(runtime) == atCompileTime);
}

void roots() {
    CHECK(nova::sqrt(Mass(9)) == Mass(3) && nova::sqrt(Length(2.25)) == Length(1.5));
    CHECK(nova::sqrt(Mass(-4)) == Mass(0));
}

} // namespace

int main() {
    const std::vector<std::pair<const char*, std::function<void()>>> tests = {
        {"quarter turns are exact, known values", quarterTurns},
        {"sin / cos against the standard library", againstStd},
        {"asin / acos / atan / atan2 and round trips", inverses},
        {"sin / cos are the nearest Q1.30 value", nearestStep},
        {"exact symmetries, axes and diagonals", symmetries},
        {"atan2 / asin / acos against the standard library", inversesAgainstStd},
        {"the same bits everywhere (reference hash)", sameBitsEverywhere},
        {"compile-time (portable) and runtime paths agree", portablePath},
        {"square roots", roots},
    };
    for (auto& [name, fn] : tests) {
        const int before = g_failures;
        fn();
        std::printf("[%s] %s\n", g_failures == before ? " OK " : "FAIL", name);
    }
    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
