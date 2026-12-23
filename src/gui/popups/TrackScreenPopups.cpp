// The popups the Track area's screens open (setslice, setscale, ampenvelope, lfo, motion, browse and sampling
// Commands.md; v1 registered them next to each screen): lists over a parameter's enum (SCALE, SHAPE), SETTING popups
// over a few parameters (AMP ENVELOPE's and the LFO's SETTING), and the lists the app's views feed (GRID SLICE,
// DESTINATION, ADD PARAMETER, FILTER TYPE) whose choice is a UiCommand. Every value goes through the host's
// ParamSource or a command; nothing here knows the model.
//
// v2 differs from v1: the SCALE list has no per-row degree strip yet and BROWSE's SETTING shows PREVIEW MONITOR as a
// fixed row (the preview always plays on MAIN).
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/SampleEditPanel.h"
#include "gui/popups/Popups.h"
#include "gui/popups/SampleName.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/ampenvelope/Mode2000View.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/SettingPopup.h"
#include "base/FxSlot.h"
#include "base/TrackModRoute.h"
#include "params/Params.h"

#include <array>
#include <bit>
#include <cmath>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace gui::popups
{
namespace
{
using screens::setTrackParam;
using screens::trackParam;

int track0(const ScreenHost& h) noexcept
{
    return (const_cast<ScreenHost&>(h).state().selectedTrack - 1) & (base::kTracks - 1);
}

// ---- lists over a catalogue enum (the spec's argument = the key; the shell binds the choice to it)
void enumItems(std::string_view key, std::vector<ListItem>& out)
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return;
    const int lo = static_cast<int>(p->minValue);
    for (std::size_t i = 0; i < p->enumLabels.size(); ++i)
        out.push_back({p->enumLabels[i], {}, {}, lo + static_cast<int>(i)});
}
constexpr ListSpec kScaleList {.id = "scale.type", .title = "SCALE", .source = &enumItems, .argument = "scale.type",
                               .binds = "scale.type"};
constexpr ListSpec kMidiScaleList {.id = "midi.scale.type", .title = "SCALE", .source = &enumItems,
                                   .argument = "midi.scale.type", .binds = "midi.scale.type"};
constexpr ListSpec kLfoShapeList {.id = "lfo.shape", .title = "SHAPE", .source = &enumItems, .argument = "lfo.shape",
                                  .binds = "lfo.shape"};

// ---- SETTING popups over track parameters: enum rows step the labels, numeric rows the parameter's column.
struct SettingKey
{
    std::string_view label, key;
    std::string_view opens {};
    std::string_view shows {}; // the LfoTargetsView whose current destination an opening row shows
};

// `disabled`: a bit per row that does not apply (drawn disabled, skipped by the rotary).
std::unique_ptr<PopupWidget> settingOf(ScreenHost& h, std::string_view title, std::span<const SettingKey> keys,
                                       unsigned disabled = 0)
{
    SettingRequest req;
    req.title = title;
    const int t = h.state().selectedTrack;
    for (const auto& k : keys)
    {
        SettingRow row;
        row.label = k.label;
        if (! k.opens.empty())
        {
            row.action = true;
            if (! k.shows.empty())
                row.shows = [&h, view = k.shows]
                {
                    const auto* v = h.viewAs<screens::LfoTargetsView>(view);
                    return v != nullptr ? v->name : std::string_view {};
                };
            req.rows.push_back(std::move(row));
            continue;
        }
        const auto* p = params::find(k.key);
        const float v = trackParam(h, k.key, t, 0);
        if (p != nullptr && ! p->enumLabels.empty())
        {
            row.options.assign(p->enumLabels.begin(), p->enumLabels.end());
            row.current = std::clamp(static_cast<int>(std::lround(v - static_cast<float>(p->minValue))), 0,
                                     static_cast<int>(row.options.size()) - 1);
        }
        else
        {
            row.spec = h.values().spec(k.key);
            row.value = v;
            row.disabled = row.spec == nullptr;
        }
        if (req.rows.size() < 32 && ((disabled >> req.rows.size()) & 1u) != 0)
            row.disabled = true;
        req.rows.push_back(std::move(row));
    }
    req.onCommit = [&h, keys, t](int row, int option, float value)
    {
        if (row < 0 || row >= static_cast<int>(keys.size()))
            return;
        const auto& setting = keys[static_cast<std::size_t>(row)];
        if (! setting.opens.empty())
        {
            h.open(setting.opens);
            return;
        }
        const auto key = setting.key;
        const auto* p = params::find(key);
        if (p != nullptr && ! p->enumLabels.empty())
            setTrackParam(h, key, t, static_cast<float>(option) + static_cast<float>(p->minValue));
        else
            setTrackParam(h, key, t, value);
    };
    return std::make_unique<SettingPopup>(std::move(req));
}

constexpr SettingKey kEnvSetting[] = {
    {"ATTACK CURVE", "env.attackCurve"}, {"RELEASE CURVE", "env.releaseCurve"}, {"RETRIGGER", "env.retrigger"}};
constexpr SettingKey kEnvSetting2000[] = {
    {"VELO > ATTACK", "env.velocityToAttack"}, {"VELO > LEVEL", "env.velocityToLevel"}, {"RETRIGGER", "env.retrigger"}};
constexpr SettingKey kLfoMode {"MODE", "lfo.triggerMode"};
constexpr SettingKey kLfoTrigger {"TRIGGER ON", "lfo.triggerOn"};
constexpr SettingKey kLfoRandom {"RANDOM START", "lfo.randomSeeds"};
constexpr SettingKey kAudioLfoSetting[] = {
    kLfoMode, kLfoTrigger, kLfoRandom,
    {"ENV DEST", {}, "lfo.envelopeDestination", "lfo.envelopeTargets"},
    {"ENV DEPTH", "lfo.envelopeDepth"}, {"ENV DECAY", "lfo.envelopeDecay"},
    {"AT DEST", {}, "lfo.aftertouchDestination", "lfo.aftertouchTargets"}, {"AT DEPTH", "lfo.aftertouchDepth"},
    {"AT MAPPINGS", "lfo.useAftertouchMappings"}};
constexpr SettingKey kMidiLfoSetting[] = {kLfoMode, kLfoTrigger, kLfoRandom, {"AT MODE", "midi.padAftertouchMode"}};

std::unique_ptr<PopupWidget> makeEnvSetting(const PopupSpec& s, ScreenHost& h)
{
    // 2000 MODE on a SAMPLE track: its attack and decay are straight lines, so ATTACK CURVE and RELEASE CURVE do not
    // apply (docs/2000-mode.md).
    const bool mode2000 = screens::amp2000::on(h, h.state().selectedTrack);
    return mode2000 ? settingOf(h, s.title, kEnvSetting2000) : settingOf(h, s.title, kEnvSetting);
}
std::unique_ptr<PopupWidget> makeLfoSetting(const PopupSpec& s, ScreenHost& h)
{
    const auto* view = h.viewAs<screens::LfoTargetsView>("lfo.targets");
    if (view != nullptr && view->midi)
        return settingOf(h, s.title, kMidiLfoSetting);
    const std::span<const SettingKey> audioRows = kAudioLfoSetting;
    const bool sample = screens::trackMode(h, h.state().selectedTrack) == 0;
    return settingOf(h, s.title, sample ? audioRows : audioRows.first(audioRows.size() - 1));
}

// "3 moved cuts, 1 pad color and 4 slice sounds": what GRID SLICE would replace; empty when there is nothing.
std::string sliceLosses(const screens::SliceView& v)
{
    const std::pair<int, const char*> kinds[] {{std::popcount(v.edited >> 1u), "moved cut"}, // GRID keeps the first cut
                                               {std::popcount(v.colourOverrides), "pad color"},
                                               {std::popcount(v.sounds), "slice sound"}};
    std::vector<std::string> parts;
    for (const auto& [n, name] : kinds)
        if (n > 0)
            parts.push_back(std::to_string(n) + " " + name + (n == 1 ? "" : "s"));
    std::string text;
    for (std::size_t i = 0; i < parts.size(); ++i)
        text += (i == 0 ? "" : i + 1 == parts.size() ? " and " : ", ") + parts[i];
    return text;
}

// ---- GRID SLICE: 2 … 64; asks first when cuts, colours or sounds would be lost (UI-296).
constexpr std::array<int, 6> kGridCounts {2, 4, 8, 16, 32, 64}; // lint-ok: GRID SLICE's rows (SLC-001)
constexpr std::string_view kGridLabels[] = {"2", "4", "8", "16", "32", "64"};

std::unique_ptr<PopupWidget> makeSliceGrid(const PopupSpec& s, ScreenHost& h)
{
    ListRequest req;
    req.title = s.title;
    const auto* v = h.viewAs<screens::SliceView>("slices");
    const int now = v != nullptr ? v->gridCount : screens::SliceView {}.gridCount;
    const bool grid = v == nullptr || v->edited == 0; // no cut was moved, slice 1's start included
    const std::string losses = v != nullptr ? sliceLosses(*v) : std::string {};
    for (std::size_t i = 0; i < kGridCounts.size(); ++i)
    {
        req.items.push_back({kGridLabels[i], {}, {}, kGridCounts[i]});
        if (kGridCounts[i] == now)
            req.current = static_cast<int>(i);
    }
    const int t = track0(h);
    req.onChoose = [&h, now, grid, losses, t](int, const ListItem& it)
    {
        if (it.value == now && grid)
            return; // with moved cuts the same count divides the sample again
        if (losses.empty())
        {
            h.command({"slice.setCount", t, it.value});
            return;
        }
        MessageRequest m;
        m.icon = glyph::Kind::Caution;
        m.title = "GRID SLICE";
        m.lines = {"Replace " + losses + "?", "Slice steps follow their audio to the new slices."};
        m.buttons = {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Destructive}};
        m.defaultButton = 0;
        const int count = it.value;
        m.onResult = [&h, t, count](int button)
        {
            if (button == 1)
                h.command({"slice.setCount", t, count});
        };
        h.showMessage(std::move(m));
    };
    return std::make_unique<ListPopup>(std::move(req));
}

