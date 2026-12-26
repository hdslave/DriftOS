// Track popups (v1 ui/screens/trackmenu/TrackMenuScreen.cpp "TRACK TYPE", ui/screens/miditrack/MidiTrackScreen.cpp and
// As1Popups.cpp): the TRACK TYPE ListPopup the context bar's type button opens (UI-225); the MIDI track's SELECT CH
// list and its BANK SELECT / PROG CHANGE SettingPopups; the AS-1 track's BANK SELECT (U1–U5, F1–F5) and PROG CHANGE
// (P01–P99) lists (the manual's 7.1 "Preset switch", A p.40-41). The project's PROGRAM CHANGE setting chooses
// whether these edit the track's scene values or its pattern overrides.
//
// v2 differs from v1 on purpose: BANK MSB / LSB / PROG are 0–127 with default 0 and always sent (plan Appendix A.4, as
// the firmware); v1 had −1 = OFF shown "---". The MIDI rows therefore list "000" … "127" and an AS-1 track starts on
// U1 / P01.
#include "gui/core/PluginLabel.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/MidiChannelsView.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/popups/Popups.h"
#include "gui/popups/ScanList.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/SettingPopup.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace gui::popups
{
namespace
{
// TRACK TYPE items, the most used first (hdslave's order), each valued by the catalogue's track.type, so the order here
// is free. EXTERNAL MIDI is one row for the two stored types (2 MIDI, 3 AS-1; domain/ExternalMidi.h): the TORAIZ AS-1
// is one of its synth presets. PLUGIN (a CLAP instrument, freesp16 PR #16) switches the type only, SELECT PLUGIN picks
// the plug-in. DECK plays a song from its file; its BROWSE picks it.
void trackTypes(std::string_view, std::vector<ListItem>& out)
{
    out.push_back({"SAMPLE", {}, {}, 0});
    out.push_back({"PLUGIN", {}, {}, 4});
    out.push_back({"EXTERNAL MIDI", {}, {}, 2});
    out.push_back({"THRU", {}, {}, 1});
    out.push_back({"DECK", {}, {}, 5});
}
constexpr ListSpec kTrackTypeList {
    .id = "track.type", .title = "TRACK TYPE", .source = &trackTypes, .binds = "track.type"};

// ---- the AS-1 preset names (plan Appendix A.4: BANK U1–U5, F1–F5 → CC32 LSB 0–9 with MSB 0; PROG P01–P99 → 0–98)
constexpr int kAs1Banks = 10, kAs1BankMsb = 0, kAs1Programs = 99;
constexpr int kUseScene = -1;
constexpr std::string_view kUseSceneLabel = "USE SCENE";
constexpr std::string_view kAs1BankNames[kAs1Banks] = {"U1", "U2", "U3", "U4", "U5", "F1", "F2", "F3", "F4", "F5"};
constexpr int as1BankOf(int msb, int lsb) noexcept
{
    return msb == kAs1BankMsb && lsb >= 0 && lsb < kAs1Banks ? lsb : -1;
}
constexpr int as1ProgramShown(int program) noexcept
{
    return program >= 0 && program < kAs1Programs ? program + 1 : -1;
}

std::string_view as1ProgramText(int shown) noexcept
{
    static const auto table = [] // rt-ok: message thread, built once
    {
        std::array<std::array<char, 4>, kAs1Programs + 1> t {};
        std::snprintf(t[0].data(), 4, "---");
        for (int p = 1; p <= kAs1Programs; ++p)
            std::snprintf(t[static_cast<std::size_t>(p)].data(), 4, "P%02d", p);
        return t;
    }();
    return table[static_cast<std::size_t>(shown >= 1 && shown <= kAs1Programs ? shown : 0)].data();
}

bool perPattern(ScreenHost& h)
{
    return h.values().spec("midi.out.programScope") != nullptr && h.values().get("midi.out.programScope", 0) >= 0.5f;
}

std::uint16_t programScope(ScreenHost& h)
{
    return perPattern(h) ? h.state().patternTrackScope() : h.state().trackScope();
}

int stored(ScreenHost& h, std::uint16_t scope, std::string_view key)
{
    return h.values().spec(key) != nullptr ? static_cast<int>(std::lround(h.values().get(key, scope))) : 0;
}

void store(ScreenHost& h, std::uint16_t scope, std::string_view key, int v)
{
    if (const auto* spec = h.values().spec(key))
        h.values().set(key, scope, v == kUseScene ? static_cast<float>(kUseScene) : spec->clamp(static_cast<float>(v)));
}

// Static storage: the popup's title is a view.
std::string_view programTitle(ScreenHost& h, bool bank)
{
    static const auto titles = [] // rt-ok: message thread, built once
    {
        std::array<std::string, 2 * base::kScenes + 2 * base::kPatterns> t;
        auto it = t.begin();
        for (const auto* action : {"BANK SELECT", "PROG CHANGE"})
            for (const auto* scope : {"SCENE", "PATTERN"})
            {
                const int count = std::string_view(scope) == "SCENE" ? base::kScenes : base::kPatterns;
                for (int i = 1; i <= count; ++i)
                {
                    char b[48];
                    std::snprintf(b, sizeof b, "%s \xC2\xB7 %s %02d", action, scope, i);
                    *it++ = b;
                }
            }
        return t;
    }();
    const auto start = bank ? 0 : base::kScenes + base::kPatterns;
    const auto i = perPattern(h) ? base::kScenes + ((h.state().pattern - 1) & (base::kPatterns - 1))
                                 : ((h.state().scene - 1) & (base::kScenes - 1));
    return titles[static_cast<std::size_t>(start + i)];
}

std::unique_ptr<PopupWidget> makeAs1Bank(const PopupSpec&, ScreenHost& h)
{
    ListRequest req;
    req.title = programTitle(h, true);
    const auto scope = programScope(h);
    const int baseIndex = (scope >> 8) != 0 ? 1 : 0;
    if (baseIndex != 0)
        req.items.push_back({kUseSceneLabel, {}, {}, kUseScene});
    for (int b = 0; b < kAs1Banks; ++b)
        req.items.push_back({kAs1BankNames[b], {}, {}, b});
    const int bank = as1BankOf(stored(h, scope, "midi.bankMsb"), stored(h, scope, "midi.bankLsb"));
    req.current = bank >= 0 ? baseIndex + bank : -1;
    req.onChoose = [&h, scope](int, const ListItem& it)
    {
        store(h, scope, "midi.bankMsb", it.value == kUseScene ? kUseScene : kAs1BankMsb);
        store(h, scope, "midi.bankLsb", it.value);
    };
    return std::make_unique<ListPopup>(std::move(req));
}

std::unique_ptr<PopupWidget> makeAs1Program(const PopupSpec&, ScreenHost& h)
{
    ListRequest req;
    req.title = programTitle(h, false);
    const auto scope = programScope(h);
    const int baseIndex = (scope >> 8) != 0 ? 1 : 0;
    if (baseIndex != 0)
        req.items.push_back({kUseSceneLabel, {}, {}, kUseScene});
    for (int p = 1; p <= kAs1Programs; ++p)
        req.items.push_back({as1ProgramText(p), {}, {}, p});
    const int shown = as1ProgramShown(stored(h, scope, "midi.program"));
    req.current = shown > 0 ? baseIndex + shown - 1 : -1;
    req.onChoose = [&h, scope](int, const ListItem& it) {
        store(h, scope, "midi.program", it.value == kUseScene ? kUseScene : it.value - 1);
    };
    return std::make_unique<ListPopup>(std::move(req));
}

// ---- MIDI track
constexpr std::string_view kChannels[] = {"CH.1", "CH.2",  "CH.3",  "CH.4",  "CH.5",  "CH.6",  "CH.7",  "CH.8",
                                          "CH.9", "CH.10", "CH.11", "CH.12", "CH.13", "CH.14", "CH.15", "CH.16"};

std::unique_ptr<PopupWidget> makeSelectCh(const PopupSpec&, ScreenHost& h)
{
    const int track0 = (h.state().selectedTrack - 1) & (base::kTracks - 1);
    ListRequest req;
    req.title = "SELECT CH";
    for (int c = 0; c < base::kTracks; ++c)
        req.items.push_back({kChannels[c], {}, {}, c + 1});
    // The MIDI OUT channel is a project value per track (UTILITY's CHANNEL MAPPING (MIDI OUT)); default n = track n.
    const auto* view = h.viewAs<MidiChannelsView>("midi.outChannels");
    const int ch = view != nullptr ? view->out[static_cast<std::size_t>(track0)] : track0 + 1;
    req.current = std::clamp(ch, 1, base::kTracks) - 1;
    req.onChoose = [&h, track0](int, const ListItem& it) { h.command({"midi.outChannel", track0, it.value}); };
    return std::make_unique<ListPopup>(std::move(req));
}

// "000" … "127": the rows' values as the reference shows them (UI-293/294).
const std::vector<std::string_view>& byteOptions(bool perPattern)
{
    static const auto table = [] // rt-ok: message thread, built once
    {
        static std::array<char[4], 128> text {};
        std::array<std::vector<std::string_view>, 2> out;
        out[0].reserve(128);
        out[1].reserve(129);
        out[1].push_back(kUseSceneLabel);
        for (int v = 0; v < 128; ++v)
        {
            std::snprintf(text[static_cast<std::size_t>(v)], 4, "%03d", v);
            for (auto& options : out)
                options.emplace_back(text[static_cast<std::size_t>(v)]);
        }
        return out;
    }();
    return table[perPattern ? 1 : 0];
}

std::unique_ptr<PopupWidget> settingFor(ScreenHost& h, bool bank)
{
    SettingRequest req;
    req.title = programTitle(h, bank);
    const auto scope = programScope(h);
    const int baseIndex = (scope >> 8) != 0 ? 1 : 0;
    static constexpr std::string_view kBank[] = {"midi.bankMsb", "midi.bankLsb"}, kProg[] = {"midi.program"};
    static constexpr std::string_view kBankLabels[] = {"BANK MSB", "BANK LSB"}, kProgLabels[] = {"PROG CHANGE"};
    const std::span<const std::string_view> keys = bank ? std::span<const std::string_view>(kBank)
                                                        : std::span<const std::string_view>(kProg);
    for (std::size_t i = 0; i < keys.size(); ++i)
    {
        SettingRow r;
        r.label = bank ? kBankLabels[i] : kProgLabels[i];
        r.options = byteOptions(baseIndex != 0); // a long enum: push opens the nested list
        r.current = baseIndex + std::clamp(stored(h, scope, keys[i]), 0, 127);
        req.rows.push_back(std::move(r));
    }
    req.onCommit = [&h, keys, scope, baseIndex](int row, int option, float)
    {
        if (row >= 0 && row < static_cast<int>(keys.size()))
            store(h, scope, keys[static_cast<std::size_t>(row)], option - baseIndex);
    };
    return std::make_unique<SettingPopup>(std::move(req));
}
std::unique_ptr<PopupWidget> makeBankSelect(const PopupSpec&, ScreenHost& h)
{
    return settingFor(h, true);
}
std::unique_ptr<PopupWidget> makeProgChange(const PopupSpec&, ScreenHost& h)
{
    return settingFor(h, false);
}
} // namespace

// ---- PLUGIN track (PR #16's plugin.select): NONE, then the scanned instruments ("name · vendor", what it is and the
// version); a row while the scan runs (the list is built again when it has finished: ScanList) or finds nothing. The
// labels are owned by the request's onChoose (it lives as long as the list).
ListRequest selectPluginList(ScreenHost& h)
{
    const auto* view = h.viewAs<PluginSelectView>("plugin.select");
    auto labels = std::make_shared<std::vector<std::string>>();
    const std::size_t n = view != nullptr ? view->plugins.size() : 0;
    labels->reserve(3 * n + 1); // the items view them: never moved
    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& p = view->plugins[i];
        labels->push_back(pluginLabel(p.id, p.name, p.vendor));
        labels->push_back(pluginDetail(p.version, {}));
        labels->emplace_back(p.description);
    }
    ListRequest req;
    req.title = "SELECT PLUGIN";
    req.width = layout::pluginPopupW;
    req.fitDetail = true;
    req.items.push_back({"NONE", {}, {}, -1});
    for (std::size_t i = 0; i < n; ++i)
    {
        const std::string* text = &(*labels)[3 * i];
        req.items.push_back({text[0], {}, {}, static_cast<int>(i), true, text[1], false, text[2]});
    }
    if (view == nullptr)
        req.items.push_back({"NO PLUG-IN HOST", {}, {}, -2, false});
    else if (view->scanning)
        req.items.push_back({"SCANNING FOR PLUG-INS\xE2\x80\xA6", {}, {}, -2, false});
    else if (n == 0)
    {
        labels->push_back("NO PLUG-INS IN " + std::string(view->folder.empty() ? "Plugins/" : view->folder));
        req.items.push_back({labels->back(), {}, {}, -2, false});
    }
    req.current = view != nullptr && view->current >= 0 ? view->current + 1 : 0;
    const int scene0 = (h.state().scene - 1) & (base::kScenes - 1);
    const int track0 = (h.state().selectedTrack - 1) & (base::kTracks - 1);
    req.onChoose = [&h, labels, scene0, track0](int, const ListItem& it)
    {
        if (it.value >= -1)
            h.command({"plugin.select", scene0, track0, it.value});
    };
    return req;
}

