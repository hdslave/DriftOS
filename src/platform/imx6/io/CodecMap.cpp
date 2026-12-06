// The codec group's data and conversions (see CodecMap.h). Device-independent.
#include "platform/imx6/io/CodecMap.h"

#include "base/simd/Pcm.h"
#include "platform/shared/audio/PcmFormat.h"

#include <algorithm>
#include <charconv>
#include <cstring>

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

void packTdm(std::span<const float* const> logical, int frames, const boards::TdmMap& map, float gain,
             std::int16_t* out, Dither* dither) noexcept
{
    constexpr int ch = boards::kMainPcmChannels;
    static_assert(ch == 16, "the vector path stores the frame as two groups of eight channels");
    if (dither != nullptr)
    {
        // Keep the channel-major draw order, including samples from mappings overwritten by a later channel.
        std::memset(out, 0, sizeof(std::int16_t) * static_cast<std::size_t>(frames) * ch);
        for (int p = 0; p < kTdmPairs; ++p)
            for (int side = 0; side < 2; ++side)
            {
                const auto c = static_cast<std::size_t>(2 * p + side);
                const int dst = side == 0 ? map[static_cast<std::size_t>(p)].left : map[static_cast<std::size_t>(p)].right;
                if (c >= logical.size() || logical[c] == nullptr || dst < 0 || dst >= ch)
                    continue;
                for (int i = 0; i < frames; ++i)
                {
                    const float x = logical[c][i] * gain;
                    out[i * ch + dst] = shared::toS16(x != 0.0f ? x + dither->lsb() / 32767.0f : x);
                }
            }
        return;
    }
    // Each TDM slot's source (null = silent). Where two logical channels share a slot the later one that has a source
    // wins, as in the per-channel passes this replaces.
    const float* slot[ch] = {};
    for (int p = 0; p < kTdmPairs; ++p)
        for (int side = 0; side < 2; ++side)
        {
            const auto c = static_cast<std::size_t>(2 * p + side);
            const int dst = side == 0 ? map[static_cast<std::size_t>(p)].left : map[static_cast<std::size_t>(p)].right;
            const float* src = c < logical.size() ? logical[c] : nullptr;
            if (src != nullptr && dst >= 0 && dst < ch)
                slot[dst] = src;
        }
    // Four frames at a time, written whole (no clearing pass, no strided stores), then the remainder per sample.
    const auto g = base::simd::F32x4::splat(gain), fullScale = base::simd::F32x4::splat(32767.0f);
    int i = 0;
    for (; i + 4 <= frames; i += 4)
    {
        base::simd::I32x4 cols[ch];
        for (int s = 0; s < ch; ++s)
            cols[s] = slot[s] != nullptr ? base::simd::quantize(base::simd::F32x4::load(slot[s] + i), g, fullScale)
                                         : base::simd::I32x4::splat(0);
        std::int16_t* row = out + static_cast<std::size_t>(i) * ch;
        base::simd::storeS16Transposed(cols, row, ch);
        base::simd::storeS16Transposed(cols + 8, row + 8, ch);
    }
    for (; i < frames; ++i)
        for (int s = 0; s < ch; ++s)
            out[i * ch + s] = slot[s] != nullptr ? shared::toS16(slot[s][i] * gain) : 0;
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
