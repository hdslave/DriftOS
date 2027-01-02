// The instrument's fixed dimensions. These are the only literal counts the code base may use (lint-specifics flags
// a bare 16 or 6 used as a track/scene/knob count elsewhere). Manual references: A = v1.60 addendum, BM = v1.00.
#pragma once

#include <cstddef>

namespace base
{
inline constexpr int kScenes = 16;            // BM: 16 scenes per project
inline constexpr int kTracks = 16;            // BM: 16 tracks per scene
inline constexpr int kPlaybackTracks = kTracks; // live strips backed by the engine
inline constexpr int kPatterns = 16;          // A: 16 patterns per scene (stock files store 4 PatternData nodes)
inline constexpr int kStepsPerBar = 16;
inline constexpr int kBarsPerPattern = 8;
inline constexpr int kStockBarsPerPattern = 4; // BM: up to 64 steps (BAR MODE 4 BARS, model/BarMode.h)
inline constexpr int kStepsPerPattern = kBarsPerPattern * kStepsPerBar;
inline constexpr int kSlices = 64;           // sample slices
inline constexpr int kSlicePitchCents = 2400; // a slice's PITCH: ± two octaves, the track's PITCH range
inline constexpr int kSliceLevelMin = -600, kSliceLevelMax = 120; // a slice's LEVEL: −60.0 … +12.0 dB, in tenths
inline constexpr int kMinPatternSteps = 4;    // A p.83: minimum pattern length 4 steps
inline constexpr int kKnobs = 6;              // the six parameter encoders under the screen
inline constexpr int kEffectPage = 2 * kKnobs; // normal and SHIFT rows
inline constexpr int kEffectKnobs = kKnobs + 4 * 9; // largest built-in, including the additional band pages
inline constexpr int kEffectTelemetry = 8; // four dynamic gain changes and four detector levels
inline constexpr int kLegacyInsertsPerTrack = 3; // fixed front-panel MIDI CC aliases
inline constexpr int kInsertsPerTrack = 6;       // stable device addresses inside a track rack
inline constexpr int kPads = 16;
inline constexpr int kDeckKeyRange = 12; // semitones either side of the recorded key
inline constexpr int kMidiChannels = 16;
inline constexpr int kMidiNotesPerStep = 8;   // NOTE + NOTE2..8
inline constexpr int kArrangerRows = 999;     // A: arranger rows

inline constexpr double kEngineRate = 44100.0; // the engine's only sample rate (the codec domain)
inline constexpr int kBlockFrames = 64;        // the engine's fixed block (the stock firmware also renders 64)
inline constexpr int kMaxDevicePeriod = 2048;  // frames
inline constexpr int kPpqn = 24;               // MIDI clock ticks per quarter note
} // namespace base
