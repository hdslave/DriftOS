// Read-only clip data for a single render block. Owned by the engine pattern, never retained by a plug-in.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace base
{
inline constexpr int kPluginLanes = 32; // per track, across its instrument and inserts
// The scene compiler and the plug-in snapshot compute these tokens off the audio thread.
// Projects store the complete device id and LV2 port symbol, never these process-local lookup keys.
inline std::uint64_t routeToken(std::string_view text) noexcept
{
    if (text.empty())
        return 0;
    std::uint64_t h = 14695981039346656037ULL;
    for (char c : text)
        h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    return h;
}

inline constexpr int kMatrixTargets = 12;
struct RouteTarget
{
    std::uint64_t plugin = 0, symbol = 0;
    std::uint32_t id = UINT32_MAX; // native ParamId or CLAP id
    int insert = -1;
    double low = 0, high = 1;
    friend bool operator==(const RouteTarget&, const RouteTarget&) = default;
};
struct RouteDepths
{
    RouteTarget target;
    std::array<float, 4> depth {};
    float via = 0;
    friend bool operator==(const RouteDepths&, const RouteDepths&) = default;
};
struct RouteBank
{
    std::array<RouteDepths, kMatrixTargets> entries {};
    unsigned count = 0;
    bool envelope = false;
    friend bool operator==(const RouteBank&, const RouteBank&) = default;
};
struct PluginOffset
{
    RouteTarget target;
    float amount = 0;
};

// A MOTION RECORD lane's value of a plug-in parameter in this block, in the parameter's units (mod/MotionPlayer).
struct PluginMotion
{
    RouteTarget target;
    double value = 0;
    bool stepped = false;
};

struct PluginLane
{
    struct Point { int step; double value; bool latch; };
    int insert = -1;
    std::string_view pluginId, symbol;
    std::uint32_t paramId = UINT32_MAX;
    double low = 0, high = 1;
    bool stepped = false;
    std::span<const Point> points;
};

struct ClipBlock
{
    struct Edge { int step, frame; bool play; };
    std::uint64_t revision = 0; // immutable pattern image, zero for uncached inputs
    std::span<const PluginLane> lanes;
    std::span<const PluginOffset> offsets {};
    std::span<const PluginMotion> motion {};
    std::array<Edge, 8> edges {}; // displaced neighbours and a pattern boundary
    int count = 0;
    bool reset = false;
    Edge* add(int step, int frame, bool play) noexcept
    {
        if (count == static_cast<int>(edges.size()))
            return nullptr;
        int i = count++;
        while (i > 0 && edges[static_cast<unsigned>(i - 1)].frame > frame)
        {
            edges[static_cast<unsigned>(i)] = edges[static_cast<unsigned>(i - 1)];
            --i;
        }
        auto& edge = edges[static_cast<unsigned>(i)];
        edge = {step, frame, play};
        return &edge;
    }
};
} // namespace base
