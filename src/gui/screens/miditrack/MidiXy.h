// EXTERNAL MIDI controller pad. The strip and rows edit the same project settings, scoped by
// track number just like SELECT CH. The finger sends live coordinates without editing the project.
#pragma once

#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/screens/miditrack/CcPicker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

namespace gui::screens
{
class MidiXy final : public Widget, public StripOwner, public HoldOwner, public LeaveGuard, public SelectionKeeper
{
public:
    static constexpr StripSpec strip {"MIDI XY", {"midi.out.channel", "midi.out.padX", "midi.out.padY",
                                                   "midi.out.padTouch", "midi.out.padInvert", ""}};
    explicit MidiXy(ScreenHost* host) : host_(host) {}
    ~MidiXy() override { releaseHold(); }
    RectF bounds() const noexcept override { return {16, 152, 1248, 480}; }
    bool holdsTrack() const override { return true; }
    bool keepsSelection(int track) const override { return trackMode(*host_, track) != kExternalMidi; }
    bool mayLeave(std::string_view) override
    {
        releaseHold();
        return true;
    }
    void releaseHold() override
    {
        if (held_)
        {
            held_ = false;
            host_->command({"midi.xy", -1});
        }
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto ink = padInk(*host_, host_->state().selectedTrack);
        const auto active = enabled();
        const auto xCc = static_cast<int>(read(1)), yCc = static_cast<int>(read(2)), touchCc = static_cast<int>(read(3));
        const bool duplicate = (xCc >= 0 && (xCc == yCc || xCc == touchCc)) || (yCc >= 0 && yCc == touchCc);
        const bool unassigned = xCc < 0 && yCc < 0 && touchCc < 0;
        const auto reverse = static_cast<int>(read(4));
        const auto xx = (reverse & 1) ? 127 - x_ : x_;
        const auto yy = (reverse & 2) ? 127 - y_ : y_;
        const auto color = held_ && active ? ink : p.text2;
        dl.fill(pad, p.surface1, tokens::radiusM);
        for (int i = 1; i < 8; ++i)
        {
            const float ratio = static_cast<float>(i) / 8;
            const auto line = i == 4 ? p.borderStrong : p.border;
            dl.fill({pad.x + pad.w * ratio, pad.y, 1, pad.h}, line);
            dl.fill({pad.x, pad.y + pad.h * ratio, pad.w, 1}, line);
        }
        dl.stroke(pad, held_ ? color : p.borderStrong, 2, tokens::radiusM);
        const float cx = pad.x + 12 + (pad.w - 24) * static_cast<float>(x_) / 127;
        const float cy = pad.bottom() - 12 - (pad.h - 24) * static_cast<float>(y_) / 127;
        dl.fill({pad.x + 1, cy, pad.w - 2, 1}, color);
        dl.fill({cx, pad.y + 1, 1, pad.h - 2}, color);
        dl.fill({cx - 11, cy - 11, 22, 22}, color, 11);
        dl.fill({cx - 5, cy - 5, 10, 10}, p.bg, 5);

        const auto axis = [&](float x, float y, int i, int value) {
            char text[48];
            const int cc = i == 1 ? xCc : yCc;
            const char axisName = i == 1 ? 'X' : 'Y';
            if (cc < 0)
                std::snprintf(text, sizeof text, "%c    OFF", axisName);
            else
                std::snprintf(text, sizeof text, "%c    CC %d    ·    %d", axisName, cc, value);
            dl.text(x, y, Align::Left, TextStyleId::Title, cc < 0 ? p.text3 : p.text1, text);
        };
        // Keep both readouts clear of the crosshair at the limits of the gesture.
        const float left = pad.x + 20, right = pad.right() - 220;
        const bool nearTopLeft = cy < pad.y + 60 && cx < pad.x + 240;
        const bool nearBottomRight = cy > pad.bottom() - 60 && cx > pad.right() - 240;
        axis(nearTopLeft ? right : left, pad.y + 28, 2, yy);
        axis(nearBottomRight ? left : right, pad.bottom() - 24, 1, xx);

        dl.fill({848, 152, 416, 64}, p.surface1, tokens::radiusM);
        const bool ready = active && !duplicate && !unassigned;
        dl.fill({870, 178, 12, 12}, !ready ? p.warn : held_ ? ink : p.text3, 6);
        dl.text(898, 186, Align::Left, TextStyleId::BodyStrong, ready ? p.text1 : p.warn,
                !active ? "NOTE/CC OUTPUT OFF" : duplicate ? "USE DIFFERENT CC NUMBERS" :
                unassigned ? "ALL CONTROLLERS OFF" : held_ ? "PAD ACTIVE" : "PAD IDLE");
        if (ready)
            dl.text(1240, 186, Align::Right, TextStyleId::Title, ink, "MIDI OUT");
        for (int i = 0; i < count; ++i)
        {
            const auto r = row(i);
            const auto& spec = setting(i).column;
            char buf[48];
            spec.formatValue(read(i), buf, sizeof buf);
            dl.fill(r, p.surface2, tokens::radiusM);
            if (focus_ == i)
                dl.stroke(r, p.accent, 2, tokens::radiusM);
            dl.text(r.x + 22, r.y + 38, Align::Left, TextStyleId::Title, p.text2, spec.label);
            dl.text(r.right() - 40, r.y + 38, Align::Right, TextStyleId::Value, p.text1, buf);
            dl.text(r.right() - 18, r.y + 38, Align::Centre, TextStyleId::Title, p.text3, "›");
        }
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        using K = hal::ControlEvent::Kind;
        if (e.control == hal::Control::Selector && e.kind == K::Turn)
        {
            focus_ = std::clamp(focus_ + e.value, 0, count - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == K::Press)
        {
            choose(focus_);
            return true;
        }
        if (!touch::isTouch(e))
            return false;
        if (e.value == touch::kUp)
        {
            const bool wasHeld = held_;
            releaseHold();
            return wasHeld;
        }
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDown)
        {
            for (int i = 0; i < count; ++i)
                if (contains(row(i), x, y))
                {
                    choose(i);
                    return true;
                }
            if (!contains(pad, x, y))
                return false;
            if (!enabled())
            {
                host_->showToast("Enable NOTE/CC in UTILITY > MIDI");
                return true;
            }
            held_ = true;
        }
        if (!held_)
            return false;
        const auto position = [](float v) { return static_cast<int>(std::lround(127 * std::clamp(v, 0.0f, 1.0f))); };
        x_ = position((x - pad.x - 12) / (pad.w - 24));
        y_ = position((pad.bottom() - 12 - y) / (pad.h - 24));
        host_->command({"midi.xy", host_->state().trackScope(), x_, y_});
        return true;
    }

    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        const auto* s = utility::findSetting(key);
        return s ? &s->column : nullptr;
    }
    void stripColumn(int i, ParamColumnModel& c) const override
    {
        if (i >= 0 && i < count && c.spec == &setting(i).column)
            c.value = read(i);
    }
    bool stripTurn(int i, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (i < 0 || i >= count || &spec != &setting(i).column)
            return false;
        focus_ = i;
        write(i, spec.step(read(i), detents, fine));
        return true;
    }
    bool stripReset(int i, std::string_view key) override
    {
        if (i < 0 || i >= count || key != setting(i).key)
            return false;
        write(i, setting(i).defaultAt(scope()));
        return true;
    }
    void stripTap(std::string_view key) override
    {
        for (int i = 0; i < count; ++i)
            if (setting(i).key == key)
                choose(i);
    }

private:
    static constexpr RectF pad {16, 152, 816, 480};
    static constexpr int count = 5;
    static RectF row(int i) { return {848, 224 + 83 * static_cast<float>(i), 416, 76}; }
    static const utility::Setting& setting(int i)
    {
        return *utility::findSetting(strip.columns[static_cast<std::size_t>(i)]);
    }
    std::uint16_t scope() const { return static_cast<std::uint16_t>(host_->state().selectedTrack - 1); }
    bool enabled() const
    {
        return trackMode(*host_, host_->state().selectedTrack) == kExternalMidi &&
               host_->values().get("midi.out.noteCc", 0) >= 0.5f;
    }
    float read(int i) const { return host_->values().get(setting(i).key, scope()); }
    void write(int i, float value)
    {
        host_->values().set(setting(i).key, scope(), i == 0 ? std::max(1.0f, value) : value);
    }
    void choose(int i)
    {
        releaseHold();
        focus_ = i;
        ListRequest req;
        const auto& spec = setting(i).column;
        req.title = spec.label;
        req.touchScroll = true;
        if (i >= 1 && i <= 3)
            fillCcPicker(req, static_cast<int>(read(i)), true);
        else
        {
            const int first = i == 0 ? 1 : 0;
            req.current = static_cast<int>(read(i)) - first;
            for (int v = first; v <= static_cast<int>(spec.maxValue); ++v)
            {
                auto& label = labels_[static_cast<std::size_t>(v - first)];
                char buf[40];
                spec.formatValue(static_cast<float>(v), buf, sizeof buf);
                label = buf;
                req.items.push_back({label, {}, {}, v});
            }
        }
        req.onChoose = [host = host_, key = setting(i).key, target = host_->state().trackScope()](int, const ListItem& it) {
            if (target == host->state().trackScope() && trackMode(*host, host->state().selectedTrack) == kExternalMidi)
                host->values().set(key, static_cast<std::uint16_t>(host->state().selectedTrack - 1), static_cast<float>(it.value));
        };
        host_->showList(std::move(req));
    }
    ScreenHost* host_;
    std::array<std::string, base::kMidiChannels> labels_ {};
    int focus_ = 1, x_ = 64, y_ = 64;
    bool held_ = false;
};
} // namespace gui::screens
