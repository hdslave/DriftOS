// The codec group's data and conversions (see CodecMap.h). Device-independent.
#include "platform/imx6/io/CodecMap.h"

#include "base/simd/Pcm.h"
#include "platform/shared/audio/PcmFormat.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>

namespace platform::imx6::io
{
bool parseTdmMap(std::string_view text, boards::TdmMap& base) noexcept
{
    static constexpr std::string_view kNames[] = {"main", "out34", "out56", "out78"};
    auto map = base;
    while (! text.empty())
    {
        const auto comma = text.find(',');
        const auto field = text.substr(0, comma);
        text = comma == std::string_view::npos ? std::string_view {} : text.substr(comma + 1);
        if (field.empty())
            continue;
        const auto colon = field.find(':'), slash = field.find('/');
        if (colon == std::string_view::npos || slash == std::string_view::npos || slash < colon)
            return false;
        const auto name = field.substr(0, colon);
        int port = -1;
        for (int p = 0; p < kTdmPairs; ++p)
            if (name == kNames[p])
                port = p;
        int l = -1, r = -1;
        const auto ls = field.substr(colon + 1, slash - colon - 1), rs = field.substr(slash + 1);
        const auto lr = std::from_chars(ls.data(), ls.data() + ls.size(), l);
        const auto rr = std::from_chars(rs.data(), rs.data() + rs.size(), r);
        if (port < 0 || lr.ec != std::errc {} || lr.ptr != ls.data() + ls.size() || rr.ec != std::errc {} ||
            rr.ptr != rs.data() + rs.size() || l < 0 || r < 0 || l >= boards::kMainPcmChannels ||
            r >= boards::kMainPcmChannels)
            return false;
        map[static_cast<std::size_t>(port)].left = l;
        map[static_cast<std::size_t>(port)].right = r;
    }
    base = map;
    return true;
}

namespace
{
using base::simd::F32x4;
using base::simd::I32x4;
constexpr auto kS32Max = std::numeric_limits<std::int32_t>::max();
constexpr float kS32Scale = 0x1p31f, kS24Scale = 0x1p23f;

std::int32_t roundEven(float scaled) noexcept
{
    const auto whole = static_cast<std::int32_t>(scaled);
    const auto fraction = scaled - static_cast<float>(whole);
    const float magnitude = std::abs(fraction);
    if (magnitude > 0.5f || (magnitude == 0.5f && whole % 2 != 0))
        return whole + (fraction < 0.0f ? -1 : 1);
    return whole;
}

std::int32_t tdmWord(float sample) noexcept
{
    if (sample >= 1.0f)
        return kS32Max;
    if (sample < -1.0f)
        return -kS32Max;
    return sample == sample ? roundEven(sample * kS32Scale) : 0;
}

I32x4 tdmWords(F32x4 sample) noexcept
{
    using namespace base::simd;
    const auto negativeClip = lessThan(sample, F32x4::splat(-1.0f));
    const auto scale = F32x4::splat(kS32Scale);
#if APP_SIMD_NEON
    // NEON's float-to-int conversion already supplies positive saturation and NaN silence.
    const auto word = roundEvenToInt(sample * scale);
#else
    const auto positiveClip = greaterEqual(sample, F32x4::splat(1.0f));
    const auto inRange = greaterEqual(sample, F32x4::splat(-1.0f)) & lessThan(sample, F32x4::splat(1.0f));
    const auto safe = select(inRange, sample, F32x4::zero());
    const auto word = select(positiveClip, I32x4::splat(kS32Max), roundEvenToInt(safe * scale));
#endif
    return select(negativeClip, I32x4::splat(-kS32Max), word);
}

float dithered(float sample, Dither* dither, float scale) noexcept
{
    return dither != nullptr && sample != 0.0f ? sample + dither->lsb() / scale : sample;
}

std::int32_t phonesWord(float sample) noexcept
{
    if (sample >= 1.0f)
        return 8388607;
    if (sample <= -1.0f)
        return -8388608;
    return sample == sample ? std::min(8388607, roundEven(sample * kS24Scale)) : 0;
}
I32x4 phonesWords(F32x4 sample) noexcept
{
    using namespace base::simd;
    const auto scaled = sample * F32x4::splat(kS24Scale);
#if APP_SIMD_NEON
    // The float-to-int instruction handles NaN, then the signed lanes limit the result to S24.
    const auto word = roundEvenToInt(scaled);
    return {vminq_s32(vmaxq_s32(word.v, vdupq_n_s32(-8388608)), vdupq_n_s32(8388607))};
#else
    const auto lo = F32x4::splat(-kS24Scale);
    const auto hi = F32x4::splat(kS24Scale - 1.0f);
    return roundEvenToInt(select(greaterEqual(abs(sample), F32x4::zero()), clamp(scaled, lo, hi), F32x4::zero()));
#endif
}

template <bool oddSlots>
int packTdmBlocks(const float* const* slots, int frames, float gain, std::int16_t* out) noexcept
{
    constexpr int ch = boards::kMainPcmChannels;
    static_assert(ch == 16, "the vector path stores the frame as two groups of eight channels");
    const auto g = F32x4::splat(gain);
    const auto silence = I32x4::splat(0);
    int i = 0;
    for (; i + 4 <= frames; i += 4)
    {
        I32x4 words[ch / 2];
        for (int s = 0; s < ch; s += 2)
        {
            auto word = slots[s] != nullptr ? tdmWords(F32x4::load(slots[s] + i) * g) : silence;
            if constexpr (oddSlots)
                if (slots[s + 1] != nullptr)
                    word = base::simd::replaceLowHalf(word, tdmWords(F32x4::load(slots[s + 1] + i) * g));
            words[s / 2] = word;
        }
        auto* row = out + static_cast<std::size_t>(i) * ch;
        base::simd::storeS32Transposed(words, row, ch);
        base::simd::storeS32Transposed(words + 4, row + 8, ch);
    }
    return i;
}
} // namespace

void packTdm(std::span<const float* const> logical, int frames, const boards::TdmMap& map, float gain,
             std::int16_t* out, Dither* dither) noexcept
{
    constexpr int ch = boards::kMainPcmChannels;
    const float* slots[ch]{};
    int destination[2 * kTdmPairs];
    bool oddSlots = false;
    for (int c = 0; c < 2 * kTdmPairs; ++c)
    {
        const auto& pair = map[static_cast<std::size_t>(c / 2)];
        const int dst = c % 2 == 0 ? pair.left : pair.right;
        const float* src =
            static_cast<std::size_t>(c) < logical.size() ? logical[static_cast<std::size_t>(c)] : nullptr;
        destination[c] = src != nullptr && dst >= 0 && dst < ch ? dst : -1;
        if (destination[c] >= 0)
        {
            slots[dst] = src;
            oddSlots |= dst % 2 != 0;
        }
    }
    // An explicit mapping to an odd slot takes precedence over the adjacent word's low half.
    int i = 0;
    if (dither == nullptr)
        i = oddSlots ? packTdmBlocks<true>(slots, frames, gain, out) : packTdmBlocks<false>(slots, frames, gain, out);
    std::fill(out + i * ch, out + frames * ch, std::int16_t{0});
    // Channel-major draws preserve the sequence for opt-in dither, including overlapping mappings.
    for (int c = 0; c < 2 * kTdmPairs; ++c)
    {
        const int dst = destination[c];
        if (dst < 0)
            continue;
        const bool hasLowHalf = dst % 2 == 0 && slots[dst + 1] == nullptr;
        for (int f = i; f < frames; ++f)
        {
            const auto word = tdmWord(dithered(logical[static_cast<std::size_t>(c)][f] * gain, dither, 32768.0f));
            auto* row = out + f * ch;
            row[dst] = static_cast<std::int16_t>(word >> 16);
            if (hasLowHalf)
                row[dst + 1] = static_cast<std::int16_t>(word);
        }
    }
}

void PhonesOutput::reset() noexcept
{
    history_ = {};
    cursor_ = 0;
}

void PhonesOutput::pack(const float* left, const float* right, int frames, float gain, std::int32_t* out,
                        Dither* dither) noexcept
{
    const auto g = F32x4::splat(gain);
    const auto silent = I32x4::splat(0);
    for (int start = 0; start < frames;)
    {
        const int count = std::min(frames - start, static_cast<int>(kDelayFrames - cursor_));
        auto* previous = history_.data() + 2 * cursor_;
        std::memcpy(out + 2 * start, previous, static_cast<std::size_t>(2 * count) * sizeof(*out));

        int i = 0;
        if (dither == nullptr)
            for (; i + 4 <= count; i += 4)
                base::simd::storeInterleaved(
                    previous + 2 * i, left != nullptr ? phonesWords(F32x4::load(left + start + i) * g) : silent,
                    right != nullptr ? phonesWords(F32x4::load(right + start + i) * g) : silent);

        for (; i < count; ++i)
        {
            const float l = left != nullptr ? left[start + i] * gain : 0.0f;
            const float r = right != nullptr ? right[start + i] * gain : 0.0f;
            previous[2 * i] = phonesWord(dithered(l, dither, kS24Scale));
            previous[2 * i + 1] = phonesWord(dithered(r, dither, kS24Scale));
        }
        cursor_ = (cursor_ + static_cast<unsigned>(count)) % kDelayFrames;
        start += count;
    }
}

void packS24(const float* l, const float* r, int frames, float gain, std::int32_t* out, Dither* dither) noexcept
{
    if (dither != nullptr)
    {
        for (int i = 0; i < frames; ++i)
        {
            const auto pack = [&](const float* in)
            {
                const float x = in == nullptr ? 0.0f : in[i] * gain;
                return shared::toS24(x != 0.0f ? x + dither->lsb() / 8388607.0f : x);
            };
            out[2 * i] = pack(l);
            out[2 * i + 1] = pack(r);
        }
        return;
    }
    const auto g = base::simd::F32x4::splat(gain), fullScale = base::simd::F32x4::splat(8388607.0f);
    const auto silent = base::simd::I32x4::splat(0);
    int i = 0;
    for (; i + 4 <= frames; i += 4)
        base::simd::storeInterleaved(
            out + 2 * i, l != nullptr ? base::simd::quantize(base::simd::F32x4::load(l + i), g, fullScale) : silent,
            r != nullptr ? base::simd::quantize(base::simd::F32x4::load(r + i), g, fullScale) : silent);
    for (; i < frames; ++i)
    {
        out[2 * i] = l != nullptr ? shared::toS24(l[i] * gain) : 0;
        out[2 * i + 1] = r != nullptr ? shared::toS24(r[i] * gain) : 0;
    }
}

void unpackS24(const std::int32_t* in, int frames, float gain, float* l, float* r) noexcept
{
    // fromS24(v)·gain: v·2^−23 is exact, so one multiply by gain·2^−23 (also exact) rounds the same product once.
    const auto scale = base::simd::F32x4::splat(gain * (1.0f / 8388608.0f));
    int i = 0;
    for (; i + 4 <= frames; i += 4)
    {
        base::simd::I32x4 a, b;
        base::simd::loadDeinterleaved(in + 2 * i, a, b);
        (base::simd::toFloat(base::simd::signExtend24(a)) * scale).store(l + i);
        (base::simd::toFloat(base::simd::signExtend24(b)) * scale).store(r + i);
    }
    for (; i < frames; ++i)
    {
        l[i] = shared::fromS24(in[2 * i]) * gain;
        r[i] = shared::fromS24(in[2 * i + 1]) * gain;
    }
}

unsigned hpCutoffDacCode(int value1023) noexcept
{
    const double x = static_cast<double>(std::clamp(value1023, 0, 1023)) / 1023.0;
    const auto code = static_cast<int>(kDacMin + (kDacMax - kDacMin) * x * x * x + 0.5);
    return static_cast<unsigned>(std::clamp(code, kDacMin, kDacMax));
}
} // namespace platform::imx6::io
