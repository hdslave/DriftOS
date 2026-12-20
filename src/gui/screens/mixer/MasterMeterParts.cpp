#include "gui/screens/mixer/MasterMeterParts.h"

#include "gui/screens/TrackInfo.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Segmented.h"

#include <algorithm>
#include <array>

namespace gui::screens::metering
{
namespace
{
constexpr float kFootX = 688, kFootY = 588, kFootH = 44;
constexpr RectF kPages {784, kFootY, 140, kFootH}, kAnalysis {928, kFootY, 180, kFootH};
constexpr RectF kReset {1116, kFootY, 72, kFootH}, kPause {1192, kFootY, 72, kFootH};
constexpr std::string_view kPageNames[] = {"LEVELS", "STEREO"}, kAnalysisNames[] = {"TUNER", "SPECTRUM"};
constexpr std::string_view kPageIds[] = {"mixer.meter", "mixer.image", "mixer.tuner", "mixer.spectrum"};

float capHeight(TextStyleId s) noexcept
{
    return 0.72f * theme::textStyle(s).size;
}
// A number and its unit on one baseline.
void valueUnit(DrawList& dl, const UiContext& ctx, float x, float cy, TextStyleId style, std::uint32_t ink,
               std::string_view text, std::string_view unit, std::uint32_t unitInk)
{
    dl.text(x, CapMid {cy}, Align::Left, style, ink, text);
    const float w = ctx.measure(style, text);
    const float unitCy = cy + (capHeight(style) - capHeight(TextStyleId::Label)) / 2;
    dl.text(x + w + 8, CapMid {unitCy}, Align::Left, TextStyleId::Label, unitInk, unit);
}
} // namespace

std::uint32_t laneInk(const tokens::Palette& p) noexcept
{
    const auto face = draw::plotPanelInk(p);
    return (face & 0xFF000000u) | (theme::mix(face, p.surface3, p.outlined ? 0.45f : 0.6f) & 0x00FFFFFFu);
}
const tokens::Palette& meterInks(const tokens::Palette& p) noexcept
{
    if (p.noir)
        return tokens::noir;
    return p.customTrackColours ? (p.driftos ? tokens::driftos : theme::classicMixer)
                                : (p.outlined ? tokens::lightContrast : tokens::dark);
}
void setPhaseRamp(MasterMeterRamp& ramp, const tokens::Palette& p) noexcept
{
    using Stop = MasterMeterRamp::Stop;
    const auto& m = meterInks(p);
    ramp.set(std::array {Stop {0.0f, m.meterLow}, Stop {0.32f, m.meterLow},
                         Stop {0.5f, blendInk(m.meterMid, m.meterHigh, 0.1f)}, Stop {0.68f, m.meterHigh},
                         Stop {1.0f, m.meterHigh}});
}

void litColumn(DrawList& dl, float px, RectF lane, float y, const MasterMeterRamp& ramp, float fade)
{
    y = std::max(y, lane.y);
    if (lane.bottom() - y < 0.02f * px)
        return;
    const auto at = [&](float v) { return (v - lane.y) / lane.h; };
    const float whole = std::min(std::ceil(y / px - 0.01f) * px, lane.bottom());
    if (whole - y > 0.01f * px)
        dl.fill({lane.x, y, lane.w, whole - y}, theme::withOpacity(ramp.litInk(at(y)), fade));
    if (lane.bottom() > whole)
        dl.image({lane.x, whole, lane.w, lane.bottom() - whole}, ramp.lit(at(whole)),
                 theme::withOpacity(kOpaque, fade));
}
void lineColumn(DrawList& dl, float px, float x, float column, float l, float r, float thick, float top, float bottom,
                std::uint32_t ink)
{
    const float mid = 0.5f * (l + r), slant = 0.5f * std::abs(r - l), slope = 2 * slant / column;
    const float half = 0.5f * thick * std::sqrt(1.0f + std::min(slope * slope, 16.0f));
    const auto lay = [&](float from, float to, std::uint32_t argb) {
        from = std::max(from, top);
        to = std::min(to, bottom);
        if (to > from)
            dl.fill({x, from, column, to - from}, argb);
    };
    if (slant < 0.5f * px || slant > half) // level, or all but upright
    {
        const float reach = slant < 0.5f * px ? half : slant + 0.5f * thick;
        lay(mid - reach, mid + reach, ink);
        return;
    }
    const auto end = theme::withOpacity(ink, 0.5f);
    lay(mid - half - slant, mid - half + slant, end);
    lay(mid - half + slant, mid + half - slant, ink);
    lay(mid + half - slant, mid + half + slant, end);
}
void phaseColumn(DrawList& dl, const tokens::Palette& p, float px, RectF lane, float value, bool valid,
                 const MasterMeterRamp& ramp)
{
    const float mid = lane.y + lane.h / 2, half = lane.h / 2 - 2 * px;
    dl.fill(lane, laneInk(p));
    if (valid)
    {
        const float y = mid - std::clamp(value, -1.0f, 1.0f) * half;
        const auto ink = theme::withOpacity(ramp.litInk((y - lane.y) / lane.h), fadeOf(p));
        dl.fill({lane.x, std::min(mid, y), lane.w, std::abs(y - mid)}, ink);
        dl.fill({lane.x, y - 1.5f * px, lane.w, 3 * px}, ink);
    }
    dl.fill({lane.x, snapped(mid - px / 2, px), lane.w, px}, withAlpha(p.text1, 0x70u));
}

void number(char* buf, std::size_t n, float v, bool plus)
{
    const float r = std::round(v * 10.0f) / 10.0f;
    if (r < 0.0f)
        std::snprintf(buf, n, "\xE2\x88\x92%.1f", static_cast<double>(-r));
    else
        std::snprintf(buf, n, plus && r > 0.0f ? "+%.1f" : "%.1f", static_cast<double>(std::abs(r))); // never "-0.0"
}
void level(char* buf, std::size_t n, float v, bool live)
{
    if (none(v))
        std::snprintf(buf, n, "%s", live ? "\xE2\x88\x92\xE2\x88\x9E" : "--");
    else
        number(buf, n, v);
}
std::uint32_t signalInk(ScreenHost* host, const tokens::Palette& p, MeterSignal signal, int track)
{
    if (signal == MeterSignal::MainOut)
        return p.text1;
    if (signal == MeterSignal::Track && host != nullptr)
        return theme::withOpacity(padInk(*host, track), fadeOf(p));
    return p.accent;
}

void correlationText(char* buf, std::size_t n, float v)
{
    const float r = std::round(std::clamp(v, -1.0f, 1.0f) * 100.0f) / 100.0f;
    if (r < 0)
        std::snprintf(buf, n, "\xE2\x88\x92%.2f", static_cast<double>(-r));
    else
        std::snprintf(buf, n, r > 0 ? "+%.2f" : "0.00", static_cast<double>(r)); // never "-0.00"
}

void tile(DrawList& dl, const UiContext& ctx, int index, const Tile& t)
{
    const auto r = tileRect(index);
    const bool hero = index == 0;
    const auto& p = ctx.palette;
    draw::plotPanel(dl, p, r, tokens::radiusM);
    if (hero)
        dl.fill(r, withAlpha(p.text1, 0x0Cu), tokens::radiusM);
    if (t.rail != 0)
        dl.fill({r.x + 5, r.y + 12, 4, r.h - 24}, t.rail, 2);
    dl.text(r.x + 16, CapMid {r.y + 15}, Align::Left, TextStyleId::Label, hero ? p.text1 : p.text2, t.caption);
    if (! t.aside.empty())
        dl.text(r.right() - 16, CapMid {r.y + 15}, Align::Right, TextStyleId::Label,
                t.asideInk != 0 ? t.asideInk : p.text3, t.aside);
    valueUnit(dl, ctx, r.x + 16, r.y + (hero ? 42 : 43), hero ? TextStyleId::ValueL : TextStyleId::Value, t.ink,
              t.value, t.unit, p.text2);
    if (t.status != nullptr && t.status[0] != '\0')
        dl.text(r.x + 16, CapMid {r.y + 71}, Align::Left, hero ? TextStyleId::BodyStrong : TextStyleId::Label,
                t.statusInk, t.status);
}

void footer(DrawList& dl, const UiContext& ctx, const Footer& f)
{
    const auto& p = ctx.palette;
    const char* state = ! f.live              ? "STARTING"
                        : f.paused            ? "PAUSED"
                        : ! f.accumulating    ? "WAITING"
                                              : "MEASURING";
    const auto ink = ! f.live ? p.text3 : f.paused ? p.text2 : ! f.accumulating ? p.warn : p.play;
    const long total = static_cast<long>(f.seconds);
    char t[64];
    if (total >= 3600)
        std::snprintf(t, sizeof t, "%ld:%02ld:%02ld", total / 3600, (total / 60) % 60, total % 60);
    else
        std::snprintf(t, sizeof t, "%02ld:%02ld", total / 60, total % 60);
    const float cy = kFootY + kFootH / 2;
    dl.text(kFootX, CapMid {cy - 11}, Align::Left, TextStyleId::Caption, ink, state);
    dl.fill({kFootX, cy + 7, 8, 8}, ink, 4);
    dl.text(kFootX + 12, CapMid {cy + 11}, Align::Left,
            fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::Label, TextStyleId::Caption}, t, kPages.x - kFootX - 14),
            p.text1, t);
    pageTabs(dl, ctx, f.page);
    Button::draw(dl, ctx, kReset, {"RESET"});
    Button::draw(dl, ctx, kPause, {"PAUSE", f.paused ? ButtonStyle::Primary : ButtonStyle::Plain});
}

bool footerTouch(ScreenHost& host, Page page, float x, float y)
{
    if (contains(kReset, x, y))
        host.command({"meter.reset"});
    else if (contains(kPause, x, y))
        host.command({"meter.pause"});
    else
        return tabTouch(host, page, x, y);
    return true;
}

void pageTabs(DrawList& dl, const UiContext& ctx, Page page)
{
    const int selected = static_cast<int>(page);
    Segmented::draw(dl, ctx, kPages, {kPageNames, selected});
    Segmented::draw(dl, ctx, kAnalysis, {kAnalysisNames, selected - 2});
}

bool tabTouch(ScreenHost& host, Page page, float x, float y)
{
    const bool analysis = contains(kAnalysis, x, y);
    if (! analysis && ! contains(kPages, x, y))
        return false;
    const auto& pair = analysis ? kAnalysis : kPages;
    const std::size_t index = (analysis ? 2u : 0u) + (x >= pair.x + pair.w / 2 ? 1u : 0u);
    if (index != static_cast<std::size_t>(page))
        host.open(kPageIds[index]);
    return true;
}
} // namespace gui::screens::metering
