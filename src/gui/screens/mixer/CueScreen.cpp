// MIXER > CUE. Taps choose headphone sources only. The performance pads keep playing normally.
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/mixer/MasterMeterParts.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <string_view>

namespace gui::screens
{
namespace
{
constexpr RectF kPanel {1024, layout::contentTop, 240, 400};
constexpr RectF kClear {kPanel.x, 564, kPanel.w, 68};
constexpr float kCentre = kPanel.x + kPanel.w / 2;
constexpr int kClearKey = base::kTracks + 1;
constexpr std::array<std::string_view, 4> kInputLabels {"", "IN 1", "IN 2", "IN 1-2"};

// Keep HOME's pad order and gutters. Reserve the bottom row for line cueing and the right side for PHONES.
constexpr RectF pad(int track) noexcept
{
    const auto tile = layout::trackTile(track);
    constexpr float dx = 22 * touch::kToCanvas, dy = 12 * touch::kToCanvas;
    return {tile.x - dx * ((track - 1) % 4), tile.y - dy * (3 - (track - 1) / 4), tile.w - dx, tile.h - dy};
}

constexpr RectF inputKey(int column) noexcept
{
    const auto tile = pad(column + 1);
    return {tile.x, kClear.y, tile.w, kClear.h};
}

class CueBody final : public Widget
{
public:
    explicit CueBody(const BodyArgs& a) : host_(a.host) {}
    RectF bounds() const noexcept override { return layout::bodyRects(BodyTemplate::Full).content; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        drawn_ = selection();
        for (int t = 1; t <= base::kTracks; ++t)
            drawPad(dl, ctx, t, (drawn_.pads & (1u << (t - 1))) != 0);
        const auto label = inputKey(0);
        dl.text(label.x + label.w / 2, CapMid{label.y + label.h / 2}, Align::Centre, TextStyleId::BodyStrong,
                ctx.palette.text2, "CUE INPUT");
        for (int i = 1; i <= 3; ++i)
        {
            const bool on = drawn_.input == static_cast<base::CueInput>(i);
            Button::draw(dl, ctx, inputKey(i), {kInputLabels[static_cast<std::size_t>(i)],
                         on ? ButtonStyle::Primary : ButtonStyle::Plain, false, held_ == kClearKey + i});
        }
        drawPhones(dl, ctx);
        Button::draw(dl, ctx, kClear, {"CLEAR CUE", ButtonStyle::Plain, ! drawn_.active(), held_ == kClearKey});
    }

    bool dirty(double nowMs) const override
    {
        if (host_ == nullptr)
            return false;
        const auto& f = host_->feeds();
        return drawn_ != selection() || available_ != f.phonesAvailable() ||
               (available_ && redraw_.dirty(f.phones(), nowMs));
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr || ! touch::isTouch(e))
            return false;
        const int key = hit(touch::x(e), touch::y(e));
        if (e.value == touch::kDown)
        {
            held_ = ctx.touchOnRelease ? key : 0;
            if (! ctx.touchOnRelease)
                activate(key);
        }
        else if (held_ != 0)
        {
            if (e.value == touch::kUp && key == held_)
                activate(key);
            if (e.value == touch::kUp || key != held_)
                held_ = 0;
        }
        return true;
    }

private:
    base::CueSelection selection() const
    {
        const auto* view = host_->viewAs<MixerView>("mixer");
        return view != nullptr ? view->cue : base::CueSelection{};
    }

    static int hit(float x, float y)
    {
        if (contains(kClear, x, y))
            return kClearKey;
        for (int i = 1; i <= 3; ++i)
            if (contains(inputKey(i), x, y))
                return kClearKey + i;
        for (int t = 1; t <= base::kTracks; ++t)
            if (contains(pad(t), x, y))
                return t;
        return 0;
    }

    void activate(int key)
    {
        if (key == 0)
            return;
        auto cue = selection();
        if (key == kClearKey)
        {
            if (! cue.active())
                return;
            cue = {};
        }
        else if (key > kClearKey)
        {
            const auto input = static_cast<base::CueInput>(key - kClearKey);
            cue.input = cue.input == input ? base::CueInput::Off : input;
        }
        else
        {
            // A cued pad can always be removed, even after changing its track type.
            const auto bit = static_cast<std::uint16_t>(1u << (key - 1));
            if ((cue.pads & bit) == 0 && midiMixed(*host_, key))
                return;
            cue.pads ^= bit;
        }
        host_->command({"mixer.setCue", cue.pads, static_cast<int>(cue.input)});
    }

