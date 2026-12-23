// Playback parameters: the PLAYBACK catalogue rows, parameter-change targets per [scene][track], step-lock
// resolution (SEQ-021 Revert / Hold) and the grid ↔ frame helper (PLY-004, model/PlaybackGrid.h).
#include "engine/voice/PlaybackParams.h"
#include "model/PlaybackGrid.h"
#include "params/Params.h"

#include "VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace pb = model::playback;
using engine::voice::PlaybackField;

TEST_CASE("voice.params: every PLAYBACK parameter of the catalogue maps to its voice field", "[voice][params]")
{
    using params::ParamId;
    namespace slot = engine::voice::lockslot;
    const struct
    {
        ParamId id;
        PlaybackField field;
        int lock; // the lock slot the voice resolves, -1 = not lockable
    } rows[] = {{ParamId::PlaybackPitch, PlaybackField::Pitch, slot::Pitch},
                {ParamId::PlaybackStart, PlaybackField::Start, slot::Start},
                {ParamId::PlaybackLoopStart, PlaybackField::LoopStart, slot::LoopStart},
                {ParamId::PlaybackLength, PlaybackField::Length, slot::Length},
                {ParamId::PlaybackLoop, PlaybackField::Loop, slot::Loop},
                {ParamId::PlaybackStretch, PlaybackField::TimeStretch, slot::TimeStretch},
                {ParamId::PlaybackReverse, PlaybackField::Reverse, slot::Reverse},
                {ParamId::PlaybackBypass, PlaybackField::Bypass, -1}};
    for (const auto& r : rows)
    {
        const auto& s = params::spec(r.id);
        INFO(std::string(s.key));
        CHECK(s.group == "PLAYBACK");
        CHECK(engine::voice::playbackFieldOf(r.id) == r.field);
        if (r.lock >= 0)
        {
            REQUIRE(s.lockSlot.has_value());
            CHECK(static_cast<int>(*s.lockSlot) == r.lock);
        }
    }
    CHECK(params::spec(ParamId::PlaybackPitch).unit == "st"); // kPitchCentsPerUnit converts to cents
    CHECK(engine::voice::playbackFieldOf(ParamId::SliceNumber) == PlaybackField::Count);
    CHECK(engine::voice::playbackFieldOf(ParamId::EnvAttack) == PlaybackField::Count);
}

TEST_CASE("voice.params: ParamChange values land in their [scene][track] slot in voice units", "[voice][params]")
{
    auto block = std::make_unique<engine::voice::PlaybackParamBlock>();
    const std::uint16_t scope = (3 << 4) | 9; // scene 4, track 10
    CHECK(block->set(PlaybackField::Pitch, scope, 7.5f));
    CHECK(block->set(PlaybackField::Start, scope, 1000.0f));
    CHECK(block->set(PlaybackField::LoopStart, scope, 1500.0f));
    CHECK(block->set(PlaybackField::Length, scope, 16777215.0f));
    CHECK(block->set(PlaybackField::Loop, scope, 1.0f));
    CHECK(block->set(PlaybackField::Reverse, scope, 1.0f));
    CHECK(block->set(PlaybackField::TimeStretch, scope, 2.0f));
    CHECK(block->set(PlaybackField::Bypass, scope, 1.0f));
    CHECK_FALSE(block->set(PlaybackField::Count, scope, 1.0f));
    CHECK_FALSE(block->set(PlaybackField::Pitch, 0xFFFF, 1.0f)); // project scope: not a track value
    const auto& p = block->at(3, 9);
    CHECK(p.pitchCents == 750.0f);
    CHECK(p.region.start == 1000);
    CHECK(p.region.loopStart == 1500);
    CHECK(p.region.length == 16777215);
    CHECK(p.region.loop);
    CHECK(p.region.reverse);
    CHECK(p.stretch == model::StretchMode::MasterTempo);
    CHECK(p.bypass);
    CHECK(block->at(0, 9).pitchCents == 0.0f); // other scenes untouched
    CHECK(block->at(3, 8).region.start == 0);
    block->set(PlaybackField::Pitch, scope, 99.0f);
    CHECK(block->at(3, 9).pitchCents == engine::voice::kMaxPitchCents);
}

