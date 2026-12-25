#include "gui/screens/mixer/ScopeCurve.h"

#include "base/simd/F32x4.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace gui::screens
{
namespace
{
// The weights of samples i − 7 … i and i + 8 … i + 1 for a step's way as a polynomial (solve()): of their sums for its
// level and its square, and of their differences for its slope and its cube. The time goes from −1 to 1 over the step.
// The least of the largest error over 0 … 16 kHz at 44.1 kHz.
alignas(16) constexpr float kWays[ScopeCurve::kTaps / 2][4] = {
    {-0.00072881f, -0.00003780f, 0.00088727f, 0.00004397f}, {0.00338483f, 0.00022318f, -0.00411448f, -0.00026384f},
    {-0.00986720f, -0.00081040f, 0.01196872f, 0.00096430f}, {0.02301419f, 0.00239658f, -0.02781878f, -0.00285321f},
    {-0.04722340f, -0.00649515f, 0.05669689f, 0.00770392f}, {0.09189263f, 0.01802777f, -0.10852299f, -0.02110629f},
    {-0.18903182f, -0.06257580f, 0.20979603f, 0.06912878f}, {0.62855958f, 0.62806553f, -0.13889267f, -0.13794037f},
};
using base::simd::F32x4;
using base::simd::I32x4;
using base::simd::M32x4;
using base::simd::inverse;
using base::simd::oneOverRoot;
using base::simd::plusLane;
using base::simd::storeInTurn;

// The weights of samples i − 7 … i + 8 for the ends of a step's lines: a row for each between its samples, the step in
// 2, then 4, 8 and 16.
struct Weights
{
    static constexpr std::size_t first(int parts) noexcept // of a step's rows: after 1 + 3 + 7 …
    {
        return static_cast<std::size_t>(parts - 1 - std::countr_zero(static_cast<unsigned>(parts)));
    }
    alignas(16) float row[1 + 3 + 7 + 15][ScopeCurve::kTaps];
    // On the way itself, for a sample and its mirror together: halfway, and the half sum and half difference of the two
    // quarters.
    float halfway[ScopeCurve::kTaps / 2], both[ScopeCurve::kTaps / 2], apart[ScopeCurve::kTaps / 2];
    // And in sixteenths of a step from a sample on: there, and what the next sixteenth has more.
    struct Along
    {
        alignas(16) float here[ScopeCurve::kTaps], more[ScopeCurve::kTaps];
        // How far the way bends there, over a step, from samples i − 3 … i + 4: what lies outside of it is more.
        alignas(16) float out[ScopeCurve::kTaps / 2];
    } along[ScopeCurve::kParts];
};
constexpr Weights kWeights = [] {
    // Places on the way itself, in sixteenths of a step: the least of the largest error over 0 … 16 kHz at 44.1 kHz,
    // under 0.05 % of a tone, with a level and a slope exact. The other half mirrors these.
    constexpr float half[ScopeCurve::kParts / 2][ScopeCurve::kTaps] = {
        {-0.00023847f, 0.00090808f, -0.00241512f, 0.00543440f, -0.01109275f, 0.02238525f, -0.05290102f, 0.99077557f,
         0.06609810f, -0.02906592f, 0.01577087f, -0.00866902f, 0.00450071f, -0.00207685f, 0.00080218f, -0.00021601f},
        {-0.00046315f, 0.00176016f, -0.00467098f, 0.01047737f, -0.02127832f, 0.04252302f, -0.09777317f, 0.96936228f,
         0.13856368f, -0.05876038f, 0.03152183f, -0.01723034f, 0.00891535f, -0.00410458f, 0.00158275f, -0.00042552f},
        {-0.00066604f, 0.00252629f, -0.00668962f, 0.01495940f, -0.03023228f, 0.05985829f, -0.13420858f, 0.93626388f,
         0.21616925f, -0.08805022f, 0.04666968f, -0.02536255f, 0.01307762f, -0.00600679f, 0.00231231f, -0.00062064f},
        {-0.00084009f, 0.00318029f, -0.00840368f, 0.01873635f, -0.03768639f, 0.07395926f, -0.16201650f, 0.89222986f,
         0.29752924f, -0.11585287f, 0.06062981f, -0.03275079f, 0.01682691f, -0.00771041f, 0.00296297f, -0.00079396f},
        {-0.00097938f, 0.00370061f, -0.00975842f, 0.02169355f, -0.04343505f, 0.08452357f, -0.18122056f, 0.83823584f,
         0.38113089f, -0.14106512f, 0.07283564f, -0.03909785f, 0.02001411f, -0.00914838f, 0.00350933f, -0.00093878f},
        {-0.00107939f, 0.00407092f, -0.01071326f, 0.02374873f, -0.04733958f, 0.09138071f, -0.19205071f, 0.77545907f,
         0.46536873f, -0.16259343f, 0.08275813f, -0.04413495f, 0.02250705f, -0.01026209f, 0.00392942f, -0.00104935f},
        {-0.00113707f, 0.00428061f, -0.01124287f, 0.02485385f, -0.04933024f, 0.09449049f, -0.19493008f, 0.70524884f,
         0.54858186f, -0.17938477f, 0.08992486f, -0.04763183f, 0.02419553f, -0.01100361f, 0.00420557f, -0.00112114f},
        {-0.00115094f, 0.00432504f, -0.01133762f, 0.02499574f, -0.04940592f, 0.09393794f, -0.19045732f, 0.62909307f,
         0.62909309f, -0.19045732f, 0.09393794f, -0.04940592f, 0.02499574f, -0.01133762f, 0.00432504f, -0.00115094f},
    };
    const auto whole = [&](int p, int t) { // of the place p / 16
        return p <= ScopeCurve::kParts / 2 ? half[p - 1][t]
                                           : half[ScopeCurve::kParts - p - 1][ScopeCurve::kTaps - 1 - t];
    };
    Weights w {};
    for (int t = 0; t < ScopeCurve::kTaps / 2; ++t)
    {
        constexpr int quarter = ScopeCurve::kParts / 4;
        w.halfway[t] = whole(2 * quarter, t);
        w.both[t] = 0.5f * (whole(quarter, t) + whole(3 * quarter, t));
        w.apart[t] = 0.5f * (whole(quarter, t) - whole(3 * quarter, t));
    }
    const auto any = [&](int p, int t) { // the samples themselves as well
        const int sample = ScopeCurve::kTaps / 2 - (p == 0 ? 1 : 0);
        return p == 0 || p == ScopeCurve::kParts ? (t == sample ? 1.0f : 0.0f) : whole(p, t);
    };
    for (int p = 0; p < ScopeCurve::kParts; ++p)
        for (int t = 0; t < ScopeCurve::kTaps; ++t)
        {
            w.along[p].here[t] = any(p, t);
            w.along[p].more[t] = any(p + 1, t) - any(p, t);
        }
    // The same for the bend, less the way's second derivative, from the sample itself on: within a tenth of it at any
    // place, up to 16 kHz.
    constexpr float bend[ScopeCurve::kParts / 2 + 1][ScopeCurve::kTaps / 2] = {
        {-0.042924f, 0.286631f, -1.768098f, 3.049594f, -1.772532f, 0.302951f, -0.065511f, 0.009889f},
        {-0.069284f, 0.401812f, -1.896740f, 2.977634f, -1.523263f, 0.099182f, 0.018711f, -0.008051f},
        {-0.089708f, 0.488968f, -1.966450f, 2.834646f, -1.220589f, -0.132265f, 0.114109f, -0.028712f},
        {-0.106089f, 0.555453f, -1.990608f, 2.637893f, -0.884184f, -0.372669f, 0.209256f, -0.049053f},
        {-0.118191f, 0.600840f, -1.970422f, 2.392120f, -0.520997f, -0.616096f, 0.301110f, -0.068364f},
        {-0.125872f, 0.625126f, -1.907928f, 2.102966f, -0.138527f, -0.856515f, 0.386735f, -0.085985f},
        {-0.129108f, 0.628802f, -1.806019f, 1.776917f, 0.255258f, -1.087844f, 0.463287f, -0.101293f},
        {-0.127999f, 0.612839f, -1.668382f, 1.421176f, 0.652076f, -1.304074f, 0.528082f, -0.113719f},
        {-0.122761f, 0.578658f, -1.499405f, 1.043509f, 1.043509f, -1.499405f, 0.578658f, -0.122761f},
    };
    for (int p = 0; p < ScopeCurve::kParts; ++p)
        for (int t = 0; t < ScopeCurve::kTaps / 2; ++t)
            w.along[p].out[t] =
                p <= ScopeCurve::kParts / 2 ? bend[p][t] : bend[ScopeCurve::kParts - p][ScopeCurve::kTaps / 2 - 1 - t];
    for (int parts = 2; parts <= ScopeCurve::kParts; parts *= 2)
        for (int k = 1; k < parts; ++k)
        {
            auto& row = w.row[Weights::first(parts) + static_cast<std::size_t>(k) - 1];
            for (int t = 0; t < ScopeCurve::kTaps; ++t)
                row[t] = whole(k * (ScopeCurve::kParts / parts), t);
            // Outside the bend by a sixteenth of it: less the second differences at samples i and i + 1, shared by k.
            const float out = 1.0f / static_cast<float>(16 * parts * parts);
            const float to = out * static_cast<float>(k) / static_cast<float>(parts), from = out - to;
            float* at = row + ScopeCurve::kTaps / 2 - 1; // sample i's
            at[-1] -= from;
            at[0] += 2 * from - to;
            at[1] += 2 * to - from;
            at[2] -= to;
        }
    return w;
}();

// A corner: a bend of 2 pixels or more with less than a fifth of it at the two samples on either side, or at the two on
// either side of it and one neighbour (a corner or a jump that falls between two samples bends at both). Squared.
constexpr float kSharp = 4.0f, kQuiet = 0.04f;
// Of a drawn figure (two traces) also a few in a row, when it is quite straight before and after them: less than a
// twentieth of it at two samples on one side and one on the other. So a quick jump has them, that begins and ends
// between samples, and so do small letters. (A tone of a quarter of the rate has one on either side.) Squared.
constexpr float kStill = 0.0025f;
constexpr int kInRow = 4; // that many at most; and as far from one its rule looks
// The samples a step's taps reach over, from its first one. (Past a corner at the outermost two all used agree.)
constexpr int kReachFirst = -6, kReachLast = 7;
static_assert(kReachFirst - kInRow - 1 >= -ScopeCurve::kBefore && kReachLast + kInRow + 1 <= ScopeCurve::kAfter);
} // namespace

namespace
{
// `held` samples of the ring from the one at `at` on, in pixels, and three times the last.
void take(const ScopeCurve::Axis& axis, std::uint32_t mask, std::uint32_t at, int held, float* to) noexcept
{
    const auto zero = F32x4::splat(axis.zero), scale = F32x4::splat(axis.scale);
    const auto far = F32x4::splat(Spot::kFar);
    const auto most = bitsOf(F32x4::splat(1e6f));
    const auto pixels = [&](F32x4 s) {
        const auto p = mulAdd(s, scale, zero);
        // No number, or no signal's: silence. (As whole numbers, which every vector unit compares four at a time.)
        return clamp(select(lessThan(bitsOf(abs(p)), most), p, zero), zero - far, far);
    };
    at &= mask;
    for (int done = 0; done < held; at = 0)
    {
        const int run = std::min(held - done, static_cast<int>(mask + 1u - at));
        const float* from = axis.samples + at;
        int i = 0;
        for (; i + 4 <= run; i += 4)
            pixels(F32x4::load(from + i)).store(to + done + i);
        for (; i < run; ++i)
            to[done + i] = pixels(F32x4::splat(from[i])).lane(0);
        done += run;
    }
    std::fill_n(to + held, 3, to[held - 1]);
}

// Of four samples in a row: one that bends enough for a corner, and quiet ones where one has them. isCorner() decides.
bool maybeCorners(const float* b, bool flat) noexcept
{
    const auto bend = F32x4::load(b), quiet = bend * F32x4::splat(kQuiet);
    const auto before2 = F32x4::load(b - 2), after2 = F32x4::load(b + 2);
    const auto far = max(before2, after2); // quiet at every corner with two on either side
    const auto before = F32x4::load(b - 1), after = F32x4::load(b + 1);
    const auto before3 = F32x4::load(b - 3), after3 = F32x4::load(b + 3);
    const auto alone = max(before, after), first = max(before, after3), second = max(after, before3);
    // None is below zero: as whole numbers they are in the same order.
    auto quieter = lessThan(bitsOf(max(far, min(alone, min(first, second)))), bitsOf(quiet));
    if (! flat) // one on either side that is, at least
    {
        const auto left = min(min(before, before2), min(before3, F32x4::load(b - kInRow)));
        const auto right = min(min(after, after2), min(after3, F32x4::load(b + kInRow)));
        quieter = quieter | lessThan(bitsOf(max(left, right)), bitsOf(bend * F32x4::splat(kStill)));
    }
    return any(lessThan(bitsOf(F32x4::splat(kSharp / 4)), bitsOf(bend)) & quieter);
}
} // namespace

void ScopeCurve::load(const Axis& x, const Axis& y, std::uint32_t mask, std::uint32_t first, int count) noexcept
{
    count = std::clamp(count, 0, kBlock);
    flat_ = false;
    take(x, mask, first - kBefore, kBefore + count + kAfter, x_.data());
    take(y, mask, first - kBefore, kBefore + count + kAfter, y_.data());
    find(count);
    measure(count);
    solved_.fill(false);
}

void ScopeCurve::load(const Axis& x, std::uint32_t mask, std::uint32_t first, int count) noexcept
{
    count = std::clamp(count, 0, kBlock);
    if (! flat_)
    {
        y_.fill(0.0f);
        bendY_.fill(0.0f);
        flat_ = true;
    }
    take(x, mask, first - kBefore, kBefore + count + kAfter, x_.data());
    find(count);
}

void ScopeCurve::find(int count) noexcept
{
    const int held = kBefore + count + kAfter;
    const auto bends = [](const float* p, float* to) {
        const auto middle = F32x4::load(p);
        const auto d = F32x4::load(p - 1) + F32x4::load(p + 1) - (middle + middle);
        d.store(to);
        return d * d;
    };
    auto most = F32x4::zero();
    for (int i = 1; i < held - 1; i += 4)
    {
        auto b = bends(x_.data() + i, bendX_.data() + i);
        if (! flat_)
            b = b + bends(y_.data() + i, bendY_.data() + i);
        b.store(bend_.data() + i);
        most = max(most, b);
    }

    if (corners_)
    {
        corner_.fill(0);
        near_.fill(0);
    }
    corners_ = false;
    if (horizontalMax(most) > kSharp / 4)
        for (int i = kReachFirst, last = count + kReachLast; i < last; i += 4)
            if (maybeCorners(bend_.data() + place(i), flat_))
                for (int k = i; k < std::min(i + 4, last); ++k)
                    if (isCorner(k))
                        mark(k);
    if (! corners_)
        return;
    // Before a corner's cut marks it as more: the steps that reach over it.
    for (int i = kReachFirst - 1; i <= count + kReachLast; ++i)
        if (corner(i))
            for (int k = std::max(i - kReachLast - 1, -kBefore), last = std::min(i - kReachFirst + 1, count + 1);
                 k <= last; ++k)
                near_[place(k)] |= k >= i - kReachLast && k <= i - kReachFirst ? kBeside | kNear : kBeside;
    for (int i = 0; i < count; ++i)
    {
        if (! corner(i) || ! corner(i + 1))
            continue;
        // Three in a row are a jump from between two samples to between the next two: it leaves in the first of these
        // steps and arrives in the second.
        const auto jump = [this](int first) {
            return ! corner(first - 1) && corner(first + 2) && ! corner(first + 3);
        };
        if (! flat_ && jump(i))
            corner_[place(i)] = kLeaves;
        else if (! flat_ && corner(i - 1) && jump(i - 1))
            corner_[place(i)] = kArrives;
        else if (meets(i))
            corner_[place(i)] = kCut;
    }
}

float ScopeCurve::missed(int from, int count) const noexcept
{
    // Halfway between two samples of a tone the cubic is off by 3/128 of the fourth difference there.
    auto most = F32x4::zero();
    const float* bend = bendX_.data() + place(from);
    for (int i = 0; i <= count + 1; i += 4)
    {
        const auto middle = F32x4::load(bend + i);
        most = max(most, abs(F32x4::load(bend + i - 1) + F32x4::load(bend + i + 1) - (middle + middle)));
    }
    return horizontalMax(most) * (3.0f / 128.0f);
}

namespace
{
// Four steps in a row from the sample at `x`: that one, and the way a quarter, half and three quarters on. Of two parts
// the quarters are not worked out, of one only the samples count.
struct Rows
{
    F32x4 here, quarter = F32x4::zero(), half = quarter, last = quarter;
};
APP_ALWAYS_INLINE Rows rowsOf(const float* x, int parts) noexcept
{
    Rows r {F32x4::load(x)};
    if (parts == 1)
        return r;
    auto even = F32x4::zero(), odd = even;
    for (int t = 0; t < ScopeCurve::kTaps / 2; ++t)
    {
        const auto a = F32x4::load(x - 7 + t), b = F32x4::load(x + 8 - t), sum = a + b;
        r.half = mulAdd(sum, F32x4::splat(kWeights.halfway[t]), r.half);
        if (parts == 2)
            continue;
        even = mulAdd(sum, F32x4::splat(kWeights.both[t]), even);
        odd = mulAdd(a - b, F32x4::splat(kWeights.apart[t]), odd);
    }
    r.quarter = even + odd;
    r.last = even - odd;
    return r;
}
// 1 / x within 0.4 %, by one step of Newton's from a guess at its bits.
APP_ALWAYS_INLINE F32x4 inverted(F32x4 x) noexcept
{
    const auto guess = fromBits(minusWrapped(I32x4::splat(0x7EF311C7), bitsOf(x))); // either sign
    return guess * (F32x4::splat(2.0f) - x * guess);
}
// The top or the bottom of the parabola through three points, where the middle one is the furthest of them; else the
// middle one. `later`: it comes after that one.
struct Turn
{
    F32x4 value;
    M32x4 later;
};
APP_ALWAYS_INLINE Turn turnOf(F32x4 before, F32x4 middle, F32x4 after) noexcept
{
    const auto rise = after - before, bend = before + after - (middle + middle);
    const auto way = rise * inverted(bend);
    const auto turns = lessThan(bitsOf(abs(rise)), bitsOf(abs(bend)));
    return {select(turns, middle - rise * way * F32x4::splat(0.125f), middle), lessThan(bitsOf(way), I32x4::splat(0))};
}
} // namespace

void ScopeCurve::halfway(int step, float* x, float* y) const noexcept
{
    const auto level = [](const float* p) {
        auto sum = F32x4::zero();
        for (int t = 0; t < kTaps / 2; ++t)
            sum = plusLane<0>(sum, F32x4::load(p - 7 + t) + F32x4::load(p + 8 - t), F32x4::load(kWays[t]));
        return sum;
    };
    level(x_.data() + place(step)).store(x);
    level(y_.data() + place(step)).store(y);
}

const float* ScopeCurve::dense(int from, int count, int parts,
                               std::array<float, static_cast<std::size_t>(kPoints)>& to) const noexcept
{
    // Four steps at a time, from the one before the first to the one after the last.
    for (int i = -1; i <= count; i += 4)
    {
        auto r = rowsOf(x_.data() + place(from + i), parts);
        float* out = to.data() + (i + 1) * parts;
        if (parts == 2)
        {
            // Only the first two of each row count: the next row goes over the rest.
            transpose4(r.here, r.half, r.quarter, r.last);
            r.here.store(out);
            r.half.store(out + 2);
            r.quarter.store(out + 4);
            r.last.store(out + 6);
            continue;
        }
        transpose4(r.here, r.quarter, r.half, r.last);
        r.here.store(out);
        r.quarter.store(out + 4);
        r.half.store(out + 8);
        r.last.store(out + 12);
    }
    return to.data() + parts;
}

void ScopeCurve::between(const float* x, const int* steps, const float* t, float* values) noexcept
{
    // Straight on between two sixteenths.
    const auto at = F32x4::load(t) * F32x4::splat(static_cast<float>(kParts));
    const auto part = truncToInt(at);
    std::array<int, 4> parts;
    std::array<float, 4> rest;
    part.store(parts.data());
    (at - toFloat(part)).store(rest.data());
    std::array<F32x4, 4> sums;
    for (std::size_t k = 0; k < 4; ++k)
    {
        const auto& w = kWeights.along[parts[k]];
        const auto on = F32x4::splat(rest[k]);
        const float* from = x + steps[k] - 7;
        sums[k] = F32x4::zero();
        for (int i = 0; i < kTaps; i += 4)
        {
            const auto weights = mulAdd(F32x4::load(w.more + i), on, F32x4::load(w.here + i));
            sums[k] = mulAdd(weights, F32x4::load(from + i), sums[k]);
        }
    }
    transpose4(sums[0], sums[1], sums[2], sums[3]);
    ((sums[0] + sums[1]) + (sums[2] + sums[3])).store(values);
}

void ScopeCurve::spans(int from, int count, int parts, float one, float* low, float* high) const noexcept
{
    // From the step before the first on. A turn next to a sample belongs to the step it is in, which may be the one
    // before: that one takes it from `ends`, where sample n's is at n + 1. The last point of step n is at n + 2.
    std::array<float, static_cast<std::size_t>(kBlock) + 8> lows, highs, ends, lasts;
    lasts[0] = 0.0f; // before the step before the first: not asked for
    for (int i = -1; i <= count; i += 4)
    {
        const float* x = x_.data() + place(from + i);
        const auto r = rowsOf(x, parts);
        const auto next = F32x4::load(x + 1);
        const auto at = static_cast<std::size_t>(i + 1);
        (parts == 1 ? r.here : parts == 2 ? r.half : r.last).store(lasts.data() + at + 1);
        const auto turn = turnOf(F32x4::load(lasts.data() + at), r.here,
                                 parts == 1 ? next : parts == 2 ? r.half : r.quarter);
        select(turn.later, r.here, turn.value).store(ends.data() + at);
        const auto later = select(turn.later, turn.value, r.here);
        auto l = min(r.here, later), h = max(r.here, later);
        const auto take = [&](F32x4 before, F32x4 middle, F32x4 after) {
            const auto v = turnOf(before, middle, after).value;
            l = min(l, min(middle, v));
            h = max(h, max(middle, v));
        };
        if (parts == 2)
            take(r.here, r.half, next);
        else if (parts == 4)
        {
            take(r.here, r.quarter, r.half);
            take(r.quarter, r.half, r.last);
            take(r.half, r.last, next);
        }
        l.store(lows.data() + at);
        h.store(highs.data() + at);
    }
    const auto unit = F32x4::splat(one);
    for (int i = 0; i < count; i += 4)
    {
        const auto at = static_cast<std::size_t>(i + 1);
        const auto next = F32x4::load(x_.data() + place(from + i + 1)), end = F32x4::load(ends.data() + at + 1);
        (min(F32x4::load(lows.data() + at), min(next, end)) * unit).store(low + i);
        (max(F32x4::load(highs.data() + at), max(next, end)) * unit).store(high + i);
    }
}

void ScopeCurve::measure(int count) noexcept
{
    // The square of the bend at each sample. A second difference is less than that, the more the higher the tone; with
    // its neighbours it is within a twentieth up to 16 kHz.
    alignas(16) std::array<float, static_cast<std::size_t>(kBlock) + 8> bent;
    const auto own = F32x4::splat(1.288f), beside = F32x4::splat(0.166f);
    const auto whole = [&](const float* b) {
        const auto d = own * F32x4::load(b) - beside * (F32x4::load(b - 1) + F32x4::load(b + 1));
        return d * d;
    };
    for (int i = 0; i <= count + 1; i += 4)
        (whole(bendX_.data() + place(i)) + whole(bendY_.data() + place(i))).store(bent.data() + i);
    // And halfway to the next, as ends() finds it: that reaches over more samples, so that it sees a jump from further.
    const auto near = F32x4::splat(0.710364f), far = F32x4::splat(0.33318f), furthest = F32x4::splat(0.122761f);
    const auto halfway = [&](const float* b) {
        const auto d = near * (F32x4::load(b) + F32x4::load(b + 1)) - far * (F32x4::load(b - 1) + F32x4::load(b + 2)) +
                       furthest * (F32x4::load(b - 2) + F32x4::load(b + 3));
        return d * d;
    };
    // A line over s steps leaves the way by a sixteenth of the bend · s², half of it on either side. So the longest, in
    // sixteenths: 16 · (straight / bend²)^¼, from the number's own logarithm and one of Newton's steps, never too long.
    // No longer than 16 steps: over more the rounding of the samples would show as a bend.
    const auto close = F32x4::splat(1.0f / straight_), quarter = F32x4::splat(0.25f);
    for (int i = 0; i <= count; i += 4) // (one more, for begin())
    {
        const auto middle = halfway(bendX_.data() + place(i)) + halfway(bendY_.data() + place(i));
        const auto x = max(middle, max(F32x4::load(bent.data() + i), F32x4::load(bent.data() + i + 1))) * close;
        const auto guess = fromBits(truncToInt(F32x4::splat(1.33060e9f) - toFloat(bitsOf(x)) * quarter));
        const auto square = guess * guess;
        const auto root = guess * (F32x4::splat(1.25f) - quarter * x * square * square);
        const auto length = min(root, F32x4::splat(16.0f)) * F32x4::splat(static_cast<float>(kParts));
        truncToInt(max(length, F32x4::splat(1.0f))).store(longest_.data() + 1 + i);
    }
}

// Four steps' ways as polynomials of the time, x = c0 + c1 s + … + c5 s⁵ with s from −1 to 1 over a step: the first four
// numbers from the sixteen samples around it, the last two so that it begins and ends at its own. Within 0.04 % of a tone
// up to 14 kHz, and 0.09 % at 16.
void ScopeCurve::solve(int step, float side) noexcept
{
    // No piece goes over much more than kReach pixels along either axis, or leaves its straight way by more than kSwing.
    constexpr float kReach = 8.0f, kSwing = 0.28f;
    solved_[static_cast<std::size_t>(step) / 4] = true;
    const auto n = static_cast<std::size_t>(step);
    const auto times = [](float f) { return F32x4::splat(f); };
    const auto half = times(0.5f), middle = times(0.5f * (side - 1.0f));
    auto fastest = F32x4::zero(), bend = fastest, furthest = fastest;
    std::array<std::array<F32x4, 6>, 2> ways;
    for (std::size_t axis = 0; axis < 2; ++axis)
    {
        const float* p = (axis == 0 ? x_.data() : y_.data()) + place(step);
        auto c0 = F32x4::zero(), c1 = c0, c2 = c0, c3 = c0;
        for (int t = 0; t < kTaps / 2; ++t)
        {
            const auto a = F32x4::load(p - 7 + t), b = F32x4::load(p + 8 - t), sum = a + b, more = b - a;
            const auto w = F32x4::load(kWays[t]);
            c0 = plusLane<0>(c0, sum, w);
            c1 = plusLane<1>(c1, more, w);
            c2 = plusLane<2>(c2, sum, w);
            c3 = plusLane<3>(c3, more, w);
        }
        const auto here = F32x4::load(p), next = F32x4::load(p + 1);
        const auto c4 = (here + next) * half - c0 - c2, c5 = (next - here) * half - c1 - c3;
        ways[axis] = {c0, c1, c2, c3, c4, c5};
        // How fast it is in the middle and at its ends, …
        const auto c33 = c3 * times(3.0f), c55 = c5 * times(5.0f);
        fastest = max(fastest, max(abs(c1), abs(c1 + c33 + c55) + abs(c2 + c4 + c4) * times(2.0f)));
        // … half of how it bends there, …
        bend = max(bend, max(abs(c2), abs(mulAdd(c4, times(6.0f), c2)) + abs(c33 + c55 + c55)));
        // … and how far from the middle of the picture it could be, by how far it leaves the straight way.
        const auto over = abs(c2) + abs(c4) + (abs(c3) + abs(c5)) * times(0.54f);
        furthest = max(furthest, max(abs(here - middle), abs(next - middle)) + over);
    }
    const auto& [x, y] = ways;
    const auto swings = bend * times(1.0f / kSwing); // of one piece; of n, a part 1 / n² of it
    const auto enough = max(fastest * times(2.0f / kReach), swings * oneOverRoot(swings + times(1e-6f)));
    const auto pieces = min(enough + times(0.999f), times(static_cast<float>(GlowPicture::kMostPieces)));
    const auto whole = max(truncToInt(pieces), I32x4::splat(1));
    inverse(toFloat(whole)).store(parts_.data() + n);
    storeInTurn(both_.data() + 4 * n, x[0], x[1], y[0], y[1]);
    storeInTurn(powersX_.data() + 4 * n, x[2], x[3], x[4], x[5]);
    storeInTurn(powersY_.data() + 4 * n, y[2], y[3], y[4], y[5]);
    // Three pixels and more from the edges, where a piece's own width is all on the picture?
    const auto most = times(0.5f * (side - 1.0f) - 3.5f);
    auto off = lessThan(bitsOf(most), bitsOf(furthest));
    if (any(off))
    {
        // That was a rough guess. The curve is within its six control points: its ends, and these.
        furthest = F32x4::zero();
        for (std::size_t axis = 0; axis < 2; ++axis)
        {
            const auto& c = ways[axis];
            const float* p = (axis == 0 ? x_.data() : y_.data()) + place(step);
            const auto fifth = times(0.2f), three = times(0.6f), level = c[0] - middle;
            const auto even = level + c[2] * fifth - c[4] * three, odd = c[1] * three - c[3] * fifth - c[5];
            const auto even2 = level - (c[2] - c[4]) * fifth, odd2 = (c[1] - c[3]) * fifth + c[5];
            furthest = max(furthest, max(max(abs(F32x4::load(p) - middle), abs(F32x4::load(p + 1) - middle)),
                                         max(abs(even) + abs(odd), abs(even2) + abs(odd2))));
        }
        off = lessThan(bitsOf(most), bitsOf(furthest));
    }
    select(off, I32x4::splat(0), whole).store(pieces_.data() + n);
}

void ScopeCurve::ends(const int* at, const float* steps, float* x, float* y) const noexcept
{
    // Outside the bend by a sixteenth of it over the line.
    const auto length = F32x4::load(steps);
    alignas(16) std::array<float, 4> outs;
    (length * length * F32x4::splat(1.0f / 16.0f)).store(outs.data());
    std::array<F32x4, 4> sx, sy;
    for (std::size_t k = 0; k < 4; ++k)
    {
        const auto& w = kWeights.along[at[k] & (kParts - 1)];
        const auto out = F32x4::splat(outs[k]);
        const auto w0 = F32x4::load(w.here), w3 = F32x4::load(w.here + 12);
        const auto w1 = mulAdd(F32x4::load(w.out), out, F32x4::load(w.here + 4));
        const auto w2 = mulAdd(F32x4::load(w.out + 4), out, F32x4::load(w.here + 8));
        const auto sum = [&](const float* p) {
            return (w0 * F32x4::load(p) + w1 * F32x4::load(p + 4)) +
                   (w2 * F32x4::load(p + 8) + w3 * F32x4::load(p + 12));
        };
        const auto first = place(at[k] >> 4) - 7;
        sx[k] = sum(x_.data() + first);
        sy[k] = sum(y_.data() + first);
    }
    transpose4(sx[0], sx[1], sx[2], sx[3]);
    transpose4(sy[0], sy[1], sy[2], sy[3]);
    ((sx[0] + sx[1]) + (sx[2] + sx[3])).store(x);
    ((sy[0] + sy[1]) + (sy[2] + sy[3])).store(y);
}

void ScopeCurve::begin(int sample, Way& way) const noexcept
{
    way.at = sample * kParts;
    // As far outside the bend as the shorter one of the lines there may be: the newer step's can bend more than this one.
    const auto n = static_cast<std::size_t>(sample);
    const float length = static_cast<float>(std::min(longest_[n], longest_[n + 1])) * (1.0f / kParts);
    const std::array<int, 4> at {way.at, way.at, way.at, way.at};
    alignas(16) const std::array<float, 4> steps {length, length, length, length};
    std::array<float, 4> x, y;
    ends(at.data(), steps.data(), x.data(), y.data());
    way.lines = 0;
    way.x[0] = x[0];
    way.y[0] = y[0];
}

void ScopeCurve::next(int oldest, Way& way) const noexcept
{
    static_assert(kParts == 1 << 4); // the shift by 4
    way.x[0] = way.x[static_cast<std::size_t>(way.lines)];
    way.y[0] = way.y[static_cast<std::size_t>(way.lines)];
    alignas(16) std::array<int, Way::kLines + 4> at, lengths; // … of each line's older end
    int n = 0, place = way.at;
    const int last = oldest * kParts;
    while (n < Way::kLines && place > last)
    {
        // As many as its step has room for, …
        const int* longest = longest_.data() + 1 + ((place - 1) >> 4);
        const int most = longest[0];
        int here = ((place - 1) & (kParts - 1)) + 1; // to that step's beginning
        for (; most <= here && n < Way::kLines; ++n)
        {
            here -= most;
            place -= most;
            at[static_cast<std::size_t>(n)] = place;
            lengths[static_cast<std::size_t>(n)] = most;
        }
        if (here == 0 || n == Way::kLines)
            continue;
        // … then one as far as it lets it, and on into those before if they do.
        int length = std::min(most, std::max(here, longest[-1]));
        for (; length > here + kParts && here < place - last; length = std::min(length, std::max(here, longest[-1])))
        {
            here += kParts;
            --longest;
        }
        length = std::min(length, place - last);
        place -= length;
        at[static_cast<std::size_t>(n)] = place;
        lengths[static_cast<std::size_t>(n)] = length;
        ++n;
    }
    way.at = place;
    way.lines = n;
    if (n == 0)
        return;
    for (int i = n; i % 4 != 0; ++i)
    {
        at[static_cast<std::size_t>(i)] = place;
        lengths[static_cast<std::size_t>(i)] = lengths[static_cast<std::size_t>(n - 1)];
    }
    for (int i = 0; i < n; i += 4)
    {
        (toFloat(I32x4::load(lengths.data() + i)) * F32x4::splat(1.0f / kParts)).store(way.steps.data() + i);
        ends(at.data() + i, way.steps.data() + i, way.x.data() + i + 1, way.y.data() + i + 1);
    }
}

void ScopeCurve::mark(int i) noexcept
{
    corner_[place(i)] = kCorner;
    corners_ = true;
    // A turn between two samples is a corner at both, also when only one of them is sharp enough by itself.
    const float* bend = bend_.data() + place(i);
    for (const int beside : {-1, 1})
        if (! (bend[beside] < kQuiet * bend[0]))
            corner_[place(i + beside)] = kCorner;
}

bool ScopeCurve::isCorner(int i) const noexcept
{
    const float* b = bend_.data() + place(i);
    if (! (b[0] > kSharp / 4))
        return false;
    const float quiet = kQuiet * b[0];
    const bool before = b[-1] < quiet && b[-2] < quiet, after = b[1] < quiet && b[2] < quiet;
    if (before && after)
        return b[0] > kSharp;
    // Between two samples a turn's bend is part at one and part at the other: together they are as sharp.
    const auto sharp = [b](float other) {
        return b[0] > kSharp || b[0] + other + 2.0f * std::sqrt(b[0] * other) > kSharp;
    };
    if (before && b[2] < quiet && b[3] < quiet)
        return sharp(b[1]);
    if (after && b[-2] < quiet && b[-3] < quiet)
        return sharp(b[-1]);
    if (flat_)
        return false;
    // One of a few: how far on either side is it straight, and is it at the next as well?
    const float still = kStill * b[0];
    int back = 1, on = 1;
    while (back < kInRow && ! (b[-back] < still))
        ++back;
    while (on < kInRow && ! (b[on] < still))
        ++on;
    if (back + on > kInRow + 1 || ! (b[-back] < still) || ! (b[on] < still))
        return false;
    if (! (back < kInRow && b[-back - 1] < still) && ! (on < kInRow && b[on + 1] < still))
        return false;
    if (back + on > 3) // three or four: a jump, that leaves and comes to rest. Half of a soft one only turns one way.
    {
        float x = 0.0f, y = 0.0f, most = 0.0f;
        for (int k = i - back + 1; k < i + on; ++k)
        {
            x += bendX_[place(k)];
            y += bendY_[place(k)];
            most = std::max(most, bend(k));
        }
        if (! (x * x + y * y < most * 0.25f))
            return false;
    }
    return sharp(std::max(back > 1 ? b[-1] : 0.0f, on > 1 ? b[1] : 0.0f));
}

// Two lines that meet between samples i and i + 1 bend the way at both, in one direction. (A jump: there and back.)
bool ScopeCurve::meets(int i) const noexcept
{
    const auto n = place(i);
    const float dot = bendX_[n] * bendX_[n + 1] + bendY_[n] * bendY_[n + 1];
    return dot > 0.0f && dot * dot > 0.9f * bend_[n] * bend_[n + 1];
}

float ScopeCurve::bendOf(int step) const noexcept
{
    if (cut(step))
        return straight_;
    const float a = corner(step) ? 0.0f : bend(step), b = corner(step + 1) ? 0.0f : bend(step + 1);
    return a > b ? a : b;
}

float ScopeCurve::meeting(int step) const noexcept
{
    // The bends at its ends share the corner's by how near they are. A jump's, which takes as long as a step, are its
    // own two: the first and the last of three.
    const auto kind = corner_[place(step)];
    const float here = std::sqrt(bend(kind == kArrives ? step - 1 : step));
    const float there = std::sqrt(bend(kind == kLeaves ? step + 2 : step + 1));
    return there / (here + there);
}

int ScopeCurve::trace(int step, std::array<Spot, kParts + 1>& ends) const noexcept
{
    if (cut(step))
    {
        const float t = meeting(step);
        const auto before = at(step - 1), a = at(step), b = at(step + 1), after = at(step + 2);
        ends[0] = end(step, 0.0f);
        ends[1] = corner_[place(step)] == kArrives
                      ? spot(b.x - (after.x - b.x) * (1.0f - t), b.y - (after.y - b.y) * (1.0f - t))
                      : spot(a.x + (a.x - before.x) * t, a.y + (a.y - before.y) * t);
        ends[2] = end(step + 1, 0.0f);
        return 2;
    }
    const float bent = bendOf(step);
    int parts = 1;
    float each = 1.0f; // of the step
    for (float straight = straight_; parts < kParts && ! (bent < straight); straight *= 16.0f, each *= 0.5f)
        parts *= 2;
    ends[0] = end(step, each);
    ends[static_cast<std::size_t>(parts)] = end(step + 1, each);
    if (parts == 1)
        return 1;
    const float* x = x_.data() + place(step);
    const float* y = y_.data() + place(step);
    if (! nearCorner(step))
    {
        const auto x0 = F32x4::load(x - 7), x1 = F32x4::load(x - 3), x2 = F32x4::load(x + 1), x3 = F32x4::load(x + 5);
        const auto y0 = F32x4::load(y - 7), y1 = F32x4::load(y - 3), y2 = F32x4::load(y + 1), y3 = F32x4::load(y + 5);
        const float* w = kWeights.row[Weights::first(parts)];
        for (int k = 1; k < parts; ++k, w += kTaps)
        {
            const auto w0 = F32x4::load(w), w1 = F32x4::load(w + 4), w2 = F32x4::load(w + 8), w3 = F32x4::load(w + 12);
            if (flat_)
            {
                ends[static_cast<std::size_t>(k)] =
                    spot(horizontalSum((w0 * x0 + w1 * x1) + (w2 * x2 + w3 * x3)), 0.0f);
                continue;
            }
            ends[static_cast<std::size_t>(k)] = spot(horizontalSum((w0 * x0 + w1 * x1) + (w2 * x2 + w3 * x3)),
                                                     horizontalSum((w0 * y0 + w1 * y1) + (w2 * y2 + w3 * y3)));
        }
        return parts;
    }
    // The cubic through the two samples on either side (Catmull-Rom). Past a corner: straight on.
    const auto cubic = [&](const float* p) {
        const float a = p[0], b = p[1];
        const float before = corner(step) ? 2 * a - b : p[-1], after = corner(step + 1) ? 2 * b - a : p[2];
        return std::array {a, 0.5f * (b - before), 0.5f * (2 * before - 5 * a + 4 * b - after),
                           0.5f * (3 * (a - b) + after - before)};
    };
    const auto cx = cubic(x), cy = cubic(y);
    const float out = each * each / 16.0f;
    const auto place = [out](const std::array<float, 4>& c, float t) {
        return c[0] + t * (c[1] + t * (c[2] + t * c[3])) - out * (2 * c[2] + 6 * c[3] * t);
    };
    for (int k = 1; k < parts; ++k)
    {
        const float t = static_cast<float>(k) * each;
        ends[static_cast<std::size_t>(k)] = spot(place(cx, t), place(cy, t));
    }
    return parts;
}
} // namespace gui::screens
