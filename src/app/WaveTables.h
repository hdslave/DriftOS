// TIME STRETCH WAVE's tables (engine/voice/wave/WaveTable.h), built off the audio thread and installed into the
// engine per scene and track. Once per UI frame the host compares every WAVE track's sample, region (START, LENGTH) and
// FRAME SIZE (domain/WaveSource.h, shared with RENDER AUDIO) with the table it installed; a change starts a build on
// the library's workers (one at a time per track: a knob turned on keeps the newest region for the next build), and the
// finished table is installed through EngineBridge (InstallKind::WaveTable). Tables are shared: the tracks and scenes
// that play the same region of the same sample hold one table, and RENDER AUDIO's files hold it too (find()). A track
// that leaves WAVE (or loses its sample) gets no table, so its memory is freed.
//
// Until its table is installed a WAVE note is silent. Message thread only; create after the engine and the sample host
// and destroy before them (completions still queued when it goes are dropped).
#pragma once

#include "app/ChangeGate.h"
#include "base/Limits.h"
#include "domain/WaveSource.h"
#include "model/Project.h"

#include <array>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace edit
{
class CommandBus;
}
namespace engine::bridge
{
class EngineBridge;
}
namespace engine::voice::wave
{
struct WaveTable;
}
namespace services::library
{
class TrackSamples;
class Workers;
} // namespace services::library

namespace app
{
class WaveTables
{
public:
    WaveTables(services::library::Workers& workers, const services::library::TrackSamples& samples,
               engine::bridge::EngineBridge& bridge);
    ~WaveTables();
    WaveTables(const WaveTables&) = delete;
    WaveTables& operator= (const WaveTables&) = delete;

    void frame(const edit::CommandBus& bus);
    int building() const noexcept { return building_; } // builds in flight (tests)
    // The table built from `source` while a track plays it (or a render holds it), else null.
    std::shared_ptr<const engine::voice::wave::WaveTable> find(const domain::wave::Source& source);

private:
    using Key = domain::wave::Source;
    struct Slot
    {
        Key sent {};       // what the engine holds (buffer null = no table: the engine starts with none, so a track
                           // that never plays WAVE posts nothing)
        bool valid = true; // false = the last install did not reach the engine (the queue was full): sent again
        bool busy = false;  // a build for this slot is in flight
    };
    using Table = std::shared_ptr<const engine::voice::wave::WaveTable>;

    bool install(int scene, int track, const Table& table, const Key& key);

    services::library::Workers& workers_;
    const services::library::TrackSamples& samples_;
    engine::bridge::EngineBridge& bridge_;
    std::vector<Slot> slots_;
    std::array<ChangeGate<1>, base::kScenes> gates_ {};    // a scene's edits: reading its WAVE tracks walks every lock
    std::array<std::uint16_t, base::kScenes> waveTracks_ {}; // domain::wave::tracksOf
    std::array<bool, base::kScenes> settled_ {};           // no WAVE track, no table installed and no build running
    std::vector<std::pair<Key, std::weak_ptr<const engine::voice::wave::WaveTable>>> cache_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    int building_ = 0;
};
} // namespace app
