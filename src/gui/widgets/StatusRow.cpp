#include "gui/widgets/StatusRow.h"

#include "gui/core/Layout.h"
#include "gui/core/Timing.h"
#include "gui/theme/Noir.h"

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr std::string_view kChevron = "\xE2\x80\xBA";  // ›
constexpr std::string_view kEllipsis = "\xE2\x80\xA6"; // …
// A 12 lpx (glyph size) chevron with 8 lpx gaps on both sides (frame.md Breadcrumb), as the mockups place it.
constexpr float kGap = tk::space[2];
constexpr float kDspGap = tk::space[1]; // between the DSP label and its value
constexpr TextStyleId kCrumb = TextStyleId::Title; // the breadcrumb, large enough to read from a distance

float chevronW(const TextMeasure& m)
{
    return m ? m(kCrumb, kChevron) : 5.0f;
}

float widthOf(std::span<const std::string_view> crumbs, const int* idx, int n, const TextMeasure& m)
{
    float w = 0;
    for (int i = 0; i < n; ++i)
        w += m(kCrumb, idx[i] < 0 ? kEllipsis : crumbs[static_cast<std::size_t>(idx[i])]);
    return w + static_cast<float>(n - 1) * (kGap + chevronW(m) + kGap);
}
} // namespace

RectF StatusRow::bounds() const noexcept
{
    return layout::statusRow;
}

int StatusRow::layout(std::span<const std::string_view> crumbs, const TextMeasure& m,
                      std::array<int, kMaxSegments>& out)
{
    const int n = static_cast<int>(std::min(crumbs.size(), kMaxSegments));
    for (int i = 0; i < n; ++i)
        out[static_cast<std::size_t>(i)] = i;
    if (n <= 2 || ! m || widthOf(crumbs, out.data(), n, m) <= layout::breadcrumbMaxW)
        return n;
    // HOME › … › tail segments: keep as many trailing segments as fit.
    int keep = n - 1;
    while (keep > 1)
    {
        std::array<int, kMaxSegments> t{};
        t[0] = 0;
        t[1] = -1;
        for (int k = 0; k < keep; ++k)
            t[static_cast<std::size_t>(2 + k)] = n - keep + k;
        if (keep < n - 1 && widthOf(crumbs, t.data(), keep + 2, m) <= layout::breadcrumbMaxW)
        {
            out = t;
            return keep + 2;
        }
        --keep;
    }
    out[0] = 0;
    out[1] = -1;
    out[2] = n - 1;
    return 3;
}

