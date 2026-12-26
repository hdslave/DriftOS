// Rows of a decoded video picture on their way to pixels: chroma brought to luma's size, luma and chroma to colour, and
// colour to 0xFFRRGGBB with a grain for a 16-bit screen; and a second picture, bent and lit, seen through the first.
// NEON where there is one, else plain C++ with the same results to the bit, but for addLightRow's
// (tests/unit/gui/test_film.cpp).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace base::simd
{
// One row of chroma, `half` values, from the two rows it lies between: three parts of `near`, one of `far`, and the
// same across. `between` holds half + 2 values.
inline void chromaRow(const std::uint8_t* near, const std::uint8_t* far, std::uint16_t* between, std::uint8_t* to,
                      int half) noexcept
{
    auto* column = between + 1;
    int x = 0;
#if defined(__ARM_NEON)
    const auto three = vdup_n_u8(3);
    for (; x + 8 <= half; x += 8)
        vst1q_u16(column + x, vaddw_u8(vmull_u8(vld1_u8(near + x), three), vld1_u8(far + x)));
#endif
    for (; x < half; ++x)
        column[x] = static_cast<std::uint16_t>(near[x] * 3 + far[x]);
    column[-1] = column[0];
    column[half] = column[half - 1];
    x = 0;
#if defined(__ARM_NEON)
    for (; x + 8 <= half; x += 8)
    {
        const auto here = vmulq_n_u16(vld1q_u16(column + x), 3);
        uint8x8x2_t pair;
        pair.val[0] = vrshrn_n_u16(vaddq_u16(here, vld1q_u16(column + x - 1)), 4);
        pair.val[1] = vrshrn_n_u16(vaddq_u16(here, vld1q_u16(column + x + 1)), 4);
        vst2_u8(to + 2 * x, pair);
    }
#endif
    for (; x < half; ++x)
    {
        to[2 * x] = static_cast<std::uint8_t>((column[x] * 3 + column[x - 1] + 8) >> 4);
        to[2 * x + 1] = static_cast<std::uint8_t>((column[x] * 3 + column[x + 1] + 8) >> 4);
    }
}

// The same in 1/16 of a value, for what is measured and not seen.
inline void chromaRowFine(const std::uint8_t* near, const std::uint8_t* far, std::uint16_t* between, std::uint16_t* to,
                          int half) noexcept
{
    auto* column = between + 1;
    int x = 0;
#if defined(__ARM_NEON)
    const auto three = vdup_n_u8(3);
    for (; x + 8 <= half; x += 8)
        vst1q_u16(column + x, vaddw_u8(vmull_u8(vld1_u8(near + x), three), vld1_u8(far + x)));
#endif
    for (; x < half; ++x)
        column[x] = static_cast<std::uint16_t>(near[x] * 3 + far[x]);
    column[-1] = column[0];
    column[half] = column[half - 1];
    x = 0;
#if defined(__ARM_NEON)
    for (; x + 8 <= half; x += 8)
    {
        const auto here = vmulq_n_u16(vld1q_u16(column + x), 3);
        vst2q_u16(to + 2 * x, (uint16x8x2_t{{vaddq_u16(here, vld1q_u16(column + x - 1)),
                                             vaddq_u16(here, vld1q_u16(column + x + 1))}}));
    }
#endif
    for (; x < half; ++x)
    {
        to[2 * x] = static_cast<std::uint16_t>(column[x] * 3 + column[x - 1]);
        to[2 * x + 1] = static_cast<std::uint16_t>(column[x] * 3 + column[x + 1]);
    }
}

// Where a row of a picture is seen from, in 1/16 pixels.
struct BentRow
{
    const std::uint32_t* picture; // stride × height pixels, 0xXXRRGGBB
    int stride, height, y;
    const std::uint16_t* right; // of chromaRowFine: 128 is no way at all
    const std::uint16_t* down;
    int reach; // how far one more of those is, in 1/32768 of 1/16 pixel
};
// The row's pixels first … last (multiples of 8), each the mean of the four round the place it is seen at, as bright as
// `bright` says: `whole` as they are, 0 not at all.
inline void bentRow(const BentRow& row, const std::uint8_t* bright, std::uint8_t* r, std::uint8_t* g, std::uint8_t* b,
                    int first, int last) noexcept
{
    constexpr int kMiddle = 128 * 16, kSixteenth = 16; // lint-ok: sixteenths
    constexpr int kGain = 193;                         // makes 170 of `bright` 128, which is once
    const int farRight = (row.stride - 1) * kSixteenth, farDown = (row.height - 1) * kSixteenth;
    for (int x = first; x < last; x += 8)
    {
        std::uint32_t any[2];
        std::memcpy(any, bright + x, sizeof any);
        if (((any[0] | any[1]) & 0xFEFEFEFEu) == 0)
        {
            std::memset(r + x, 0, 8);
            std::memset(g + x, 0, 8);
            std::memset(b + x, 0, 8);
            continue;
        }
#if defined(__ARM_NEON)
        static constexpr std::array<std::int16_t, 8> kStep{0, 16, 32, 48, 64, 80, 96, 112}; // lint-ok: sixteenths
        const auto middle = vdupq_n_s16(kMiddle), zero = vdupq_n_s16(0);
        const auto place = [&](const std::uint16_t* way, int16x8_t from, int most)
        {
            const auto d = vsubq_s16(vreinterpretq_s16_u16(vld1q_u16(way + x)), middle);
            const auto at = vaddq_s16(from, vqrdmulhq_n_s16(d, static_cast<std::int16_t>(row.reach)));
            return vreinterpretq_u16_s16(vminq_s16(vmaxq_s16(at, zero), vdupq_n_s16(static_cast<std::int16_t>(most))));
        };
        const auto px =
            place(row.right, vaddq_s16(vdupq_n_s16(static_cast<std::int16_t>(x * kSixteenth)), vld1q_s16(kStep.data())),
                  farRight);
        const auto py = place(row.down, vdupq_n_s16(static_cast<std::int16_t>(row.y * kSixteenth)), farDown);
        // On the last column and row the four pixels are those before it, all the weight on the last.
        const auto stride = static_cast<std::uint16_t>(row.stride);
        const auto ix = vminq_u16(vshrq_n_u16(px, 4), vdupq_n_u16(static_cast<std::uint16_t>(row.stride - 2))),
                   iy = vminq_u16(vshrq_n_u16(py, 4), vdupq_n_u16(static_cast<std::uint16_t>(row.height - 2)));
        alignas(16) std::array<std::uint32_t, 8> at;
        vst1q_u32(at.data(), vmlal_n_u16(vmovl_u16(vget_low_u16(ix)), vget_low_u16(iy), stride));
        vst1q_u32(at.data() + 4, vmlal_n_u16(vmovl_u16(vget_high_u16(ix)), vget_high_u16(iy), stride));
        alignas(16) std::array<std::uint16_t, 8> fx;
        alignas(8) std::array<std::uint8_t, 8> fy;
        vst1q_u16(fx.data(), vsubq_u16(px, vshlq_n_u16(ix, 4)));
        vst1_u8(fy.data(), vmovn_u16(vsubq_u16(py, vshlq_n_u16(iy, 4))));
        const auto sixteen8 = vdup_n_u8(kSixteenth);
        const auto sixteen = vdup_n_u16(kSixteenth);
        const auto seen = [&](std::size_t i)
        {
            const auto* top = row.picture + at[i];
            const auto low = vld1_dup_u8(&fy[i]);
            const auto v = vmlal_u8(vmull_u8(vreinterpret_u8_u32(vld1_u32(top)), vsub_u8(sixteen8, low)),
                                    vreinterpret_u8_u32(vld1_u32(top + row.stride)), low);
            const auto across = vld1_dup_u16(&fx[i]);
            return vmla_u16(vmul_u16(vget_low_u16(v), vsub_u16(sixteen, across)), vget_high_u16(v), across);
        };
        const auto pair = [&](std::size_t i) { return vrshrn_n_u16(vcombine_u16(seen(i), seen(i + 1)), 8); };
        const auto p0 = pair(0), p1 = pair(2), p2 = pair(4), p3 = pair(6); // lint-ok: the last two of eight
        // b0 g0 r0 . b1 g1 r1 . … to a row of each.
        const auto a = vuzp_u8(p0, p1), c = vuzp_u8(p2, p3); // b r …  and  g . …
        const auto br = vuzp_u8(a.val[0], c.val[0]), gx = vuzp_u8(a.val[1], c.val[1]);
        const auto shown = vld1_u8(bright + x);
        const auto gain = vand_u8(vrshrn_n_u16(vmull_u8(shown, vdup_n_u8(kGain)), 8), vcge_u8(shown, vdup_n_u8(2)));
        vst1_u8(b + x, vqrshrn_n_u16(vmull_u8(br.val[0], gain), 7));
        vst1_u8(r + x, vqrshrn_n_u16(vmull_u8(br.val[1], gain), 7));
        vst1_u8(g + x, vqrshrn_n_u16(vmull_u8(gx.val[0], gain), 7));
#else
        for (int i = x; i < x + 8; ++i)
        {
            const auto place = [&row, i](const std::uint16_t* way, int from, int most)
            { return std::clamp(from + (((way[i] - kMiddle) * row.reach + (1 << 14)) >> 15), 0, most); };
            const int px = place(row.right, i * kSixteenth, farRight),
                      py = place(row.down, row.y * kSixteenth, farDown);
            const int ix = std::min(px >> 4, row.stride - 2), iy = std::min(py >> 4, row.height - 2);
            const auto* top = row.picture + static_cast<std::ptrdiff_t>(iy) * row.stride + ix;
            const auto* below = top + row.stride;
            const int fx = px - ix * kSixteenth, fy = py - iy * kSixteenth;
            const int gain = bright[i] < 2 ? 0 : (bright[i] * kGain + 128) >> 8;
            const auto seen = [&](int shift)
            {
                const auto of = [shift](std::uint32_t p) { return static_cast<int>(p >> shift & 0xFFu); };
                const int left = of(top[0]) * (kSixteenth - fy) + of(below[0]) * fy;
                const int right = of(top[1]) * (kSixteenth - fy) + of(below[1]) * fy;
                const int mean = (left * (kSixteenth - fx) + right * fx + 128) >> 8;
                return static_cast<std::uint8_t>(std::min((mean * gain + 64) >> 7, 255));
            };
            r[i] = seen(16); // lint-ok: bits
            g[i] = seen(8);
            b[i] = seen(0);
        }
#endif
    }
}

// Adds light to light: both rows hold what a screen is given, whose brightness goes with a power of that, about the
// square. (The root of the squares' sum comes out a little brighter than a screen's true curve; a part of the darker
// one taken off again makes it that to 3 of 255.) NEON's root and the other may round apart, by one at most.
inline void addLightRow(std::uint8_t* to, const std::uint8_t* light, int first, int last) noexcept
{
    for (int x = first; x < last; x += 8)
    {
        std::uint32_t any[2];
        std::memcpy(any, to + x, sizeof any);
        if ((any[0] | any[1]) == 0)
        {
            std::memcpy(to + x, light + x, 8);
            continue;
        }
        std::memcpy(any, light + x, sizeof any);
        if ((any[0] | any[1]) == 0)
            continue;
#if defined(__ARM_NEON)
        const auto a = vld1_u8(to + x), b = vld1_u8(light + x);
        const auto a2 = vmull_u8(a, a), b2 = vmull_u8(b, b);
        const auto root = [](uint32x4_t sum) // in 1/16
        {
            const auto v = vaddq_f32(vcvtq_f32_u32(sum), vdupq_n_f32(0.01f));
            auto e = vrsqrteq_f32(v);
            e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(v, e), e));
            return vmovn_u32(vcvtq_n_u32_f32(vmulq_f32(v, e), 4));
        };
        const auto sum = vcombine_u16(root(vaddl_u16(vget_low_u16(a2), vget_low_u16(b2))),
                                      root(vaddl_u16(vget_high_u16(a2), vget_high_u16(b2))));
        const auto less = vshrq_n_u16(vmull_u8(vmin_u8(a, b), vdup_n_u8(3)), 2);
        vst1_u8(to + x, vqrshrn_n_u16(vsubq_u16(sum, less), 4));
#else
        for (int i = x; i < x + 8; ++i)
        {
            const int a = to[i], b = light[i];
            const int sum = static_cast<int>(std::sqrt(static_cast<float>(a * a + b * b) + 0.01f) * 16.0f);
            to[i] = static_cast<std::uint8_t>(std::min((sum - (std::min(a, b) * 3 >> 2) + 8) >> 4, 255));
        }
#endif
    }
}

