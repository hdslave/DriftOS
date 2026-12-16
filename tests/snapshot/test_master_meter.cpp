// MASTER METER (mixer.meter): a touch on MIXER's MASTER meter opens it; the page draws a measured view in every skin
// (written as <artifacts>/master-meter-<skin>.ppm for a person to look at), keeps the engine measuring with
// meter.keepAlive, and its keys send their commands.
#include "gui/screens/mixer/MasterMeterParams.h"
#include "gui/screens/mixer/MasterMeterView.h"
#include "snapshot/Fixture.h"
#include "snapshot/LocalColumns.h"
#include "snapshot/Snapshot.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
using gui::screens::MasterMeterView;

snapshot::LocalColumn meterLocal(std::string_view key)
{
    const auto* p = gui::screens::meterParam(key);
    return p != nullptr ? snapshot::LocalColumn {&p->column, p->defaultValue} : snapshot::LocalColumn {};
}
using hal::Control;
using Kind = hal::ControlEvent::Kind;

struct Rig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource table;
    snapshot::LocalSource values {table, &meterLocal};
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent; // command ids
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;
    MasterMeterView view;
    std::vector<float> momentary, shortTerm;

    Rig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        views[std::string(gui::screens::kMasterMeterView)] = &view;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sent.push_back(std::string(c.id));
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        demo();
        settle();
    }
    ~Rig() { shell.reset(); }
    Rig(const Rig&) = delete;
    Rig& operator= (const Rig&) = delete;

    const gui::DrawList& settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
        return dl;
    }
    void demo()
    {
        // A mastered loop: about −14 LUFS with a quieter break, the filter taking 1.8 dB off.
        constexpr int steps = 300; // 30 s
        momentary.assign(steps, MasterMeterView::kNone);
        shortTerm.assign(steps, MasterMeterView::kNone);
        for (int i = 0; i < steps; ++i)
        {
            const float t = static_cast<float>(i) * 0.1f;
            const float base = (t > 12.0f && t < 17.0f) ? -21.0f : -13.5f;
            const auto at = static_cast<std::size_t>(i);
            momentary[at] = base + 2.5f * std::sin(t * 7.3f) + 1.2f * std::sin(t * 2.1f);
            shortTerm[at] = base + 0.6f * std::sin(t * 0.9f);
            const int bin = static_cast<int>(shortTerm[at] - MasterMeterView::kDistributionLow);
            if (bin >= 0 && bin < MasterMeterView::kDistributionBins)
                ++view.distribution[static_cast<std::size_t>(bin)];
        }
        for (const auto n : view.distribution)
            view.distributionMax = std::max(view.distributionMax, n);
        view.historyMomentary = momentary.data();
        view.historyShortTerm = shortTerm.data();
        view.historyCapacity = steps;
        view.historyCount = steps;
        view.historyHead = 0;
        view.live = view.accumulating = true;
        const float pre[2] = {-6.8f, -7.1f}, post[2] = {-8.6f, -8.9f};
        for (int c = 0; c < 2; ++c)
        {
            auto& a = view.taps[0];
            a.peakDb[c] = pre[c] + 4.0f;
            a.holdDb[c] = pre[c] + 5.2f;
            a.rmsDb[c] = pre[c] - 6.0f;
            a.maxDb[c] = -0.4f;
            auto& b = view.taps[1];
            b.peakDb[c] = post[c] + 4.0f;
            b.holdDb[c] = post[c] + 5.0f;
            b.rmsDb[c] = post[c] - 6.0f;
            b.maxDb[c] = -2.1f;
            view.taps[2] = b;
        }
        view.truePeakDb[0] = -1.9f;
        view.truePeakDb[1] = -2.2f;
        view.truePeakMaxDb = -1.3f;
        view.overs = 0;
        view.correlation = 0.72f;
        view.correlationValid = true;
        view.momentary = -12.9f;
        view.shortTerm = -13.6f;
        view.integrated = -14.2f;
        view.momentaryMax = -9.7f;
        view.shortTermMax = -12.8f;
        view.range = 6.4f;
        view.rangeValid = true;
        view.filter = MasterMeterView::Filter::Master;
        view.filterDeltaDb = -1.8f;
        view.filterDeltaValid = true;
        view.outputDeltaDb = 0.0f;
        view.outputDeltaValid = true;
        view.programSeconds = 30.0;
        ++view.serial;
    }
    void tap(float x, float y)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        now += 1;
        shell->dispatch({Kind::Touch, Control::Screen, gui::touch::kDown, 0, 0, lx, ly}, now);
        now += 1;
        shell->dispatch({Kind::Touch, Control::Screen, gui::touch::kUp, 0, 0, lx, ly}, now);
        settle();
    }
    long count(std::string_view id) const { return std::count(sent.begin(), sent.end(), id); }
    bool drewText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
};
} // namespace

