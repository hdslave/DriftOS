// The codec conversions' vector code (platform/imx6/io/CodecMap over base/simd/Pcm.h) against the per-sample code
// implementation used here as a reference: the same bits for every length 0…70 (the four-frame steps and the
// remainder), gains 0…3, values beyond full scale, signed zeros, subnormals and the rounding boundaries, the default
// map and maps with shared or missing slots, and S24 words with garbage in the padding byte. Output buffers start
// filled with a pattern, so a slot the vector code forgot to write fails too. scripts/armel-check.sh runs this on the
// unit's ABI (NEON, flush-to-zero).
#include "platform/imx6/io/CodecMap.h"
#include "platform/shared/audio/PcmFormat.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

using namespace platform::imx6::io;
namespace boards = platform::imx6::boards;
namespace shared = platform::shared;

namespace
{
constexpr int kCh = boards::kMainPcmChannels;
constexpr int kMaxFrames = 70;

void refPackTdm(std::span<const float* const> logical, int frames, const boards::TdmMap& map, float gain,
                std::int16_t* out)
{
    std::memset(out, 0, sizeof(std::int16_t) * static_cast<std::size_t>(frames * kCh));
    const auto store = [out](int frame, int slot, std::int16_t value) { out[frame * kCh + slot] = value; };
    // Write the implicit low halves first, then explicit slots, so a custom map can reserve an odd slot.
    for (const bool lowHalf : {true, false})
        for (int c = 0; c < static_cast<int>(logical.size()); ++c)
        {
            const auto& pair = map[static_cast<std::size_t>(c / 2)];
            const int slot = c % 2 == 0 ? pair.left : pair.right;
            const float* src = logical[static_cast<std::size_t>(c)];
            if (src == nullptr || slot < 0 || (lowHalf && slot % 2 != 0))
                continue;
            for (int i = 0; i < frames; ++i)
            {
                const float x = src[i] * gain;
                const auto word =
                    x >= 1.0f ? INT32_MAX
                              : (x < -1.0f ? -INT32_MAX
                                           : static_cast<std::int32_t>(std::llrint(static_cast<double>(x) * 0x1p31)));
                store(i, slot + static_cast<int>(lowHalf), static_cast<std::int16_t>(lowHalf ? word : word >> 16));
            }
        }
}

void refPackS24(const float* l, const float* r, int frames, float gain, std::int32_t* out)
{
    for (int i = 0; i < frames; ++i)
    {
        out[2 * i] = l != nullptr ? shared::toS24(l[i] * gain) : 0;
        out[2 * i + 1] = r != nullptr ? shared::toS24(r[i] * gain) : 0;
    }
}

// The old CodecGroup::readCapture: unpack, then the return gain in its own pass when it is not 1.
void refUnpackS24(const std::int32_t* in, int frames, float gain, float* l, float* r)
{
    for (int i = 0; i < frames; ++i)
    {
        l[i] = shared::fromS24(in[2 * i]);
        r[i] = shared::fromS24(in[2 * i + 1]);
    }
    if (gain != 1.0f)
        for (int i = 0; i < frames; ++i)
        {
            l[i] *= gain;
            r[i] *= gain;
        }
}

// Finite samples only (NaN and infinity handling is not relied upon anywhere, base/simd/F32x4.h).
std::vector<float> samples(std::mt19937& rng, int n)
{
    static const float special[] = {0.0f,       -0.0f,       1.0f,     -1.0f,     1e-40f, -1e-40f, 1e30f, -1e30f,
                                    1.0000001f, -1.0000001f, 0.99999f, -0.99999f, 3e-5f,  -3e-5f};
    std::uniform_real_distribution<float> wide(-1.6f, 1.6f);
    std::uniform_int_distribution<int> code(-32767, 32766), code24(-8388607, 8388606);
    std::vector<float> v(static_cast<std::size_t>(n));
    for (auto& x : v)
    {
        switch (rng() % 6)
        {
        case 0: x = special[rng() % std::size(special)]; break;
        case 1: x = (static_cast<float>(code(rng)) + 0.5f) / 32767.0f; break; // the S16 rounding boundaries
        case 2: x = (static_cast<float>(code24(rng)) + 0.5f) / 8388607.0f; break;
        case 3: x = std::nextafter((static_cast<float>(code(rng)) + 0.5f) / 32767.0f, rng() % 2 ? 2.0f : -2.0f); break;
        default: x = wide(rng); break;
        }
    }
    return v;
}

bool sameBits(const float* a, const float* b, int n)
{
    for (int i = 0; i < n; ++i)
        if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i]))
            return false;
    return true;
}

