// EXPORT TO PIANO ROLL (app/views/track/SlinkExport.cpp) over a stand-in for Slink (fixtures/clap/SlinkFixture.cpp):
// the PLUGIN page knows Slink, the options and the summary say what will happen, EXPORT is one undo step and turns
// Slink to its notes, CANCEL and a project that changed meanwhile leave everything alone. With a real Slink
// ($SLINK_CLAP, a hidden test) its sequencer and the exported notes are rendered and compared.
#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/UiRouter.h"
#include "app/views/track/SlinkReader.h"
#include "app/views/track/TrackShared.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/Render.h"
#include "domain/StepChord.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/plugin/PluginView.h"
#include "model/Project.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace
{
namespace fs = std::filesystem;
namespace slink = app::track::slink;
enum Row
{
    Steps,
    Repeat,
    Accents,
    Slides,
    Swing,
    ToNotes,
    Review
};

struct Screen final : gui::ScreenHost
{
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    using gui::ScreenHost::showToast;
    void showToast(std::string_view text) override { toast = text; }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { std::abort(); }
    gui::ParamSource& values() override { std::abort(); }
    const gui::ScreenSpec& current() const override { std::abort(); }
    void showSetting(gui::SettingRequest r) override { options = std::move(r); }
    void showMessage(gui::MessageRequest r) override { summary = std::move(r); }

    gui::UiState ui;
    std::string toast;
    std::optional<gui::SettingRequest> options;
    std::optional<gui::MessageRequest> summary;
};

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("slink-export-" + std::to_string(base::os::processId()));
    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    std::unique_ptr<app::PluginHost> host;
    Screen screen;
    app::AppContext ctx;
    std::unique_ptr<app::track::Shared> shared;
    std::unique_ptr<app::UiRouter> router = std::make_unique<app::UiRouter>();

    explicit Rig(const char* id = "com.hdslave.tb-mpc-3-p-0")
    {
        fs::remove_all(dir);
        fs::create_directories(dir / "clap");
        for (const auto* file : {"clap_slink_fixture.clap", "clap_behaviour_fixture.clap"})
            fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / file, dir / "clap" / file);
        auto p = model::newProject();
        auto& track = p->scenes[0].tracks[0];
        track.type = model::TrackType::Plugin;
        track.plugin.id = id;
        p->scenes[0].patterns[0].length = 16;
        bus.replaceProject(std::move(p));
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& now) { engine.sync().apply(c, now); });
        engine.sync().installScene(bus.project(), 0); // Slink runs, so it takes the edits
        app::PluginHost::Options o;
        o.scan.probeExe = CLAP_PROBE_TOOL;
        o.scan.workDir = dir.string();
        o.searchPaths = {(dir / "clap").string()};
        o.background = false;
        o.autosaveMs = 1u << 30;
        o.sessionFolder = (dir / "session").string();
        host = std::make_unique<app::PluginHost>(
            libraries, engine.bridge(), 44100.0, bus, [this] { return dir / "Song.sixteen"; }, o);
        host->frame(16, 0, -1);
        engine.engine().processBlock();
        ctx.bus = &bus;
        ctx.plugins = host.get();
        ctx.host = &screen;
        shared = std::make_unique<app::track::Shared>(ctx);
        app::track::registerPluginPage(*router, *shared);
    }
    ~Rig()
    {
        router.reset();
        host.reset();
        bus.setApplyHook({});
        fs::remove_all(dir);
    }
    const gui::screens::PluginPageView& page() const
    {
        return *static_cast<const gui::screens::PluginPageView*>(router->view("plugin.page"));
    }
    // Opens the options, picks `off` (their second value) and REVIEW.
    void review(std::initializer_list<Row> off = {})
    {
        screen.options.reset();
        screen.summary.reset();
        screen.toast.clear();
        REQUIRE(router->command({"plugin.slinkExport"}));
        REQUIRE(screen.options);
        for (const Row row : off)
            screen.options->onCommit(row, 1, 0);
        screen.options->onCommit(Review, 0, 0);
    }
    bool says(std::string_view line) const
    {
        return screen.summary && std::ranges::find(screen.summary->lines, line) != screen.summary->lines.end();
    }
    plugin::clap::Instance& slinkNow() const { return host->tracks().node(0, 0)->instance(); }
    const model::Pattern& pattern() const { return bus.project().scenes[0].patterns[0]; }
    model::Track& track() { return const_cast<model::Track&>(bus.project().scenes[0].tracks[0]); }
};
} // namespace

