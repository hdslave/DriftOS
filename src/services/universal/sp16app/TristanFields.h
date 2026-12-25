// The names and numbers of EMBER16's settings that both directions need: the reader (TristanSidecar.cpp) and the
// writer that keeps them up to date in a package (TristanUpdate.cpp). Internal to this folder.
#pragma once

#include "model/Project.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace services::interop::sp16::tristan
{
// TIME STRETCH GRAIN and WAVE on LfoData, in the order of this app's knobs.
inline constexpr std::array<std::string_view, model::kGrainKnobs> kGrainNames {"grainScatter", "grainScan",  "grainSize",
                                                                               "grainDensity", "grainSpray", "grainSpread"};
inline constexpr std::array<std::string_view, model::kWaveKnobs> kWaveNames {"wavePosition", "waveScan",   "waveFrameSize",
                                                                             "waveMorph",    "waveDetune", "waveTone"};
// Sp16MidiMix: a MIDI track's VOLUME, PAN and SEND, and their CC numbers.
inline constexpr std::array<std::string_view, 3> kMixValues {"vol", "pan", "send"}, kMixNumbers {"ccVol", "ccPan", "ccSend"};

const Node* child(const Node*, std::string_view type);
const Var* property(const Node*, std::string_view key);
std::string_view string(const Node*, std::string_view key); // "" = none
int integer(const Node*, std::string_view key, int fallback = 0);
bool indexed(const Node&, std::string_view type, int limit); // "TrackData3"

// An effectType that stock firmware does not know.
bool ownEffect(std::string_view effectType);
// How EMBER16 writes an effect (in a track insert, or on a bus as Sp16BusFx); "" = it has none like it.
std::string_view effectName(model::EffectType);
// The numbers of a modulation destination; 0 = it has none for it. `holds`: the effect of the slot, for "fx1.p3".
int modulationId(std::string_view key);
int destinationId(std::string_view key, const model::Track& holds);
// The lock a word of the stock step record holds.
std::optional<model::LockSlot> lockSlotOfWord(model::TrackType, int word);
} // namespace services::interop::sp16::tristan
