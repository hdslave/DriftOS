// The per-block working set the engine's steps read and write (plan §5.1): fixed size, allocated once with the engine,
// never resized. "active" bits let empty stages cost almost nothing: a track whose bit is clear is skipped by the
// strips and bus sums (its buffer content is then unspecified, never read).
#pragma once

#include "base/TrackFeed.h"
#include "engine/Block.h"
#include "engine/Topology.h"
#include "model/InputCodes.h"

#include <array>
#include <cstdint>
#include <limits>

namespace engine
{
struct BlockBuffers
{
    std::array<StereoBlock, kTracks> track {}; // step 9: one block per track (post-fader after the mixer)
    std::uint32_t activeTracks = 0;            // bit t = track t produced audio this block
    // Each strip writes its own dry tap before the mixer changes it. Read only captured, active tracks after join.
    std::array<StereoBlock, kTracks> cueTap {};
    std::uint16_t cueCapture = 0; // selected pads and any still fading out
    base::TrackFeed trackFeed;    // the last block of the tracks a plug-in listens to (each strip writes its own)
    StereoBlock mainBus {}, sendBus {}, aux {}, master {};
    bool sendActive = false, auxActive = false;
    // What only the headphones play, at unity whatever their cue: the BROWSE preview with PREVIEW MONITOR = HEADPHONES
    // (Engine::setPreviewPhonesOnly). Not in the master, so MAIN, the outputs and resampling never hear it.
    // The click joins it with METRONOME MONITOR = HEADPHONES (mix::ClickMonitor).
    StereoBlock phonesAux {};
    bool phonesAuxActive = false;
    // As aux, but only in the master: the click with METRONOME MONITOR = MASTER.
    StereoBlock masterAux {};
    bool masterAuxActive = false;
    // Step 1: this block's engine input channels (model/InputCodes.h order, one block late; null = absent). The input
    // stage (engine/taps/InputStage) replaces a channel the soft limiter shapes with its post-limiter copy.
    std::array<const float*, model::input::kMaxInputs> inputs {};
    // The monitored input (the sampler's SOURCE, LINE IN while it resamples): the input monitor, the input meter and
    // the BPM detection; null = no input. Set by the input stage.
    const float* inputL = nullptr;
    const float* inputR = nullptr;
    // Step 13: the block each logical output port plays this block (port[2p] = L, port[2p + 1] = R of OutPort p),
    // then the direct outputs 1–8 (port[kDirectFirst + n]); null = silent (the block adapter writes zeros).
    std::array<const float*, kOutputChannels> port{};
    // Steps 3 and 5: where the pattern is (written by the transport stage and the scene/pattern switcher).
    struct Timing
    {
        std::uint8_t scene = 0, pattern = 0; // current scene / pattern this block
        double patternStartPpq = 0.0;        // PPQ at which the current pattern's step 1 started
        struct Boundary
        {
            bool has = false;                // a queued switch lands inside this block
            std::uint8_t frame = 0;          // 0 … kBlockFrames − 1
            double ppq = 0.0;
            double barBpm = 0.0; // the bars' tempo from it (SCENE BPM, an arrangement row's; Engine); 0 = none
        } boundary;
        double nextSwitchPpq = std::numeric_limits<double>::infinity(); // a queued switch beyond this block
        double nextSwitchBarBpm = 0.0; // the bars' tempo that switch sets (its SCENE BPM; Engine); 0 = unchanged
        bool preCount = false;               // recording pre-count running (the transport plays no pattern)
        bool sceneChanged = false;           // the scene changed at the start or at the boundary of this block
    } timing;
};
} // namespace engine
