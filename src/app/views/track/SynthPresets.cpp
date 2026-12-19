#include "app/views/track/TrackShared.h"

#include "app/MidiPresetDefaults.h"
#include "app/SampleHost.h"
#include "base/os/File.h"
#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/miditrack/SynthPresetView.h"
#include "gui/widgets/Progress.h"
#include "midi/PresetCatalog.h"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace app::track
{
namespace
{
constexpr std::size_t kMaxPresetBytes = 2u << 20;

using Type = midi::GuideControl::Type;
using Search = midi::PresetCatalog;
constexpr auto kGenericKey = model::kGenericSynthPreset;
constexpr int kLocalGuides = -1;

int address(model::MidiControlMode mode, int number) noexcept
{
    if (number < 0 || number > 16383)
        return -1;
    return (static_cast<int>(mode) << 14) | number;
}

std::string_view deviceName(std::string_view key)
{
    const auto slash = key.find('/');
    return slash == key.npos ? key : key.substr(slash + 1);
}

bool autoAssign(const midi::PresetControl& control)
{
    if (control.type == Type::Nrpn)
        return true;
    // Bank select, data entry, RPN/NRPN selectors and MIDI channel-mode messages are separate actions.
    constexpr std::array kSeparateActions {0, 6, 32, 38, 96, 97, 98, 99, 100, 101};
    const int cc = control.number;
    return cc < 120 && std::find(kSeparateActions.begin(), kSeparateActions.end(), cc) == kSeparateActions.end();
}

void mapPreset(model::MidiTrack& next, std::span<const midi::PresetControl> controls)
{
    std::vector<bool> mapped(controls.size());
    const auto assign = [&](auto& slot, bool extended) {
        for (std::size_t i = 0; i < controls.size(); ++i)
        {
            const auto& control = controls[i];
            if (mapped[i] || ! autoAssign(control) || (! extended && control.type != Type::Cc7))
                continue;
            slot(control);
            // A device may expose the same parameter as both a CC and an NRPN.
            for (std::size_t j = 0; j < controls.size(); ++j)
                if (controls[j].name == control.name && controls[j].section == control.section)
                    mapped[j] = true;
            return;
        }
        slot(midi::PresetControl {});
    };
    const auto cc7 = [&](auto& page) {
        for (auto& slot : page)
        {
            auto set = [&](const auto& control) {
                slot.cc = control.number;
                slot.value = control.value;
                slot.active = false;
            };
            assign(set, false);
        }
    };
    const auto extra = [&](auto& page) {
        for (auto& slot : page)
        {
            auto set = [&](const auto& control) {
                slot.mode = static_cast<model::MidiControlMode>(control.type);
                slot.number = control.number;
                slot.value = control.value;
                slot.active = false;
            };
            assign(set, true);
        }
    };
    cc7(next.cc1);
    cc7(next.cc2);
    extra(next.cc3);
    extra(next.cc4);
}

std::unique_ptr<Search> loadCatalog(const std::filesystem::path& path)
{
    std::string data;
    if (! path.empty())
        if (auto file = base::os::InputFile::open(path.string()); file && file->size() > 0 &&
            static_cast<std::uint64_t>(file->size()) <= kMaxPresetBytes)
        {
            data.resize(static_cast<std::size_t>(file->size()));
            if (file->read(0, data.data(), data.size()) != data.size())
                data.clear();
        }
    auto catalog = std::make_unique<Search>(std::move(data));
    catalog->prepareSearch();
    return catalog;
}

struct Presets : std::enable_shared_from_this<Presets>
{
    explicit Presets(Shared& shared) : sh(shared) {}

    Shared& sh;
    gui::screens::SynthPresetView view;
    gui::screens::SynthCcNames names {}, presetNames {};
    std::unique_ptr<Search> catalog;
    std::function<void()> pending;
    gui::Progress* progress = nullptr;
    bool loading = false;
    using Addresses = std::array<std::array<int, base::kKnobs>, 4>;
    Addresses namedAddresses {};
    std::string namedPreset;
    bool namesReady = false, namedAs1 = false;
    std::string cachedKey;
    std::vector<midi::PresetControl> cachedControls;
    std::vector<std::pair<int, std::string_view>> labels;

    const model::Track& track(int scene, int index) const
    {
        return sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(index)];
    }

    bool ensureCatalog()
    {
        if (catalog)
            return true;
        if (loading)
            return false;
        if (sh.ctx.samples == nullptr || sh.ctx.synthPresetFile.empty())
        {
            catalog = loadCatalog(sh.ctx.synthPresetFile);
            return true;
        }
        loading = true;
        auto result = std::make_shared<std::unique_ptr<Search>>();
        sh.ctx.samples->workers().run([result, path = sh.ctx.synthPresetFile] { *result = loadCatalog(path); },
                                      [weak = weak_from_this(), result] {
            if (auto self = weak.lock())
            {
                self->catalog = std::move(*result);
                self->loading = false;
                if (auto* popup = std::exchange(self->progress, nullptr))
                    popup->done();
                if (auto ready = std::exchange(self->pending, {}))
                    ready();
                if (self->sh.ctx.host != nullptr)
                    self->sh.ctx.host->requestRedraw();
            }
        });
        return false;
    }

    void whenReady(gui::ScreenHost& host, std::function<void()> ready)
    {
        if (ensureCatalog())
        {
            ready();
            return;
        }
        if (progress != nullptr)
            return;
        progress = host.showProgress({"LOADING SYNTH PRESETS", {}, true, [weak = weak_from_this()] {
            if (auto self = weak.lock())
            {
                self->progress = nullptr;
                self->pending = {};
            }
        }});
        if (progress != nullptr)
        {
            progress->setIndeterminate();
            pending = std::move(ready);
        }
    }

    std::span<const midi::PresetControl> controlsFor(std::string_view key)
    {
        if (key != cachedKey)
        {
            const auto* found = catalog->find(key);
            cachedKey = key;
            cachedControls = found == nullptr ? std::vector<midi::PresetControl> {} : Search::controls(*found);
            labels.clear();
            labels.reserve(cachedControls.size());
            for (const auto& c : cachedControls)
                labels.emplace_back(address(static_cast<model::MidiControlMode>(c.type), c.number), c.name);
            std::sort(labels.begin(), labels.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        }
        return cachedControls;
    }

    const gui::screens::SynthPresetView* fill()
    {
        const auto& selected = track(sh.scene(), sh.track());
        if (selected.type != model::TrackType::As1)
            return nullptr;
        ensureCatalog(); // Warm the picker while the selected External Synth track is visible.
        view.as1 = selected.usesAs1();
        const auto& key = selected.midi.synthPreset;
        view.name = view.as1 ? midi::toraizAs1().name : key == kGenericKey ? "Generic MIDI" : deviceName(key);
        return &view;
    }

    const gui::screens::SynthCcNames* fillNames()
    {
        const auto& selected = track(sh.scene(), sh.track());
        if (selected.type != model::TrackType::As1 && selected.type != model::TrackType::Midi)
            return nullptr;
        const auto* preset = fill();
        const auto& m = selected.midi;
        if (preset == nullptr && m.guideLabels.empty())
            return nullptr;
        const bool mapped = preset != nullptr && ! preset->as1 && m.synthPreset != kGenericKey;
        Addresses assignments {};
        assignments[0].fill(-1); // the first two cards are Pitch Bend and After Touch
        for (std::size_t i = 0; i < m.cc1.size(); ++i)
            assignments[0][i + 2] = address(model::MidiControlMode::Cc7, m.cc1[i].cc);
        for (std::size_t i = 0; i < m.cc2.size(); ++i)
        {
            assignments[1][i] = address(model::MidiControlMode::Cc7, m.cc2[i].cc);
            assignments[2][i] = address(m.cc3[i].mode, m.cc3[i].number);
            assignments[3][i] = address(m.cc4[i].mode, m.cc4[i].number);
        }
        const std::string_view presetKey = preset != nullptr ? m.synthPreset : std::string_view {};
        const bool as1 = preset != nullptr && preset->as1;
        if (! namesReady || namedAs1 != as1 || namedPreset != presetKey || namedAddresses != assignments)
        {
            namesReady = ! mapped || catalog != nullptr;
            namedAs1 = as1;
            namedPreset = presetKey;
            namedAddresses = assignments;
            presetNames = {};
            if (mapped && catalog)
                controlsFor(presetKey);
            for (std::size_t page = 0; page < assignments.size(); ++page)
                for (std::size_t column = 0; column < assignments[page].size(); ++column)
                {
                    const int key = assignments[page][column];
                    if (as1 && key >= 0 && key <= 127)
                        presetNames[page][column] = midi::ccName(midi::toraizAs1(), key);
                    else if (mapped && catalog && key >= 0)
                    {
                        const auto found = std::lower_bound(labels.begin(), labels.end(), key,
                            [](const auto& label, int value) { return label.first < value; });
                        if (found != labels.end() && found->first == key)
                            presetNames[page][column] = found->second;
                    }
                }
        }
        if (m.guideLabels.empty())
            return &presetNames;
        names = presetNames;
        for (const auto& label : m.guideLabels)
            if (label.slot >= 2 && label.slot < static_cast<int>(assignments.size()) * base::kKnobs)
            {
                const auto page = static_cast<std::size_t>(label.slot / base::kKnobs);
                const auto column = static_cast<std::size_t>(label.slot % base::kKnobs);
                const int key = assignments[page][column];
                if (key >= 0 && key == address(label.mode, label.number) && ! label.name.empty())
                    names[page][column] = label.name;
            }
        return &names;
    }

    void apply(int scene, int index, std::string_view key)
    {
        const auto& selected = track(scene, index);
        if (selected.type != model::TrackType::As1 || selected.midi.synthPreset == key ||
            (selected.usesAs1() && model::isAs1SynthPreset(key)))
            return;
        auto next = selected.midi;
        next.synthPreset = key;
        if (model::isAs1SynthPreset(key) || key == kGenericKey)
            applyCcDefaults(next, model::isAs1SynthPreset(key) ? midi::toraizAs1() : midi::genericMidi());
        else
        {
            const auto definitions = controlsFor(key);
            if (definitions.empty())
                return sh.toast("This synth preset has no supported MIDI controls");
            mapPreset(next, definitions);
            next.guideLabels.clear();
        }
        if (next == selected.midi)
            return;
        sh.bus().execute(edit::makeSetValue("SYNTH PRESET", domain::midiControlsValue(scene, index),
                                           std::move(next), edit::Coalesce::No));
        sh.toast("Synth preset loaded. Enable controls with ACTIVE.");
    }

    void choosePreset(gui::ScreenHost& host)
    {
        const auto generation = sh.bus().generation();
        const auto scope = host.state().trackScope();
        whenReady(host, [this, &host, generation, scope] {
            if (sh.bus().generation() == generation && host.state().trackScope() == scope &&
                track(sh.scene(), sh.track()).type == model::TrackType::As1)
                showPresets(host, generation, scope);
        });
    }

    gui::ListRequest deviceList(const model::Track& current, std::string_view title, bool includeFiles = false)
    {
        gui::ListRequest request;
        request.title = title;
        request.grouped = true;
        const auto& devices = catalog->devices();
        const int itemOffset = includeFiles ? 1 : 0;
        request.items.reserve(devices.size() + Search::kFirstDeviceItem + static_cast<std::size_t>(itemOffset));
        if (includeFiles)
            request.items.push_back({"LIBRARY / USB GUIDES", {}, {}, kLocalGuides});
        request.items.push_back({"TORAIZ AS-1", {}, {}, Search::kAs1Item, true, "Pioneer DJ"});
        request.items.push_back({"Generic MIDI", {}, {}, Search::kGenericItem});
        request.current = current.usesAs1() ? Search::kAs1Item + itemOffset
                          : current.midi.synthPreset == kGenericKey ? Search::kGenericItem + itemOffset : -1;
        for (std::size_t i = 0; i < devices.size(); ++i)
        {
            const auto& device = devices[i];
            const int item = static_cast<int>(i) + Search::kFirstDeviceItem;
            if (device.key == current.midi.synthPreset)
                request.current = item + itemOffset;
            request.items.push_back({device.name, device.maker, {}, item, true, device.maker});
        }
        request.search = [this, itemOffset](std::string_view query, std::vector<int>& rows) {
            catalog->search(query, rows);
            if (itemOffset != 0)
                for (auto& row : rows)
                    row += itemOffset;
        };
        return request;
    }

    std::string_view deviceKey(int item) const
    {
        if (item == Search::kAs1Item)
            return model::kAs1SynthPreset;
        if (item == Search::kGenericItem)
            return kGenericKey;
        return catalog->devices()[static_cast<std::size_t>(item - Search::kFirstDeviceItem)].key;
    }

    void showPresets(gui::ScreenHost& host, std::uint64_t generation, std::uint16_t scope)
    {
        const int scene = sh.scene(), index = sh.track();
        auto request = deviceList(track(scene, index), "SYNTH PRESET");
        request.onChoose = [this, &host, scene, index, scope, generation](int, const gui::ListItem& item) {
            if (sh.bus().generation() == generation && host.state().trackScope() == scope)
                apply(scene, index, deviceKey(item.value));
        };
        host.showList(std::move(request));
    }

    bool guideTrack() const
    {
        const auto type = track(sh.scene(), sh.track()).type;
        return type == model::TrackType::As1 || type == model::TrackType::Midi;
    }

    bool chooseGuide(gui::ScreenHost& host, int page, std::size_t column)
    {
        if (! guideTrack())
            return false;
        const auto generation = sh.bus().generation();
        const auto scope = host.state().trackScope();
        whenReady(host, [this, &host, generation, scope, page, column] {
            if (sh.bus().generation() != generation || host.state().trackScope() != scope || ! guideTrack())
                return;
            auto request = deviceList(track(sh.scene(), sh.track()), "INSTRUMENT GUIDE", true);
            request.onChoose = [this, &host, scope, generation, page, column](int, const gui::ListItem& item) {
                if (sh.bus().generation() != generation || host.state().trackScope() != scope || ! guideTrack())
                    return;
                if (item.value == kLocalGuides)
                    host.command({"midi.guideFiles", page, static_cast<int>(column)});
                else
                    showControls(host, page, column, deviceKey(item.value), "INSTRUMENT CONTROLS");
            };
            host.showList(std::move(request));
        });
        return true;
    }

    bool chooseControl(gui::ScreenHost& host, int page, std::size_t column)
    {
        const auto& selected = track(sh.scene(), sh.track());
        if (selected.type != model::TrackType::As1)
            return false;
        const auto generation = sh.bus().generation();
        const auto scope = host.state().trackScope();
        whenReady(host, [this, &host, scope, page, column, generation] {
            const auto& current = track(sh.scene(), sh.track());
            if (sh.bus().generation() == generation && host.state().trackScope() == scope &&
                current.type == model::TrackType::As1)
                showControls(host, page, column, current.usesAs1() ? model::kAs1SynthPreset : current.midi.synthPreset,
                             "SYNTH PARAMETERS");
        });
        return true;
    }

    void showControls(gui::ScreenHost& host, int page, std::size_t column, std::string_view key, std::string_view title)
    {
        const int scene = sh.scene(), index = sh.track();
        const auto scope = host.state().trackScope();
        const auto& selected = track(scene, index);
        auto definitions = std::make_shared<std::vector<midi::PresetControl>>();
        if (model::isAs1SynthPreset(key))
        {
            for (const auto& c : midi::toraizAs1().ccNames)
                definitions->push_back({Type::Cc7, c.cc, 0, {}, c.name});
        }
        else if (key == kGenericKey)
        {
            for (const auto& c : midi::genericMidi().ccNames)
                definitions->push_back({Type::Cc7, c.cc, 0, {}, c.name});
        }
        else
        {
            const auto controls = controlsFor(key);
            definitions->assign(controls.begin(), controls.end());
        }
        if (definitions->empty())
        {
            host.showToast("This device has no controller map");
            return;
        }
        gui::ListRequest request;
        request.title = title;
        request.grouped = true;
        constexpr std::array<std::string_view, 3> kModes {"CC", "14-BIT CC", "NRPN"};
        for (std::size_t i = 0; i < definitions->size(); ++i)
        {
            const auto& c = (*definitions)[i];
            if (page >= 3 || c.type == Type::Cc7)
                request.items.push_back({c.name, c.section, {}, static_cast<int>(i), true,
                                         kModes[static_cast<std::size_t>(c.type)]});
        }
        if (request.items.empty())
        {
            host.showToast("Use CC3 or CC4 for high-resolution controls");
            return;
        }
        const auto generation = sh.bus().generation();
        const auto presetKey = selected.midi.synthPreset;
        const auto trackType = selected.type;
        request.onChoose = [this, &host, scope, page, column, scene, index, definitions, presetKey, trackType, generation](
                               int, const gui::ListItem& item) {
            if (sh.bus().generation() != generation || host.state().trackScope() != scope)
                return;
            const auto& current = track(scene, index);
            if (current.type == trackType && current.midi.synthPreset == presetKey)
            {
                const auto& c = (*definitions)[static_cast<std::size_t>(item.value)];
                assignMidiControl(sh, page, static_cast<int>(column), static_cast<model::MidiControlMode>(c.type),
                                  c.number, c.name, c.value);
            }
        };
        host.showList(std::move(request));
    }
};
} // namespace

void assignMidiControl(Shared& sh, int page, int column, model::MidiControlMode mode, int number,
                       std::string_view name, std::optional<int> defaultValue)
{
    const int scene = sh.scene(), track = sh.track();
    const auto& before = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].midi;
    auto next = before;
    const auto index = static_cast<std::size_t>(column);
    const auto init = [defaultValue](auto& control) {
        if (defaultValue)
        {
            control.value = *defaultValue;
            control.active = false;
        }
    };
    if (page <= 2)
    {
        auto& control = page == 1 ? next.cc1[index - 2] : next.cc2[index];
        if (control.cc != number)
            init(control);
        control.cc = number;
    }
    else
    {
        auto& control = (page == 3 ? next.cc3 : next.cc4)[index];
        if (control.mode != mode || control.number != number)
            init(control);
        control.mode = mode;
        control.number = number;
    }

    const int slot = (page - 1) * base::kKnobs + column;
    const auto found = std::find_if(next.guideLabels.begin(), next.guideLabels.end(),
                                    [slot](const auto& label) { return label.slot == slot; });
    if (found == next.guideLabels.end())
        next.guideLabels.push_back({slot, mode, number, std::string(name)});
    else
    {
        found->mode = mode;
        found->number = number;
        found->name = name;
    }

    if (next != before)
        sh.bus().execute(edit::makeSetValue("SYNTH PARAMETER", domain::midiControlsValue(scene, track),
                                           std::move(next), edit::Coalesce::No));
}