TEST_CASE("Slink export: the summary, one undo step, and Slink on its notes", "[app][plugin][slink]")
{
    Rig rig;
    CHECK(rig.page().slink);
    rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::EnvVelocitySensitive,
                                                     base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                                                     0));
    const auto before = rig.pattern();
    rig.review();
    CHECK(rig.says("16 NOTES TO PATTERN 1"));
    CHECK(rig.says("TRACK VELOCITY GOES ON IN EVERY PATTERN"));
    CHECK(rig.says("SLINK GOES TO NOTES MODE IN EVERY PATTERN"));
    CHECK(rig.says("THIS SCALE'S KEYS ROUND TO SEMITONES"));
    CHECK(rig.screen.summary->lines.size() == 4);
    CHECK(rig.pattern() == before);

    rig.screen.summary->onResult(0); // CANCEL
    CHECK(rig.pattern() == before);
    CHECK_FALSE(slink::playsNotes(rig.slinkNow()));

    rig.review();
    rig.screen.summary->onResult(1);
    CHECK(rig.screen.toast == "EXPORTED TO PIANO ROLL");
    rig.engine.engine().processBlock();
    CHECK(slink::playsNotes(rig.slinkNow()));
    CHECK(rig.track().ampEnv.velocitySensitive);
    // Only the second step is accented and only the third slides; Slink plays from the second on.
    const auto note = [&](int step) { return domain::chordOf(rig.pattern(), rig.track(), 0, step, 0).notes[0]; };
    CHECK(note(0).pitch == 37);
    CHECK(note(0).velocity == 127);
    CHECK(note(1).velocity < 100);
    CHECK(note(0).length == Catch::Approx(0.5));
    CHECK(note(1).length > 1);
    CHECK(note(2).length == Catch::Approx(0.5));

    REQUIRE(rig.bus.undo());
    CHECK(rig.pattern() == before);
    CHECK_FALSE(rig.track().ampEnv.velocitySensitive);
    REQUIRE(rig.bus.redo());

    // Again, onto the steps just written: Slink is on its notes already, and the summary counts what it replaces.
    REQUIRE(rig.slinkNow().setValue(slink::kScale, 6)); // Aeolian
    rig.engine.engine().processBlock();
    rig.review({Repeat});
    CHECK(rig.says("8 NOTES TO PATTERN 1, REPLACING 16 TRIGGERS"));
    CHECK(rig.screen.summary->lines.size() == 1);
    CHECK(rig.screen.summary->defaultButton == 0);
    rig.review({Steps});
    CHECK_FALSE(rig.screen.summary);
    CHECK(rig.screen.toast == "NO FREE STEPS");
}

TEST_CASE("Slink export: nothing is written over a project that changed under the summary", "[app][plugin][slink]")
{
    Rig rig;
    rig.review({ToNotes});
    REQUIRE(rig.screen.summary);
    rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::EnvVelocitySensitive,
                                                     base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {1}),
                                                     0));
    const auto before = rig.pattern();
    rig.screen.summary->onResult(1);
    CHECK(rig.screen.toast == "TRACK CHANGED - EXPORT AGAIN");
    CHECK(rig.pattern() == before);

    rig.review({ToNotes});
    rig.screen.ui.selectedTrack = 2;
    rig.screen.summary->onResult(1);
    CHECK(rig.screen.toast == "TRACK CHANGED - EXPORT AGAIN");
    CHECK(rig.pattern() == before);
    rig.screen.ui.selectedTrack = 1;

    rig.review({ToNotes});
    rig.bus.beginGroup("REC");
    rig.screen.summary->onResult(1);
    CHECK(rig.pattern() == before);
    rig.bus.endGroup();

    rig.review({ToNotes});
    rig.screen.summary->onResult(1);
    CHECK_FALSE(rig.pattern() == before);
    rig.engine.engine().processBlock();
    CHECK_FALSE(slink::playsNotes(rig.slinkNow()));
}

TEST_CASE("Slink export: other plug-ins have no line to export", "[app][plugin][slink]")
{
    Rig rig("test.synth.clap");
    CHECK_FALSE(rig.page().slink);
    REQUIRE(rig.router->command({"plugin.slinkExport"}));
    CHECK_FALSE(rig.screen.options);
    CHECK(rig.screen.toast == "SELECT A TRACK WITH SLINK");
}

