// app/FxPresetSource: the presets of a built-in effect slot as the PRESETS browser and the PRESET card see them — the
// card names the effect and the preset, "*" once a knob moves; the list is USER (A→Z, from the folder), FACTORY, INIT
// with the current one marked; a save writes <folder>/<family>/p-<name>.preset and names it, a taken name asks
// REPLACE; rename follows the slot; delete removes the file; a list made for another effect is refused.
#include "app/FxPresetSource.h"

#include "app/ModelParamSource.h"
#include "base/FxSlot.h"
#include "domain/FxEdits.h"
#include "domain/FxPresets.h"
#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/PresetBrowser.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <unistd.h>

#include <filesystem>
#include <string>
#include <vector>

namespace
{
using model::EffectType;
using Kind = gui::PresetKind;
using Saved = gui::PresetSource::Saved;
namespace fs = std::filesystem;

struct Rig
{
    fs::path dir;
    edit::CommandBus bus;
    int scene = 0, track = 5;
    app::FxPresetSource source;
    explicit Rig(int slot = 0)
        : dir(fs::temp_directory_path() / ("fxpresets-" + std::to_string(::getpid()) + "-" + std::to_string(slot))),
          source(bus, dir.string(), slot, [this](int& s, int& t) { s = scene, t = track; })
    {
        fs::remove_all(dir);
    }
    ~Rig() { fs::remove_all(dir); }
    std::vector<gui::PresetItem> list(std::uint64_t& token)
    {
        std::vector<gui::PresetItem> out;
        REQUIRE(source.list(out, token));
        return out;
    }
    static int indexOf(const std::vector<gui::PresetItem>& items, std::string_view name)
    {
        for (std::size_t i = 0; i < items.size(); ++i)
            if (items[i].name == name)
                return static_cast<int>(i);
        return -1;
    }
};
} // namespace

TEST_CASE("app: an FX slot's presets: card, list, load, modified", "[app][presets]")
{
    Rig rig;
    gui::PresetInfo info;
    CHECK_FALSE(rig.source.info(info)); // an empty slot has no presets
    std::uint64_t token = 0;
    std::vector<gui::PresetItem> none;
    CHECK_FALSE(rig.source.list(none, token));

    REQUIRE(domain::selectFxType(rig.bus, 0, 0, 5, EffectType::InsertDelay));
    REQUIRE(rig.source.info(info));
    CHECK(info.target == "DELAY");
    CHECK(info.name == "INIT"); // a fresh effect: its defaults
    CHECK(info.origin == Kind::Init);
    CHECK_FALSE(info.modified);

    auto items = rig.list(token);
    REQUIRE(items.size() == domain::fxFactoryPresets("delay").size() + 1);
    CHECK(items.front().kind == Kind::Factory);
    CHECK(items.back().kind == Kind::Init);
    const int dub = Rig::indexOf(items, "Dub Echo");
    REQUIRE(dub >= 0);
    std::string message;
    REQUIRE(rig.source.load(token, static_cast<std::size_t>(dub), message));
    CHECK(message.empty());
    CHECK(rig.bus.undoLabel() == "LOAD PRESET");
    REQUIRE(rig.source.info(info));
    CHECK(info.name == "Dub Echo");
    CHECK(info.origin == Kind::Factory);
    CHECK_FALSE(info.modified);
    items = rig.list(token);
    CHECK(items[static_cast<std::size_t>(dub)].current);

    // A knob moves: modified ("*"); INIT gives the defaults back.
    REQUIRE(domain::setFxKnob(rig.bus, 0, 0, 5, 0, 0.9));
    REQUIRE(rig.source.info(info));
    CHECK(info.modified);
    REQUIRE(rig.source.load(token, items.size() - 1, message));
    REQUIRE(rig.source.info(info));
    CHECK(info.name == "INIT");
    CHECK(info.origin == Kind::Init);
    CHECK_FALSE(info.modified);

    // Another track selected (a delay there too): the old list is refused.
    REQUIRE(domain::selectFxType(rig.bus, 0, 0, 6, EffectType::InsertDelay));
    rig.track = 6;
    CHECK_FALSE(rig.source.load(token, 0, message));
    CHECK(message == "Effect selection changed");
}