void registerSynthPresets(UiRouter& router, Shared& sh)
{
    auto presets = std::make_shared<Presets>(sh);
    router.addView(gui::screens::kSynthPresetView, [presets] { return static_cast<const void*>(presets->fill()); });
    router.addView(gui::screens::kSynthCcNamesView, [presets] { return static_cast<const void*>(presets->fillNames()); });
    router.addCommand(gui::screens::kSynthPresetCommand, [presets](const gui::UiCommand&) {
        auto& context = presets->sh;
        if (context.ctx.host == nullptr || presets->track(context.scene(), context.track()).type != model::TrackType::As1)
            return false;
        presets->choosePreset(*context.ctx.host);
        return true;
    });
    const auto selectParameter = [&sh, presets](const gui::UiCommand& command) {
        auto* host = sh.ctx.host;
        if (host == nullptr || command.a < 1 || command.a > 4 || command.b < 0 || command.b >= base::kKnobs ||
            (command.a == 1 && command.b < 2))
            return false;
        const auto column = static_cast<std::size_t>(command.b);
        return command.id == gui::screens::kSynthParameterCommand
                   ? presets->chooseControl(*host, command.a, column)
                   : presets->chooseGuide(*host, command.a, column);
    };
    router.addCommand(gui::screens::kSynthParameterCommand, selectParameter);
    router.addCommand("midi.guide", selectParameter);
}
} // namespace app::track
