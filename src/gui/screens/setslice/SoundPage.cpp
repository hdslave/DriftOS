// SLICE's SOUND page: hear the slices and give each its own REVERSE, PITCH and LEVEL on top of the track's. The waveform
// and the sixteen slice keys pick one; a card stands over the knob that turns the same value. Nothing here moves a cut.
#include "gui/screens/setslice/SlicePages.h"

#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <bit>
#include <string>

namespace gui::screens::slice
{
namespace
{
namespace tk = ::gui::tokens;
constexpr RectF kWave {16, 236, 1248, 136}; // lint-ok: the page margin
constexpr RectF sliceKey(int i) noexcept { return {16 + 78.25f * static_cast<float>(i), 380, 74.25f, 64}; } // lint-ok: the page margin
constexpr RectF card(int column) noexcept { return {16 + 209.6f * static_cast<float>(column), 456, 200, 176}; } // lint-ok: the page margin
constexpr RectF stepKey(int column, bool up) noexcept { return {card(column).x + (up ? 102.0f : 4.0f), 540, 94, 88}; }
constexpr TextStyleId kBadge = TextStyleId::Body;
constexpr int kSemitone = 100, kDecibel = 10; // a key's step: cents, tenths of a dB

// "REV", "+3", "REV -5", "-6 dB", as much of it as the key holds in `style`.
ShortText badge(const UiContext& ctx, const View& v, int k, TextStyleId style, float room)
{
    const int cents = v.pitch(k), tenths = v.level(k);
    const std::string_view rev = v.reversed(k) ? "REV" : "";
    const auto fits = [&](const ShortText& t) { return ! ctx.measure || ctx.measure(style, t.view()) <= room; };
    ShortText pitch, level, text;
    if (cents != 0)
        pitch = pitchText(cents);
    if (tenths != 0)
        level.format(tenths % 10 == 0 ? "%+.0f dB" : "%+.1f dB", tenths / 10.0);
    const auto join = [&](std::string_view a, std::string_view b) {
        const char* gap = a.empty() || b.empty() ? "" : " ";
        text.format("%.*s%s%.*s", static_cast<int>(a.size()), a.data(), gap, static_cast<int>(b.size()), b.data());
    };
    join(rev, pitch.view());
    if (const ShortText both = text; ! level.view().empty())
    {
        join(both.view(), level.view());
        if (! fits(text))
            join(both.view(), "\xE2\x80\xA6"); // …
    }
    if (fits(text))
        return text;
    if (cents != 0) // whole semitones
        pitch.format("%+d", (cents + (cents > 0 ? 50 : -50)) / 100);
    join(rev, pitch.view());
    return text;
}

class SoundPage final : public Page
{
public:
    using Page::Page;

    void keys(const View&, Keys& out) const override
    {
        for (int i = 0; i < kBank; ++i)
            out.add(kFirstSliceKey + i, sliceKey(i), Press::Hold);
        out.add(kPrevious, stepKey(0, false), Press::Repeat);
        out.add(kNext, stepKey(0, true), Press::Repeat);
        out.add(kReverse, card(1), Press::Touch);
        out.add(kPitchDown, stepKey(2, false), Press::Repeat);
        out.add(kPitchUp, stepKey(2, true), Press::Repeat);
        out.add(kLevelDown, stepKey(3, false), Press::Repeat);
        out.add(kLevelUp, stepKey(3, true), Press::Repeat);
        out.add(kReset, card(4));
        out.add(kToAll, card(5));
    }

    const char* refusal(int id, const View& v) const override
    {
        const int k = v.selected;
        if (id >= kFirstSliceKey && id < kFirstSliceKey + kBank)
            return v.bank() + id - kFirstSliceKey < v.count() ? nullptr : "There is no slice here. CUTS makes more of them";
        switch (id)
        {
        case kPrevious: return k > 0 ? nullptr : "This is the first slice";
        case kNext: return k + 1 < v.count() ? nullptr : "This is the last slice";
        case kReverse: return reverseWorks() ? nullptr : "REVERSE does nothing while TIME STRETCH is WAVE";
        case kPitchDown:
        case kPitchUp:
            if (! pitchWorks())
                return "PITCH does nothing while TIME STRETCH is RESAMPLE";
            return id == kPitchUp ? (v.pitch(k) < base::kSlicePitchCents ? nullptr : "PITCH goes no higher")
                                  : (v.pitch(k) > -base::kSlicePitchCents ? nullptr : "PITCH goes no lower");
        case kLevelDown: return v.level(k) > base::kSliceLevelMin ? nullptr : "LEVEL goes no lower";
        case kLevelUp: return v.level(k) < base::kSliceLevelMax ? nullptr : "LEVEL goes no higher";
        case kReset: return ((v.slices->sounds >> k) & 1u) != 0 ? nullptr : "This slice plays like the track already";
        case kToAll: return allAlike(v) ? "Every slice sounds like this one already" : nullptr;
        default: return nullptr;
        }
    }

