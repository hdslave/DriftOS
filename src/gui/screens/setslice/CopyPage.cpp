// SLICE's COPY / SAVE page: a copy of the slice for another pad, or files of the slices as they sound. Neither changes
// this track. The left panel is the sixteen pads as they lie on the unit; the right one writes WAV files or opens CHOP.
#include "gui/screens/setslice/SlicePages.h"

#include "gui/theme/Draw.h"

#include <string>

namespace gui::screens::slice
{
namespace
{
namespace tk = ::gui::tokens;
constexpr RectF kCopy {16, 236, 760, 396}, kSave {792, 236, 472, 396}; // lint-ok: the page margin
constexpr RectF kChoice {464, 244, 296, 64};
constexpr RectF half(int i) noexcept { return {kChoice.x + kChoice.w / 2 * static_cast<float>(i), kChoice.y, kChoice.w / 2, kChoice.h}; }
constexpr RectF padCell(int track0) noexcept // pad 1 stands bottom left
{
    return {32 + 183.0f * static_cast<float>(track0 % 4), 320 + 77.0f * static_cast<float>(3 - track0 / 4), 179, 73};
}
constexpr RectF kFile {808, 340, 440, 80}, kFiles {808, 432, 440, 80}, kChop {808, 536, 440, 80};

class CopyPage final : public Page
{
public:
    using Page::Page;

    void keys(const View&, Keys& out) const override
    {
        out.add(kOneSlice, half(0), Press::Touch);
        out.add(kAndUp, half(1), Press::Touch);
        for (int t = 0; t < base::kTracks; ++t)
            out.add(kFirstPad + t, padCell(t));
        out.add(kSaveOne, kFile);
        out.add(kSaveAll, kFiles);
        out.add(kOpenInChop, kChop);
    }

    const char* refusal(int id, const View& v) const override
    {
        if (id < kFirstPad || id >= kFirstPad + base::kTracks)
            return nullptr;
        const int t = id - kFirstPad;
        return t == v.track ? "This pad plays the slices already. Tap another one"
               : pad(v, t).type != 0 ? "Slices go to SAMPLE tracks. This pad plays another kind of track"
                                     : nullptr;
    }

    void act(int id, const View& v, double) override
    {
        switch (id)
        {
        case kOneSlice: andUp_ = false; break;
        case kAndUp: andUp_ = true; break;
        case kSaveOne: desk.edit("slice.save", v); break;
        case kSaveAll: desk.edit("slice.saveAll", v); break;
        case kOpenInChop:
            if (! desk.edit("slice.process", v))
                desk.host.showToast("CHOP opens files. Save this recording first");
            break;
        default: copyTo(v, id - kFirstPad); break;
        }
    }

    bool down(float, float, double, const View&) override { return false; }

    void draw(DrawList& dl, const UiContext& ctx, const View& v, int pressed) const override
    {
        const auto& p = ctx.palette;
        ShortText one, up, file, files;
        one.format("SLICE %d", v.selected + 1);
        up.format("%d AND UP", v.selected + 1);
        file.format("SAVE SLICE %d", v.selected + 1);
        files.format(v.count() == 1 ? "SAVE THE SLICE" : "SAVE ALL %d SLICES", v.count());
        draw::plotPanel(dl, p, kCopy, tk::radiusM);
        title(dl, ctx, kCopy, "COPY TO ANOTHER PAD", "Tap a pad here on the screen");
        const std::string_view choice[] {one.view(), up.view()};
        drawChoice(dl, ctx, kChoice, choice, andUp_ ? 1 : 0, false);
        for (int t = 0; t < base::kTracks; ++t)
            drawPad(dl, ctx, v, t, pressed == kFirstPad + t);
        draw::plotPanel(dl, p, kSave, tk::radiusM);
        title(dl, ctx, kSave, "SAVE AS WAV FILES", "To Samples, with pitch, reverse, level and stretch,", "without effects. The pads do not change.");
        drawKey(dl, ctx, kFile, {.label = file.view(), .pressed = pressed == kSaveOne});
        drawKey(dl, ctx, kFiles, {.label = files.view(), .pressed = pressed == kSaveAll});
        drawKey(dl, ctx, kChop, {.label = "OPEN IN CHOP", .hint = "stretch, mono, trim, fades", .pressed = pressed == kOpenInChop});
    }

private:
    static SlicePad pad(const View& v, int track0) noexcept
    {
        return static_cast<std::size_t>(track0) < v.slices->pads.size() ? v.slices->pads[static_cast<std::size_t>(track0)] : SlicePad {};
    }

