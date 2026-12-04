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