    void act(int id, const View& v, double nowMs) override
    {
        if (id >= kFirstSliceKey && id < kFirstSliceKey + kBank)
            return pick(v, v.bank() + id - kFirstSliceKey);
        const int k = v.selected;
        switch (id)
        {
        case kPrevious: desk.select(v, k - 1); break;
        case kNext: desk.select(v, k + 1); break;
        case kReverse: desk.edit("slice.setReverse", v, v.reversed(k) ? 0 : 1); break;
        case kPitchDown: desk.edit("slice.setPitch", v, v.pitch(k) - kSemitone); break; // the edit keeps the range
        case kPitchUp: desk.edit("slice.setPitch", v, v.pitch(k) + kSemitone); break;
        case kLevelDown: desk.edit("slice.setLevel", v, v.level(k) - kDecibel); break;
        case kLevelUp: desk.edit("slice.setLevel", v, v.level(k) + kDecibel); break;
        case kReset: desk.edit("slice.resetSound", v); break;
        case kToAll: toAll(v); return;
        default: return;
        }
        desk.sound.changed(nowMs);
    }

    bool down(float x, float y, double, const View& v) override
    {
        if (! contains(kWave, x, y))
            return false;
        pick(v, v.sliceAt(WaveformEditor::frameAt(waveModel(desk, v), plotOf(kWave), x)));
        return true;
    }
    void up(double, const View&) override { desk.sound.release(desk.host); }

    void draw(DrawList& dl, const UiContext& ctx, const View& v, int pressed) const override
    {
        drawWave(dl, ctx, kWave, waveModel(desk, v), v, kWave.y + 6);
        for (int i = 0; i < kBank; ++i)
            drawSliceKey(dl, ctx, v, i, pressed);
        ShortText value;
        value.format("%d / %d", v.selected + 1, v.count());
        drawCard(dl, ctx, 0, "SLICE", value.view(), "\xE2\x80\xB9", "\xE2\x80\xBA", kPrevious, v, pressed); // ‹ ›
        drawReverse(dl, ctx, v, pressed);
        if (pitchWorks())
            drawCard(dl, ctx, 2, "PITCH", pitchText(v.pitch(v.selected)).view(), "\xE2\x88\x92", "+", kPitchDown, v, pressed); // −
        else
            drawIdle(dl, ctx, card(2), "PITCH", pitchText(v.pitch(v.selected)).view(), "RESAMPLE");
        drawCard(dl, ctx, 3, "LEVEL", levelText(v.level(v.selected)).view(), "\xE2\x88\x92", "+", kLevelDown, v, pressed);
        ShortText reset, like;
        reset.format("RESET SLICE %d", v.selected + 1);
        like.format("sounds like %d", v.selected + 1);
        drawKey(dl, ctx, card(4), {.label = reset.view(), .hint = "like the track", .pressed = pressed == kReset,
                                   .disabled = refusal(kReset, v) != nullptr});
        drawKey(dl, ctx, card(5), {.label = "USE FOR ALL", .hint = "every slice", .hint2 = like.view(), .pressed = pressed == kToAll,
                                   .disabled = refusal(kToAll, v) != nullptr});
    }

private:
    bool reverseWorks() const { return desk.stretch() != kStretchWave; }
    bool pitchWorks() const { return desk.stretch() != kStretchResample; }

    static bool allAlike(const View& v) noexcept
    {
        const int s = v.selected;
        for (int k = 0; k < v.count(); ++k)
            if (v.reversed(k) != v.reversed(s) || v.pitch(k) != v.pitch(s) || v.level(k) != v.level(s))
                return false;
        return true;
    }

    // The slice under the finger, sounding until it lifts as a pad does.
    void pick(const View& v, int slice)
    {
        desk.select(v, slice);
        if (desk.place().listen)
            desk.sound.press(desk.host, v, slice);
    }

    void toAll(const View& v)
    {
        const auto others = std::popcount(v.slices->sounds & ~(std::uint64_t {1} << v.selected));
        const auto give = [&h = desk.host, track = v.track, slice = v.selected] { h.command({"slice.soundToAll", track, slice}); };
        if (others == 0)
            return give();
        MessageRequest m;
        m.icon = glyph::Kind::Caution;
        m.title = "USE FOR ALL";
        m.lines = {"Give every slice the sound of slice " + std::to_string(v.selected + 1) + "?",
                   std::to_string(others) + (others == 1 ? " other slice has a sound of its own, which is replaced."
                                                         : " other slices have a sound of their own, which is replaced.")};
        m.buttons = {{"CANCEL"}, {"REPLACE", ButtonStyle::Destructive}};
        m.defaultButton = 0;
        m.onResult = [give, still = sameScene(desk.host)](int button) {
            if (button == 1 && still())
                give();
        };
        desk.host.showMessage(std::move(m));
    }