    // A pad with a sample is asked about. The slices from one on ask themselves: they know which pads they reach.
    void copyTo(const View& v, int track0)
    {
        const auto send = [&h = desk.host, track = v.track, slice = v.selected, track0] {
            h.command({"slice.toPad", track, slice, track0});
        };
        const auto target = pad(v, track0);
        if (andUp_)
            desk.edit("slice.toPads", v, track0);
        else if (target.empty)
            send();
        else
        {
            MessageRequest m;
            m.icon = glyph::Kind::Caution;
            m.title = "COPY TO PAD " + std::to_string(track0 + 1);
            m.lines = {"Replace " + std::string(target.sample.empty() ? "the sample" : target.sample) + " on pad " +
                           std::to_string(track0 + 1) + "?",
                       "UNDO brings it back."};
            m.buttons = {{"CANCEL"}, {"REPLACE", ButtonStyle::Destructive}};
            m.defaultButton = 0;
            m.onResult = [send, still = sameScene(desk.host)](int button) {
                if (button == 1 && still())
                    send();
            };
            desk.host.showMessage(std::move(m));
        }
    }

    static void title(DrawList& dl, const UiContext& ctx, RectF r, std::string_view text, std::string_view line,
                      std::string_view line2 = {})
    {
        const auto& p = ctx.palette;
        dl.text(r.x + 16, CapMid {r.y + 28}, Align::Left, TextStyleId::ValueS, p.text1, text);
        dl.text(r.x + 16, CapMid {r.y + 56}, Align::Left, TextStyleId::Body, p.text2, line);
        if (! line2.empty())
            dl.text(r.x + 16, CapMid {r.y + 80}, Align::Left, TextStyleId::Body, p.text2, line2);
    }

    void drawPad(DrawList& dl, const UiContext& ctx, const View& v, int t, bool pressed) const
    {
        static constexpr std::array<std::string_view, 6> kTypes {"SAMPLE", "THRU",   "MIDI",
                                                                "AS-1",   "PLUGIN", "DECK"}; // "track.type"
        const auto& p = ctx.palette;
        const auto r = padCell(t);
        const auto what = pad(v, t);
        const bool open = refusal(kFirstPad + t, v) == nullptr;
        if (pressed)
            draw::controlFace(dl, p, r, p.surface3, tk::radiusS);
        else if (open && what.empty)
            dl.stroke(r, p.borderStrong, 1.5f, tk::radiusS);
        else
            draw::controlFace(dl, p, r, open ? p.surface2 : p.surface1, tk::radiusS);
        ShortText number;
        number.format("%d", t + 1);
        dl.text(r.x + 26, CapMid {r.y + r.h / 2}, Align::Centre, TextStyleId::ValueS, open ? p.text1 : p.text3, number.view());
        const auto type = kTypes[static_cast<std::size_t>(std::clamp(what.type, 0, 4))];
        const auto name = t == v.track ? "THIS TRACK" : what.type != 0 ? type : what.empty ? "EMPTY" : what.sample;
        drawFitted(dl, ctx, r.x + 50 + (r.w - 58) / 2, r.y + r.h / 2, r.w - 58, {TextStyleId::BodyStrong, TextStyleId::Body},
                   open ? p.text2 : p.text3, name);
    }

    bool andUp_ = false;
};
} // namespace

std::unique_ptr<Page> copyPage(Desk& d) { return std::make_unique<CopyPage>(d); }
} // namespace gui::screens::slice
