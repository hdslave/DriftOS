#include "gui/screens/mixer/ScopeWave.h"

#include "gui/screens/mixer/MasterMeterParams.h"
#include "gui/screens/mixer/MasterMeterParts.h"

#include <algorithm>
#include <cstdlib>

namespace gui::screens::metering
{
namespace
{
constexpr float kLine = 3.2f;                               // a trace is two pixels on the panel
constexpr float kLeastGainDb = -12.0f, kMostGainDb = 36.0f; // AUTO turns down louder ones too

// Two inks that are told apart where their lines cross: not neighbours as red and orange are.
bool apart(std::uint32_t a, std::uint32_t b) noexcept
{
    int sum = 0;
    for (const int shift : {0, 8, 16})
        sum += std::abs(static_cast<int>(a >> shift & 255u) - static_cast<int>(b >> shift & 255u));
    return sum > 140;
}
} // namespace

bool ScopeGain::glide(float gainDb, float peak, float full, float seconds, bool snap) noexcept
{
    if (gainDb != kZoomAuto)
    {
        db = snap ? gainDb : db + (gainDb - db) * (1.0f - std::exp(-12.0f * seconds));
        return std::abs(gainDb - db) > 0.02f;
    }
    if (peak <= 0.0f)
        return false;
    reach = snap ? peak : std::max(peak, reach * std::exp(-0.6f * seconds));
    const float aim = std::clamp(20.0f * std::log10(full / std::max(reach, 1e-4f)), kLeastGainDb, kMostGainDb);
    db = snap || aim < db ? aim : db + (aim - db) * (1.0f - std::exp(-3.0f * seconds));
    return false;
}

std::uint32_t scopeInk(ScreenHost* host, const tokens::Palette& p, const ScopeView& v, int trace)
{
    const auto own = [&](int t) -> std::uint32_t
    {
        const auto& s = v.traces[static_cast<std::size_t>(t)];
        if (s.signal != MeterSignal::Track)
            return 0u;
        const auto ink = signalInk(host, p, s.signal, s.track);
        // On a light panel deeper, or a yellow track's line would be lost.
        return p.outlined ? (ink & 0xFF000000u) | (theme::mix(ink, p.text1, 0.35f) & 0x00FFFFFFu) : ink;
    };
    const auto first = own(0) != 0 ? own(0) : p.accent;
    if (trace == 0)
        return first;
    const auto second = v.paired ? own(1) : 0u;
    return second != 0 && apart(first, second) ? second : p.text1;
}

void scopeCurve(DrawList& dl, const ScopeTrace& traces, int trace, RectF lane, std::uint32_t ink, float gain, float px,
                float column)
{
    const DrawList::Together one(dl);
    const float mid = lane.y + lane.h / 2, scale = gain * lane.h / 2;
    const auto y = [&](float x) { return std::clamp(mid - x * scale, lane.y, lane.bottom()); };
    for (int c = traces.begin(); c < traces.end();)
    {
        const auto& k = traces.at(trace, c);
        const float x = lane.x + column * static_cast<float>(c);
        const float from = y(k.from), to = y(k.to), top = y(k.high), bottom = y(k.low);
        if (bottom - top < 0.04f * px) // level for a while: one rectangle
        {
            int next = c + 1;
            while (next < traces.end() && std::abs(y(traces.at(trace, next).high) - top) < 0.04f * px &&
                   std::abs(y(traces.at(trace, next).low) - top) < 0.04f * px)
                ++next;
            dl.fill({x, top - kLine / 2, column * static_cast<float>(next - c), kLine}, ink);
            c = next;
            continue;
        }
        // A slope is a slanted line; a column with a peak in it is all that it passed through.
        if (std::min(from, to) - top < 0.5f * px && bottom - std::max(from, to) < 0.5f * px)
            lineColumn(dl, px, x, column, from, to, kLine, lane.y, lane.bottom(), ink);
        else
            dl.fill({x, top - kLine / 2, column, bottom - top + kLine}, ink);
        ++c;
    }
}
} // namespace gui::screens::metering
