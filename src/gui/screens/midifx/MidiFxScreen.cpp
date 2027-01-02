// MIDI FX (midifx/Commands.md; ported from tristantinus's SP-16 APP, its own design). Template rail+content, context
// bar trackContext, breadcrumb HOME › TRACK MENU › MIDI FX. Opened from the TRACK MENU's MIDI FX tiles of a MIDI, AS-1
// or PLUGIN track (the slot the tile names, midiFx.select).
//   Rail     SLOT (FX1 → FX2 → FX3 → FX1), SELECT FX (the effect list, NONE first), BYPASS (the slot), PATTERN OFF
//            (the current pattern plays the track's steps dry), FREEZE TO PATTERN (MIDI / AS-1 tracks).
//   Body     the chain FX1 › FX2 › FX3 (a tap selects a slot, a tap on the selected one opens SELECT FX), under it the
//            selected slot's values as the strip shows them: the knobs' six, then the SHIFT layer's.
//   Strip    the selected slot's values (MidiFxKnobs; tab "MIDI FX1 : ARP"); SHIFT shows the rest where there are more
//            than six. Not lockable.
//   FREEZE   into the next empty pattern, which is then queued (selected while stopped); the report offers UNDO (the
//            source pattern queued again). No empty pattern, or SHIFT held: replace the shown pattern, after a question.
#include "gui/screens/midifx/MidiFxKnobs.h"
#include "gui/screens/midifx/MidiFxView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/ModuleCard.h"

#include "params/MidiFx.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace fxp = ::params::midifx;
constexpr int kRailSlot = 0, kRailSelect = 1, kRailBypass = 2, kRailOff = 3, kRailFreeze = 4;
constexpr int kSlots = fxp::kSlots, kKnobs = base::kKnobs;

constexpr RectF slotRect(int s) noexcept
{
    return {240 + 344 * static_cast<float>(s), 168, 312, 104};
}
constexpr RectF valueRect(int i) noexcept // i: the strip's column, 0–11 (SHIFT layer 6–11)
{
    return {240 + 168 * static_cast<float>(i % kKnobs), i < kKnobs ? 312.0f : 416.0f, 160, 88};
}
constexpr RectF kStatus {240, 528, 1008, 64};

std::string_view effectName(int type) noexcept
{
    const auto* d = fxp::def(type);
    return d == nullptr ? std::string_view("NONE") : d->name;
}

const MidiFxSlotsView* viewOf(ScreenHost& h)
{
    return h.viewAs<MidiFxSlotsView>(kMidiFxView);
}

int selectedOf(const MidiFxSlotsView& v) noexcept
{
    return std::clamp(v.selected, 0, kSlots - 1);
}

// The report: the target queued (selected at once while stopped); UNDO takes the freeze back and the source again.
void report(ScreenHost& h)
{
    const auto* v = viewOf(h);
    if (v == nullptr)
        return;
    const int scene = h.state().scene - 1, source = v->freeze.source, target = v->freeze.target;
    if (target != source)
        h.command({"scene.queue", scene, target});
    MessageRequest m;
    m.title = "FREEZE TO PATTERN";
    m.lines = v->freeze.lines;
    m.buttons = {{"UNDO", ButtonStyle::Plain}, {"OK", ButtonStyle::Primary}};
    m.cancelButton = 1; // BACK keeps it
    m.onResult = [hp = &h, scene, source, target](int button) {
        if (button != 0 || ! hp->command({"edit.undo"}))
            return;
        if (target != source)
            hp->command({"scene.queue", scene, source});
    };
    h.showMessage(std::move(m));
}

