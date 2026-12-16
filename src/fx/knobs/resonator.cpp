// Parameter catalogue of the Resonator (ours; engine side fx/effects/Resonator.cpp, descriptor "resonator", knobs
// fx.resonator.<key> in page order = internal index k). Every slot kind; no SYNC form, no options.
//   k0 NOTE    C1 … C7 (MIDI 24 … 96, C4 = 60)       k3 BRIGHT  0 … 100 %
//   k1 CHORD   UNISON … MIN7 (8 steps)                k4 SPREAD  0 … 100 %
//   k2 DECAY   0.05 … 10 s, 0.05·200^(i/100)          k5 MIX     0 … 100 %
// Defaults: C3, FIFTHS, 0.7 s, 70 % bright, 30 % spread; 40 % wet on a track, fully wet on the Send.
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kNote{24, 97}, kChord{0, 8}, kPercent{0, 101};

constexpr const char* kNoteNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
constexpr const char* kChordNames[8] = {"UNISON", "OCTAVES", "FIFTHS", "MAJOR", "MINOR", "SUS4", "MAJ7", "MIN7"};

int put(int n, int len) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}
int fmtNote(float v, char* b, int n) noexcept
{
    const int m = stepIndex(v, kNote);
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%s%d", kNoteNames[m % 12], m / 12 - 1));
}
int fmtChord(float v, char* b, int n) noexcept
{
    int c = stepIndex(v, kChord);
    c = c < 0 ? 0 : (c > 7 ? 7 : c);
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%s", kChordNames[c]));
}
int fmtDecay(float v, char* b, int n) noexcept
{
    const double s = 0.05 * std::pow(200.0, stepIndex(v, kPercent) / 100.0);
    if (s < 1.0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.0f ms", s * 1000.0));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f s", s));
}
int fmtPercent(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)));
}

constexpr float kNoteDefault = 24.0f / 72.0f; // C3
constexpr float kChordDefault = 2.0f / 7.0f;  // FIFTHS

constexpr EffectParamDef kParams[] = {
    {.key = "note",
     .label = "NOTE",
     .shortLabel = "NOTE",
     .k = 0,
     .free = kNote,
     .defInsert = kNoteDefault,
     .defSend = kNoteDefault,
     .defMaster = kNoteDefault,
     .format = &fmtNote},
    {.key = "chord",
     .label = "CHORD",
     .shortLabel = "CHORD",
     .k = 1,
     .free = kChord,
     .defInsert = kChordDefault,
     .defSend = kChordDefault,
     .defMaster = kChordDefault,
     .format = &fmtChord},
    {.key = "decay",
     .label = "DECAY",
     .shortLabel = "DECAY",
     .k = 2,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtDecay},
    {.key = "bright",
     .label = "BRIGHTNESS",
     .shortLabel = "BRIGHT",
     .k = 3,
     .free = kPercent,
     .defInsert = 0.7f,
     .defSend = 0.7f,
     .defMaster = 0.7f,
     .format = &fmtPercent},
    {.key = "spread",
     .label = "SPREAD",
     .shortLabel = "SPREAD",
     .k = 4,
     .free = kPercent,
     .defInsert = 0.3f,
     .defSend = 0.3f,
     .defMaster = 0.3f,
     .format = &fmtPercent},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .free = kPercent,
     .defInsert = 0.4f,
     .defSend = 1.0f,
     .defMaster = 0.25f,
     .format = &fmtPercent},
};
} // namespace

const EffectParamSet kResonatorParamSet{
    "resonator", kParams, {}, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
