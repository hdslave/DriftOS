// The track exchanges the message thread posted that engine events still in the queue may predate: the exchange hooks
// run when the bundle is posted, the engine applies it at its next block. The engine stamps every event with the
// number of exchanges it had applied (EngineEvent::exchanges), so an event stamped before an exchange names that
// exchange's two tracks as they were. translate() moves them through each exchange the event predates, in order, and
// the recorder and the performer find the tracks where the model has them: a recorded hit, an erased step, a MIDI IN
// key's length or CC, a mute latch's track bits. UI thread only.
#pragma once

#include "engine/EngineEvent.h"
#include "engine/ExchangeBits.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace domain
{
class EventExchange
{
public:
    static constexpr std::size_t kMax = 64; // exchanges kept (posted between two drains of the queue: one UI frame)
    // The `serial`-th exchange posted to the engine (EngineSync's count of posted exchanges) swapped a and b of
    // `scene`.
    void posted(std::uint32_t serial, int scene, int a, int b)
    {
        if (log_.size() >= kMax)
            log_.erase(log_.begin());
        log_.push_back({serial, scene, a, b});
    }
    // An event popped from the queue, its tracks made the model's. `currentScene` stands for an event that names no
    // scene (−1: the recorder's current one).
    void translate(engine::EngineEvent& e, int currentScene)
    {
        // Applied before e was pushed: done with (the queue is in order).
        std::erase_if(log_, [&](const Posted& x) { return ! predates(e.exchanges, x.serial); });
        for (const auto& x : log_)
            apply(e, x, currentScene);
    }
    std::size_t pending() const noexcept { return log_.size(); }

private:
    struct Posted
    {
        std::uint32_t serial = 0;
        int scene = 0, a = 0, b = 0;
    };
    // An event stamped `stamp` was pushed before the engine applied exchange `serial` (wrap-safe).
    static bool predates(std::uint32_t stamp, std::uint32_t serial) noexcept
    {
        return static_cast<std::int32_t>(serial - stamp) > 0;
    }
    static void apply(engine::EngineEvent& e, const Posted& x, int currentScene) noexcept
    {
        using Kind = engine::EngineEvent::Kind;
        const int scene = e.kind == Kind::MidiParam ? e.step : e.scene >= 0 ? e.scene : currentScene;
        if (scene != x.scene)
            return;
        switch (e.kind)
        {
            case Kind::RecordedHit:
            case Kind::ErasedStep:
            case Kind::RecordedLength:
            case Kind::MidiParam: e.track = static_cast<std::uint8_t>(engine::exchangedTrack(e.track, x.a, x.b)); break;
            case Kind::MuteLatch:
            {
                const auto muted = static_cast<std::uint16_t>(e.value);
                e.value = static_cast<std::int16_t>(engine::exchangeBits(muted, x.a, x.b));
                e.unmuted = engine::exchangeBits(e.unmuted, x.a, x.b);
                break;
            }
            default: break; // no track (MidiActivity's `track` is a port)
        }
    }
    std::vector<Posted> log_;
};
} // namespace domain
