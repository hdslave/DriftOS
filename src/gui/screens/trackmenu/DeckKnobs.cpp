#include "gui/screens/trackmenu/DeckKnobs.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
const ColumnSpec* DeckKnobs::spec(std::string_view key) noexcept
{
    static constexpr ColumnSpec seek {"SEEK", ColumnSpec::Kind::Continuous, 0, 1};
    static constexpr ColumnSpec semitones {"KEY", ColumnSpec::Kind::Integer, -kKeys, kKeys};
    return key == kStrip.columns[kSeek] ? &seek : key == kStrip.columns[kKey] ? &semitones : nullptr;
}

void DeckKnobs::column(int column0, ParamColumnModel& c) const
{
    const auto* v = view();
    const bool ready = v != nullptr && v->ready();
    if (column0 == kTempo && ready && v->sync && v->beat > 0)
    {
        c.disabled = true;
        c.subReadout = "SYNC";
    }
    else if (column0 == kSeek)
    {
        c.disabled = ! ready;
        c.value = v != nullptr ? v->fraction() : 0.0f;
        time(v != nullptr ? v->seconds : 0.0, seek_);
        c.valueText = ready ? seek_.view() : std::string_view("--");
    }
    else if (column0 == kKey)
    {
        c.disabled = ! ready;
        c.value = ready ? static_cast<float>(v->key) : 0.0f;
        key(ready ? v->key : 0, key_);
        c.valueText = ready ? key_.view() : std::string_view("--");
    }
}

bool DeckKnobs::turn(int column0, int detents, bool fine)
{
    const auto* v = view();
    if (v == nullptr || ! v->ready())
        return column0 == kSeek || column0 == kKey;
    if (column0 == kSeek)
        host_->command({kDeckSeekBy, detents, fine ? 1 : 0});
    else if (column0 == kKey)
        host_->command({kDeckKey, std::clamp(v->key + detents, -kKeys, kKeys)});
    else
        return column0 == kTempo && v->sync && v->beat > 0; // the project's tempo leads
    return true;
}

bool DeckKnobs::reset(std::string_view key)
{
    if (key == kStrip.columns[kKey])
        host_->command({kDeckKey, 0});
    return key == kStrip.columns[kKey] || key == kStrip.columns[kSeek];
}

void DeckKnobs::time(double seconds, FixedText<16>& out) noexcept // lint-ok: text size
{
    // Whole tenths gone by. The microsecond is for sums like 372.4 - 93.1, which fall just short of their tenth.
    const auto tenths = static_cast<long long>(std::floor((std::max(0.0, seconds) + 1e-6) * 10.0));
    const auto s = tenths / 10;
    if (s >= 3600)
        out.format("%lld:%02lld:%02lld.%lld", s / 3600, s / 60 % 60, s % 60, tenths % 10);
    else
        out.format("%lld:%02lld.%lld", s / 60, s % 60, tenths % 10);
}

void DeckKnobs::key(int semitones, FixedText<8>& out) noexcept // lint-ok: text size
{
    out.format(semitones == 0 ? "%d" : "%+d", semitones);
}
} // namespace gui::screens
