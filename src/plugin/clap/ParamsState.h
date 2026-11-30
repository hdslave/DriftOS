// The state of a plug-in without clap.state (PR #16's "params-v1"): its writable parameters, kept by the host. The text
// `params-v1:` and a JSON array of [id, value], one pair per writable parameter in the plug-in's order:
//   params-v1:[[10, 0.5], [13, 2.0], [16, 0.10000000000000001]]
// Values are written with double's round-trip precision and non-finite values are omitted. A reader accepts
// legacy JSON number spellings and skips IDs outside the unsigned integer range.
#pragma once

#include <clap/id.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace plugin::clap
{
inline constexpr std::string_view kParamsStatePrefix = "params-v1:";

struct ParamValue
{
    clap_id id;
    double value;
};

std::string encodeParamsState(std::span<const ParamValue> values);
bool isParamsState(std::span<const std::byte> bytes) noexcept; // starts with the prefix
// The pairs of a params-v1 text in order. False (out cleared) when it is not one or is malformed.
bool decodeParamsState(std::string_view text, std::vector<ParamValue>& out);
} // namespace plugin::clap