const float kGains[] = {0.0f, 0.5f, -1.0f, 1.0f, 0.70710678f, 1.9952623f, 3.0f};
} // namespace

TEST_CASE("imx6 codec simd: packTdm gives the per-sample code's bits for every length, gain and map",
          "[platform_imx6][simd]")
{
    std::mt19937 rng(1);
    auto shared34 = boards::kTdmMap; // OUT 3-4 onto MAIN's slots: the later pair wins where it has a source
    shared34[1].left = 12;
    shared34[1].right = 14;
    auto missing = boards::kTdmMap; // OUT 5-6 not on this PCM, OUT 7-8 on odd slots
    missing[2].left = missing[2].right = -1;
    missing[3].left = 15;
    missing[3].right = 1;
    const boards::TdmMap maps[] = {boards::kTdmMap, shared34, missing};

    std::vector<std::vector<float>> ch(8);
    std::vector<std::int16_t> got(kMaxFrames * kCh), want(kMaxFrames * kCh);
    for (int frames = 0; frames <= kMaxFrames; ++frames)
        for (int trial = 0; trial < 24; ++trial)
        {
            for (auto& c : ch)
                c = samples(rng, kMaxFrames);
            std::vector<const float*> logical;
            for (int c = 0; c < 8; ++c)
                logical.push_back(rng() % 5 == 0 ? nullptr : ch[static_cast<std::size_t>(c)].data());
            if (trial % 6 == 5)
                logical.resize(5); // fewer logical channels than pairs·2
            const float gain = kGains[static_cast<std::size_t>(trial) % std::size(kGains)];
            const auto& map = maps[static_cast<std::size_t>(trial) % std::size(maps)];
            std::fill(got.begin(), got.end(), std::int16_t {0x5A5A});
            std::fill(want.begin(), want.end(), std::int16_t {0x5A5A});
            packTdm(logical, frames, map, gain, got.data());
            refPackTdm(logical, frames, map, gain, want.data());
            INFO("frames " << frames << " trial " << trial << " gain " << gain);
            REQUIRE(got == want); // including the untouched pattern past `frames`
        }
}

TEST_CASE("imx6 codec: PHONES SIMD keeps exact words and dither across delay wraparound", "[platform_imx6][simd]")
{
    std::mt19937 rng(45);
    constexpr int kFrames = 428;
    constexpr int kDelay = static_cast<int>(PhonesOutput::kDelayFrames);
    constexpr std::array blocks{13, 64, 0, 5, 75, 2, 135, 64, 70};
    for (const float gain : kGains)
        for (const bool ditherEnabled : {false, true})
        {
            auto left = samples(rng, kFrames), right = samples(rng, kFrames);
            left[0] = std::numeric_limits<float>::quiet_NaN();
            right[0] = -std::numeric_limits<float>::infinity();
            left[1] = 0x1p-24f;
            right[1] = -0x1.8p-23f;
            left[2] = std::numeric_limits<float>::infinity();
            right[3] = 0.0f;
            std::array<std::int32_t, 2 * (kFrames + kDelay)> expected{};
            std::array<std::int32_t, 2 * (kFrames + kDelay)> got{};
            PhonesOutput phones;
            Dither actual, reference;
            const auto encode = [&](const float* input, int frame)
            {
                float x = input != nullptr ? input[frame] * gain : 0.0f;
                if (ditherEnabled && x != 0.0f)
                    x += reference.lsb() * 0x1p-23f;
                if (std::isnan(x))
                    return 0;
                const double scaled = static_cast<double>(std::clamp(x, -1.0f, 1.0f)) * 0x1p23;
                return static_cast<int>(std::clamp(std::llrint(scaled), -8388608LL, 8388607LL));
            };
            int cursor = 0;
            for (std::size_t block = 0; block < blocks.size(); ++block)
            {
                const int frames = blocks[block];
                const float* l = block % 3 == 1 ? nullptr : left.data() + cursor;
                const float* r = block % 3 == 2 ? nullptr : right.data() + cursor;
                phones.pack(l, r, frames, gain, got.data() + 2 * cursor, ditherEnabled ? &actual : nullptr);
                for (int i = 0; i < frames; ++i)
                {
                    const auto sample = static_cast<std::size_t>(2 * (cursor + kDelay + i));
                    expected[sample] = encode(l, i);
                    expected[sample + 1] = encode(r, i);
                }
                cursor += frames;
            }
            REQUIRE(cursor == kFrames);
            phones.pack(nullptr, nullptr, kDelay, gain, got.data() + 2 * kFrames, ditherEnabled ? &actual : nullptr);
            INFO("gain " << gain << " dither " << ditherEnabled);
            REQUIRE(got == expected);
        }
}

