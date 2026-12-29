// Automation access shared by the six host columns and the Clips grid. Row indices are local to this track.
#pragma once

#include "base/Limits.h"
#include "gui/widgets/ParamColumn.h"

#include <array>
#include <span>
#include <string_view>

namespace gui::screens
{
struct ClipRow
{
    struct Point { float value = -1; bool latch = false; };
    std::string_view name, device, group;
    int insert = -1, count = 0, outside = 0;
    bool enabled = false, available = false;
    float base = 0;
    bool recording = false;
    std::span<const float> curve {}; // recorded take, eight samples per step including the end
    std::array<Point, base::kStepsPerPattern> points {};
};

struct ClipSource
{
    enum Action { Turn, Draw, Toggle, End, Clear, Delete, Details, Undo };
    virtual ~ClipSource() = default;
    virtual int count() const = 0;
    virtual ClipRow row(int index) const = 0;
    virtual void edit(int index, int step, Action action, int amount = 0, unsigned stroke = 0) const = 0;
};

struct ClipEditor : ClipSource
{
    virtual int focus(int& step) const = 0;
    virtual bool accepts(std::string_view key) const = 0;
    virtual bool held(std::string_view key, int knob, ParamColumnModel* column, int delta, bool fine) const = 0;
    // How many held steps lock the parameter that knob shows; `clear` takes those points off as one undo step.
    // −1 = the key is not a plug-in's.
    virtual int heldLocks(std::string_view key, int knob, bool clear) const = 0;
};
} // namespace gui::screens