TEST_CASE("app: the PRESETS browser says when an older preset of the same name comes up", "[app][presets]")
{
    Rig rig;
    const auto dir = rig.dir.string();
    const presets::PresetFiles older(dir + "/older", "effect", presets::PresetFiles::Folder::Plain);
    app::FxPresetSource source(rig.bus, presets::Root {dir + "/new", dir + "/older"}, 0,
                               [&](int& s, int& t) { s = rig.scene, t = rig.track; });
    REQUIRE(domain::selectFxType(rig.bus, 0, 0, 5, EffectType::InsertDelay));
    const presets::PresetFiles newer(dir + "/new", "effect", presets::PresetFiles::Folder::Plain);
    for (const auto* name : {"Dub", "Wide"})
    {
        REQUIRE(older.save("delay", name, "old", false).value());
        REQUIRE(newer.save("delay", name, "new", false).value());
    }

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    const int pattern = 0;
    app::ModelParamSource values(rig.bus, &pattern);
    std::string toast;
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &values, .log = [&](const std::string& line) {
        if (line.starts_with("TOAST "))
            toast = line.substr(6);
    }});
    gui::openPresetBrowser(shell, &source);
    auto* browser = dynamic_cast<gui::PresetBrowser*>(shell.topPopup());
    REQUIRE(browser != nullptr);
    const auto erase = [&](std::string_view name) {
        browser->select(Rig::indexOf(browser->items(), name));
        browser->act(gui::PresetBrowser::Action::Delete);
        auto* sure = dynamic_cast<gui::Message*>(shell.topPopup());
        REQUIRE(sure != nullptr);
        sure->press(1);
        gui::DrawList dl;
        shell.frame(dl, 1000);
    };
    erase("Dub");
    CHECK(toast == "Deleted Dub. An older Dub is in the list now");
    CHECK(older.exists("delay", "Dub")); // the user's file: not deleted unseen
    CHECK(Rig::indexOf(browser->items(), "Dub") >= 0);
    erase("Dub");
    CHECK(toast == "Deleted Dub");
    CHECK(Rig::indexOf(browser->items(), "Dub") < 0);

    browser->select(Rig::indexOf(browser->items(), "Wide"));
    browser->act(gui::PresetBrowser::Action::Rename);
    shell.textKey(gui::TextKey::End);
    shell.typeText(" 2");
    shell.textKey(gui::TextKey::Return);
    CHECK(toast == "Renamed to Wide 2. An older Wide is in the list now");
    CHECK(newer.exists("delay", "Wide 2"));
}

TEST_CASE("app: an FX slot's user presets: save, replace, rename, delete", "[app][presets]")
{
    Rig rig(2); // SEND
    REQUIRE(domain::selectFxType(rig.bus, 2, 0, 0, EffectType::Reverb));
    std::uint64_t token = 0;
    rig.list(token);
    std::string message;
    REQUIRE(domain::setFxKnob(rig.bus, 2, 0, 0, 0, 0.75));
    CHECK(rig.source.save(token, "Big Room", false, message) == Saved::Done);
    CHECK(fs::exists(rig.dir / "reverb" / "p-Big Room.preset"));
    gui::PresetInfo info;
    REQUIRE(rig.source.info(info));
    CHECK(info.name == "Big Room");
    CHECK(info.origin == Kind::User);
    CHECK(info.chip == "SEND");
    CHECK_FALSE(info.modified);
    CHECK(rig.bus.undoLabel() == "SAVE PRESET");

    auto items = rig.list(token);
    REQUIRE(items.front().name == "Big Room");
    CHECK(items.front().kind == Kind::User);
    CHECK(items.front().current);
    CHECK(rig.source.save(token, "big room", false, message) == Saved::Exists); // FAT's case rule
    CHECK(rig.source.save(token, "big room", true, message) == Saved::Done);
    REQUIRE(rig.source.info(info));
    CHECK(info.name == "Big Room"); // the file keeps its name

    // The send belongs to the scene even if a performance pad selects another track.
    rig.track = 9;
    REQUIRE(rig.source.load(token, 0, message));

    // Load it back after a change.
    REQUIRE(domain::setFxKnob(rig.bus, 2, 0, 0, 0, 0.1));
    items = rig.list(token);
    REQUIRE(rig.source.load(token, 0, message));
    CHECK(domain::fxSlotOf(rig.bus.project(), 2, 0, 0).params[0] > 0.5);

    // Rename: the slot follows; delete: the file goes, the slot keeps its sound and name.
    items = rig.list(token);
    CHECK(rig.source.rename(token, 0, "Hall A", message) == Saved::Done);
    REQUIRE(rig.source.info(info));
    CHECK(info.name == "Hall A");
    CHECK(fs::exists(rig.dir / "reverb" / "p-Hall A.preset"));
    items = rig.list(token);
    CHECK(rig.source.remove(token, 0, message));
    CHECK_FALSE(fs::exists(rig.dir / "reverb" / "p-Hall A.preset"));
    items = rig.list(token);
    CHECK(items.front().kind == Kind::Factory);
    CHECK_FALSE(rig.source.remove(token, 0, message)); // factory presets stay
}

TEST_CASE("app: FX3 presets recall SHIFT knobs and report changes", "[app][presets]")
{
    constexpr int slot = static_cast<int>(base::FxSlot::Fx3);
    Rig rig(slot);
    REQUIRE(domain::selectFxType(rig.bus, slot, rig.scene, rig.track, EffectType::ChannelEq));
    constexpr int knob = base::kKnobs;
    REQUIRE(domain::setFxKnob(rig.bus, slot, rig.scene, rig.track, knob, 0.75));
    std::uint64_t token = 0;
    rig.list(token);
    std::string message;
    REQUIRE(rig.source.save(token, "FX3 EQ", false, message) == Saved::Done);
    auto items = rig.list(token);
    REQUIRE(items.front().name == "FX3 EQ");

    REQUIRE(domain::setFxKnob(rig.bus, slot, rig.scene, rig.track, knob, 0.1));
    gui::PresetInfo info;
    REQUIRE(rig.source.info(info));
    CHECK(info.modified);
    REQUIRE(rig.source.load(token, 0, message));
    const auto& fx = domain::fxSlotOf(rig.bus.project(), slot, rig.scene, rig.track);
    REQUIRE(fx.shiftParams);
    CHECK((*fx.shiftParams)[0] > 0.7);
    REQUIRE(rig.source.info(info));
    CHECK_FALSE(info.modified);

    REQUIRE(rig.source.load(token, items.size() - 1, message));
    CHECK_FALSE(domain::fxSlotOf(rig.bus.project(), slot, rig.scene, rig.track).shiftParams);
}
