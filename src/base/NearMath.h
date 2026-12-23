// Rounding, remainders and repeated pure values without a call into the maths library where the answer is near at
// hand. On the unit every such call goes through the soft-float calling convention into an old libm, per voice and
// per block where the voices use them. Each helper gives exactly the library function's value for every input
// (tests/unit/base/test_nearmath.cpp); the library function is what each falls back to.
#pragma once

#include <cmath>
#include <cstdint>

namespace base
{
// std::lround(v): to the nearest whole number, halves away from zero. Below 2^23 in size the cast truncates in
// range and v − trunc(v) is exact, so the three cases below are the rounding.
inline long lroundExact(float v) noexcept
{
    constexpr float kExact = 8388608.0f; // 2^23
    if (! (v > -kExact && v < kExact))
        return std::lround(v);
    const long whole = static_cast<long>(v);
    const float part = v - static_cast<float>(whole);
    return part >= 0.5f ? whole + 1 : (part <= -0.5f ? whole - 1 : whole);
}

// The same for a double, within 2^30 either way, where the truncated value and one more fit a 32-bit long.
inline long lroundExact(double v) noexcept
{
    constexpr double kExact = 1073741824.0; // 2^30
    if (! (v > -kExact && v < kExact))
        return std::lround(v);
    const auto whole = static_cast<std::int32_t>(v);
    const double part = v - static_cast<double>(whole);
    return part >= 0.5 ? whole + 1 : (part <= -0.5 ? whole - 1 : whole);
}

// std::floor(x): below 2^23 in size the truncated value is exact, and one less when it lies above x. A −0 and any
// whole value come back as they are.
inline float floorExact(float x) noexcept
{
    constexpr float kExact = 8388608.0f; // 2^23
    if (! (x > -kExact && x < kExact))
        return std::floor(x);
    const float whole = static_cast<float>(static_cast<long>(x));
    return whole == x ? x : (whole > x ? whole - 1.0f : whole);
}

// std::floor(x) and std::ceil(x) for a double: within 32 bits either way the truncated value, moved one down
// (floor) or up (ceil) when x lies on the far side of it. A whole value comes back as it is (a −0 too), and ceil of
// a value between −1 and 0 is −0, as the library's.
inline double floorExact(double x) noexcept
{
    constexpr double kWord = 2147483648.0; // 2^31
    if (! (x > -kWord && x < kWord))
        return std::floor(x);
    const double whole = static_cast<double>(static_cast<std::int32_t>(x));
    return whole == x ? x : (whole > x ? whole - 1.0 : whole);
}
inline double ceilExact(double x) noexcept
{
    constexpr double kWord = 2147483648.0; // 2^31
    if (! (x > -kWord && x < kWord))
        return std::ceil(x);
    const double whole = static_cast<double>(static_cast<std::int32_t>(x));
    if (whole == x)
        return x;
    const double up = whole < x ? whole + 1.0 : whole;
    return up == 0.0 ? -0.0 : up; // only a value between −1 and 0 rounds up to zero
}

// static_cast<std::int64_t>(std::floor(x)) for a position in frames: on the unit std::floor is a call and so is the
// conversion to 64 bits. Within 32 bits either way the truncated value is one instruction, and one less when it
// lies above x. Up to 2^62 in size the same is done on the two 32-bit halves: x less its whole multiples of 2^32 is
// exact. Beyond that (and for a NaN) the plain expression.
inline std::int64_t floorToInt64(double x) noexcept
{
    constexpr double kWord = 4294967296.0; // 2^32
    if (x > -0.5 * kWord && x < 0.5 * kWord)
    {
        const auto whole = static_cast<std::int32_t>(x); // towards zero
        return static_cast<double>(whole) > x ? static_cast<std::int64_t>(whole) - 1 : static_cast<std::int64_t>(whole);
    }
    constexpr double kMost = 4611686018427387904.0; // 2^62
    if (! (x > -kMost && x < kMost))
        return static_cast<std::int64_t>(std::floor(x));
    const auto high = static_cast<std::int32_t>(x * (1.0 / kWord)); // towards zero
    const double rest = x - static_cast<double>(high) * kWord;      // exact; x's sign or zero, under 2^32 in size
    const std::int64_t base = static_cast<std::int64_t>(high) * 4294967296LL;
    if (rest >= 0.0)
        return base + static_cast<std::int64_t>(static_cast<std::uint32_t>(rest));
    const auto under = static_cast<std::uint32_t>(-rest); // towards zero: one more when a fraction was cut
    return base - static_cast<std::int64_t>(under) - (static_cast<double>(under) < -rest ? 1 : 0);
}

// std::fmax(a, b) and std::fmin(a, b): a when it is at least (at most) b or b is a NaN, else b, so a NaN gives way
// to a number. One pair is open: of two zeros of opposite sign the standard allows either, the library returns its
// first argument, and the compiler may hand the library the two in either order. These return a, so use them only
// where that pair cannot arise (magnitudes, a bound that is not zero, a value that is never −0).
inline float fmaxExact(float a, float b) noexcept
{
    return a >= b || b != b ? a : b;
}
inline float fminExact(float a, float b) noexcept
{
    return a <= b || b != b ? a : b;
}

// std::fmod(x, y) for y > 0: x itself when |x| < y, one exact step of y when y ≤ |x| < 2y (a position that has just
// moved past its range; the difference of two values within a factor of two is exact). The result keeps x's sign,
// a zero's included (fmod(−y, y) is −0).
template <typename T> inline T fmodNear(T x, T y) noexcept
{
    if (y > T {0})
    {
        if (x >= T {0})
        {
            if (x < y)
                return x;
            if (x - y < y)
                return x - y;
        }
        else
        {
            if (x > -y)
                return x;
            if (x + y > -y)
                return x + y != T {0} ? x + y : -T {0};
        }
    }
    return std::fmod(x, y);
}

// The value of a pure function of a key, kept until the key changes: f runs once per change, not once per block.
// A key that does not equal itself (a NaN) never matches the kept one, so f runs for it every time.
template <typename Key, typename Value> class Memo
{
public:
    template <typename F> const Value& get(const Key& key, F&& f) noexcept(noexcept(f(key)))
    {
        if (! valid_ || ! (key == key_))
        {
            value_ = f(key);
            key_ = key;
            valid_ = true;
        }
        return value_;
    }

private:
    Key key_ {};
    Value value_ {};
    bool valid_ = false;
};
} // namespace base
