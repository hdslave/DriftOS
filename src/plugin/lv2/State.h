// Message-thread serialization of LV2 controls and portable in-memory state properties.
#pragma once

#include <clap/stream.h>
#include <lv2/state/state.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace plugin::lv2
{
constexpr std::size_t kStateBytes = 8 * 1024 * 1024;
constexpr std::uint32_t kStateFlags = LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE;
struct StateProperty
{
    std::string type;
    std::vector<std::byte> bytes;
};
using Properties = std::map<std::string, StateProperty>;
struct State
{
    std::map<std::string, float> controls;
    std::string legacyControls;
    Properties properties;
};
bool writeState(const clap_ostream_t& stream, const State& state);
bool readState(const clap_istream_t& stream, State& state);
} // namespace plugin::lv2