// ---- LFO DESTINATION: the app's generated list, grouped by module.
std::string_view targetGroup(int id) noexcept
{
    if (id < 0)
        return {};
    if (const int unit = params::fxParamUnit(static_cast<params::ParamId>(id)); unit >= 0)
        return base::effectSlotTab(base::insertFxSlot(unit));
    if (params::isStepLfoTarget(static_cast<params::ParamId>(id)))
        return "SEQUENCE";
    return params::spec(static_cast<params::ParamId>(id)).group;
}

std::unique_ptr<PopupWidget> makeLfoDestination(const PopupSpec& s, ScreenHost& h)
{
    using Route = base::TrackModRoute;
    auto route = Route::Lfo;
    std::string_view key = "lfo.targets";
    if (s.id == "lfo.destination2")
    {
        route = Route::LfoSecond;
        key = "lfo.targets2";
    }
    else if (s.id == "lfo.envelopeDestination")
    {
        route = Route::Envelope;
        key = "lfo.envelopeTargets";
    }
    else if (s.id == "lfo.aftertouchDestination")
    {
        route = Route::Aftertouch;
        key = "lfo.aftertouchTargets";
    }
    const auto* v = h.viewAs<screens::LfoTargetsView>(key);
    if (v == nullptr)
        return nullptr;
    ListRequest req;
    req.title = s.title;
    req.grouped = true;
    for (const auto& target : v->targets)
        req.items.push_back({target.name, targetGroup(target.id), {}, target.id});
    req.current = v->none ? 0 : v->current;
    const int t = track0(h);
    req.onChoose = [&h, t, route](int, const ListItem& it) {
        h.command({"lfo.setDestination", t, it.value, static_cast<int>(route)});
    };
    return std::make_unique<ListPopup>(std::move(req));
}

