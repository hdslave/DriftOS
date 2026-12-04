// MUTE / SOLO MEMORY (a setting of tristantinus's SP-16 APP, reimplemented on this model's two layers): a track is muted
// when its own mute (Track::mute, one per scene) or the playing pattern's (Pattern::trackMutes) is on, and soloed
// likewise; the engine has always applied both (engine/mix/Mixer.cpp). The UTILITY setting seq.muteMemory chooses the
// layer a mute or solo edit writes, and so what a pattern switch keeps:
//   PATTERN  the playing pattern's: each pattern keeps its own mutes and solos. Releasing a track held by its scene
//            layer moves that layer's bit into the scene's other patterns, so only the playing pattern changes.
//   SCENE    the track's own, for every pattern of the scene: a release also clears the track's bits in every
//            pattern of the scene, so the track plays in all of them.
// A saved project plays the same in both modes: only where the next edit lands differs. One rule for the message
// thread's edits (domain/MuteMemory) and the engine's mute latch (Engine::landMutes). Header only, no allocation.
#pragma once

#include "base/Types.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace model::mutes
{
enum class Memory : std::uint8_t { Pattern, Scene }; // seq.muteMemory 0 / 1
inline constexpr Memory kDefaultMemory = Memory::Pattern;

constexpr Memory memoryOf(int setting) noexcept { return setting == 1 ? Memory::Scene : Memory::Pattern; }

// One flag (mute or solo) of one scene: bit t = track t.
struct Layers
{
    std::uint16_t scene = 0;                                  // the tracks' own flags
    std::array<std::uint16_t, base::kPatterns> patterns {};   // each pattern's flags
    friend constexpr bool operator== (const Layers&, const Layers&) = default;
    constexpr bool on(int pattern, int track) const noexcept
    {
        const auto here = patterns[static_cast<std::size_t>(pattern & (base::kPatterns - 1))];
        return ((scene | here) >> (track & (base::kTracks - 1)) & 1u) != 0;
    }
};

// The layers after the tracks in `set` are turned on and those in `clear` off while `pattern` plays, under `memory`.
constexpr Layers change(Layers l, Memory memory, int pattern, std::uint16_t set, std::uint16_t clear) noexcept
{
    const auto cur = static_cast<std::size_t>(pattern & (base::kPatterns - 1));
    set = static_cast<std::uint16_t>(set & ~clear);
    if (memory == Memory::Pattern)
    {
        const auto moved = static_cast<std::uint16_t>(clear & l.scene); // held by the scene: kept by the other patterns
        l.scene = static_cast<std::uint16_t>(l.scene & ~moved);
        for (std::size_t q = 0; q < l.patterns.size(); ++q)
            l.patterns[q] = q == cur ? static_cast<std::uint16_t>((l.patterns[q] | (set & ~l.scene)) & ~clear)
                                     : static_cast<std::uint16_t>(l.patterns[q] | moved);
    }
    else
    {
        l.scene = static_cast<std::uint16_t>((l.scene | set) & ~clear);
        for (auto& m : l.patterns)
            m = static_cast<std::uint16_t>(m & ~clear);
    }
    return l;
}
} // namespace model::mutes
