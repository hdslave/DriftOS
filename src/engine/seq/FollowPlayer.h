// FOLLOW ACTIONS on the audio thread (ported from tristantinus's SP-16 APP, its own design; reimplemented on this
// engine's switcher, pattern chain and arranger). Runs in step 5 right after the transport, before the pattern chain
// (engine/seq/ChainPlayer.h), and drives the switcher through its boundary contract like the chain does: the pass end
// B comes from ChainPlayer::patternEndInBlock, and a request made in that block (requestAtPassEnd) lands exactly on B
// whatever PATTERN QUANTIZE is.
//
//   process(ctx, timing, switcher, chain, arrangerEngaged, sequencer) → true = STOP (the engine sends Stop(1); the
//   transport stops at the next block start and the sequencer is fenced at B, so nothing of the next pass sounds)
//     at the pass end B: count the pass that ended, then at most one kind of action, decided now and landing on B
//       1. SCENE   the playing scene's rule (COUNT in plays of any pattern, or in bars): another scene on the same
//                  pattern number, or STOP. A scene rule that fires wins over the pattern and track rules of the pass.
//       2. PATTERN the playing pattern's rule (COUNT in its plays): another pattern of the scene, or STOP. A running
//                  chain counts as one: its first entry's rule, counted in whole chain cycles, decided at the end of
//                  its last entry (NEXT after its last entry, PREV before its first, OTHER outside it); the action ends
//                  the chain.
//       3. TRACKS  (not during a chain) per track, the rule of the pattern whose steps it plays now: from B it plays
//                  another pattern's steps (Sequencer::setTrackSources); that track counts from 1 again.
//     "With steps": a pattern with a trigger on any track (on that track, for a track rule); a scene with such a pattern.
//
// Rules (our choices):
//   - The counts start at PLAY (CONTINUE too) and when another pattern or scene starts to play, also one that plays
//     shorter than a pass (P, Q, back to P: P counts from 1); a new chain plan starts its cycle count again. Every
//     track is back on its own steps when another pattern plays, the transport stops or starts again, or song mode
//     takes over.
//   - Song mode (the arranger engaged) overrides: no follow action is decided and nothing is counted (the song is the
//     plan); turning song mode off starts the counts again.
//   - The user goes first: with a scene / pattern request pending at B, or while switching is blocked (SAMPLING /
//     EDIT), the pass is counted but nothing is decided (a rule due then fires COUNT plays later).
//   - CHANCE is rolled with a seeded generator that starts from a fixed seed when the engine is made, so an offline
//     render (its own engine) makes the same choices every time; live playing continues the sequence.
//
// Real-time: noexcept, no allocation; per block one boundary computation while playing; at a pass end at most 16 + 16
// rule checks and one pick over 16 slots (a scene pick reads the 16 × 16 installed patterns' step masks).
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/seq/ChainPlayer.h"
#include "engine/seq/FollowCore.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/seq/Sequencer.h"
#include "model/FollowRule.h"

#include <array>
#include <cstdint>
#include <utility>

namespace engine::seq
{
class FollowPlayer
{
public:
    // ---- scene images (installScene) ----
    void setSceneRule(int scene, const model::FollowRule& r) noexcept
    {
        sceneRules_[static_cast<std::size_t>(scene & (kScenes - 1))] = r;
    }
    const model::FollowRule& sceneRule(int scene) const noexcept
    {
        return sceneRules_[static_cast<std::size_t>(scene & (kScenes - 1))];
    }
    void seed(std::uint32_t s) noexcept { rng_.seed(s); } // tests
    // Track exchange (Engine::exchangeTracks): the playing scene's tracks a and b swap their source and count.
    void exchangeTracks(int scene, int a, int b) noexcept
    {
        if (scene != scene_ || a == b)
            return;
        const auto i = static_cast<std::size_t>(a & (kTracks - 1)), j = static_cast<std::size_t>(b & (kTracks - 1));
        std::swap(src_[i], src_[j]);
        std::swap(trackPlays_[i], trackPlays_[j]);
    }

    // ---- step 5, after the transport, before the pattern chain ----
    bool process(const BlockContext& ctx, const BlockBuffers::Timing& timing, ScenePatternSwitcher& sw, ChainPlayer& chain,
                 bool arrangerEngaged, Sequencer& seq) noexcept;
    // The switcher's pass ended at `at` (this block): count it and decide. Returns true for STOP. Public for tests.
    bool onPassEnd(ScenePatternSwitcher& sw, ChainPlayer& chain, Sequencer& seq, double at) noexcept;

    // ---- reads (tests, diagnostics) ----
    long long plays() const noexcept { return plays_; }           // plays of the playing pattern (the last pass end)
    long long scenePlays() const noexcept { return scenePlays_; }
    long long trackPlays(int track) const noexcept { return trackPlays_[static_cast<std::size_t>(track & (kTracks - 1))]; }
    int trackSource(int track) const noexcept { return src_[static_cast<std::size_t>(track & (kTracks - 1))]; }
    std::uint32_t actions() const noexcept { return actions_; }  // follow actions taken (switches, track sets, stops)

private:
    void restart() noexcept;                     // the counts start again (PLAY, song mode)
    void enter(int scene, int pattern) noexcept; // another pattern plays: its counts start again
    bool stop(ChainPlayer& chain, Sequencer& seq, double at) noexcept;

    std::array<model::FollowRule, kScenes> sceneRules_ {};
    follow::Rng rng_ {};
    bool running_ = false;                // the transport played the previous block (outside song mode)
    int scene_ = -1, pattern_ = -1;       // the pattern whose passes are counted (−1 = none yet)
    long long plays_ = 0, scenePlays_ = 0, chainCycles_ = 0;
    double sceneBars_ = 0.0;
    std::uint32_t chainSeen_ = 0; // the chain whose cycles are counted (ChainPlayer::installs, 0 = none)
    std::array<long long, kTracks> trackPlays_ {};
    std::array<std::int8_t, kTracks> src_ {}; // each track's source pattern (−1 = its own); see restart()
    std::uint32_t actions_ = 0;
};
} // namespace engine::seq