TEST_CASE("voice.locks: locked values apply to one note and revert, Hold keeps them", "[voice][locks]")
{
    namespace slot = engine::voice::lockslot;
    engine::voice::PlaybackLocks locks;
    engine::voice::PlaybackParams base;
    base.region.start = 10;
    base.pitchCents = 100;
    float values[35] {};
    std::uint8_t change[35] {};
    values[slot::Start] = 500;
    values[slot::Pitch] = -12; // semitones (the ParamSpec unit)
    values[slot::Reverse] = 1;
    change[slot::Pitch] = static_cast<std::uint8_t>(engine::voice::LockChange::Hold);
    const std::uint64_t mask = (1ull << slot::Start) | (1ull << slot::Pitch) | (1ull << slot::Reverse) | (1ull << 0);
    auto p = locks.resolve(base, mask, values, change);
    CHECK(p.region.start == 500);
    CHECK(p.pitchCents == -1200.0f);
    CHECK(p.region.reverse);
    // The next trigger without locks: Start and Reverse revert, the held pitch stays.
    p = locks.resolve(base, 0, nullptr, nullptr);
    CHECK(p.region.start == 10);
    CHECK_FALSE(p.region.reverse);
    CHECK(p.pitchCents == -1200.0f);
    // A Revert lock of the slot ends the hold after its note.
    values[slot::Pitch] = 3;
    change[slot::Pitch] = 0;
    p = locks.resolve(base, 1ull << slot::Pitch, values, change);
    CHECK(p.pitchCents == 300.0f);
    CHECK(locks.resolve(base, 0, nullptr, nullptr).pitchCents == 100.0f);
}

TEST_CASE("voice.locks: any set of locks and holds resolves slot by slot", "[voice][locks]")
{
    using engine::voice::LockChange;
    namespace slot = engine::voice::lockslot;
    std::vector<std::pair<int, PlaybackField>> slots {
        {slot::Start, PlaybackField::Start},   {slot::LoopStart, PlaybackField::LoopStart},
        {slot::Length, PlaybackField::Length}, {slot::Pitch, PlaybackField::Pitch},
        {slot::TimeStretch, PlaybackField::TimeStretch}, {slot::Loop, PlaybackField::Loop},
        {slot::Reverse, PlaybackField::Reverse}};
    const auto after = [](PlaybackField first, int k) { return static_cast<PlaybackField>(static_cast<int>(first) + k); };
    for (int k = 0; k < engine::voice::kGrainKnobs; ++k)
        slots.emplace_back(slot::GrainFirst + k, after(PlaybackField::GrainJitter, k));
    for (int k = 0; k < slot::kWaveSlots; ++k)
        slots.emplace_back(slot::WaveFirst + k, after(PlaybackField::WavePosition, slot::kWaveKnobOfSlot[k]));
    std::mt19937 random(5);
    const auto below = [&](int n) { return std::uniform_int_distribution<int>(0, n - 1)(random); };
    engine::voice::PlaybackLocks locks;
    std::array<bool, 128> held {};
    std::array<float, 128> heldValue {}, values {};
    std::array<std::uint8_t, 128> change {};
    auto block = std::make_unique<engine::voice::PlaybackParamBlock>();
    for (int note = 0; note < 4000; ++note)
    {
        // None, one or many of the slots, and always one that is no playback slot.
        std::uint64_t mask = 1, maskHi = 0;
        const int among = below(3) == 0 ? 1 : 2 + below(30);
        for (const auto& [s, field] : slots)
        {
            values[static_cast<std::size_t>(s)] = static_cast<float>(below(60));
            change[static_cast<std::size_t>(s)] = static_cast<std::uint8_t>(below(4) == 0 ? LockChange::Hold : LockChange::Revert);
            if (note % 3 != 0 && below(among) == 0)
                (s < 64 ? mask : maskHi) |= std::uint64_t {1} << (s % 64);
        }
        const bool any = note % 5 != 0;
        block->set(PlaybackField::Pitch, 0, static_cast<float>(note % 24));
        block->set(PlaybackField::GrainSize, 0, static_cast<float>(note % 100));
        const auto base = block->at(0, 0);
        const auto got = locks.resolve(base, mask, any ? values.data() : nullptr, change.data(), maskHi);
        auto want = std::make_unique<engine::voice::PlaybackParamBlock>();
        want->at(0, 0) = base;
        for (const auto& [s, field] : slots)
        {
            const auto i = static_cast<std::size_t>(s);
            if (any && ((s < 64 ? mask : maskHi) >> (s % 64) & 1) != 0)
            {
                held[i] = change[i] == static_cast<std::uint8_t>(LockChange::Hold);
                heldValue[i] = values[i];
                want->set(field, 0, values[i]);
            }
            else if (held[i])
                want->set(field, 0, heldValue[i]);
        }
        const auto& w = want->at(0, 0);
        CAPTURE(note, mask, maskHi, any);
        CHECK(got.region.start == w.region.start);
        CHECK(got.region.loopStart == w.region.loopStart);
        CHECK(got.region.length == w.region.length);
        CHECK(got.region.loop == w.region.loop);
        CHECK(got.region.reverse == w.region.reverse);
        CHECK(got.pitchCents == w.pitchCents);
        CHECK(got.stretch == w.stretch);
        CHECK(got.bypass == w.bypass);
        CHECK(got.grain == w.grain);
        CHECK(got.wave == w.wave);
    }
}

