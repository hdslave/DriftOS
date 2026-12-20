// The MIDI FX knobs on the strip: see MidiFxKnobs.h.
#include "gui/screens/midifx/MidiFxKnobs.h"

#include "base/Limits.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/midifx/MidiFxView.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace fxp = params::midifx;
constexpr int kSlots = fxp::kSlots, kValues = fxp::kValues, kTypes = fxp::kTypes;
constexpr int kKnobs = base::kKnobs;
constexpr int kWideSpan = 200; // a value range this wide turns five per detent (one with SHIFT)
constexpr std::size_t kKeyText = 32; // "midiFx.3.12" and room to spare

struct Cell
{
    fxp::Type type = fxp::Type::None;
    int k = 0;
};

int formatValue(const void* ctx, float v, char* buf, int size) noexcept
{
    const auto* c = static_cast<const Cell*>(ctx);
    return fxp::format(buf, size, c->type, c->k, static_cast<int>(std::lround(v)));
}

// Every (slot, effect, value) its own ColumnSpec, so a spec names its slot and value (the strip's turns and readouts).
struct Tables
{
    std::array<std::array<std::array<ColumnSpec, kValues>, kTypes + 1>, kSlots> specs {};
    std::array<std::array<Cell, kValues>, kTypes + 1> cells {};
    std::array<std::array<std::array<char, kKeyText>, kValues>, kSlots> keys {};

    Tables()
    {
        for (int s = 0; s < kSlots; ++s)
            for (int k = 0; k < kValues; ++k)
                std::snprintf(keys[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)].data(), kKeyText,
                              "midiFx.%d.%d", s + 1, k + 1);
        for (const auto& d : fxp::all())
            for (int k = 0; k < d.count; ++k)
            {
                const auto t = static_cast<std::size_t>(d.type);
                const auto& p = d.values[static_cast<std::size_t>(k)];
                cells[t][static_cast<std::size_t>(k)] = {d.type, k};
                ColumnSpec c;
                c.label = p.name;
                c.kind = p.names.empty() ? ColumnSpec::Kind::Integer : ColumnSpec::Kind::Enum;
                c.minValue = static_cast<float>(p.lo);
                c.maxValue = static_cast<float>(p.hi);
                c.bipolar = p.lo < 0 && p.hi > 0;
                c.coarseStep = p.hi - p.lo >= kWideSpan ? 5.0f : 1.0f;
                c.fineStep = 1.0f;
                c.format = &formatValue;
                c.ctx = &cells[t][static_cast<std::size_t>(k)];
                for (auto& slot : specs)
                    slot[t][static_cast<std::size_t>(k)] = c;
            }
    }
    std::string_view key(int slot, int k) const noexcept
    {
        return keys[static_cast<std::size_t>(slot)][static_cast<std::size_t>(k)].data();
    }
    // The slot and value of one of these specs; false for another spec.
    bool find(const ColumnSpec* spec, int& slot, int& type, int& k) const noexcept
    {
        const auto* first = &specs[0][0][0];
        const auto n = static_cast<std::ptrdiff_t>(kSlots * (kTypes + 1) * kValues);
        if (spec < first || spec >= first + n)
            return false;
        const auto i = static_cast<int>(spec - first);
        slot = i / ((kTypes + 1) * kValues);
        type = i / kValues % (kTypes + 1);
        k = i % kValues;
        return true;
    }
};

const Tables& tables()
{
    static const Tables t; // built once, on the message thread
    return t;
}

// The value shown in the other's place (one of a pair, by SYNC / MODE); −1 = none.
int alternate(fxp::Type t, int k) noexcept
{
    switch (t)
    {
        case fxp::Type::Gate:
            return k == fxp::gate::Length ? fxp::gate::Fixed : (k == fxp::gate::Fixed ? fxp::gate::Length : -1);
        case fxp::Type::Shift:
            return k == fxp::shift::Ticks ? fxp::shift::Ms : (k == fxp::shift::Ms ? fxp::shift::Ticks : -1);
        case fxp::Type::Echo:
            return k == fxp::echo::Time ? fxp::echo::Ms : (k == fxp::echo::Ms ? fxp::echo::Time : -1);
        default:
            return -1;
    }
}

} // namespace

// "midiFx.<slot>.<k>" (1-based) → slot and k, 0-based.
bool MidiFxKnobs::parseKey(std::string_view key, int& slot, int& k) noexcept
{
    constexpr std::string_view prefix = "midiFx.";
    if (! key.starts_with(prefix) || key.size() < prefix.size() + 3 || key.size() > prefix.size() + 4)
        return false;
    key.remove_prefix(prefix.size());
    slot = key[0] - '1';
    if (slot < 0 || slot >= kSlots || key[1] != '.')
        return false;
    key.remove_prefix(2);
    k = 0;
    for (const char c : key)
    {
        if (c < '0' || c > '9')
            return false;
        k = k * 10 + (c - '0');
    }
    --k;
    return k >= 0 && k < kValues;
}

const MidiFxSlotsView* MidiFxKnobs::view() const
{
    return host_ == nullptr ? nullptr : host_->viewAs<MidiFxSlotsView>(kMidiFxView);
}

