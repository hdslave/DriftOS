// Rounding, remainders and repeated pure values without a call into the maths library where the answer is near at
// hand. On the unit every such call goes through the soft-float calling convention into an old libm, per voice and
// per block where the voices use them. Each helper gives exactly the library function's value for every input
// (tests/unit/base/test_nearmath.cpp); the library function is what each falls back to.
#pragma once

#include <cmath>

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