    void drawPad(DrawList& dl, const UiContext& ctx, int t, bool on) const
    {
        const auto& p = ctx.palette;
        const auto r = pad(t);
        const auto& track = host_->state().tracks[static_cast<std::size_t>(t - 1)];
        const bool midi = midiMixed(*host_, t);
        const bool dim = ! on && (! track.hasContent || midi);
        const auto ink = theme::trackColour(p, padColour(*host_, t), dim);
        const auto face = on ? theme::withOpacity(theme::mix(p.surface2, ink, 0.22f), metering::fadeOf(p)) : p.surface2;
        draw::controlFace(dl, p, r, held_ == t ? p.surface3 : face, tokens::radiusS);
        if (on)
            dl.stroke({r.x + 1.6f, r.y + 1.6f, r.w - 3.2f, r.h - 3.2f}, ink, 3.2f, tokens::radiusS);
        char id[8];
        std::snprintf(id, sizeof id, "%d", t);
        const RectF chip {r.x + 14, r.y + 10, 48, 32};
        dl.fill(chip, ink, tokens::radiusXs);
        draw::classicTrackNumber(dl, chip, theme::trackLabelInk(p, dim), id);
        const float cy = chip.y + chip.h / 2;
        dl.text(chip.right() + 12, CapMid{cy}, Align::Left, TextStyleId::Label,
                dim ? p.text3 : p.text2, midi ? "MIDI ONLY" : track.typeBadge);
        if (on)
        {
            dl.fill({r.right() - 68, chip.y, 54, chip.h}, ink, tokens::radiusXs);
            dl.text(r.right() - 41, CapMid{cy}, Align::Centre, TextStyleId::BodyStrong, theme::trackLabelInk(p), "CUE");
        }
        const auto name = ! track.name.empty() ? track.name : track.pluginName;
        TrackTile::drawName(dl, ctx, r.x + 14, r.y + 67, r.w - 28, TextStyleId::Title, dim ? p.text3 : p.text1,
                            name.empty() ? "EMPTY" : name);
    }

    void drawPhones(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto& f = host_->feeds();
        available_ = f.phonesAvailable();
        // EngineFeeds::phones() falls back to MAIN on desktop. Never label that signal as the cue mix.
        const auto m = available_ ? Meter::bus("phones", &f, nullptr, ctx.nowMs) : MeterModel{};
        redraw_.record(m);
        draw::plotPanel(dl, p, kPanel, tokens::radiusM);
        dl.text(kCentre, CapMid{178}, Align::Centre, TextStyleId::BodyStrong, p.text1, "HEADPHONES");
        char status[32];
        const int count = std::popcount(drawn_.pads);
        const auto input = kInputLabels[static_cast<std::size_t>(drawn_.input)];
        std::string_view source = input.empty() ? "HP CUE" : input;
        if (count > 0)
        {
            std::snprintf(status, sizeof status, "%d PAD%s%s%s", count, count == 1 ? "" : "S",
                          input.empty() ? " / PRE-FADER" : " + ", input.data());
            source = status;
        }
        dl.text(kCentre, CapMid{207}, Align::Centre, TextStyleId::Label, available_ ? p.text2 : p.warn,
                available_ ? source : "NO PHONES OUTPUT");
        constexpr float top = 266, bottom = 534;
        const auto y = [](float db) { return meterY(db, top, bottom); };
        const auto& inks = metering::meterInks(p);
        using Stop = MasterMeterRamp::Stop;
        ramp_.set(std::array {Stop {0, inks.meterHigh}, Stop {0.06f, inks.meterHigh},
                              Stop {0.17f, inks.meterMid}, Stop {0.35f, inks.meterLow}, Stop {1, inks.meterLow}});
        dl.text(kCentre, CapMid{242}, Align::Centre, TextStyleId::Caption, p.text3, "dBFS");
        for (int db : {0, -6, -12, -18, -24, -30, -40, -50})
        {
            char label[8];
            std::snprintf(label, sizeof label, "%d", db);
            dl.text(kCentre, CapMid{y(static_cast<float>(db))}, Align::Centre, TextStyleId::Label,
                    db == 0 ? p.text1 : p.text2, label);
        }
        for (int ch = 0; ch < 2; ++ch)
        {
            const float cx = kCentre + (ch == 0 ? -73 : 73);
            const RectF lane {cx - 31, top, 62, bottom - top};
            dl.fill(lane, metering::laneInk(p));
            metering::litColumn(dl, metering::pixelOf(ctx), lane, y(m.db[ch]), ramp_, metering::fadeOf(p));
            if (m.peakDb[ch] > -50)
                dl.fill({lane.x, y(m.peakDb[ch]), lane.w, 2}, p.text1);
            if (m.clip[ch])
                dl.fill({lane.x, top, lane.w, 5}, p.rec);
            dl.text(cx - 29, CapMid{242}, Align::Centre, TextStyleId::Label, p.text2, ch == 0 ? "L" : "R");
            Meter::peakReadout(dl, ctx, cx + 10, 242, 52, m.peakDb[ch], false);
        }
    }

    ScreenHost* host_;
    int held_ = 0;
    mutable base::CueSelection drawn_ {};
    mutable bool available_ = false;
    mutable MeterRedraw redraw_;
    mutable MasterMeterRamp ramp_;
};

std::unique_ptr<Widget> makeCue(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<CueBody>(a);
}
} // namespace

void registerCue(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("CuePads", &makeCue);
    screens.add(ScreenSpec {.id = "mixer.cue",
                            .title = "CUE",
                            .parent = "mixer",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "CuePads",
                            .strip = {"CUE", {"", "", "", "project.headphoneVolume"}},
                            .alignToPads = true});
}
} // namespace gui::screens