TEST_CASE("voice.grid: grid positions and frames (PLY-004), coarse steps (PLY-002), CC mapping (PLY-003)",
          "[voice][grid]")
{
    static_assert(pb::gridFrame(1, 16, 1600) == 0);
    static_assert(pb::gridFrame(16, 16, 1600) == 1500);
    static_assert(pb::gridFrame(99, 16, 1600) == 1500); // clamped to N
    static_assert(pb::gridPosition(0, 16, 1600) == 1);
    static_assert(pb::gridPosition(149, 16, 1600) == 2);
    static_assert(pb::gridPosition(150, 16, 1600) == 2); // a tie goes to the earlier position
    static_assert(pb::gridPosition(151, 16, 1600) == 3);
    static_assert(pb::gridPosition(1600, 16, 1600) == 16);
    static_assert(pb::snapToGrid(1234, 16, 1600) == 1200);
    static_assert(pb::coarseStep(44100) == 344);
    static_assert(pb::coarseStep(50) == 1);
    static_assert(pb::ccToFrame(0, 1000) == 0);
    static_assert(pb::ccToFrame(127, 1000) == 1000);
    static_assert(pb::ccToFrame(64, 1000) == 504);
    for (int count : {1, 3, 16, 64})
        for (std::int64_t frames : {1LL, 7LL, 1000LL, 44100LL * 60 * 10})
            for (int n = 1; n <= count; ++n)
            {
                INFO(count << " " << frames << " " << n);
                if (frames >= count)
                    REQUIRE(pb::gridPosition(pb::gridFrame(n, count, frames), count, frames) == n); // round trip
                REQUIRE(pb::gridFrame(n, count, frames) < frames);
            }
    CHECK(pb::clampGridCount(0) == 1);
    CHECK(pb::clampGridCount(100) == pb::kMaxGridCount);
}

