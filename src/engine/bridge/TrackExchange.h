// Two tracks of a scene exchanged (TRACK SETTING's swap; domain::EngineSync builds it from the edit's exchange
// record, InstallKind::TrackExchange): the scene's image, its 16 patterns and its 16 motion sets as they are after the
// exchange, applied by the bridge in one block together with the exchange of what the engine keeps per track (the
// samples, slice maps and instruments of every scene, and the live state of the current scene's two tracks:
// Engine::exchangeTracks). Nothing is reloaded and no block plays half of it.
//
// Ownership: the bundle owns its patterns and motion sets until the audio thread installs them (`installed`); then
// the bridge holds them as any installed pattern, and destroyTrackExchange frees only the bundle.
#pragma once

#include "base/Limits.h"
#include "engine/scene/SceneImage.h"

#include <array>
#include <cstdint>

namespace engine::seq
{
struct PatternData;
}
namespace engine::mod
{
struct MotionSet;
}

namespace engine::bridge
{
struct TrackExchange
{
    std::uint8_t scene = 0, a = 0, b = 0;
    scene::SceneImage image {};
    std::array<const seq::PatternData*, base::kPatterns> patterns {};
    std::array<const mod::MotionSet*, base::kPatterns> motion {};
    mutable bool installed = false; // audio thread: the patterns and motion sets now belong to the bridge
};

// Frees a TrackExchange (message thread: collect(), or a post that failed).
void destroyTrackExchange(const void* object) noexcept;
} // namespace engine::bridge