std::unique_ptr<PopupWidget> makeSelectPlugin(const PopupSpec&, ScreenHost& h)
{
    h.command({"plugin.scan"});
    const auto scanning = [&h]
    {
        const auto* v = h.viewAs<PluginSelectView>("plugin.select");
        return v != nullptr && v->scanning;
    };
    if (! scanning())
        return std::make_unique<ListPopup>(selectPluginList(h));
    return std::make_unique<ScanList>([&h] { return selectPluginList(h); }, scanning);
}

void registerTrackPopups(PopupRegistry& r)
{
    using K = PopupSpec::Kind;
    r.add({.kind = K::List, .id = "track.type", .title = "TRACK TYPE", .list = &kTrackTypeList});
    r.add({.kind = K::List, .id = "track.midiChannel", .title = "SELECT CH", .create = &makeSelectCh});
    r.add({.kind = K::Setting, .id = "midi.bankSelect", .title = "BANK SELECT", .create = &makeBankSelect});
    r.add({.kind = K::Setting, .id = "midi.progChange", .title = "PROG CHANGE", .create = &makeProgChange});
    r.add({.kind = K::List, .id = "as1.bankSelect", .title = "BANK SELECT", .create = &makeAs1Bank});
    r.add({.kind = K::List, .id = "as1.progChange", .title = "PROG CHANGE", .create = &makeAs1Program});
    r.add({.kind = K::List, .id = "plugin.select", .title = "SELECT PLUGIN", .create = &makeSelectPlugin});
}
} // namespace gui::popups
