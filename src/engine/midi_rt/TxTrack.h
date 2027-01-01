// What a MIDI / AS-1 track transmits (plan §9.5, Appendix A.4): the MidiTrackData values of one [scene][track] as
// the MIDI stage holds them (SceneImage → Engine::installScene, live edits → ParamApply), and the wire facts of the
// instrument profile (the profile's names and defaults for the UI are in midi/Profiles, which checks them against
// these).
#pragma once

#include "base/Limits.h"
#include "params/Params.h"

#include <array>
#include <cstdint>

namespace model
{
struct MidiTrack;
enum class MidiControlMode : std::uint8_t;
}

namespace engine::midi_rt
{
inline constexpr int kCcSlots = 4 + base::kKnobs; // CC1 P3–6, then CC2 P1–6

struct TxControl
{
    model::MidiControlMode mode {};
    std::uint16_t number = 0, value = 0;
    bool active = false;
};

struct TxTrack
{
    std::array<std::int16_t, base::kMidiNotesPerStep> notes {60};
    bool sampleChord = false;
    int strum = 0; // NOTE 0–119, NOTE2–8 −127…127 (0 OFF)
    std::uint8_t velocity = 100; // 0 = OFF (the pad / step velocity)
    // TRACK SETTING VELOCITY (env.velocitySensitive): OFF plays a PLUGIN track's notes at full velocity, as a SAMPLE
    // track plays at its AMP ENVELOPE VELOCITY. MIDI / AS-1 tracks keep the stock MIDI NOTE VELOCITY above.
    bool velocitySensitive = true;
    float length = 1.0f;         // steps, 0.25–64
    std::int16_t pitchBend = 0;  // −8192…8191
    std::uint8_t aftertouch = 0;
    std::uint8_t padAftertouchMode = 0;
    bool pitchBendActive = false, aftertouchActive = false;
    bool cc1Bypass = false, cc2Bypass = false;
    std::array<std::uint8_t, kCcSlots> ccNumber {7, 1, 2, 10, 71, 72, 73, 74, 75, 76};
    std::array<std::uint8_t, kCcSlots> ccValue {};
    std::array<bool, kCcSlots> ccActive {};
    std::array<std::array<TxControl, base::kKnobs>, 2> extraCc {};
    std::array<bool, 2> extraCcBypass {};
    std::array<std::int8_t, 3> mixValue {-1, -1, -1}, mixCc {7, 10, 91};
    int notesTo = 0, pluginThru = -1, captureTo = -1;
    bool as1Profile = true; // only relevant while the router has the track as TrackType::As1
    std::uint8_t bankMsb = 0, bankLsb = 0, program = 0; // zero is a valid bank/program (A.4)
};

// The model's values (SceneImage build: message thread / worker).
TxTrack txTrackOf(const model::MidiTrack& m) noexcept;
// A live parameter edit; false = not a MIDI track transmit parameter.
bool applyTxParam(TxTrack& t, params::ParamId id, float value) noexcept;

// The wire facts of an instrument profile (plan §9.5).
struct TxProfile
{
    int maxNotes = base::kMidiNotesPerStep; // AS-1: 1 (mono: NOTE2–8 never sent)
    int numPreamble = 0;                     // CC messages before BANK / PROGRAM (AS-1: NRPN 1030 = 1)
    std::array<std::array<std::uint8_t, 2>, 4> preamble {};
};

inline constexpr TxProfile kGenericTx {};
// TORAIZ AS-1: NRPN 1030 = 1 (CC99 = 8, CC98 = 6, CC6 = 0, CC38 = 1) before bank / program (FW MidiBankPrgOutputProc).
inline constexpr TxProfile kAs1Tx {1, 4, {{{99, 8}, {98, 6}, {6, 0}, {38, 1}}}};
} // namespace engine::midi_rt
