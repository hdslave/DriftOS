// The aftertouch's time stages (AT ATTACK, a machine preference; AT RELEASE, the project's and each AFTERTOUCH SETTING
// place's; own design, model/AftertouchLaw.h), per track, on the pressure the note router holds (a pad's pressure
// after the surface's static feel, or a keyboard's channel / poly pressure: the larger). Once per block, before the
// LFO stage (AT DEST) and the strip's pad mappings (AT MAPPINGS) read it; the MIDI stage eases the pad pressure it
// sends with the same times (ease()).
//
//   value v follows the pressure p (0–1): a rise eases in with the ATTACK time constant (OFF: at once); a fall is
//   followed at once, or with an explicit RELEASE by at most full scale per RELEASE time — while the pad is held and
//   after it is lifted.
//   AT DEST reads v (after a lift it glides back to 0); the AT MAPPINGS read v while pressed (0 lifted), and after the
//   lift each place fades back to its target's own value over its own RELEASE (mappingTimes(): a place's PROJECT is
//   the project's RELEASE; AUTO keeps the places' built-in fade, kAutoPlaceRelease).
//   With ATTACK OFF and RELEASE AUTO, v == p exactly: the behaviour from before these settings.
//
// Setters and process: audio thread (the bridge's control messages); no allocation, no locks.
#pragma once

#include "engine/BlockContext.h"
#include "model/Project.h"

#include <array>
#include <cstdint>
#include <span>

namespace engine::mod
{
// The AT MAPPINGS places' fade after a lift when AT RELEASE is AUTO (the places' built-in glide back).
inline constexpr double kAutoPlaceRelease = 0.06; // seconds

struct PadMappingTimes
{
    bool attack = false; // ATTACK set: a place takes the followed pressure as it is (no de-zipper of its own)
    float rise = 0.25f;  // per block: a place's weight back to 1 when pressed again during an explicit fade
    std::array<float, model::kRibbonItems> fall {};             // per block: the weight step after the lift (1 = at once)
    std::array<bool, model::kRibbonItems> explicitRelease {};   // the place's RELEASE is a chosen time (not AUTO)
};

class PressureFollow
{
public:
    PressureFollow() noexcept { prepare(base::kEngineRate); }
    void prepare(double sampleRate) noexcept;

    // ---- audio thread ----
    void setAttackMs(float ms) noexcept;                   // 0 = OFF
    void setReleaseMs(float ms) noexcept;                  // < 0 = AUTO, 0 = INSTANT
    void setPlaceReleaseMs(int place, float ms) noexcept;  // < 0 = the project's
    void process(std::span<const std::uint8_t> pressure) noexcept;

    std::span<const float> dest() const noexcept { return value_; } // AT DEST: 0–1
    std::span<const float> held() const noexcept { return held_; }  // AT MAPPINGS: 0–1 while pressed, 0 lifted
    const PadMappingTimes& mappingTimes() const noexcept { return times_; }
    // MIDI pressure out (0–127 units): one block's step from `current` toward `target`; eases() = either time is set.
    bool eases() const noexcept { return attackMs_ > 0.0f || releaseMs_ > 0.0f; }
    float ease(float current, float target) const noexcept;

    float attackMs() const noexcept { return attackMs_; }
    float releaseMs() const noexcept { return releaseMs_; }
    float placeReleaseMs(int place) const noexcept
    {
        return placeMs_[static_cast<std::size_t>(place & (model::kRibbonItems - 1))];
    }
    // Track exchange (Engine::exchangeTracks): the followed values move with their tracks.
    void exchangeTracks(int a, int b) noexcept;

private:
    void update() noexcept;

    double blockSeconds_ = kBlockFrames / base::kEngineRate;
    float attackMs_ = 0.0f, releaseMs_ = -1.0f;
    std::array<float, model::kRibbonItems> placeMs_ = [] {
        std::array<float, model::kRibbonItems> a {};
        a.fill(-1.0f);
        return a;
    }();
    float attackCoef_ = 1.0f, releaseStep_ = 1.0f; // per block, 0–1 units (1 = at once)
    PadMappingTimes times_ {};
    std::array<float, kTracks> value_ {}, held_ {};
};
} // namespace engine::mod