// ---- AUTOMATION › ADD PARAMETER: the slots without a lane, by group.
std::unique_ptr<PopupWidget> makeAddParameter(const PopupSpec& s, ScreenHost& h)
{
    const auto* v = h.viewAs<screens::MotionView>("motion");
    if (v == nullptr)
        return nullptr;
    ListRequest req;
    req.title = s.title;
    req.grouped = true;
    const bool mode2000 = screens::amp2000::on(h, h.state().selectedTrack);
    for (const auto& slot : v->slots)
    {
        if (mode2000 && screens::amp2000::inactive(slot.key))
            continue;
        if (v->lane(slot.slot) || v->isAdded(slot.slot) || v->isRecorded(slot.slot))
            continue;
        std::string_view label = slot.key;
        if (const auto* spec = mode2000 ? screens::amp2000::column(slot.key, nullptr) : nullptr)
            label = spec->label;
        else if (const auto* p = params::find(slot.key))
            label = p->label;
        else if (const auto* c = h.values().spec(slot.key))
            label = c->label;
        req.items.push_back({label, slot.group, {}, slot.slot});
    }
    if (req.items.empty())
        req.items.push_back({"No more parameters", {}, {}, -1, false});
    const int t = track0(h);
    req.onChoose = [&h, t](int, const ListItem& it)
    {
        if (it.value >= 0)
            h.command({"motion.addLane", t, it.value});
    };
    return std::make_unique<ListPopup>(std::move(req));
}

