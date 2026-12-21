#pragma once
#include "base/Limits.h"

#include <array>
#include <string>

namespace gui::screens
{
enum class ChordAction
{
    Mode,
    Key,
    Pad,
    Octave,
    Played,
    Result,
    Reset,
    Turn,
    Step,
    Write,
    Undo,
    More,
    Bank,
    Keep,
    Overlay,
    Copy,
    Paste,
    Default,
    Clear,
    Root,
    Mono,
    TransposeKeys,
    Play,
    Close,
    Numbers,
    Bar,
    AutoBuild,
    MenuTurn,
    Release
};
struct ChordView
{
    int mode = 0, octave = 4, selectedPad = -1, step = 0, bar = 0, length = 0, activeStep = -1;
    bool more = false, kept = false, mono = false, transposeKeys = false, numbers = false, canWrite = false;
    bool autoBuild = false, padLock = false;
    std::string bank, played, result, sourceNotes, resultNotes, write, root, policy;
    std::array<bool, 128> input{}, output{};
    std::array<std::string, base::kStepsPerBar> steps{};
    std::array<std::string, base::kPads> pads{};
    std::array<std::string, base::kKnobs> labels{}, values{}, menuValues{};
    bool occupied() const { return ! steps[step % base::kStepsPerBar].empty(); }
};
} // namespace gui::screens
