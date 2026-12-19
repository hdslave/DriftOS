// Integer remainders and step counts without a division where the answer is near at hand. The unit's Cortex-A9 has
// no divide instruction, so every `/` and `%` on integers there is a library routine, and a 64-bit one costs far
// more than the arithmetic around it. The audio path's per-block and per-voice sites use these instead. Each gives
// exactly the plain expression's value for every input (tests/unit/base/test_intmath.cpp); the plain expression is
// what each falls back to.
#pragma once

#include <cstdint>

namespace base
{
// a % n: no division when 0 ≤ a < 2n (a position that has just stepped past its range by less than the range).
template <typename T> constexpr T modNear(T a, T n) noexcept
{
    if (a >= 0 && a < n)
        return a;
    if (a >= n && a - n < n)
        return a - n;
    return a % n;
}

// How many steps of `step` take d to `boundary` or past it, at most cap: 0 when d ≥ boundary, else
// min(cap, (boundary − d + step − 1) / step). No division when the boundary is further off than cap steps reach,
// which is every block but the one a play range ends in: the quotient is above cap exactly when
// boundary − d > cap · step.
constexpr int stepsUntil(std::int64_t d, std::int64_t boundary, std::int64_t step, int cap) noexcept
{
    if (d >= boundary)
        return 0;
    constexpr int kHalvingCap = 4096;
    if (step > 0 && cap >= 0)
    {
        const std::int64_t left = boundary - d;
        if (left > static_cast<std::int64_t>(cap) * step)
            return cap;
        // The range ends within cap steps: the quotient is the smallest q in 1 … cap with q · step ≥ left. For a
        // block's worth of steps it is found by halving (a few multiplications) instead of the division: a loop
        // shorter than a block ends a pass in every block.
        if (cap <= kHalvingCap)
        {
            int lo = 1, hi = cap;
            while (lo < hi)
            {
                const int mid = (lo + hi) >> 1;
                if (static_cast<std::int64_t>(mid) * step >= left)
                    hi = mid;
                else
                    lo = mid + 1;
            }
            return lo;
        }
    }
    const std::int64_t q = (boundary - d + step - 1) / step;
    return q > cap ? cap : static_cast<int>(q);
}

// min(cap, 1 + a / b): how many steps of b a span of a takes in, the first included, held to cap. It is the cap
// whenever (cap − 1) · b ≤ a, which a multiplication tells (a ≥ 0, b > 0, and sizes whose product cannot overflow);
// else the plain expression.
constexpr std::int64_t stepsWithin(std::int64_t a, std::int64_t b, std::int64_t cap) noexcept
{
    constexpr std::int64_t kCapMost = std::int64_t {1} << 20, kStepMost = std::int64_t {1} << 40;
    if (a >= 0 && b > 0 && b <= kStepMost && cap >= 1 && cap <= kCapMost && (cap - 1) * b <= a)
        return cap;
    const std::int64_t q = 1 + a / b;
    return q < cap ? q : cap;
}

// The floor of a / b for b > 0, a >= 0 ? a / b : −((−a + b − 1) / b): −1, 0 or 1 without a division when
// −b ≤ a < 2b (a step counted from the start of its pass, a pass either side).
constexpr std::int64_t floorDivNear(std::int64_t a, std::int64_t b) noexcept
{
    if (a >= 0 && a < b)
        return 0;
    if (a < 0 && a + b >= 0)
        return -1;
    if (a >= b && a - b < b)
        return 1;
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

// ((i % n) + n) % n, the index i wrapped into a ring of n places (n > 0): no division when −n ≤ i < 2n.
constexpr std::int64_t wrapNear(std::int64_t i, std::int64_t n) noexcept
{
    if (i >= 0 && i < n)
        return i;
    if (i >= n && i - n < n)
        return i - n;
    if (i < 0 && i + n >= 0)
        return i + n;
    return ((i % n) + n) % n;
}

// count · index / of (of > 0): `index` itself when count == of; a 32-bit division when the product fits one.
constexpr std::int64_t scaledIndex(std::int64_t count, std::int64_t index, std::int64_t of) noexcept
{
    if (count == of)
        return index;
    const std::int64_t product = count * index;
    constexpr std::int64_t kWord = 0xffffffffLL;
    if (product >= 0 && product <= kWord && of > 0 && of <= kWord)
        return static_cast<std::int64_t>(static_cast<std::uint32_t>(product) / static_cast<std::uint32_t>(of));
    return product / of;
}

// static_cast<double>(v) for a 64-bit integer, which on the unit is a library routine too. This is that routine's
// own sum with each half converted by an instruction: the high half · 2^32 and the low half are both exact, and
// their sum is rounded once, to the nearest double of v, as the conversion is.
constexpr double toDouble(std::int64_t v) noexcept
{
    return static_cast<double>(static_cast<std::int32_t>(v >> 32)) * 4294967296.0 +
           static_cast<double>(static_cast<std::uint32_t>(v));
}

// static_cast<double>(v) for an unsigned 64-bit integer: as toDouble, with the high word unsigned.
constexpr double unsignedToDouble(std::uint64_t v) noexcept
{
    return static_cast<double>(static_cast<std::uint32_t>(v >> 32)) * 4294967296.0 +
           static_cast<double>(static_cast<std::uint32_t>(v));
}

// static_cast<std::uint64_t>(d) for 0 ≤ d < 2^64 (truncated, as the cast), also a library routine on the unit: the
// high word is d · 2^−32 truncated by an instruction; what is left, d less that word · 2^32, is exact (a multiple of
// d's ulp below 2^32, so 52 bits or fewer) and is truncated as the 32-bit number it is.
constexpr std::uint64_t truncToUnsigned(double d) noexcept
{
    const auto high = static_cast<std::uint32_t>(d * (1.0 / 4294967296.0));
    const double rest = d - static_cast<double>(high) * 4294967296.0;
    return (static_cast<std::uint64_t>(high) << 32) + static_cast<std::uint32_t>(rest);
}

// static_cast<std::int64_t>(d) for −2^63 < d < 2^63 (truncated toward zero, as the cast).
constexpr std::int64_t truncToSigned(double d) noexcept
{
    return d < 0.0 ? -static_cast<std::int64_t>(truncToUnsigned(-d)) : static_cast<std::int64_t>(truncToUnsigned(d));
}

// static_cast<double>(v & 0xffffffff): the low word of a 64-bit value (a 32.32 position's fraction, times 2^32),
// converted as the 32-bit number it is.
constexpr double lowWordToDouble(std::int64_t v) noexcept
{
    return static_cast<double>(static_cast<std::uint32_t>(v));
}

// frame % size for a frame count that usually moves on by `step` from one call to the next (a ring's write place).
// Then the last remainder moves on by a step, wrapping once, with no division; any other call (the first, a
// restart, another size or step) takes the remainder afresh.
class SteppedRemainder
{
public:
    constexpr std::int64_t at(std::int64_t frame, std::int64_t size, std::int64_t step) noexcept
    {
        if (frame_ >= 0 && frame == frame_ + step && size == size_ && step > 0 && step <= size)
        {
            at_ += step;
            if (at_ >= size)
                at_ -= size;
        }
        else
            at_ = frame % size;
        frame_ = frame;
        size_ = size;
        return at_;
    }

    // ((index % size) + size) % size for a read near the last frame given to at(): the frame that at()'s place 0
    // stood at is a multiple of the size, so the index counted from it wraps to the same place, and a read out of
    // the ring's last pass is within one size of it. Any other read, or another size, takes the plain expression.
    constexpr std::int64_t wrap(std::int64_t index, std::int64_t size) const noexcept
    {
        if (frame_ >= 0 && size == size_ && size > 0 && index >= -size)
            return wrapNear(index - (frame_ - at_), size);
        return ((index % size) + size) % size;
    }

private:
    std::int64_t at_ = 0, frame_ = -1, size_ = 0;
};
} // namespace base
