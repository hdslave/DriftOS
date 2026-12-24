// The parameter catalogue (plan §4.2): ParamId is generated from params/catalogue.def, one ParamSpec per row. Lookups
// by id are an array index; by key (what files store) a binary search; by lock slot and stock CC a table.
//
// Model access works in parameter units: set() clamps (integral types rounded) and applies modelScale; a scope that
// does not fit the parameter (a track parameter without a track) or a lock-only parameter reads nothing and writes
// nothing. Message thread only: the engine never sees the model (it reads SceneImages).
#pragma once

#include "base/Types.h"
#include "params/ParamSpec.h"

#include <optional>
#include <span>
#include <string_view>

namespace params
{
enum class ParamId : std::uint16_t
{
#define APP_PARAM(Name, ...) Name,
#include "params/catalogue.def"
#undef APP_PARAM
    Count_
};
inline constexpr int kParamCount = static_cast<int>(ParamId::Count_);

// These LFO routes are sampled by the sequencer. TrackMute as an LFO destination vetoes
// a step only. The parameter itself and its locks still belong to the mixer.
constexpr bool isStepLfoTarget(ParamId id) noexcept
{
    return id == ParamId::SeqProbability || id == ParamId::TrackMute;
}

// The sample source reads these LFO destinations when a note starts.
constexpr bool isSampleRegionLfoTarget(ParamId id) noexcept
{
    return id == ParamId::PlaybackStart || id == ParamId::PlaybackLength;
}

constexpr ParamId fxParamId(int unit, int knob) noexcept
{
    constexpr ParamId first[] = {ParamId::Fx1P1, ParamId::Fx2P1, ParamId::Fx3P1,
                                 ParamId::Fx4P1, ParamId::Fx5P1, ParamId::Fx6P1};
    return static_cast<ParamId>(static_cast<int>(first[unit]) + knob);
}

constexpr int fxParamUnit(ParamId id) noexcept
{
    for (int unit = 0; unit < base::kInsertsPerTrack; ++unit)
        if (id >= fxParamId(unit, 0) && id <= fxParamId(unit, base::kKnobs - 1))
            return unit;
    return -1;
}

const ParamSpec& spec(ParamId id) noexcept;
std::span<const ParamSpec> catalogue() noexcept; // in ParamId order
const ParamSpec* find(std::string_view key) noexcept;
const ParamSpec* forLock(model::LockSlot slot) noexcept; // the parameter a step lock of this slot locks
double clampLock(model::LockSlot slot, double value) noexcept; // to what a step can hold; without a parameter, as it is
const ParamSpec* forMidiCc(int cc) noexcept;             // the stock's fixed CC (null: none or out of range)

std::optional<double> get(const model::Project& project, ParamId id, base::Scope scope) noexcept;
// True when the model changed.
bool set(model::Project& project, ParamId id, base::Scope scope, double value) noexcept;

// Pad pressure shares the strip's audio targets and also supports relative amp-envelope offsets.
inline bool isAftertouchTarget(const ParamSpec& s) noexcept
{
    return (s.has(kStripTarget) && ! s.key.starts_with("midi.")) ||
           (s.group == "AMP ENV" && s.has(kLfoTarget));
}

// The model's own value of the parameter (no clamping, no modelScale; an absent optional is 0): what an undo stores and
// restores, exactly (a value between the knob's steps, from an imported file, survives). The scope rules as above.
std::optional<double> getRaw(const model::Project& project, ParamId id, base::Scope scope) noexcept;
bool setRaw(model::Project& project, ParamId id, base::Scope scope, double modelValue) noexcept;

// The same for one track (a Track-scope parameter) or one scene (a Scene-scope parameter).
std::optional<double> get(const model::Track& track, ParamId id) noexcept;
bool set(model::Track& track, ParamId id, double value) noexcept;
std::optional<double> get(const model::Scene& scene, ParamId id) noexcept;
bool set(model::Scene& scene, ParamId id, double value) noexcept;
} // namespace params