// ---- BROWSE: FILTER TYPE (TEXT asks for the search text) and SETTING.
void searchDialog(ScreenHost& h)
{
    DialogRequest d;
    d.title = "Search samples";
    d.prompt = "Search for:";
    d.buttons = {{"CANCEL", ButtonStyle::Plain}, {"GO", ButtonStyle::Primary}};
    d.onResult = [&h](int button, std::string_view text)
    {
        if (button != 1 || text.empty())
            return;
        const std::string id = "browse.search." + std::string(text); // the text rides on the id (UiCommand has none)
        h.command({id});
    };
    h.showDialog(std::move(d));
}

std::unique_ptr<PopupWidget> makeFilterType(const PopupSpec& s, ScreenHost& h)
{
    ListRequest req;
    req.title = s.title;
    req.items = {{"FOLDER", {}, {}, 0}, {"TEXT", {}, {}, 1}};
    req.current = h.values().spec("browse.filterType") != nullptr && h.values().get("browse.filterType", 0) >= 0.5f;
    req.onChoose = [&h](int, const ListItem& it)
    {
        if (it.value == 0)
        {
            h.values().set("browse.filterType", 0, 0.0f);
            h.command({"browse.setting", 0, 0});
        }
        else
            searchDialog(h);
    };
    return std::make_unique<ListPopup>(std::move(req));
}

constexpr std::string_view kPreviewMonitor[] = {"MASTER + HEADPHONES", "HEADPHONES"};

std::unique_ptr<PopupWidget> makeBrowseSetting(const PopupSpec& s, ScreenHost& h)
{
    SettingRequest req;
    req.title = s.title;
    SettingRow monitor; // MAIN and the headphones, or the headphones only (engine::Engine::setPreviewPhonesOnly)
    monitor.label = "PREVIEW MONITOR";
    monitor.options.assign(std::begin(kPreviewMonitor), std::end(kPreviewMonitor));
    const bool hasMonitor = h.values().spec("browse.previewMonitor") != nullptr;
    monitor.current = hasMonitor && h.values().get("browse.previewMonitor", 0) >= 0.5f ? 1 : 0;
    monitor.disabled = ! hasMonitor;
    req.rows.push_back(std::move(monitor));
    SettingRow volume;
    volume.label = "PREVIEW VOLUME";
    volume.spec = h.values().spec("browse.previewVolume");
    volume.value = volume.spec != nullptr ? h.values().get("browse.previewVolume", 0) : 50.0f;
    volume.disabled = volume.spec == nullptr;
    req.rows.push_back(std::move(volume));
    req.onCommit = [&h](int row, int option, float value)
    {
        if (row == 0)
            h.values().set("browse.previewMonitor", 0, static_cast<float>(option));
        else if (row == 1)
            h.values().set("browse.previewVolume", 0, value);
    };
    return std::make_unique<SettingPopup>(std::move(req));
}

