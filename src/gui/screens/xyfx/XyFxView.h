// XY FX (freesp16): what the XY FX screen shows that is not a value — the effect list (engine::fxbank::kXyFxEffects:
// label, the effect's name, its default X / Y knobs, its twelve knob captions — 6–11 a pair's second effect's, "" = no
// knob), the knobs' own value texts
// (as the Master FX page writes them). The app provides it as the view
// "xyfx", with the effects' options (FILTER TYPE / SLOPE, DELAY SYNC); the values themselves are the xy.* keys
// (app/views/frame/XyFxViews.cpp: preferences, the pad's position for the session). Null view: an empty list.
#pragma once

#include "base/XyGravity.h"

#include <array>
#include <functional>
#include <span>
#include <string_view>

namespace gui::screens
{
constexpr const char* gravityLabel(float value) noexcept
{
    const auto mode = base::xy::gravity(value);
    return mode == base::xy::Gravity::Zero ? "ZERO" : (mode == base::xy::Gravity::On ? "ON" : "OFF");
}

inline constexpr std::string_view kXyFxView = "xyfx";
inline constexpr int kXyAxisOff = -2; // xy.xParam / xy.yParam: the axis moves nothing (engine::fxbank::kXyAxisOff)

// An effect's option the screen offers (FILTER TYPE / SLOPE, DELAY SYNC): its caption and its values' labels.
struct XyFxOptionInfo
{
    std::string_view label;
    std::span<const std::string_view> values {};
};

struct XyFxEffectInfo
{
    std::string_view label, name;
    int kx = 0, ky = 1;
    std::array<std::string_view, 12> knobs {}; // captions, "" = no knob there (6–11: a pair's second effect)
    std::array<XyFxOptionInfo, 3> options {};
    int optionCount = 0;
    bool hasReverse = false; // a REVERSE button (xy.reverse) instead of options (LOOPER)
};

struct XyFxView
{
    std::span<const XyFxEffectInfo> effects {};
    // The knob k of effect e at step fraction v as its Master FX page writes it ("2.4 kHz"); the length written.
    std::function<int(int effect, int k, float v01, char* buf, int size)> format;
    // The option i of effect e (a value index of its labels), kept per effect as a preference.
    std::function<int(int effect, int option)> option;
    std::function<void(int effect, int option, int value)> setOption;
    std::function<void(float vx, float vy)> fling; // pad spans per second at lift
};
} // namespace gui::screens