void askReplace(ScreenHost& h)
{
    const auto& st = h.state();
    MessageRequest m;
    m.icon = glyph::Kind::Caution;
    m.title = "FREEZE TO PATTERN";
    char a[64], b[64];
    std::snprintf(a, sizeof a, "REPLACE PATTERN %d WITH WHAT THE", st.pattern);
    std::snprintf(b, sizeof b, "MIDI FX OF TRACK %d PLAY?", st.selectedTrack);
    m.lines = {a, b, "(UNDO IN THE REPORT)"};
    m.buttons = {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Primary}};
    m.onResult = [hp = &h](int button) {
        if (button != 1)
            return;
        if (hp->command({"midiFx.freeze", 1}))
            report(*hp);
        else if (const auto* v = viewOf(*hp); v != nullptr && ! v->freeze.why.empty())
            hp->showToast(v->freeze.why);
    };
    h.showMessage(std::move(m));
}

// FREEZE TO PATTERN: into the next empty pattern; SHIFT, or no empty pattern left: the shown one, after a question.
void freeze(ScreenHost& h, bool replace)
{
    if (replace)
    {
        askReplace(h);
        return;
    }
    if (h.command({"midiFx.freeze", 0}))
    {
        report(h);
        return;
    }
    const auto* v = viewOf(h);
    if (v != nullptr && v->freeze.noEmptyPattern)
    {
        askReplace(h);
        return;
    }
    MessageRequest m;
    m.icon = glyph::Kind::Caution;
    m.title = "FREEZE TO PATTERN";
    m.lines = {v == nullptr || v->freeze.why.empty() ? std::string("NOTHING TO FREEZE") : v->freeze.why};
    m.buttons = {{"OK", ButtonStyle::Primary}};
    h.showMessage(std::move(m));
}

class MidiFxBody final : public Widget, public RailOwner, public StripOwner
{
public:
    explicit MidiFxBody(const BodyArgs& a) noexcept : host_(a.host), knobs_(a.host) {}
    RectF bounds() const noexcept override { return {224, layout::contentTop, 1040, layout::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto* v = view();
        drawn_ = v == nullptr ? 0 : v->changes + 1;
        if (v == nullptr)
            return;
        const auto& p = ctx.palette;
        if (! v->takes)
        {
            dl.text(744, 380, Align::Centre, TextStyleId::Body, p.text3, "MIDI FX ARE FOR EXTERNAL MIDI AND PLUGIN TRACKS");
            return;
        }
        const auto colour = padInk(*host_, host_->state().selectedTrack);
        for (int s = 0; s < kSlots; ++s)
        {
            slotBox(dl, ctx, *v, s, colour);
            if (s + 1 < kSlots)
                dl.text(slotRect(s).right() + 16, slotRect(s).y + slotRect(s).h / 2, Align::Centre, TextStyleId::Label,
                        p.text3, "\xE2\x80\xBA"); // ›
        }
        values(dl, ctx, *v);
        status(dl, ctx, *v);
    }

    bool dirty(double) const override
    {
        const auto* v = view();
        return (v == nullptr ? 0 : v->changes + 1) != drawn_;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        const auto* v = view();
        if (v == nullptr || ! v->takes || ! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        for (int s = 0; s < kSlots; ++s)
            if (contains(slotRect(s), x, y))
            {
                if (s == v->selected)
                    selectFx();
                else
                    host_->command({"midiFx.select", s});
                return true;
            }
        if (host_->midiMap && host_->midiMap->active())
        {
            const auto* strip = contextualStrip();
            for (int i = 0; strip && i < fxp::kValues; ++i)
                if (contains(valueRect(i), x, y))
                {
                    const auto n = static_cast<std::size_t>(i % kKnobs);
                    const auto key = i < kKnobs ? strip->columns[n] : strip->shiftColumns[n];
                    const auto* spec = knobs_.stripSpec(key);
                    if (spec)
                        return host_->mapParameter(key, host_->state().trackScope(), spec->label);
                }
        }
        return contains(bounds(), x, y);
    }

    // --- rail ---
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        const auto* v = view();
        if (v == nullptr)
            return;
        const auto& slot = v->slots[static_cast<std::size_t>(selectedOf(*v))];
        st.disabled = ! v->takes;
        switch (index)
        {
            case kRailSlot:
                st.value = kMidiFxSlotNames[static_cast<std::size_t>(selectedOf(*v))];
                break;
            case kRailSelect:
                st.value = effectName(slot.type);
                break;
            case kRailBypass:
                st.on = slot.bypass;
                st.disabled = st.disabled || slot.type == 0;
                break;
            case kRailOff:
                st.on = v->patternOff;
                break;
            case kRailFreeze:
                st.disabled = ! v->freezable;
                break;
            default:
                break;
        }
    }
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        const auto* v = view();
        if (v == nullptr || ! v->takes)
            return true;
        switch (index)
        {
            case kRailSlot:
                host_->command({"midiFx.select", (v->selected + 1) % kSlots});
                return true;
            case kRailSelect:
                selectFx();
                return true;
            case kRailBypass:
                host_->command({"midiFx.toggleBypass", v->selected});
                return true;
            case kRailOff:
                host_->command({"midiFx.togglePatternOff"});
                return true;
            case kRailFreeze:
                if (v->freezable)
                    freeze(*host_, host_->state().shift);
                return true;
            default:
                return false;
        }
    }

