#pragma once

#include "base/TranceGatePattern.h"
#include "fx/Knobs.h"

#include <string_view>

namespace fx::trance
{
struct Division
{
    const char* label;
    double stepsPerBeat;
};
inline constexpr Division kDivisions[] = {
    {"1/1", 0.25}, {"1/2", 0.5}, {"1/4D", 2.0 / 3},  {"1/2T", 0.75}, {"1/4", 1},  {"1/8D", 4.0 / 3},
    {"1/4T", 1.5}, {"1/8", 2},   {"1/16D", 8.0 / 3}, {"1/8T", 3},    {"1/16", 4}, {"1/32D", 16.0 / 3},
    {"1/16T", 6},  {"1/32", 8},  {"1/32T", 12},      {"1/64", 16},
};
inline constexpr std::string_view kStereo[] = {"LINK", "R +1", "R +2", "R +4", "MIRROR", "SPLIT"};
inline constexpr std::string_view kModes[] = {"GATE", "DUCK", "WIDE GATE", "WIDE DUCK", "SOFT GATE", "SOFT DUCK"};
inline constexpr Grid kDiv{0, std::size(kDivisions)}, kLength{1, base::trance::kSteps + 1}, kWidth{5, 101},
    kAttack{1, 101}, kRelease{1, 201}, kDepth{0, 101}, kWord{0, base::trance::kMaxWord + 1}, kSwing{50, 76},
    kRotate{0, base::trance::kSteps};
} // namespace fx::trance