    void drawSliceKey(DrawList& dl, const UiContext& ctx, const View& v, int i, int pressed) const
    {
        const auto& p = ctx.palette;
        const auto r = sliceKey(i);
        const int k = v.bank() + i;
        if (k >= v.count())
        {
            dl.stroke(r, p.border, 1.5f, tk::radiusS);
            return;
        }
        const bool selected = k == v.selected, silent = ((v.silent >> k) & 1u) != 0;
        draw::controlFace(dl, p, r, selected ? p.accent : pressed == kFirstSliceKey + i ? p.surface3 : p.surface2, tk::radiusS);
        ShortText number;
        number.format("%d", k + 1);
        const auto own = badge(ctx, v, k, kBadge, r.w - 4);
        const float cx = r.x + r.w / 2;
        dl.text(cx, CapMid {r.y + (own.length > 0 ? 22 : r.h / 2)}, Align::Centre, TextStyleId::ValueS,
                selected ? p.onAccent : silent ? p.warn : p.text1, number.view());
        if (own.length > 0)
            dl.text(cx, CapMid {r.y + 47}, Align::Centre, kBadge, selected ? p.onAccent : p.accent, own.view());
    }

    // A value over its knob, with the key under each thumb. `first` and the id after it are the two keys.
    void drawCard(DrawList& dl, const UiContext& ctx, int column, std::string_view caption, std::string_view value,
                  std::string_view less, std::string_view more, int first, const View& v, int pressed) const
    {
        const auto& p = ctx.palette;
        const auto r = card(column);
        draw::plotPanel(dl, p, r, tk::radiusM);
        drawTexts(dl, ctx, r, caption, value, p.text2, p.text1);
        for (const bool up : {false, true})
        {
            const int id = first + (up ? 1 : 0);
            const auto key = stepKey(column, up);
            const bool off = refusal(id, v) != nullptr;
            draw::controlFace(dl, p, key, off ? p.surface1 : pressed == id ? p.surface3 : p.surface2, tk::radiusS);
            dl.text(key.x + key.w / 2, CapMid {key.y + key.h / 2}, Align::Centre, TextStyleId::ValueL, off ? p.text3 : p.text1,
                    up ? more : less);
        }
    }
    static void drawTexts(DrawList& dl, const UiContext& ctx, RectF r, std::string_view caption, std::string_view value,
                          std::uint32_t captionInk, std::uint32_t valueInk)
    {
        drawFitted(dl, ctx, r.x + r.w / 2, r.y + 20, r.w - 16, {TextStyleId::ValueS}, captionInk, caption);
        drawFitted(dl, ctx, r.x + r.w / 2, r.y + 56, r.w - 16, {TextStyleId::ValueL, TextStyleId::Value}, valueInk, value);
    }
    // The card of a value the track's TIME STRETCH has no use for: it says so in place of its keys.
    static void drawIdle(DrawList& dl, const UiContext& ctx, RectF r, std::string_view caption, std::string_view value,
                         std::string_view stretch)
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, r, tk::radiusM);
        drawTexts(dl, ctx, r, caption, value, p.text3, p.text3);
        float y = r.y + 104;
        for (const auto line : {std::string_view("No effect with"), std::string_view("TIME STRETCH"), stretch})
        {
            drawFitted(dl, ctx, r.x + r.w / 2, y, r.w - 16, {TextStyleId::Body, TextStyleId::Label}, p.text2, line);
            y += 24;
        }
    }

    void drawReverse(DrawList& dl, const UiContext& ctx, const View& v, int pressed) const
    {
        const auto& p = ctx.palette;
        const auto r = card(1);
        const bool on = v.reversed(v.selected);
        if (! reverseWorks())
            return drawIdle(dl, ctx, r, "REVERSE", on ? "ON" : "OFF", "WAVE");
        draw::controlFace(dl, p, r, pressed == kReverse ? p.surface3 : p.surface2, tk::radiusS);
        if (on)
            dl.fill({r.x + 2, r.y + 2, r.w - 4, r.h - 4}, p.accentWeak, tk::radiusS);
        draw::toggleLamp(dl, p, {r.x + 16, r.y + 8, r.w - 32, 4}, on, p.accent);
        const float cx = r.x + r.w / 2;
        drawFitted(dl, ctx, cx, r.y + 36, r.w - 16, {TextStyleId::ValueS}, p.text1, "REVERSE");
        drawFitted(dl, ctx, cx, r.y + 88, r.w - 16, {TextStyleId::ValueL}, on ? p.accent : p.text1, on ? "ON" : "OFF");
        const bool backwards = on != trackFlag(desk.host, "playback.reverse", v.track + 1); // it turns the track's around
        drawFitted(dl, ctx, cx, r.y + 140, r.w - 16, {TextStyleId::Body, TextStyleId::Label}, p.text2,
                   backwards ? "plays backwards" : "plays forwards");
    }
};
} // namespace

std::unique_ptr<Page> soundPage(Desk& d) { return std::make_unique<SoundPage>(d); }
} // namespace gui::screens::slice
