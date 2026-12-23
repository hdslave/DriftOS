#include "gui/popups/SampleEditPanel.h"

#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/PadPicker.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/WaveNav.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui::popups
{
namespace
{
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;

struct EditKey
{
    std::string_view label, line2, command; // no command: the key opens a screen or a popup
};
enum : int { kChop = 10, kToPad = 11, kSave = 12 };
constexpr std::array<EditKey, 13> kEdits {{{"TRIM TO", "SELECTION", "sampling.trim"},
                                           {"AUTO TRIM", {}, "sampling.autoTrim"},
                                           {"NORMALIZE", "SELECTION", "sampling.normalize"},
                                           {"NORMALIZE", "WHOLE SAMPLE", "sampling.normalizeWhole"},
                                           {"FADE IN", {}, "sampling.fadeIn"},
                                           {"FADE OUT", {}, "sampling.fadeOut"},
                                           {"SILENCE", {}, "sampling.silence"},
                                           {"REVERSE", {}, "sampling.reverse"},
                                           {"SNAP ENDS", "TO ZERO", "sampling.zeroSnap"},
                                           {"PAUL STRETCH", {}, "sampling.paulStretch"},
                                           {"SLICE", {}, {}},
                                           {"SELECTION", "TO PAD", {}},
                                           {"SAVE", "SELECTION", {}}}};
constexpr int kBar = 0, kBpm = 1, kFirstEdit = 2, kAuto = kFirstEdit + static_cast<int>(kEdits.size());

class SampleEditPanel final : public PopupWidget
{
public:
    explicit SampleEditPanel(ScreenHost& h)
        : PopupWidget(PopupSpec::Kind::Modal), host_(h), track_((h.state().selectedTrack - 1) & (base::kTracks - 1)),
          scene_((h.state().scene - 1) & (base::kScenes - 1))
    {
    }

    RectF bounds() const noexcept override { return place({112, 64, 1056, 576}); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (held_ >= 0 && ctx.nowMs >= nextMs_)
        {
            nextMs_ = ctx.nowMs + WaveNav::kRepeatMs;
            tempoKey(held_);
        }
        const auto& p = ctx.palette;
        const auto b = bounds();
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, layout::gridTitleH, "EDIT", false, true, true);
        const auto s = selection();
        const bool disabled = empty();
        for (const int field : {kBar, kBpm})
        {
            const auto r = card(field);
            const bool editing = editing_ && focus_ == field, holds = s.holdBpm == (field == kBpm);
            draw::controlFace(dl, p, r, editing ? p.surface3 : p.surface1, tk::radiusS);
            char text[24] = "\xE2\x80\x94"; // —
            if (! disabled)
                std::snprintf(text, sizeof text, field == kBar ? "%.2f" : "%.1f", field == kBar ? s.bars : s.bpm);
            const float cx = r.x + r.w / 2;
            dl.text(cx, CapMid {r.y + 20}, Align::Centre, TextStyleId::Caption, holds ? p.accent : p.text2,
                    field == kBar ? (holds && s.known ? "BAR  FIXED" : "BAR") : (holds && s.known ? "BPM  FIXED" : "BPM"));
            dl.text(cx, CapMid {r.y + 54}, Align::Centre, TextStyleId::ValueS, holds ? p.accent : p.text1, text);
            if (focus_ == field)
                draw::focusRing(dl, p, r, tk::radiusS);
            static constexpr std::string_view kSigns[] = {"\xC3\xB7" "2", "\xE2\x88\x92", "+", "\xC3\x97" "2"}; // ÷2 − + ×2
            for (int k = 0; k < 4; ++k)
                Button::draw(dl, ctx, sign(field, k), {.label = kSigns[k], .disabled = disabled, .pressed = held_ == field * 4 + k});
        }
        for (int i = 0; i < static_cast<int>(kEdits.size()); ++i)
        {
            const auto& edit = kEdits[static_cast<std::size_t>(i)];
            drawWaveKey(dl, ctx, cell(i), {.label = edit.label, .line2 = edit.line2, .disabled = disabled,
                                           .focused = focus_ == kFirstEdit + i});
        }
        const auto reset = autoKey();
        char status[64];
        std::snprintf(status, sizeof status, "TRACK %02d    SOURCE %.1f BPM", track_ + 1, s.sourceBpm);
        const auto hint = disabled ? "Load a sample to edit its tempo"
                          : s.sourceBpm > 0 ? status
                          : s.known ? "Using sample tempo. Set BAR or BPM to override it"
                                    : "Set BAR or BPM to sync this track to project tempo";
        dl.text(b.x + 24, CapMid {reset.y + reset.h / 2}, Align::Left, TextStyleId::Label, p.text2, hint);
        Button::draw(dl, ctx, reset, {.label = "AUTO BPM", .disabled = disabled || s.sourceBpm <= 0,
                                      .focused = focus_ == kAuto});
    }
    bool dirty(double) const override { return held_ >= 0; }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (editing_)
                turn(focus_, e.value, host_.state().shift);
            else
                focus_ = std::clamp(focus_ + e.value, 0, kAuto);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (focus_ == kAuto)
                resetTempo();
            else if (focus_ >= kFirstEdit)
                run(focus_ - kFirstEdit);
            else
                editing_ = ! editing_ && ! empty();
            return true;
        }
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            if (editing_)
                editing_ = false;
            else
                back();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        if (e.value != touch::kDown)
        {
            if (e.value == touch::kUp)
                held_ = -1;
            return true;
        }
        const float x = touch::x(e), y = touch::y(e);
        const auto b = bounds();
        held_ = -1;
        if (! contains(b, x, y) || (y < b.y + layout::gridTitleH && x >= b.right() - 64))
        {
            cancel();
            return true;
        }
        if (contains(autoKey(), x, y))
        {
            resetTempo();
            return true;
        }
        for (const int field : {kBar, kBpm})
        {
            for (int k = 0; k < 4; ++k)
                if (contains(sign(field, k), x, y) && ! empty())
                {
                    focus_ = field;
                    editing_ = false;
                    tempoKey(field * 4 + k);
                    if (k == 1 || k == 2) // − and + repeat
                    {
                        held_ = field * 4 + k;
                        nextMs_ = ctx.nowMs + WaveNav::kRepeatAfterMs;
                    }
                    return true;
                }
            if (contains(card(field), x, y)) // the value itself: the rotary has it
            {
                editing_ = ! (editing_ && focus_ == field) && ! empty();
                focus_ = field;
                return true;
            }
        }
        for (int i = 0; i < static_cast<int>(kEdits.size()); ++i)
            if (contains(cell(i), x, y))
                run(i);
        return true;
    }