    // --- strip: the selected slot's values ---
    const StripSpec* contextualStrip() const override
    {
        const auto* v = view();
        return v == nullptr || ! v->takes ? nullptr : knobs_.strip(v->selected);
    }
    const ColumnSpec* stripSpec(std::string_view key) const override { return knobs_.stripSpec(key); }
    void stripColumn(int, ParamColumnModel& c) const override { knobs_.stripColumn(c); }
    bool stripTurn(int, const ColumnSpec& spec, int detents, bool fine) override
    {
        return knobs_.stripTurn(spec, detents, fine);
    }
    bool stripReset(int, std::string_view key) override { return knobs_.stripReset(key); }

private:
    const MidiFxSlotsView* view() const { return host_ == nullptr ? nullptr : viewOf(*host_); }

    // SELECT FX: NONE, then the effects in their order; the current one marked.
    void selectFx()
    {
        const auto* v = view();
        if (v == nullptr)
            return;
        const int slot = selectedOf(*v);
        ListRequest r;
        r.touchScroll = true;
        r.title = kMidiFxTitles[static_cast<std::size_t>(slot)];
        r.items.push_back({"NONE", {}, {}, 0});
        for (const auto& d : fxp::all())
            r.items.push_back({d.name, {}, {}, static_cast<int>(d.type)});
        const int type = v->slots[static_cast<std::size_t>(slot)].type;
        for (std::size_t i = 0; i < r.items.size(); ++i)
            if (r.items[i].value == type)
                r.current = static_cast<int>(i);
        r.onChoose = [h = host_, slot](int, const ListItem& it) { h->command({"midiFx.setType", slot, it.value}); };
        host_->showList(std::move(r));
    }

    void slotBox(DrawList& dl, const UiContext& ctx, const MidiFxSlotsView& v, int s, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto r = slotRect(s);
        const auto& slot = v.slots[static_cast<std::size_t>(s)];
        const bool selected = s == v.selected;
        const bool empty = slot.type == 0;
        draw::controlFace(dl, p, r, selected ? p.surface3 : p.surface2, tk::radiusM, selected);
        if (selected)
            dl.fill({r.x, r.y, 6, r.h}, colour, tk::radiusXs);
        dl.text(r.x + 24, r.y + 24, Align::Left, TextStyleId::Caption, p.text2,
                kMidiFxSlotNames[static_cast<std::size_t>(s)]);
        if (slot.bypass)
        {
            dl.fill({r.right() - 88, r.y + 14, 72, 20}, p.surface1, tk::radiusXs);
            dl.text(r.right() - 52, CapMid{r.y + 24}, Align::Centre, TextStyleId::Caption, p.warn, "BYPASS");
        }
        const auto ink = empty || slot.bypass || v.patternOff ? p.text3 : p.text1;
        dl.text(r.x + 24, r.y + 56, Align::Left, TextStyleId::Title, ink, effectName(slot.type));
        if (! empty)
        {
            char summary[48];
            const int n = fxp::summary(summary, sizeof summary, static_cast<fxp::Type>(slot.type), slot.values);
            if (n > 0)
                dl.text(r.x + 24, r.y + 84, Align::Left, TextStyleId::Caption, p.text2, summary);
        }
        if (selected)
            draw::focusRing(dl, p, r, tk::radiusM);
    }

