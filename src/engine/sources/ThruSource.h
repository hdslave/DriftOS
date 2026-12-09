// The source of a THRU track (plan §5.2; ported from v1 engine/trigger/TrackSource, its Thru half): the audio input
// its THRU SOURCE names, with no envelope. Unity pass-through is bit-exact (NFR-030); switching the track to or from
// THRU fades the input in or out over 2 ms (TRK-002). LINE IN MONO sums L+R.
#pragma once

#include "base/Compiler.h"
#include "engine/Block.h"
#include "model/InputCodes.h"

namespace engine::sources
{
class alignas(kCacheLine) ThruSource
{
public:
    void prepare(double sampleRate) noexcept;
    void setActive(bool on) noexcept { active_ = on; } // the track is THRU: fade in; else fade out
    bool active() const noexcept { return active_; }
    void setInput(int code) noexcept { input_ = model::input::decode(code); }
    const model::input::InputChoice& input() const noexcept { return input_; }
    // Start the selected input's crossfade at this frame of the next render.
    void scheduleInput(int offset) noexcept;
    bool sounding() const noexcept { return gain_ > 0.0f; }

    // in[0 … numIn): this block's engine input channels (model/InputCodes.h order; null = absent). Writes (add =
    // false) or adds (add = true) one block into l/r; false = nothing written.
    bool render(const float* const* in, int numIn, float* l, float* r, bool add) noexcept;

private:
    model::input::InputChoice input_ {}; // LINE IN
    model::input::InputChoice playing_, previous_;
    int fadeFrames_ = 88, routeFramesLeft_ = 0, waitFrames_ = 0;
    float lastL_ = 0, lastR_ = 0, fromL_ = 0, fromR_ = 0;
    bool holdPrevious_ = false, active_ = false;
    float gain_ = 0.0f, step_ = 1.0f / 88.0f;
};
} // namespace engine::sources