void StatusRow::build(DrawList& dl, const UiContext& ctx) const
{
    auto p = ctx.palette.noir ? noir::paper(ctx.palette) : ctx.palette;
    if (p.noir)
        p.text3 = ctx.palette.borderStrong; // leave contrast for live MIDI activity
    // Capitals stand centred on cy (CapMid); the chevrons and the ▶ ● signs are drawn about their own middle.
    const float cy = layout::statusCentreY;
    std::array<int, kMaxSegments> idx{};
    const int n = model_.copySource ? 0 : layout(model_.breadcrumb, ctx.measure, idx);
    dl.fill(layout::statusRow, p.noir ? p.surface2 : p.surface1);
    const float margin = model_.alignToPads ? layout::padGridX : layout::breadcrumbX;
    float x = margin, crumbsEnd = 0;
    if (! p.noir)
    {
        dl.fill({x - 12, cy - 9, 4, 18}, p.accent, 2);
        dl.fill({0, layout::statusH - 1.6f, layout::canvasW, 1.6f}, p.border);
    }
    // Use the breadcrumb area while SHIFT owns the clipboard. Keep the transport and meters visible.
    if (model_.copySource)
    {
        FixedText<24> source, destination;
        source.format("COPY STEP %02d", model_.copySource);
        if (model_.copyDestination)
            destination.format("PASTE STEP %02d", model_.copyDestination);
        else
            destination.set("TAP STEP TO PASTE");
        const float w = (ctx.measure ? ctx.measure(kCrumb, source.view()) : 160.0f) + 24;
        dl.fill({x, cy - 15, w, 30}, p.accent, tk::radiusXs);
        dl.text(x + w / 2, CapMid{cy}, Align::Centre, kCrumb, p.onAccent, source.view());
        dl.text(x + w + 16, CapMid{cy}, Align::Left, kCrumb, p.text1, destination.view());
    }
    for (int i = 0; i < n; ++i)
    {
        const bool last = i == n - 1;
        const auto text = idx[static_cast<std::size_t>(i)] < 0
                              ? kEllipsis
                              : model_.breadcrumb[static_cast<std::size_t>(idx[static_cast<std::size_t>(i)])];
        const float room = layout::breadcrumbX + layout::breadcrumbMaxW - x;
        const auto style = p.noir && ! last ? TextStyleId::Body : kCrumb;
        const float tracking = last ? noir::tracking(ctx, style, text, room, 5.6f) : 0.0f;
        const auto ink = last ? p.text1 : p.noir ? ctx.palette.surface2 : p.text2;
        dl.text(x, CapMid{cy}, Align::Left, style, ink, text, tracking);
        // The NOIR title is already black. Deepen just the antialiased edges without shifting the glyphs.
        if (p.noir)
            dl.text(x, CapMid{cy}, Align::Left, style, theme::withOpacity(ink, 0.35f), text, tracking);
        x += ctx.measure ? ctx.measure(style, text) : 0;
        crumbsEnd = x + tracking * static_cast<float>(text.size());
        if (last)
            break;
        const auto divider = p.noir ? std::string_view("/") : kChevron;
        x += kGap;
        dl.text(x, cy, Align::Left, kCrumb, p.text3, divider);
        x += (ctx.measure ? ctx.measure(kCrumb, divider) : 5.0f) + kGap;
    }

    const auto width = [&ctx](std::string_view s)
    { return ctx.measure ? ctx.measure(TextStyleId::Caption, s) : 8.0f * static_cast<float>(s.size()); };
    float ix = p.noir ? layout::canvasW - margin : layout::indicatorsRight;
    if (! model_.wallClock.empty())
    {
        dl.text(ix, CapMid{cy}, Align::Right, TextStyleId::Caption, p.text1, model_.wallClock);
        ix -= width(model_.wallClock.size() > 5 ? "12:00 PM" : "00:00") + tk::space[4];
    }
    // Indicators, right to left: PLAY, REC, OUT, IN, the take's chip, then SYNC.
    const auto idle = p.noir ? p.border : p.text3;
    const double now = ctx.nowMs;
    dl.text(ix, cy, Align::Right, TextStyleId::Label, model_.playing ? p.play : idle, "\xE2\x96\xB6"); // ▶
    ix -= layout::indicatorPitch;
    // REC: rec while armed; pulsing 1 Hz while armed and stopped (blink-slow).
    const bool recLit = model_.recArmed && (model_.playing || theme::blinkOn(now, tk::motionBlinkSlowMs));
    dl.text(ix, cy, Align::Right, TextStyleId::Label, recLit ? p.rec : idle, "\xE2\x97\x8F"); // ●
    ix -= layout::indicatorPitch;
    dl.text(ix, CapMid{cy}, Align::Right, TextStyleId::Label,
            now - model_.midiOutAtMs < timing::midiActivityMs ? p.accent : p.text3, "OUT");
    ix -= layout::indicatorPitch;
    dl.text(ix, CapMid{cy}, Align::Right, TextStyleId::Label,
            now - model_.midiInAtMs < timing::midiActivityMs ? p.accent : p.text3, "IN");
    ix -= layout::indicatorPitch;
    // In Label, so the badges read well beside the screen's name.
    const auto labelW = [&ctx](std::string_view s)
    { return ctx.measure ? ctx.measure(TextStyleId::Label, s) : 9.0f * static_cast<float>(s.size()); };
    takeChip_ = {};
    if (const auto& take = model_.take; take.track != 0) // filled while it records; steady, so it costs no frames
    {
        FixedText<20> text;
        const char* state = take.recording ? "REC" : "ARMED";
        if (take.scene == model_.scene)
            text.format("%s T%02d", state, take.track);
        else
            text.format("%s S%02d T%02d", state, take.scene, take.track);
        const float w = labelW(text.view()) + 2 * static_cast<float>(tk::space[3]), h = 30;
        takeChip_ = {ix - w, cy - h / 2, w, h};
        if (take.recording)
            dl.fill(takeChip_, p.rec, tk::radiusXs);
        else
            dl.stroke(takeChip_, p.rec, 2, tk::radiusXs);
        dl.text(ix - w / 2, CapMid{cy}, Align::Centre, TextStyleId::Label,
                take.recording && ! p.noir ? p.onAccent : p.text1, text.view());
        ix -= w + static_cast<float>(tk::space[5]);
    }
    if (! model_.syncBadge.empty())
    {
        dl.text(ix, CapMid{cy}, Align::Right, TextStyleId::Caption, model_.syncLost ? p.warn : p.text2,
                model_.syncBadge);
        ix -= layout::indicatorPitch;
    }
    // Reserve fixed fields for DSP usage and CPU temperature.
    if (! model_.cpuTemp.empty())
    {
        const float field = width("100\xC2\xB0" "C");
        dl.text(ix - field, CapMid{cy}, Align::Left, TextStyleId::Caption, p.text2, model_.cpuTemp);
        dl.text(ix - field - kDspGap, CapMid{cy}, Align::Right, TextStyleId::Caption, p.text3, "CPU");
        ix -= field + kDspGap + width("CPU") + tk::space[5];
    }
    if (! model_.dsp.empty())
    {
        const float field = width("100%");
        dl.text(ix - field, CapMid{cy}, Align::Left, TextStyleId::Caption, model_.dspHigh ? p.warn : p.text2,
                model_.dsp);
        dl.text(ix - field - kDspGap, CapMid{cy}, Align::Right, TextStyleId::Caption, p.text3, "DSP");
        ix -= field + kDspGap + width("DSP") + tk::space[5];
    }
    // MUTE / SOLO: a filled badge, right-aligned before the indicators, the MUTE MODE detail after it.
    if (model_.padMute != UiState::PadMuteView::None)
    {
        using View = UiState::PadMuteView;
        const auto view = model_.padMute;
        const bool solo = view == View::Solo, armed = view == View::Armed; // warn: SOLO, MUTES ARMED
        const std::string_view label = solo                  ? "SOLO"
                                       : armed               ? "MUTES ARMED"
                                       : view == View::Latch ? "MUTE LATCH"
                                                             : "MUTE";
        const auto detail = view == View::Mute ? model_.muteMode : std::string_view{};
        const float w = labelW(label) + 2 * static_cast<float>(tk::space[4]), h = 30;
        float right = ix;
        // With every readout on, a take's chip can leave no room for the detail: the page's name comes first.
        if (const float room = labelW(detail) + static_cast<float>(tk::space[3]);
            ! detail.empty() && right - room - w >= crumbsEnd + kGap)
        {
            dl.text(right, CapMid{cy}, Align::Right, TextStyleId::Label, p.text1, detail);
            right -= room;
        }
        dl.fill({right - w, cy - h / 2, w, h}, solo || armed ? p.warn : p.accent, tk::radiusXs);
        dl.text(right - w / 2, CapMid{cy}, Align::Centre, TextStyleId::Label, p.onAccent, label);
        ix = right - w - static_cast<float>(tk::space[5]);
    }
    // STRIP: the touch strip's takers, left to right in the engine's order (the first has it: filled).
    if (! model_.stripOwners.empty())
    {
        const float h = 24, padX = static_cast<float>(tk::space[3]), gap = static_cast<float>(tk::space[2]);
        float total = width("STRIP");
        for (const auto owner : model_.stripOwners)
            total += gap + width(owner) + 2 * padX;
        float sx = ix - total;
        dl.text(sx, cy, Align::Left, TextStyleId::Caption, p.accent, "STRIP");
        sx += width("STRIP");
        bool first = true;
        for (const auto owner : model_.stripOwners)
        {
            sx += gap;
            const RectF chip{sx, cy - h / 2, width(owner) + 2 * padX, h};
            if (first)
                dl.fill(chip, p.accent, tk::radiusXs);
            else
                dl.stroke(chip, p.accent, 1, tk::radiusXs);
            dl.text(chip.x + chip.w / 2, cy, Align::Centre, TextStyleId::Caption, first ? p.onAccent : p.accent, owner);
            sx += chip.w;
            first = false;
        }
    }
}

bool StatusRow::dirty(double nowMs) const
{
    return (model_.recArmed && ! model_.playing) || nowMs - model_.midiInAtMs < timing::midiActivityMs + 20 ||
           nowMs - model_.midiOutAtMs < timing::midiActivityMs + 20;
}
} // namespace gui