// ---- SAMPLING/EDIT: the unsaved take's leave question (UID-784). SAVE… offers the take's own name.
std::unique_ptr<PopupWidget> makeSamplingDiscard(const PopupSpec&, ScreenHost& h)
{
    MessageRequest m;
    m.icon = glyph::Kind::Caution;
    m.title = "Unsaved recording";
    m.lines = {"Discard the recording?"};
    m.buttons = {{"CANCEL", ButtonStyle::Plain}, {"DISCARD", ButtonStyle::Destructive}, {"SAVE\xE2\x80\xA6", ButtonStyle::Primary}};
    m.defaultButton = 0;
    const int t = track0(h), scene = (h.state().scene - 1) & (base::kScenes - 1);
    m.onResult = [&h, t, scene](int button)
    {
        if (button == 1)
            h.command({"sampling.discard", t, scene});
        else if (button == 2)
            h.command({"sampling.keep", t, scene});
    };
    return std::make_unique<Message>(std::move(m));
}
// ---- SAMPLING/EDIT: the EDIT list (UID-781) and SAVE SELECTION (UID-780, SMP-009) over the selected track.
int scene0(const ScreenHost& h) noexcept
{
    return (const_cast<ScreenHost&>(h).state().scene - 1) & (base::kScenes - 1);
}

std::unique_ptr<PopupWidget> makeSaveSelection(const PopupSpec& s, ScreenHost& h)
{
    const bool recording = s.id == "sampling.saveRecording";
    const auto* name = h.viewAs<std::string>(recording ? "sampling.recordingName" : "sampling.saveName");
    auto d = sampleName(std::string(s.title), name != nullptr ? *name : recording ? "RECORDING" : "SELECTION");
    d.prompt = recording ? "Save recording as" : "Save selection as";
    d.buttons = {{"CANCEL", ButtonStyle::Plain}, {"SAVE & REPLACE", ButtonStyle::Primary}, {"SAVE", ButtonStyle::Plain}};
    const int t = track0(h), sc = scene0(h);
    d.onResult = [&h, t, sc, recording](int button, std::string_view text)
    {
        if ((button != 1 && button != 2) || ! sampleNameError(text).empty())
            return;
        const std::string id = (recording ? "sampling.saveRecording." : "sampling.saveSelection.") + std::string(text);
        h.command({id, t, sc, button == 1 ? 1 : 0});
    };
    return std::make_unique<Dialog>(std::move(d));
}

std::unique_ptr<PopupWidget> makeEditList(const PopupSpec&, ScreenHost& h) { return sampleEditPanel(h); }
} // namespace

void registerTrackScreenPopups(PopupRegistry& r)
{
    using K = PopupSpec::Kind;
    r.add({.kind = K::List, .id = "scale.type", .title = "SCALE", .list = &kScaleList});
    r.add({.kind = K::List, .id = "midi.scale.type", .title = "SCALE", .list = &kMidiScaleList});
    r.add({.kind = K::List, .id = "lfo.shape", .title = "SHAPE", .list = &kLfoShapeList});
    r.add({.kind = K::Setting, .id = "env.setting", .title = "SETTING", .create = &makeEnvSetting});
    r.add({.kind = K::Setting, .id = "lfo.setting", .title = "SETTING", .create = &makeLfoSetting});
    r.add({.kind = K::List, .id = "slice.grid", .title = "GRID SLICE", .create = &makeSliceGrid});
    r.add({.kind = K::List, .id = "lfo.destination", .title = "DESTINATION", .create = &makeLfoDestination});
    r.add({.kind = K::List, .id = "lfo.destination2", .title = "DESTINATION 2", .create = &makeLfoDestination});
    r.add({.kind = K::List, .id = "lfo.envelopeDestination", .title = "ENV DEST", .create = &makeLfoDestination});
    r.add({.kind = K::List, .id = "lfo.aftertouchDestination", .title = "AT DEST", .create = &makeLfoDestination});
    r.add({.kind = K::List, .id = "motion.addParameter", .title = "ADD PARAMETER", .create = &makeAddParameter});
    r.add({.kind = K::List, .id = "browse.filterType", .title = "FILTER TYPE", .create = &makeFilterType});
    r.add({.kind = K::Setting, .id = "browse.setting", .title = "SETTING", .create = &makeBrowseSetting});
    r.add({.kind = K::Message, .id = "sampling.discard", .title = "Unsaved recording", .create = &makeSamplingDiscard});
    r.add({.kind = K::Setting, .id = "sampling.editList", .title = "EDIT", .create = &makeEditList});
    r.add({.kind = K::Dialog, .id = "sampling.saveRecording", .title = "SAVE RECORDING", .create = &makeSaveSelection});
    r.add({.kind = K::Dialog, .id = "sampling.saveSelection", .title = "SAVE SELECTION", .create = &makeSaveSelection});
}
} // namespace gui::popups
