// BROWSE asks for a preview of the focused file whenever the focus lands on another file (UI-313), also when the list
// changed under the same row index: a TEXT search, a SORT change or ASSIGNED SAMPLE can put another file where the
// previewed one was. The screen used to compare row indices only, so that file stayed silent.
#include "gui/screens/browse/BrowseView.h"
#include "gui/core/Touch.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
struct BrowseRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;
    gui::screens::BrowseView view;
    std::vector<gui::TreeRowModel> rows;
    std::vector<gui::screens::BrowseRowInfo> info;
    int loads = 0, order = -1;
    std::vector<int> previews; // the rows of every "browse.preview" sent

    BrowseRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c) {
            if (c.id == "browse.load")
                ++loads;
            if (c.id == "browse.setting")
                order = c.b;
            if (c.id == "browse.preview")
                previews.push_back(c.a);
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void* { return n == "browse" ? &view : nullptr; };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
    }
    ~BrowseRig() { shell.reset(); }
    BrowseRig(const BrowseRig&) = delete;
    BrowseRig& operator= (const BrowseRig&) = delete;

    // One folder row, then the files (names must outlive the view: string literals).
    void list(std::vector<const char*> files, int focusRow)
    {
        rows.clear();
        info.clear();
        rows.push_back({0, gui::TreeRowModel::Kind::OpenFolder, "Drums"});
        info.push_back({});
        for (const char* f : files)
        {
            rows.push_back({1, gui::TreeRowModel::Kind::File, f});
            info.push_back({true, 0.1f});
        }
        view.rows = rows;
        view.info = info;
        view.focusRow = focusRow;
        ++view.focusSerial;
    }
    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void turn(int by) { shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(by)}, now); }
};
} // namespace

TEST_CASE("browse: the focus landing on another file at the previewed row's index previews it", "[browse][preview]")
{
    BrowseRig rig;
    rig.list({"kick.wav", "snare.wav", "hat.wav"}, 1);
    REQUIRE(rig.shell->open("track.browse"));
    rig.settle();
    REQUIRE_FALSE(rig.previews.empty());
    CHECK(rig.previews.back() == 1); // kick, on entry

    rig.turn(1);
    rig.settle();
    CHECK(rig.previews.back() == 2); // snare, by the selector
    const auto sent = rig.previews.size();

    // A TEXT search (or SORT, or ASSIGNED SAMPLE) lists other files and asks for the focus on the same index.
    rig.list({"clap.wav", "rim.wav"}, 2);
    rig.settle();
    REQUIRE(rig.previews.size() == sent + 1);
    CHECK(rig.previews.back() == 2); // rim plays

    // The same file again at the same row (nothing changed under the focus): no second request.
    rig.list({"clap.wav", "rim.wav"}, 2);
    rig.settle();
    CHECK(rig.previews.size() == sent + 1);
}

TEST_CASE("Browse touch scrolling cannot load the focused sample, and SORT offers Size and Time", "[file-workflows]")
{
    BrowseRig r;
    r.list({"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12"}, 4);
    REQUIRE(r.shell->open("track.browse"));
    r.settle();
    const auto touch = [&](std::int16_t value, std::int16_t x, std::int16_t y) {
        r.shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, value, 0, 0, x, y}, ++r.now);
        r.settle();
    };
    touch(gui::touch::kDown, 330, 249);
    touch(gui::touch::kDrag, 330, 141);
    touch(gui::touch::kUp, 330, 141);
    CHECK(r.loads == 0);
    touch(gui::touch::kDown, 730, 110);
    touch(gui::touch::kUp, 730, 110);
    REQUIRE(r.shell->topPopup());
    REQUIRE(r.shell->textKey(gui::TextKey::End));
    REQUIRE(r.shell->textKey(gui::TextKey::Return));
    CHECK(r.order == 4);
}
