#include "base/DynamicEq.h"
#include "fx/Knobs.h"

#include <algorithm>
#include <cstdio>

namespace fx
{
namespace
{
namespace deq = base::deq;
int put(int n, int len) noexcept { return std::max(0, std::min(n - 1, len)); }
int hz(float v, char* b, int n) noexcept
{
    const double f = static_cast<double>(deq::frequency(v));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), f < 1000 ? "%.0f Hz" : "%.2f kHz", f < 1000 ? f : f / 1000));
}
int gain(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%+.1f dB", static_cast<double>(deq::gain(v))));
}
int range(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%+.1f dB", static_cast<double>(deq::range(v))));
}
int threshold(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f dB", static_cast<double>(deq::threshold(v))));
}
int ratio(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f:1", static_cast<double>(deq::ratio(v))));
}
int q(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f", static_cast<double>(deq::q(v))));
}
int attack(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f ms", static_cast<double>(deq::attack(v))));
}
int release(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.0f ms", static_cast<double>(deq::release(v))));
}
int mix(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.0f%%", static_cast<double>(v * 100)));
}
int mode(float v, char* b, int n) noexcept
{
    constexpr const char* labels[] = {"OFF", "ABOVE", "BELOW"};
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%s", labels[stepIndex(v, {0, 3})]));
}
int shape(float v, char* b, int n) noexcept
{
    constexpr const char* labels[] = {"LOW SHELF", "BELL", "HI SHELF"};
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%s", labels[stepIndex(v, {0, 3})]));
}

constexpr auto parameters()
{
    std::array<EffectParamDef, base::kEffectKnobs> defs{};
    auto add = [&](int k, std::string_view key, std::string_view label, Grid grid, int initial, KnobFormatter format) {
        const float v = static_cast<float>(initial - grid.lo) / static_cast<float>(grid.span());
        defs[static_cast<std::size_t>(k)] = {.key = key, .label = label, .shortLabel = label,
            .k = static_cast<std::int8_t>(k), .free = grid, .defInsert = v, .defSend = v, .defMaster = v,
            .bipolar = grid.lo == -grid.hi + 1, .format = format};
    };
    constexpr std::string_view keys[][deq::Count + 1] = {
        {"b1freq", "b1gain", "b1q", "b1thresh", "b1ratio", "b1attack", "b1release", "b1mode", "b1shape", "b1range"},
        {"b2freq", "b2gain", "b2q", "b2thresh", "b2ratio", "b2attack", "b2release", "b2mode", "b2shape", "b2range"},
        {"b3freq", "b3gain", "b3q", "b3thresh", "b3ratio", "b3attack", "b3release", "b3mode", "b3shape", "b3range"},
        {"b4freq", "b4gain", "b4q", "b4thresh", "b4ratio", "b4attack", "b4release", "b4mode", "b4shape", "b4range"}};
    constexpr int freq[] = {233, 434, 667, 867};
    constexpr std::string_view ranges[] = {"B1 RANGE", "B2 RANGE", "B3 RANGE", "B4 RANGE"};
    for (int i = 0; i < deq::kBands; ++i)
    {
        const auto& k = keys[i];
        add(i, k[deq::Count], ranges[i], {-180, 181}, 0, range);
        add(deq::index(i, deq::Frequency), k[deq::Frequency], "FREQ", {0, 1001}, freq[i], hz);
        add(deq::index(i, deq::Gain), k[deq::Gain], "GAIN", {-150, 151}, 0, gain);
        add(deq::index(i, deq::Q), k[deq::Q], "Q", {3, 121}, 10, q);
        add(deq::index(i, deq::Threshold), k[deq::Threshold], "THRESH", {-720, 1}, -240, threshold);
        add(deq::index(i, deq::Ratio), k[deq::Ratio], "RATIO", {10, 201}, 30, ratio);
        add(deq::index(i, deq::Attack), k[deq::Attack], "ATTACK", {0, 101}, 57, attack);
        add(deq::index(i, deq::Release), k[deq::Release], "RELEASE", {0, 101}, 47, release);
        add(deq::index(i, deq::Mode), k[deq::Mode], "MODE", {0, 3}, deq::Above, mode);
        add(deq::index(i, deq::Shape), k[deq::Shape], "SHAPE", {0, 3}, deq::Bell, shape);
    }
    add(deq::kOutput, "output", "OUTPUT", {-150, 151}, 0, gain);
    add(deq::kMix, "mix", "MIX", {0, 101}, 100, mix);
    return defs;
}
constexpr auto kParams = parameters();
} // namespace

const EffectParamSet kDynamicEqParamSet{"dynamiceq", kParams, {}, kSlotInsert | kSlotSend | kSlotMaster, {}};
} // namespace fx
