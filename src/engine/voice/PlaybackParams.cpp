#include "engine/voice/PlaybackParams.h"

#include <cmath>

namespace engine::voice
{
namespace
{
std::int64_t toFrames(float v) noexcept
{
    return v <= 0.0f ? 0 : static_cast<std::int64_t>(std::llround(static_cast<double>(v)));
}

PlaybackField fieldOfSlot(int slot) noexcept
{
    switch (slot)
    {
        case lockslot::Start: return PlaybackField::Start;
        case lockslot::LoopStart: return PlaybackField::LoopStart;
        case lockslot::Length: return PlaybackField::Length;
        case lockslot::Pitch: return PlaybackField::Pitch;
        case lockslot::TimeStretch: return PlaybackField::TimeStretch;
        case lockslot::Loop: return PlaybackField::Loop;
        case lockslot::Reverse: return PlaybackField::Reverse;
        default:
            if (slot >= lockslot::GrainFirst && slot < lockslot::GrainFirst + kGrainKnobs)
                return static_cast<PlaybackField>(static_cast<int>(PlaybackField::GrainJitter) + slot - lockslot::GrainFirst);
            return PlaybackField::Count;
    }
}

constexpr float clampf(float v, float lo, float hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }
} // namespace

PlaybackField playbackFieldOf(params::ParamId id) noexcept
{
    using params::ParamId;
    switch (id)
    {
        case ParamId::PlaybackPitch: return PlaybackField::Pitch;
        case ParamId::PlaybackStart: return PlaybackField::Start;
        case ParamId::PlaybackLoopStart: return PlaybackField::LoopStart;
        case ParamId::PlaybackLength: return PlaybackField::Length;
        case ParamId::PlaybackLoop: return PlaybackField::Loop;
        case ParamId::PlaybackStretch: return PlaybackField::TimeStretch;
        case ParamId::PlaybackReverse: return PlaybackField::Reverse;
        case ParamId::PlaybackBypass: return PlaybackField::Bypass;
        case ParamId::PlaybackGrainJitter: return PlaybackField::GrainJitter;
        case ParamId::PlaybackGrainSpeed: return PlaybackField::GrainSpeed;
        case ParamId::PlaybackGrainSize: return PlaybackField::GrainSize;
        case ParamId::PlaybackGrainDensity: return PlaybackField::GrainDensity;
        case ParamId::PlaybackGrainSpray: return PlaybackField::GrainSpray;
        case ParamId::PlaybackGrainSpread: return PlaybackField::GrainSpread;
        default: return PlaybackField::Count;
    }
}

void setField(PlaybackParams& p, PlaybackField field, float value) noexcept
{
    switch (field)
    {
        case PlaybackField::Pitch:
        {
            const float c = value * kPitchCentsPerUnit;
            p.pitchCents = c < -kMaxPitchCents ? -kMaxPitchCents : (c > kMaxPitchCents ? kMaxPitchCents : c);
            break;
        }
        case PlaybackField::Start: p.region.start = toFrames(value); break;
        case PlaybackField::LoopStart: p.region.loopStart = toFrames(value); break;
        case PlaybackField::Length: p.region.length = toFrames(value); break;
        case PlaybackField::Loop: p.region.loop = value >= 0.5f; break;
        case PlaybackField::Reverse: p.region.reverse = value >= 0.5f; break;
        case PlaybackField::Bypass: p.bypass = value >= 0.5f; break;
        case PlaybackField::TimeStretch:
        {
            const long m = std::lround(value);
            p.stretch = m <= 0 ? StretchMode::Off
                        : m == 1 ? StretchMode::Resample
                        : m == 2 ? StretchMode::MasterTempo
                                 : StretchMode::Grain;
            break;
        }
        case PlaybackField::GrainJitter:
        case PlaybackField::GrainSpeed:
        case PlaybackField::GrainSize:
        case PlaybackField::GrainDensity:
        case PlaybackField::GrainSpray:
        case PlaybackField::GrainSpread:
        {
            const int k = static_cast<int>(field) - static_cast<int>(PlaybackField::GrainJitter);
            const bool speed = field == PlaybackField::GrainSpeed; // −64…63, the others 0–127
            p.grain[static_cast<std::size_t>(k)] = clampf(value, speed ? -64.0f : 0.0f, speed ? 63.0f : 127.0f);
            break;
        }
        case PlaybackField::Count: break;
    }
}

bool PlaybackParamBlock::set(PlaybackField field, std::uint16_t scope, float value) noexcept
{
    if (field == PlaybackField::Count || scope > 0xFF)
        return false;
    setField(params_[(scope / kTracks) & (kScenes - 1)][scope % kTracks], field, value);
    return true;
}

void PlaybackLocks::resolveSlot(PlaybackParams& p, int slot, std::uint64_t locked, std::uint64_t& held,
                                std::uint64_t bit, const float* values, const std::uint8_t* change) noexcept
{
    if (locked & bit)
    {
        const float v = values[slot];
        setField(p, fieldOfSlot(slot), v);
        const auto kind = change != nullptr ? static_cast<LockChange>(change[slot]) : LockChange::Revert;
        if (kind == LockChange::Revert)
            held &= ~bit;
        else
        {
            held |= bit;
            heldValue_[slot] = v;
        }
    }
    else if (held & bit)
        setField(p, fieldOfSlot(slot), heldValue_[slot]);
}

PlaybackParams PlaybackLocks::resolve(const PlaybackParams& base, std::uint64_t mask, const float* values,
                                      const std::uint8_t* change, std::uint64_t maskHi) noexcept
{
    PlaybackParams p = base;
    if (values == nullptr)
        mask = maskHi = 0;
    for (const int slot : lockslot::kPlaybackSlots)
        resolveSlot(p, slot, mask, held_, std::uint64_t {1} << slot, values, change);
    constexpr int kWord = 64; // the slots of one mask word (LockSet::mask, then maskHi)
    for (int slot = lockslot::GrainFirst; slot < lockslot::GrainFirst + kGrainKnobs; ++slot) // the GRAIN knobs
    {
        const bool hi = slot >= kWord;
        resolveSlot(p, slot, hi ? maskHi : mask, hi ? heldHi_ : held_, std::uint64_t {1} << (slot % kWord), values,
                    change);
    }
    return p;
}
} // namespace engine::voice