TEST_CASE("voice.params: TIME STRETCH 3 is GRAIN; the GRAIN knobs map, clamp and resolve their lock slots",
          "[voice][params][grain]")
{
    using params::ParamId;
    const ParamId ids[] = {ParamId::PlaybackGrainJitter, ParamId::PlaybackGrainSpeed,   ParamId::PlaybackGrainSize,
                           ParamId::PlaybackGrainDensity, ParamId::PlaybackGrainSpray, ParamId::PlaybackGrainSpread};
    for (int k = 0; k < engine::voice::kGrainKnobs; ++k)
    {
        const auto field = engine::voice::playbackFieldOf(ids[k]);
        CHECK(static_cast<int>(field) == static_cast<int>(PlaybackField::GrainJitter) + k);
        REQUIRE(params::spec(ids[k]).lockSlot.has_value());
        CHECK(static_cast<int>(*params::spec(ids[k]).lockSlot) == engine::voice::lockslot::GrainFirst + k);
    }
    auto block = std::make_unique<engine::voice::PlaybackParamBlock>();
    const std::uint16_t scope = (1 << 4) | 2;
    CHECK(block->set(PlaybackField::TimeStretch, scope, 3.0f));
    CHECK(block->at(1, 2).stretch == model::StretchMode::Grain);
    CHECK(block->set(PlaybackField::GrainSpeed, scope, -200.0f));
    CHECK(block->set(PlaybackField::GrainSize, scope, 300.0f));
    CHECK(block->set(PlaybackField::GrainSpray, scope, 33.0f));
    const auto& p = block->at(1, 2);
    CHECK(p.grain[1] == -64.0f);
    CHECK(p.grain[2] == 127.0f);
    CHECK(p.grain[4] == 33.0f);
    CHECK(p.grain[0] == 0.0f);   // the defaults: model::Playback::grain
    CHECK(p.grain[3] == 80.0f);
    CHECK(block->at(0, 2).grain[4] == 0.0f); // other scenes untouched
}

TEST_CASE("voice.params: TIME STRETCH 4 is WAVE; the WAVE knobs map, clamp and resolve their lock slots; FRAME SIZE "
          "is no lock",
          "[voice][params][wave]")
{
    using params::ParamId;
    const ParamId ids[] = {ParamId::PlaybackWavePosition, ParamId::PlaybackWaveScan,   ParamId::PlaybackWaveFrameSize,
                           ParamId::PlaybackWaveMorph,    ParamId::PlaybackWaveDetune, ParamId::PlaybackWaveTone};
    int slots = 0;
    for (int k = 0; k < engine::voice::kWaveKnobs; ++k)
    {
        const auto field = engine::voice::playbackFieldOf(ids[k]);
        CHECK(static_cast<int>(field) == static_cast<int>(PlaybackField::WavePosition) + k);
        const auto& spec = params::spec(ids[k]);
        CHECK(spec.lockSlot.has_value() == (k != 2));
        CHECK(spec.has(params::kLfoTarget) == (k != 2));
        if (! spec.lockSlot)
            continue;
        CHECK(static_cast<int>(*spec.lockSlot) == engine::voice::lockslot::WaveFirst + slots);
        CHECK(engine::voice::lockslot::kWaveKnobOfSlot[static_cast<std::size_t>(slots)] == k);
        ++slots;
    }
    CHECK(slots == engine::voice::lockslot::kWaveSlots);
    auto block = std::make_unique<engine::voice::PlaybackParamBlock>();
    const std::uint16_t scope = (1 << 4) | 2;
    CHECK(block->set(PlaybackField::TimeStretch, scope, 4.0f));
    CHECK(block->at(1, 2).stretch == model::StretchMode::Wave);
    CHECK(block->set(PlaybackField::TimeStretch, scope, 5.0f));
    CHECK(block->at(1, 2).stretch == model::StretchMode::TwoBand);
    CHECK(block->set(PlaybackField::TimeStretch, scope, 9.0f)); // past the last mode
    CHECK(block->at(1, 2).stretch == model::StretchMode::TwoBand);
    CHECK(block->set(PlaybackField::WaveScan, scope, -200.0f));
    CHECK(block->set(PlaybackField::WaveFrameSize, scope, 9.0f));
    CHECK(block->set(PlaybackField::WaveDetune, scope, 300.0f));
    CHECK(block->set(PlaybackField::WavePosition, scope, 33.0f));
    const auto& p = block->at(1, 2);
    CHECK(p.wave[1] == -64.0f);
    CHECK(p.wave[2] == 5.0f);
    CHECK(p.wave[4] == 127.0f);
    CHECK(p.wave[0] == 33.0f);
    CHECK(p.wave[3] == 127.0f); // the defaults: model::Playback::wave
    CHECK(p.wave[5] == 127.0f);
    CHECK(block->at(0, 2).wave[0] == 0.0f); // other scenes untouched
}