TEST_CASE("snapshot.master_meter: a touch on MIXER's MASTER meter opens MASTER METER", "[snapshot][meter]")
{
    Rig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.settle();
    rig.tap(1235, 400); // the MASTER bus meter
    CHECK(rig.shell->current().id == "mixer.meter");
    rig.settle();
    CHECK(rig.count("meter.keepAlive") > 0);
    CHECK(rig.drewText("\xE2\x88\x92" "0.2 LU  ON TARGET"));
    CHECK(rig.drewText("\xE2\x88\x92" "14.2"));
    CHECK(rig.drewText("ANALOG"));
    CHECK(rig.drewText("\xE2\x88\x92" "1.8 dB")); // what the analog filter does
    CHECK(rig.drewText("STAGE"));
    CHECK(rig.drewText("0.0 dB")); // what MAIN OUT's stage does
    CHECK(rig.drewText("HEADROOM 0.3 dB"));
}

TEST_CASE("snapshot.master_meter: a touch beside it (SEND, a strip) does not", "[snapshot][meter]")
{
    Rig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.settle();
    rig.tap(1165, 400); // the SEND bus meter
    CHECK(rig.shell->current().id == "mixer");
}

TEST_CASE("snapshot.master_meter: the keys send their commands", "[snapshot][meter]")
{
    Rig rig;
    REQUIRE(rig.shell->open("mixer.meter"));
    rig.settle();
    rig.tap(1075, 610); // RESET
    CHECK(rig.count("meter.reset") == 1);
    rig.tap(1205, 610); // PAUSE
    CHECK(rig.count("meter.pause") == 1);
    rig.tap(800, 400); // the graph: nothing
    CHECK(rig.count("meter.reset") == 1);
    CHECK(rig.count("meter.pause") == 1);
}

TEST_CASE("snapshot.master_meter: the knobs set TARGET, TP CEILING and RANGE on the page", "[snapshot][meter]")
{
    Rig rig;
    REQUIRE(rig.shell->open("mixer.meter"));
    rig.settle();
    CHECK(rig.drewText("TARGET \xE2\x88\x92" "14"));
    CHECK(rig.drewText("TP CEILING"));
    CHECK(rig.drewText("\xE2\x88\x92" "1.0 dBTP"));
    CHECK_FALSE(rig.drewText("\xE2\x88\x92" "21")); // RANGE 60 dB: a label every 6 dB
    rig.values.set("meter.target", 0, -23);
    rig.values.set("meter.ceiling", 0, -20); // tenths: −2.0 dBTP
    rig.values.set("meter.range", 0, 3);     // 24 dB: a label every 3 dB
    rig.settle();
    CHECK(rig.drewText("TARGET \xE2\x88\x92" "23"));
    CHECK(rig.drewText("+8.8 LU  ABOVE TARGET"));
    CHECK(rig.drewText("OVER BY 0.7 dB"));
    CHECK(rig.drewText("\xE2\x88\x92" "21"));
    CHECK(rig.drewText("\xE2\x88\x92" "23")); // the graph's TARGET line label
}

TEST_CASE("snapshot.master_meter: the page in every skin, measured and empty", "[snapshot][meter]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Classic, "classic"}};
    for (const auto& [skin, name] : skins)
    {
        CAPTURE(name);
        Rig rig;
        rig.shell->state().skin = skin;
        REQUIRE(rig.shell->open("mixer.meter"));
        const auto& dl = rig.settle();
        CHECK(rig.drewText("LOUDNESS RANGE"));
        snapshot::writePpm(snapshot::render(dl),
                           std::string(APP_ARTIFACT_DIR) + "/master-meter-" + std::string(name) + ".ppm");
        rig.view = MasterMeterView {}; // nothing measured yet
        rig.view.serial = 1000;
        const auto& empty = rig.settle();
        CHECK(rig.drewText("STARTING"));
        CHECK(rig.drewText("00:00"));
        snapshot::writePpm(snapshot::render(empty),
                           std::string(APP_ARTIFACT_DIR) + "/master-meter-" + std::string(name) + "-empty.ppm");
    }
}
