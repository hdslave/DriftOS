// The unit's codec group as data and pure conversions (plan §13.1 "CodecGroup"): how the logical channels of the
// internal audio device map onto the three PCMs of the board (boards/Sp16Board.h). Host-testable; the ALSA side is
// platform/imx6/audio/CodecGroup.
//
// The internal device's logical channels, in the order the app maps them (hal OutputPort pairs):
//   outputs  0/1 MAIN, 2/3 OUT 3-4, 4/5 OUT 5-6, 6/7 OUT 7-8, 8/9 PHONES, 10/11 FILTER SEND (with the loop)
//   inputs   0/1 LINE IN, 2/3 FILTER RETURN (with the loop)
#pragma once

#include "platform/imx6/boards/Sp16Board.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace platform::imx6::io
{
constexpr int kTdmPairs = 4;              // MAIN, OUT 3-4, OUT 5-6, OUT 7-8 on the TDM PCM
constexpr int kLogicalPairsMain = kTdmPairs;
constexpr int kPhonesFirst = 2 * kTdmPairs; // logical output channel of PHONES L
constexpr int kSendFirst = kPhonesFirst + 2;

// "main:12/14,out34:8/10,…" over `map` (ports main, out34, out56, out78). False (map unchanged) on bad syntax, an
// unknown port or a channel outside 0…15.
bool parseTdmMap(std::string_view text, boards::TdmMap& map) noexcept;

// Triangular dither in the output quantizer's least significant bit.
class Dither
{
public:
    // Difference of two uniform draws, in output quantizer steps. Call only for nonzero samples.
    float lsb() noexcept
    {
        const auto first = next() >> 16;
        const auto second = next() >> 16;
        return (static_cast<float>(first) - static_cast<float>(second)) * (1.0f / 65536.0f);
    }

private:
    std::uint32_t next() noexcept
    {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return state_;
    }
    std::uint32_t state_ = 0x17AD541Du;
};

// The logical pairs → 32-bit DAC words split high-half first across pairs of S16 TDM channels, × gain.
// Explicit odd-slot mappings take priority over low halves. Unused channels are zero.
// `logical` holds kTdmPairs·2 channel pointers (null = silent). The undithered conversions use SIMD.
void packTdm(std::span<const float* const> logical, int frames, const boards::TdmMap& map, float gain,
             std::int16_t* interleaved, Dither* dither = nullptr) noexcept;
// The PHONES codec stream carries S24_LE after a fixed 64-frame delay, independent of the ALSA period.
class PhonesOutput
{
public:
    static constexpr unsigned kDelayFrames = 64;
    void reset() noexcept;
    void pack(const float* left, const float* right, int frames, float gain, std::int32_t* out,
              Dither* dither = nullptr) noexcept;

private:
    std::array<std::array<std::int32_t, 2>, kDelayFrames> history_{};
    unsigned cursor_ = 0;
};

// A stereo pair → interleaved S24_LE (low-aligned in 32 bits) × gain; null = silence.
void packS24(const float* left, const float* right, int frames, float gain, std::int32_t* interleaved,
             Dither* dither = nullptr) noexcept;
// Interleaved stereo S24_LE → a planar pair × gain (the FILTER RETURN's calibration; 1 elsewhere).
void unpackS24(const std::int32_t* interleaved, int frames, float gain, float* left, float* right) noexcept;
inline void unpackS24(const std::int32_t* interleaved, int frames, float* left, float* right) noexcept
{
    unpackS24(interleaved, frames, 1.0f, left, right);
}

// The HP CUTOFF control voltage: the 12-bit DAC code (DAC7811 on /dev/dac_spi4.0) of afs.hpCutoff 0…1023, kept in
// the board's calibrated span 4…3276: 4 + 3272·(i/1023)³ (v1 AnalogBoard, an exponential-looking sweep in Hz).
constexpr int kDacMin = 4, kDacMax = 3276;
unsigned hpCutoffDacCode(int value1023) noexcept;
// Keep the analog selector low to enable MAIN OUT and the separate filter send/return.
constexpr unsigned char kNormalFilterSelectLevel = 0;
// The vendor DAC driver's synchronous write returns 0 on success, a generic one 2: both are a sent word.
constexpr bool dacWriteOk(long result) noexcept { return result == 0 || result == 2; }
} // namespace platform::imx6::io
