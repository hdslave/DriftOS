// The values of one XY pad (engine/fx/XyFx.h) for the screens. XY FX has one over the settings file
// (app/views/frame/XyFxViews.cpp), every DECK track with a song has its own over the project (app/DeckHost).
//
//   effect, mix, hold, xParam, yParam, release, limiter        saved, by these names
//   strip, output, tracks, bypass                              … of XY FX alone
//   x, y, touch, reverse, marble, gravity                      pad, finger, LOOPER's REVERSE, MARBLE and GRAVITY: not
//                                                              saved
//   <effect>[+<second>].<option>                               the effects' options (FILTER TYPE / SLOPE, DELAY SYNC),
//                                                              saved, through the view (gui/screens/xyfx/XyFxView.h)
//
// Every change goes to the pad's engine; all of it again whenever that starts anew. Message thread only.
#pragma once

#include "engine/fx/XyFx.h"
#include "gui/core/ColumnSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/xyfx/XyFxView.h"

#include <array>
#include <bitset>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace app
{
class XyPad final : public gui::ParamSource
{
public:
    static constexpr int kKeyCount = 17, kMaxOptions = 3;
    struct Feed // of the pad's engine
    {
        std::uint64_t blocks = 0; // goes back when it started anew
        std::uint32_t marbleSteps = 0;
        float x = 0, y = 0;
    };
    struct Home
    {
        std::string prefix;  // of its keys: "xy."
        bool output = false; // it has strip, output, tracks and bypass
        std::function<std::string(std::string_view name)> text; // of a saved value, "" = none
        std::function<void(std::string_view name, const std::string& value)> setText;
        std::function<bool(engine::fxbank::XyField, float value, int b)> send; // false: later
        std::function<std::optional<Feed>()> feed;                             // none: there is no engine
    };
    explicit XyPad(Home home);
    XyPad(const XyPad&) = delete;
    XyPad& operator= (const XyPad&) = delete;

    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope = 0) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    bool lockOf(std::string_view, std::uint16_t, int, float&) const override { return false; }
    void setLock(std::string_view, std::uint16_t, int, float) override {}

    const gui::screens::XyFxView& view() const noexcept { return view_; }
    void follow(); // once per UI frame
    void reload(); // the saved values were changed elsewhere

private:
    using XyField = engine::fxbank::XyField;
    int index(std::string_view key) const noexcept; // −1: not one of its keys
    float value(int i) const noexcept { return values_[static_cast<std::size_t>(i)]; }
    void post(int i);
    void postOption(int effect, int i);
    bool syncOn(int effect) const;
    int format(int effect, int k, float v, char* buf, int n) const;

    Home home_;
    std::array<float, kKeyCount> values_ {};
    std::bitset<kKeyCount> pending_;
    std::array<std::array<int, kMaxOptions>, engine::fxbank::kXyFxCount> options_ {};
    std::array<std::array<bool, kMaxOptions>, engine::fxbank::kXyFxCount> optionsPending_ {};
    bool anyOptionPending_ = false;
    bool posted_ = false;
    bool previewRelease_ = false;
    std::uint32_t lastMarbleSteps_ = 0;
    std::uint64_t lastBlocks_ = 0;
    gui::screens::XyFxView view_;
};
} // namespace app
