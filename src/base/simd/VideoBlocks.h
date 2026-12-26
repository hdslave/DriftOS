// The blocks of eight by eight that video is made of: from coefficients to differences, and onto the picture; and the
// squares a picture takes from the one before. NEON where there is one, else plain C++ with the same results to the bit
// (tests/unit/gui/test_film.cpp).
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace base::simd
{
using VideoBlock = std::array<std::int16_t, 64>;

namespace detail
{
constexpr int kOne = 13; // the bits of the constants below

#if defined(__ARM_NEON)
// Four columns of the inverse cosine transform. `Few`: the last four values of each are zero.
template <int Shift, bool Few>
inline void transformFour(const std::array<int16x4_t, 8>& c, std::array<int16x4_t, 8>& to) noexcept
{
    static constexpr std::array<std::int16_t, 12> kFactors{4433, 10703, 11363, 9633,  6437,  2260,
                                                           2261, 2259,  6436,  11362, 10704, 0};
    const auto k = vld1q_s16(kFactors.data());
    const auto k0 = vget_low_s16(k), k1 = vget_high_s16(k), k2 = vld1_s16(kFactors.data() + 8);
    auto a0 = vshll_n_s16(c[0], kOne), a1 = a0;
    auto a2 = vmull_lane_s16(c[2], k0, 0), a3 = vmull_lane_s16(c[2], k0, 1);
    auto o0 = vmlal_lane_s16(vmull_lane_s16(c[1], k0, 2), c[3], k0, 3);
    auto o1 = vmlsl_lane_s16(vmull_lane_s16(c[1], k0, 3), c[3], k1, 3);
    auto o2 = vmlsl_lane_s16(vmull_lane_s16(c[1], k1, 0), c[3], k2, 1);
    auto o3 = vmlsl_lane_s16(vmull_lane_s16(c[1], k1, 1), c[3], k2, 0);
    if constexpr (! Few)
    {
        const auto c4 = vshll_n_s16(c[4], kOne);
        a0 = vaddq_s32(a0, c4);
        a1 = vsubq_s32(a1, c4);
        a2 = vmlsl_lane_s16(a2, c[6], k2, 2); // lint-ok: the value of that number
        a3 = vmlal_lane_s16(a3, c[6], k0, 0); // lint-ok: the value of that number
        o0 = vmlal_lane_s16(vmlal_lane_s16(o0, c[5], k1, 0), c[7], k1, 1);
        o1 = vmlsl_lane_s16(vmlsl_lane_s16(o1, c[5], k2, 1), c[7], k2, 0);
        o2 = vmlal_lane_s16(vmlal_lane_s16(o2, c[5], k1, 2), c[7], k0, 3);
        o3 = vmlsl_lane_s16(vmlal_lane_s16(o3, c[5], k0, 3), c[7], k0, 2);
    }
    const auto e0 = vaddq_s32(a0, a3), e3 = vsubq_s32(a0, a3), e1 = vaddq_s32(a1, a2), e2 = vsubq_s32(a1, a2);
    // The second pass goes down in two steps, because one narrowing takes 16 bits at most: whole ones here, and
    // inverseTransform() does the rest, rounded.
    const auto narrow = [](int32x4_t v)
    {
        if constexpr (Shift > 16) // lint-ok: bits
            return vshrn_n_s32(v, 16);
        else
            return vrshrn_n_s32(v, Shift);
    };
    to = {narrow(vaddq_s32(e0, o0)), narrow(vaddq_s32(e1, o1)), narrow(vaddq_s32(e2, o2)), narrow(vaddq_s32(e3, o3)),
          narrow(vsubq_s32(e3, o3)), narrow(vsubq_s32(e2, o2)), narrow(vsubq_s32(e1, o1)), narrow(vsubq_s32(e0, o0))};
}

inline void transposeEight(std::array<int16x8_t, 8>& r) noexcept
{
    const auto a = vtrnq_s16(r[0], r[1]), b = vtrnq_s16(r[2], r[3]), c = vtrnq_s16(r[4], r[5]),
               d = vtrnq_s16(r[6], r[7]); // lint-ok: the last two rows
    const auto wide = [](int16x8_t v) { return vreinterpretq_s32_s16(v); };
    const auto e = vtrnq_s32(wide(a.val[0]), wide(b.val[0])), f = vtrnq_s32(wide(a.val[1]), wide(b.val[1])),
               g = vtrnq_s32(wide(c.val[0]), wide(d.val[0])), h = vtrnq_s32(wide(c.val[1]), wide(d.val[1]));
    const auto low = [](int32x4_t top, int32x4_t bottom)
    { return vreinterpretq_s16_s32(vcombine_s32(vget_low_s32(top), vget_low_s32(bottom))); };
    const auto high = [](int32x4_t top, int32x4_t bottom)
    { return vreinterpretq_s16_s32(vcombine_s32(vget_high_s32(top), vget_high_s32(bottom))); };
    r = {low(e.val[0], g.val[0]),  low(f.val[0], h.val[0]),  low(e.val[1], g.val[1]),  low(f.val[1], h.val[1]),
         high(e.val[0], g.val[0]), high(f.val[0], h.val[0]), high(e.val[1], g.val[1]), high(f.val[1], h.val[1])};
}
#else
template <int Shift> void transformColumns(VideoBlock& block) noexcept
{
    for (std::size_t i = 0; i < 8; ++i)
    {
        const auto c = [&block, i](std::size_t row) { return static_cast<int>(block[row * 8 + i]); };
        const int a0 = (c(0) + c(4)) * (1 << kOne), a1 = (c(0) - c(4)) * (1 << kOne);
        const int a2 = c(2) * 4433 - c(6) * 10704, a3 = c(2) * 10703 + c(6) * 4433; // lint-ok: rows of eight
        const std::array<int, 4> even{a0 + a3, a1 + a2, a1 - a2, a0 - a3};
        const std::array<int, 4> odd{c(1) * 11363 + c(3) * 9633 + c(5) * 6437 + c(7) * 2260,
                                     c(1) * 9633 - c(3) * 2259 - c(5) * 11362 - c(7) * 6436,
                                     c(1) * 6437 - c(3) * 11362 + c(5) * 2261 + c(7) * 9633,
                                     c(1) * 2260 - c(3) * 6436 + c(5) * 9633 - c(7) * 11363};
        for (std::size_t k = 0; k < 4; ++k)
        {
            constexpr int kHalf = 1 << (Shift - 1);
            block[k * 8 + i] = static_cast<std::int16_t>((even[k] + odd[k] + kHalf) >> Shift);
            block[(7 - k) * 8 + i] = static_cast<std::int16_t>((even[k] - odd[k] + kHalf) >> Shift);
        }
    }
}
#endif
} // namespace detail

// The inverse cosine transform. In: the coefficients, a column of the picture's block in each row. Out: the block's
// rows. `few`: nothing but zeros outside the first four rows and columns.
inline void inverseTransform(VideoBlock& block, bool few) noexcept
{
    constexpr int kKeep = 2, kFirst = detail::kOne - kKeep, kSecond = detail::kOne + kKeep + 3;
#if defined(__ARM_NEON)
    std::array<int16x8_t, 8> r;
    std::array<int16x4_t, 8> in, left, right;
    if (few)
    {
        for (std::size_t i = 0; i < 4; ++i)
            in[i] = vld1_s16(block.data() + i * 8);
        in[4] = in[5] = in[6] = in[7] = vdup_n_s16(0); // lint-ok: the last four
        detail::transformFour<kFirst, true>(in, left);
        // Four columns became four rows of eight.
        const auto a = vtrnq_s16(vcombine_s16(left[0], left[4]), vcombine_s16(left[1], left[5])),
                   b = vtrnq_s16(vcombine_s16(left[2], left[6]), vcombine_s16(left[3], left[7])); // lint-ok: rows
        const auto e = vtrnq_s32(vreinterpretq_s32_s16(a.val[0]), vreinterpretq_s32_s16(b.val[0])),
                   f = vtrnq_s32(vreinterpretq_s32_s16(a.val[1]), vreinterpretq_s32_s16(b.val[1]));
        r[0] = vreinterpretq_s16_s32(e.val[0]);
        r[1] = vreinterpretq_s16_s32(f.val[0]);
        r[2] = vreinterpretq_s16_s32(e.val[1]);
        r[3] = vreinterpretq_s16_s32(f.val[1]);
        for (std::size_t half = 0; half < 2; ++half)
        {
            for (std::size_t i = 0; i < 4; ++i)
                in[i] = half == 0 ? vget_low_s16(r[i]) : vget_high_s16(r[i]);
            detail::transformFour<kSecond, true>(in, half == 0 ? left : right);
        }
    }
    else
    {
        for (std::size_t i = 0; i < 8; ++i)
            r[i] = vld1q_s16(block.data() + i * 8);
        const auto pass = [&]<int Shift>(std::integral_constant<int, Shift>)
        {
            for (std::size_t i = 0; i < 8; ++i)
                in[i] = vget_low_s16(r[i]);
            detail::transformFour<Shift, false>(in, left);
            for (std::size_t i = 0; i < 8; ++i)
                in[i] = vget_high_s16(r[i]);
            detail::transformFour<Shift, false>(in, right);
        };
        pass(std::integral_constant<int, kFirst>{});
        for (std::size_t i = 0; i < 8; ++i)
            r[i] = vcombine_s16(left[i], right[i]);
        detail::transposeEight(r);
        pass(std::integral_constant<int, kSecond>{});
    }
    for (std::size_t i = 0; i < 8; ++i)
        vst1q_s16(block.data() + i * 8, vrshrq_n_s16(vcombine_s16(left[i], right[i]), kSecond - 16)); // lint-ok: bits
#else
    (void)few;
    detail::transformColumns<kFirst>(block);
    for (std::size_t y = 0; y < 8; ++y)
        for (std::size_t x = 0; x < y; ++x)
            std::swap(block[y * 8 + x], block[x * 8 + y]);
    detail::transformColumns<kSecond>(block);
#endif
}

// The block as pixels, or added to those there.
inline void putBlock(std::uint8_t* to, std::size_t stride, const VideoBlock& block) noexcept
{
    const auto* from = block.data();
    for (int y = 0; y < 8; ++y, to += stride, from += 8)
#if defined(__ARM_NEON)
        vst1_u8(to, vqmovun_s16(vld1q_s16(from)));
#else
        for (int x = 0; x < 8; ++x)
            to[x] = static_cast<std::uint8_t>(std::clamp<int>(from[x], 0, 255));
#endif
}
inline void addBlock(std::uint8_t* to, std::size_t stride, const VideoBlock& block) noexcept
{
    const auto* from = block.data();
    for (int y = 0; y < 8; ++y, to += stride, from += 8)
#if defined(__ARM_NEON)
        vst1_u8(to, vqmovun_s16(vaddq_s16(vld1q_s16(from), vreinterpretq_s16_u16(vmovl_u8(vld1_u8(to))))));
#else
        for (int x = 0; x < 8; ++x)
            to[x] = static_cast<std::uint8_t>(std::clamp<int>(static_cast<std::int16_t>(from[x] + to[x]), 0, 255));
#endif
}
// The same step, −256 … 256, for the whole block.
inline void addToBlock(std::uint8_t* to, std::size_t stride, int step) noexcept
{
    for (int y = 0; y < 8; ++y, to += stride)
#if defined(__ARM_NEON)
        vst1_u8(to, vqmovun_s16(vaddq_s16(vdupq_n_s16(static_cast<std::int16_t>(step)),
                                          vreinterpretq_s16_u16(vmovl_u8(vld1_u8(to))))));
#else
        for (int x = 0; x < 8; ++x)
            to[x] = static_cast<std::uint8_t>(std::clamp(to[x] + step, 0, 255));
#endif
}

// Copies a square of `Size`, 8 or 16, half a pixel on where asked (the mean of its neighbours, rounded up).
template <int Size>
void copySquare(std::uint8_t* to, const std::uint8_t* from, std::size_t stride, bool halfX, bool halfY) noexcept
{
    for (int y = 0; y < Size; ++y, to += stride, from += stride)
    {
        const auto* below = from + stride;
#if defined(__ARM_NEON)
        for (int x = 0; x < Size; x += 8)
        {
            const auto here = vld1_u8(from + x);
            auto v = here;
            if (halfX && halfY)
                v = vrshrn_n_u16(vaddq_u16(vaddl_u8(here, vld1_u8(from + x + 1)),
                                           vaddl_u8(vld1_u8(below + x), vld1_u8(below + x + 1))),
                                 2);
            else if (halfX)
                v = vrhadd_u8(here, vld1_u8(from + x + 1));
            else if (halfY)
                v = vrhadd_u8(here, vld1_u8(below + x));
            vst1_u8(to + x, v);
        }
#else
        if (! halfX && ! halfY)
            std::memcpy(to, from, Size);
        else if (! halfY)
            for (int x = 0; x < Size; ++x)
                to[x] = static_cast<std::uint8_t>((from[x] + from[x + 1] + 1) >> 1);
        else if (! halfX)
            for (int x = 0; x < Size; ++x)
                to[x] = static_cast<std::uint8_t>((from[x] + below[x] + 1) >> 1);
        else
            for (int x = 0; x < Size; ++x)
                to[x] = static_cast<std::uint8_t>((from[x] + from[x + 1] + below[x] + below[x + 1] + 2) >> 2);
#endif
    }
}
} // namespace base::simd
