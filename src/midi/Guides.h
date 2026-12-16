#pragma once

#include "base/Result.h"

#include <string>
#include <string_view>
#include <vector>

namespace midi
{
struct GuideControl
{
    enum class Type { Cc7, Cc14, Nrpn };
    Type type = Type::Cc7;
    int number = 0;
    std::string section, name;
};

// midi.guide CSV: read names and controller addresses. The other columns are device documentation.
base::Result<std::vector<GuideControl>> readGuide(std::string_view csv);

struct DrumTrigger
{
    int note = 0;
    std::string name;
};

base::Result<std::vector<DrumTrigger>> readTriggers(std::string_view csv);
} // namespace midi