    // The selected slot's values as the strip binds them (the knobs' six on the first row, SHIFT's on the second).
    void values(DrawList& dl, const UiContext& ctx, const MidiFxSlotsView& v) const
    {
        const auto& p = ctx.palette;
        const auto& slot = v.slots[static_cast<std::size_t>(selectedOf(v))];
        const auto type = static_cast<fxp::Type>(slot.type);
        const auto* d = fxp::def(type);
        if (d == nullptr)
        {
            dl.text(744, 400, Align::Centre, TextStyleId::Body, p.text3, "SELECT FX TO ADD AN EFFECT TO THIS SLOT");
            return;
        }
        std::array<int, fxp::kValues> cols {};
        const int n = MidiFxKnobs::columns(type, slot.values, cols);
        if (n > kKnobs)
        {
            constexpr auto first = valueRect(0), second = valueRect(kKnobs);
            dl.text(first.x, CapMid{(first.bottom() + second.y) / 2}, Align::Left, TextStyleId::Caption, p.text2, "SHIFT");
        }
        for (int i = 0; i < n; ++i)
        {
            const int k = cols[static_cast<std::size_t>(i)];
            const auto r = valueRect(i);
            dl.fill(r, p.surface2, tk::radiusS);
            dl.text(r.x + r.w / 2, r.y + 22, Align::Centre, TextStyleId::Caption, p.text2,
                    d->values[static_cast<std::size_t>(k)].name);
            char value[24];
            fxp::format(value, sizeof value, type, k, slot.values[static_cast<std::size_t>(k)]);
            dl.text(r.x + r.w / 2, r.y + 58, Align::Centre, TextStyleId::ValueS, slot.bypass ? p.text3 : p.text1, value);
        }
    }

    void status(DrawList& dl, const UiContext& ctx, const MidiFxSlotsView& v) const
    {
        const auto& p = ctx.palette;
        const float cy = kStatus.y + kStatus.h / 2;
        if (v.patternOff)
        {
            char text[64];
            std::snprintf(text, sizeof text, "MIDI FX OFF IN PATTERN %d: ITS STEPS PLAY DRY", host_->state().pattern);
            dl.text(kStatus.x, CapMid{cy}, Align::Left, TextStyleId::BodyStrong, p.warn, text);
        }
        else if (! v.freezable)
            dl.text(kStatus.x, CapMid{cy}, Align::Left, TextStyleId::Body, p.text3,
                    "FREEZE TO PATTERN: EXTERNAL MIDI TRACKS");
    }

    ScreenHost* host_;
    MidiFxKnobs knobs_;
    mutable std::uint32_t drawn_ = 0;
};

std::unique_ptr<Widget> makeMidiFxBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MidiFxBody>(a);
}

constexpr RailItemSpec kMidiFxRail[] = {{RailItemSpec::Kind::Option, "SLOT"},
                                        {RailItemSpec::Kind::Option, "SELECT FX"},
                                        {RailItemSpec::Kind::Toggle, "BYPASS"},
                                        {RailItemSpec::Kind::Toggle, "PATTERN OFF"},
                                        {RailItemSpec::Kind::Button, "FREEZE TO PATTERN"}};
} // namespace

void registerMidiFx(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("MidiFxChain", &makeMidiFxBody);
    screens.add(ScreenSpec {.id = "track.midiFx",
                            .title = "MIDI FX",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kMidiFxRail,
                            .bodyComponent = "MidiFxChain",
                            .strip = {.tab = "MIDI FX", .columns = {}}});
}
} // namespace gui::screens