TEST_CASE("imx6 codec simd: packS24 gives the per-sample code's bits for every length and gain",
          "[platform_imx6][simd]")
{
    std::mt19937 rng(2);
    std::vector<std::int32_t> got(2 * kMaxFrames), want(2 * kMaxFrames);
    for (int frames = 0; frames <= kMaxFrames; ++frames)
        for (int trial = 0; trial < 24; ++trial)
        {
            const auto l = samples(rng, kMaxFrames), r = samples(rng, kMaxFrames);
            const float* lp = trial % 7 == 3 ? nullptr : l.data();
            const float* rp = trial % 7 == 5 ? nullptr : r.data();
            const float gain = kGains[static_cast<std::size_t>(trial) % std::size(kGains)];
            std::fill(got.begin(), got.end(), 0x5A5A5A5A);
            std::fill(want.begin(), want.end(), 0x5A5A5A5A);
            packS24(lp, rp, frames, gain, got.data());
            refPackS24(lp, rp, frames, gain, want.data());
            INFO("frames " << frames << " trial " << trial << " gain " << gain);
            REQUIRE(got == want);
        }
}

TEST_CASE("imx6 codec simd: unpackS24 with the return gain gives the old unpack-then-gain bits",
          "[platform_imx6][simd]")
{
    std::mt19937 rng(3);
    const float gains[] = {1.0f, 0.0f, 0.5f, 1.0233f, 0.70710678f, 2.0f};
    std::vector<std::int32_t> in(2 * kMaxFrames);
    std::vector<float> gl(kMaxFrames), gr(kMaxFrames), wl(kMaxFrames), wr(kMaxFrames);
    for (int frames = 0; frames <= kMaxFrames; ++frames)
        for (int trial = 0; trial < 24; ++trial)
        {
            for (auto& w : in) // any 32-bit word: the padding byte is garbage as often as not
                w = static_cast<std::int32_t>(trial % 2 == 0 ? rng() : (rng() & 0x00FFFFFFu));
            in[0] = static_cast<std::int32_t>(0x00800000); // the most negative sample, unextended
            in[1] = static_cast<std::int32_t>(0xFF7FFFFF); // the most positive one with a set padding byte
            const float gain = gains[static_cast<std::size_t>(trial) % std::size(gains)];
            std::fill(gl.begin(), gl.end(), 7.0f);
            std::fill(gr.begin(), gr.end(), 7.0f);
            std::fill(wl.begin(), wl.end(), 7.0f);
            std::fill(wr.begin(), wr.end(), 7.0f);
            unpackS24(in.data(), frames, gain, gl.data(), gr.data());
            refUnpackS24(in.data(), frames, gain, wl.data(), wr.data());
            INFO("frames " << frames << " trial " << trial << " gain " << gain);
            REQUIRE(sameBits(gl.data(), wl.data(), kMaxFrames));
            REQUIRE(sameBits(gr.data(), wr.data(), kMaxFrames));
        }
}
