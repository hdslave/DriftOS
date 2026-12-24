#include "gui/screens/plugin/PluginKnobs.h"

#include "gui/screens/plugin/PluginView.h"

namespace gui::screens
{
namespace
{
constexpr std::array<std::string_view, base::kKnobs> kKeys {"plugin.k1", "plugin.k2", "plugin.k3",
                                                            "plugin.k4", "plugin.k5", "plugin.k6"};

int keyIndex(std::string_view key) noexcept
{
    for (int k = 0; k < base::kKnobs; ++k)
        if (kKeys[static_cast<std::size_t>(k)] == key)
            return k;
    return -1;
}
} // namespace

bool PluginKnobs::isKey(std::string_view key) noexcept
{
    return keyIndex(key) >= 0;
}

const PluginPageView* PluginKnobs::view() const
{
    return host_ != nullptr ? host_->viewAs<PluginPageView>("plugin.page") : nullptr;
}

const StripSpec* PluginKnobs::strip() const
{
    const auto* v = view();
    // The tab: the page's name, PLUGIN without one (or without a running plug-in).
    FixedText<48> tab;
    if (v == nullptr || v->status != PluginPageView::Status::Live || v->pageName.empty())
        tab.set("PLUGIN");
    else
        tab.set(v->pageName);
    if (current_ >= 0 && tabs_[static_cast<std::size_t>(current_)].view() == tab.view())
        return &strips_[static_cast<std::size_t>(current_)];
    current_ = current_ == 0 ? 1 : 0;
    auto& t = tabs_[static_cast<std::size_t>(current_)];
    t = tab;
    auto& s = strips_[static_cast<std::size_t>(current_)];
    s.tab = t.view();
    for (std::size_t k = 0; k < kKeys.size(); ++k)
        s.columns[k] = kKeys[k];
    return &s;
}

const ColumnSpec* PluginKnobs::stripSpec(std::string_view key) const
{
    const int k = keyIndex(key);
    return k < 0 ? nullptr : &knobs_[static_cast<std::size_t>(k)].spec;
}

void PluginKnobs::stripColumn(int column0, ParamColumnModel& c) const
{
    if (column0 < 0 || column0 >= base::kKnobs || c.spec != &knobs_[static_cast<std::size_t>(column0)].spec)
        return; // not one of ours
    const auto* v = view();
    const bool shift = host_->state().shift && ! host_->state().stepHeld;
    const int slot = v != nullptr ? pluginSlot(*v, column0, shift) : column0;
    const auto* p =
        v != nullptr && v->status == PluginPageView::Status::Live ? &v->slots[static_cast<std::size_t>(slot)] : nullptr;
    knobs_[column0].fill(*host_, p, c);
    c.fine = shift && slot == column0; // SHIFT on a slot of its own is the SHIFT slot, not FINE
}

void PluginKnob::fill(ScreenHost& host, const PluginParamView* p, ParamColumnModel& c)
{
    id = p ? p->id : UINT32_MAX;
    if (! p || p->name.empty())
    {
        c.spec = nullptr; // an empty slot: an empty column (UID-003)
        return;
    }
    name.set(p->name);
    value.set(p->value);
    spec.label = name.view();
    spec.bipolar = p->bipolar;
    c.value = p->norm;
    c.valueText = value.view();
    c.stepped = p->stepped;
    c.pinned = p->pinned;
    int mark = 0;
    if (const int lane = p->motionKey.empty()
                             ? -1
                             : host.values().motionLane(p->motionKey, host.state().trackScope(), mark);
        lane >= 0)
        c.motion = static_cast<std::uint8_t>(mark), c.motionLane = lane;
    c.inactive = host.values().spec("plugin.bypass") != nullptr &&
                 host.values().get("plugin.bypass", host.state().trackScope()) >= 0.5f;
}

bool PluginKnobs::stripTurn(int column0, int detents, bool shift)
{
    if (column0 < 0 || column0 >= base::kKnobs || detents == 0 || host_ == nullptr)
        return false;
    const auto* v = view();
    if (v == nullptr || v->status != PluginPageView::Status::Live ||
        v->slots[static_cast<std::size_t>(pluginSlot(*v, column0, shift))].name.empty())
        return true; // an empty column: nothing to turn
    host_->command({"plugin.turn", column0, detents, shift ? 1 : 0});
    return true;
}
} // namespace gui::screens