// SLINK_CLAP = a Slink built for this machine (its Makefile's sp16-preview). Slink's sequencer over empty steps against
// the exported steps with Slink on its notes, through the whole offline engine.
TEST_CASE("Slink export: a real Slink sounds the same from the piano roll", "[slink][.slink-render]")
{
    const auto* file = std::getenv("SLINK_CLAP");
    if (file == nullptr)
        SKIP("SLINK_CLAP names no plug-in");
    const int seed = GENERATE(1, 7, 1234, 40000), slide = GENERATE(0, 1), division = GENERATE(3, 5, 7);
    const double swing = GENERATE(0.5, 0.6);
    const int transpose = seed == 7 ? 5 : seed == 1234 ? -7 : 0; // the track's: Slink adds it to its line and its notes
    CAPTURE(seed, slide, division, swing, transpose);
    plugin::clap::DsoRegistry libraries;
    std::vector<std::byte> states[2];
    domain::slink::Score score;
    bool ownTranspose = false;
    {
        auto made = plugin::clap::Instance::create(libraries, file, std::string(slink::kId),
                                                    plugin::clap::Role::Instrument);
        REQUIRE(made.ok());
        auto& inst = *made.value();
        for (const auto& [id, value] : {std::pair<clap_id, double> {9, 1}, {10, seed}, {slink::kSlide, slide},
                                        {slink::kClockDiv, division}, {slink::kSwing, swing}, {slink::kScale, 6}})
            REQUIRE(inst.setValue(id, value));
        for (const int mode : {0, 1})
        {
            REQUIRE(inst.setValue(slink::kMode, mode));
            auto state = inst.saveSettledState();
            REQUIRE(state.ok());
            states[mode] = state.value();
        }
        auto again = plugin::clap::Instance::create(libraries, file, std::string(slink::kId),
                                                    plugin::clap::Role::Instrument);
        REQUIRE(again.ok());
        REQUIRE(again.value()->loadState(states[0]).ok());
        REQUIRE(slink::read(*again.value(), score));
        REQUIRE(score.division == division);
        ownTranspose = again.value()->takesTranspose();
    }
    auto project = model::newProject();
    project->settings.tempo = 105; // 6300 frames a step
    auto& scene = project->scenes[0];
    scene.tracks[0].type = model::TrackType::Plugin;
    scene.tracks[0].plugin.id = slink::kId;
    scene.tracks[0].ampEnv.velocitySensitive = true;
    scene.tracks[0].seq.transpose = transpose;
    scene.patterns[0].length = 32;
    auto exported = scene.patterns[0];
    if (division == 7)
        exported.loops.rate[0] = model::TrackRate::ThirtySecond; // the same key can come twice in a row
    const auto report =
        domain::slink::print(exported, scene.tracks[0], 0, 32, project->settings.swing, ownTranspose, score, {});
    INFO(report.error);
    REQUIRE(report.error.empty());

    std::vector<float> audio[2];
    for (const int mode : {0, 1})
    {
        if (mode == 1)
            scene.patterns[0] = exported;
        domain::render::Plugins with;
        with.registry = &libraries;
        with.binary = [&](const auto&) -> base::Result<std::string> { return std::string(file); };
        with.state = [&](const std::string&) -> base::Result<std::vector<std::byte>> { return states[mode]; };
        scene.tracks[0].plugin.state = mode == 0 ? "sequence" : "notes";
        domain::render::Job job;
        job.source = domain::render::Source::Track;
        job.track = 0;
        job.instrumentOnly = true;
        domain::render::OfflineRender render(*project, job, {}, with);
        while (render.step(256))
        {
        }
        auto done = render.take();
        REQUIRE(done.missing.empty());
        audio[mode] = std::move(done.left);
    }
    const auto n = std::min(audio[0].size(), audio[1].size());
    REQUIRE(n > 32 * 6300 / 2);
    // To the sample where nothing has to be approximated: Notes glides as Slide: 303 does, a swung gate can end a frame
    // apart, and a slide out of a silent step starts a little late or, from the loop's end, not on the first pass.
    bool leadIn = score.steps[0].slide;
    for (int k = 0; k < score.count; ++k)
    {
        const auto& from = score.steps[static_cast<std::size_t>(k)];
        const auto& before = score.steps[static_cast<std::size_t>((k + score.count - 1) % score.count)];
        leadIn = leadIn || (from.slide && ! from.gate && ! before.slide);
    }
    if (slide == 1 && swing == 0.5 && ! leadIn)
        CHECK(std::equal(audio[0].begin(), audio[0].begin() + static_cast<std::ptrdiff_t>(n), audio[1].begin()));
    // Everywhere: the same clocks sound and rest.
    const int clock = division == 3 ? 12600 : division == 5 ? 6300 : 3150;
    const auto sounds = [&](const std::vector<float>& a, std::size_t at)
    {
        double power = 0;
        for (std::size_t k = at; k < at + static_cast<std::size_t>(clock) / 4; ++k)
            power += static_cast<double>(a[k]) * static_cast<double>(a[k]);
        return power > 4e-4 * clock / 4;
    };
    int sounding = 0;
    for (int k = 0; static_cast<std::size_t>(k + 1) * static_cast<std::size_t>(clock) <= n; ++k)
    {
        const double late = (k % 2 != 0 ? 2 * swing - 1 : 0) + 0.12;
        const auto at = static_cast<std::size_t>((k + late) * clock);
        CAPTURE(k);
        CHECK(sounds(audio[0], at) == sounds(audio[1], at));
        sounding += sounds(audio[0], at) ? 1 : 0;
    }
    CHECK(sounding > 5);
}
#endif