// Full-range BT.601, its factors in 1/64.
inline void colourRow(const std::uint8_t* y, const std::uint8_t* cb, const std::uint8_t* cr, std::uint8_t* r,
                      std::uint8_t* g, std::uint8_t* b, int width) noexcept
{
    constexpr int kRedCr = 90, kGreenCb = 22, kGreenCr = 46, kBlueCb = 113;
    int x = 0;
#if defined(__ARM_NEON)
    const auto middle = vdupq_n_s16(128);
    for (; x + 8 <= width; x += 8)
    {
        const auto luma = vreinterpretq_s16_u16(vshll_n_u8(vld1_u8(y + x), 6));
        const auto u = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(cb + x))), middle);
        const auto v = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(cr + x))), middle);
        vst1_u8(r + x, vqrshrun_n_s16(vaddq_s16(luma, vmulq_n_s16(v, kRedCr)), 6));
        vst1_u8(g + x, vqrshrun_n_s16(vsubq_s16(luma, vmlaq_n_s16(vmulq_n_s16(u, kGreenCb), v, kGreenCr)), 6));
        vst1_u8(b + x, vqrshrun_n_s16(vaddq_s16(luma, vmulq_n_s16(u, kBlueCb)), 6));
    }
#endif
    const auto clip = [](int v) { return static_cast<std::uint8_t>(std::clamp(v >> 6, 0, 255)); };
    for (; x < width; ++x)
    {
        const int luma = y[x] * 64 + 32, u = cb[x] - 128, v = cr[x] - 128;
        r[x] = clip(luma + v * kRedCr);
        g[x] = clip(luma - u * kGreenCb - v * kGreenCr);
        b[x] = clip(luma + u * kBlueCb);
    }
}

