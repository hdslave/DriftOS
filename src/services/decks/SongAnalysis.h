// A cached beat grid is valid only for the analyser that made it. The waveform
// is independent and can be shown while an older grid is being replaced.
#pragma once

#include "dsp/SongPeaks.h"
#include "services/library/Hash.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace services::decks::analysis
{
inline constexpr std::string_view kFirstLine = "driftos-song 3";
inline constexpr std::string_view kWave = "DWV2";
inline constexpr std::string_view kLegacyWave = "DWV1";

inline std::size_t payload(const dsp::SongPeaks& peaks) noexcept
{
    return kWave.size() + static_cast<std::size_t>(3 * peaks.count());
}

inline bool validWave(std::string_view bytes, std::size_t length) noexcept
{
    if (bytes.size() == length && bytes.starts_with(kLegacyWave))
        return true;
    if (bytes.size() != length + sizeof(std::uint64_t) || ! bytes.starts_with(kWave))
        return false;
    std::uint64_t stored;
    std::memcpy(&stored, bytes.data() + length, sizeof(stored));
    return stored == library::Xxh64::of(bytes.data(), length);
}

inline bool restore(std::string_view bytes, dsp::SongPeaks& peaks) noexcept
{
    if (! validWave(bytes, payload(peaks)))
        return false;
    const auto at = [bytes](std::size_t i) { return static_cast<std::uint8_t>(bytes[i]); };
    for (std::int64_t c = 0; c < peaks.count(); ++c)
    {
        const auto i = kWave.size() + static_cast<std::size_t>(3 * c);
        peaks.set(c, {at(i), at(i + 1), at(i + 2)});
    }
    return true;
}

inline std::string encode(const dsp::SongPeaks& peaks)
{
    std::string bytes(kWave);
    bytes.reserve(payload(peaks) + sizeof(std::uint64_t));
    for (std::int64_t c = 0; c < peaks.count(); ++c)
    {
        const auto word = peaks.columns()[c].load(std::memory_order_relaxed);
        for (const int shift : {0, 8, 16})
            bytes.push_back(static_cast<char>(word >> shift & 0xffu));
    }
    const auto checksum = library::Xxh64::of(bytes.data(), bytes.size());
    bytes.append(reinterpret_cast<const char*>(&checksum), sizeof(checksum));
    return bytes;
}
} // namespace services::decks::analysis