int MidiFxKnobs::columns(fxp::Type t, const fxp::Values& v, std::array<int, kValues>& out) noexcept
{
    const auto* d = fxp::def(t);
    if (d == nullptr)
        return 0;
    std::array<bool, kValues> used {};
    int n = 0;
    for (int k = 0; k < d->count; ++k)
    {
        int pick = k;
        if (! fxp::shown(t, k, v))
        {
            pick = alternate(t, k);
            if (pick < 0 || ! fxp::shown(t, pick, v))
                continue;
        }
        if (used[static_cast<std::size_t>(pick)])
            continue;
        used[static_cast<std::size_t>(pick)] = true;
        out[static_cast<std::size_t>(n++)] = pick;
    }
    return n;
}

const StripSpec* MidiFxKnobs::strip(int slot) const
{
    const auto* v = view();
    if (v == nullptr || slot < 0 || slot >= kSlots)
        return nullptr;
    const auto& s = v->slots[static_cast<std::size_t>(slot)];
    const auto type = static_cast<fxp::Type>(s.type);
    std::array<int, kValues> cols {};
    const int n = columns(type, s.values, cols);
    std::uint64_t key = static_cast<std::uint64_t>(slot) << 8 | static_cast<std::uint64_t>(s.type);
    for (int i = 0; i < n; ++i)
        key = key * (kValues + 1) + static_cast<std::uint64_t>(cols[static_cast<std::size_t>(i)] + 1);
    if (key == key_)
        return &strips_[static_cast<std::size_t>(index_)];
    key_ = key;
    index_ ^= 1;
    const auto at = static_cast<std::size_t>(index_);
    auto& st = strips_[at];
    st = {};
    const auto* d = fxp::def(type);
    const auto name = d == nullptr ? std::string_view("NONE") : d->rowName;
    const auto title = kMidiFxTitles[static_cast<std::size_t>(slot)];
    std::snprintf(tabs_[at].data(), tabs_[at].size(), "%.*s : %.*s", static_cast<int>(title.size()), title.data(),
                  static_cast<int>(name.size()), name.data());
    st.tab = tabs_[at].data();
    const auto& t = tables();
    for (int i = 0; i < n; ++i)
    {
        const auto k = t.key(slot, cols[static_cast<std::size_t>(i)]);
        if (i < kKnobs)
            st.columns[static_cast<std::size_t>(i)] = k;
        else
            st.shiftColumns[static_cast<std::size_t>(i - kKnobs)] = k;
    }
    if (n > kKnobs)
    {
        std::snprintf(shiftTabs_[at].data(), shiftTabs_[at].size(), "%.*s SHIFT", static_cast<int>(title.size()),
                      title.data());
        st.shiftTab = shiftTabs_[at].data();
    }
    return &st;
}

bool MidiFxKnobs::isKey(std::string_view key) noexcept
{
    int slot = 0, k = 0;
    return parseKey(key, slot, k);
}

const ColumnSpec* MidiFxKnobs::stripSpec(std::string_view key) const
{
    int slot = 0, k = 0;
    const auto* v = view();
    if (v == nullptr || ! parseKey(key, slot, k))
        return nullptr;
    const int type = v->slots[static_cast<std::size_t>(slot)].type;
    const auto* d = fxp::def(type);
    if (d == nullptr || k >= d->count)
        return nullptr;
    return &tables().specs[static_cast<std::size_t>(slot)][static_cast<std::size_t>(type)][static_cast<std::size_t>(k)];
}

bool MidiFxKnobs::stripColumn(ParamColumnModel& c) const
{
    int slot = 0, type = 0, k = 0;
    const auto* v = view();
    if (v == nullptr || ! tables().find(c.spec, slot, type, k))
        return false;
    const auto& s = v->slots[static_cast<std::size_t>(slot)];
    c.value = s.type == type ? static_cast<float>(s.values[static_cast<std::size_t>(k)]) : c.spec->minValue;
    c.inactive = s.bypass;
    c.stepped = c.spec->kind == ColumnSpec::Kind::Enum;
    return true;
}

bool MidiFxKnobs::stripTurn(const ColumnSpec& spec, int detents, bool fine)
{
    int slot = 0, type = 0, k = 0;
    const auto* v = view();
    if (v == nullptr || ! tables().find(&spec, slot, type, k))
        return false;
    const auto& s = v->slots[static_cast<std::size_t>(slot)];
    if (s.type != type || host_->state().stepHeld > 0)
        return true; // the slot changed under the strip, or a step is held: nothing to turn
    const float now = static_cast<float>(s.values[static_cast<std::size_t>(k)]);
    const int next = static_cast<int>(std::lround(spec.step(now, detents, fine)));
    if (next != s.values[static_cast<std::size_t>(k)])
        host_->command({"midiFx.setValue", slot, k, next});
    return true;
}

bool MidiFxKnobs::stripReset(std::string_view key)
{
    int slot = 0, k = 0;
    const auto* v = view();
    if (v == nullptr || ! parseKey(key, slot, k))
        return false;
    const auto* d = fxp::def(v->slots[static_cast<std::size_t>(slot)].type);
    if (d == nullptr || k >= d->count)
        return false;
    return host_->command({"midiFx.setValue", slot, k, d->values[static_cast<std::size_t>(k)].def});
}
} // namespace gui::screens