private:
    RectF group(int field) const noexcept
    {
        const auto b = bounds();
        return {b.x + 24 + 512 * static_cast<float>(field), b.y + 72, 496, 80};
    }
    RectF card(int field) const noexcept // between the keys
    {
        const auto g = group(field);
        return {g.x + 2 * 80, g.y, g.w - 4 * 80, g.h};
    }
    RectF sign(int field, int k) const noexcept
    {
        const auto g = group(field);
        return {k < 2 ? g.x + 80 * static_cast<float>(k) : g.right() - 72 - 80 * static_cast<float>(3 - k), g.y, 72, g.h};
    }
    RectF cell(int i) const noexcept
    {
        const auto b = bounds();
        if (i >= 8) // five keys on the last row, keeping the first two rows and the tempo controls in place
            return {b.x + 24 + 204 * static_cast<float>(i - 8), b.y + 396, 192, 100};
        return {b.x + 24 + 255 * static_cast<float>(i % 4), b.y + 172 + 112 * static_cast<float>(i / 4), 243, 100};
    }
    RectF autoKey() const noexcept
    {
        const auto b = bounds();
        return {b.right() - 267, b.bottom() - 68, 243, 48};
    }
    void resetTempo()
    {
        if (! empty() && selection().sourceBpm > 0)
        {
            editing_ = false;
            focus_ = kBpm;
            host_.command({"sampling.autoBpm", track_});
        }
    }
    bool empty() const
    {
        return host_.state().scene != scene_ + 1 || host_.state().selectedTrack != track_ + 1 ||
               screens::sampleOf(host_, track_ + 1).empty();
    }
    screens::SamplingSelection selection() const
    {
        const auto* v = host_.viewAs<screens::SamplingView>("sampling");
        return v != nullptr ? v->selection : screens::SamplingSelection {};
    }
    void set(int field, double value) const
    {
        if (empty())
            return;
        if (field == kBar)
            host_.command({"sampling.bars", track_, static_cast<int>(std::lround(std::clamp(value, 0.01, 999.0) * 1000.0))});
        else
            host_.command({"sampling.bpm", track_, static_cast<int>(std::lround(std::clamp(value, 20.0, 300.0) * 100.0))});
    }
    // BAR in quarters (from one that lies between two, to the next that way), BPM by whole ones; fine: 0.01 and 0.1.
    void turn(int field, int detents, bool fine) const
    {
        const auto s = selection();
        if (field == kBpm)
            return set(kBpm, s.bpm + detents * (fine ? 0.1 : 1.0));
        if (fine)
            return set(kBar, s.bars + detents * 0.01);
        const double quarters = s.bars * 4.0;
        if (detents < 0 && quarters <= 1.02) // − never makes a short one longer
            return;
        const double from = detents > 0 ? std::floor(quarters + 0.02) : std::ceil(quarters - 0.02);
        set(kBar, std::max(1.0, from + detents) / 4.0);
    }
    void tempoKey(int key) const
    {
        const int field = key / 4, k = key % 4;
        const auto s = selection();
        if (k == 1 || k == 2)
            turn(field, k == 1 ? -1 : 1, host_.state().shift);
        else
            set(field, (field == kBar ? s.bars : s.bpm) * (k == 0 ? 0.5 : 2.0));
    }
    void run(int i)
    {
        if (closed || empty())
            return;
        closed = true;
        if (i == kChop)
            host_.open("track.playback.setSlice");
        else if (i == kSave)
            host_.open("sampling.saveSelection");
        else if (i == kToPad)
        {
            PadPickRequest pick;
            pick.title = "SELECTION TO PAD";
            pick.source = track_ + 1;
            pick.onPick = [&h = host_, t = track_, sc = scene_](int pad) { h.command({"sampling.toPad", t, sc, pad}); };
            host_.showPopup(padPicker(std::move(pick)));
        }
        else
            host_.command({kEdits[static_cast<std::size_t>(i)].command, track_, scene_});
    }

    ScreenHost& host_;
    int track_, scene_;
    int focus_ = 0;
    bool editing_ = false;
    int held_ = -1; // field × 4 + key, −1 none
    mutable double nextMs_ = 0;
};
} // namespace

std::unique_ptr<PopupWidget> sampleEditPanel(ScreenHost& h)
{
    return std::make_unique<SampleEditPanel>(h);
}
} // namespace gui::popups
