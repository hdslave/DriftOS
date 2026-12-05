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
    if (step > 0 && cap >= 0 && boundary - d > static_cast<std::int64_t>(cap) * step)
        return cap;
    const std::int64_t q = (boundary - d + step - 1) / step;
    return q > cap ? cap : static_cast<int>(q);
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

private:
    std::int64_t at_ = 0, frame_ = -1, size_ = 0;
};
} // namespace base