inline void pixelRow(const std::uint8_t* r, const std::uint8_t* g, const std::uint8_t* b, std::uint32_t* out,
                     int width) noexcept
{
    int x = 0;
#if defined(__ARM_NEON)
    for (; x + 8 <= width; x += 8)
        vst4_u8(reinterpret_cast<std::uint8_t*>(out + x),
                (uint8x8x4_t{{vld1_u8(b + x), vld1_u8(g + x), vld1_u8(r + x), vdup_n_u8(255)}}));
#endif
    for (; x < width; ++x)
        out[x] = 0xFF000000u | static_cast<std::uint32_t>(r[x] << 16 | g[x] << 8 | b[x]);
}

constexpr int over255(int n) noexcept // n / 255, for 0 … 65534
{
    return (n + 1 + (n >> 8)) >> 8;
}
// The byte a screen makes of 5 or 6 bits.
constexpr int widen5(int v) noexcept
{
    return v << 3 | v >> 2;
}
constexpr int widen6(int v) noexcept
{
    return v << 2 | v >> 4;
}

// The same on a screen with 5, 6 and 5 bits a colour: every value goes to the step below or above it, as its grain
// (0 … 254 of a step) decides. The grain rows repeat every `period` values, a multiple of 8, and are at least that
// long.
inline void pixelRow565(const std::uint8_t* r, const std::uint8_t* g, const std::uint8_t* b, const std::uint8_t* grainR,
                        const std::uint8_t* grainG, const std::uint8_t* grainB, int period, std::uint32_t* out,
                        int width) noexcept
{
    int x = 0, k = 0;
#if defined(__ARM_NEON)
    const auto over = [](uint16x8_t n) { return vshrn_n_u16(vsraq_n_u16(vaddq_u16(n, vdupq_n_u16(1)), n, 8), 8); };
    const auto five = vdup_n_u8(31), six = vdup_n_u8(63);
    for (; x + 8 <= width; x += 8, k = k + 8 == period ? 0 : k + 8)
    {
        const auto red = over(vaddw_u8(vmull_u8(vld1_u8(r + x), five), vld1_u8(grainR + k)));
        const auto green = over(vaddw_u8(vmull_u8(vld1_u8(g + x), six), vld1_u8(grainG + k)));
        const auto blue = over(vaddw_u8(vmull_u8(vld1_u8(b + x), five), vld1_u8(grainB + k)));
        vst4_u8(reinterpret_cast<std::uint8_t*>(out + x),
                (uint8x8x4_t{{vorr_u8(vshl_n_u8(blue, 3), vshr_n_u8(blue, 2)),
                              vorr_u8(vshl_n_u8(green, 2), vshr_n_u8(green, 4)),
                              vorr_u8(vshl_n_u8(red, 3), vshr_n_u8(red, 2)), vdup_n_u8(255)}}));
    }
#endif
    for (; x < width; ++x, k = k + 1 == period ? 0 : k + 1)
        out[x] = 0xFF000000u | static_cast<std::uint32_t>(widen5(over255(r[x] * 31 + grainR[k])) << 16 |
                                                          widen6(over255(g[x] * 63 + grainG[k])) << 8 |
                                                          widen5(over255(b[x] * 31 + grainB[k])));
}
} // namespace base::simd
