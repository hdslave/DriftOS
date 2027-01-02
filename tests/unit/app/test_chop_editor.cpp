// CHOP's slice editor on a file, driven through the real shell. Nothing the user did may be lost by a cancelled dialog, a
// refusal or a failure, and what a slice was given has to be seen, heard and carried along.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "app/UiSync.h"
#include "base/os/File.h"
#include "domain/ModelSlots.h"
#include "domain/SliceEdits.h"
#include "dsp/SampleBuffer.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/SettingPopup.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/interop/sp16/StockDisk.h"

#include "../services/LibraryTestAudio.h"
#include "unit/app/StickPlatform.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace sl = domain::slice;
using hal::Control;
using Kind = hal::ControlEvent::Kind;

namespace
{
constexpr int kFrames = 44100;
constexpr int kQuarter = kFrames / 4;

struct Bench
{
    bool booted = false; // from a stick
    libtest::TempDir folder {"chop-editor"};
    fs::path stick = booted ? folder / "stick" : fs::path {};
    fs::path data = booted ? stick / "data" / "driftos" : folder.dir();
    fs::path input = folder / "Take.wav";
    fs::path written = write();
    std::unique_ptr<hal::Platform> platform = booted ? usb() : nullptr;
    app::Document document {{.dataDir = data, .resume = false, .autosave = false, .bootUsbRoot = stick}};
    app::SampleHost samples {base::threads::ThreadMap {}, data, [this] { return document.bundle(); }, stick};
    app::EngineHost engine {2, 0, 44100};
    app::AppContext context = [this] {
        app::AppContext c;
        c.document = &document;
        c.samples = &samples;
        c.platform = platform.get();
        return c;
    }();
    app::GuiHost host {document.bus(), &engine, "", {}, context};
    gui::Shell& shell = host.shell();
    double now = 0;
    bool playing = false;
    int scene = 0;
    std::vector<float> heard; // the last preview's first channel
    int previews = 0;
    bool sounding = false;

    explicit Bench(bool fromStick = false) : booted(fromStick)
    {
        samples.attach(engine);
        document.bus().setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        document.bus().replaceProject(model::newProject());
        shell.state().reduceMotion = true;
        samples.preview().onPlay = [this](const dsp::SampleBuffer* b) {
            sounding = b != nullptr;
            if (b != nullptr)
            {
                ++previews;
                heard.resize(static_cast<std::size_t>(b->frames));
                dsp::readFrames(*b, 0, 0, static_cast<int>(b->frames), heard.data());
            }
            return true;
        };
        frame();
    }
    ~Bench()
    {
        document.bus().setApplyHook({});
        samples.preview().onPlay = {};
        samples.detach();
    }

    std::unique_ptr<hal::Platform> usb() const
    {
        fs::create_directories(stick);
        auto headless = hal::createPlatform({{"data_root", folder.dir().string()}});
        REQUIRE(headless.ok());
        return std::make_unique<StickPlatform>(std::move(headless.value()), std::vector {stick}, false);
    }

    // Four rising ramps of a quarter each: slice n of 4 starts at 0, and at its peak when it is reversed.
    fs::path write(int rate = 44100) const
    {
        platform::shared::WavWriter wav;
        REQUIRE(wav.open(input.string(), rate, 1, platform::shared::WavSampleFormat::Pcm16));
        std::vector<float> ramp(static_cast<std::size_t>(rate)); // one second
        for (std::size_t i = 0; i < ramp.size(); ++i)
            ramp[i] = 0.5f * static_cast<float>(i % kQuarter) / static_cast<float>(kQuarter);
        REQUIRE(wav.write(ramp));
        REQUIRE(wav.close());
        return input;
    }

    void frame()
    {
        std::vector<float> l(256), r(256);
        float* outs[] = {l.data(), r.data()};
        hal::AudioIO io;
        io.outputs = std::span<float* const>(outs, 2);
        io.frames = 256;
        engine.process(io);
        engine.collect();
        samples.frame();
        host.router().frame(++now);
        app::fillUiState(shell.state(), document.bus().project(), nullptr);
        shell.state().playing = playing;
        shell.state().scene = scene + 1;
        gui::DrawList dl;
        shell.frame(dl, now);
        screen.clear();
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text)
                screen.emplace_back(dl.textOf(cmd));
    }
    std::vector<std::string> screen; // every text of the last frame, the toast's too
    bool says(std::string_view part)
    {
        frame();
        return std::ranges::any_of(screen, [&](const auto& t) { return t.find(part) != std::string::npos; });
    }
    template <class F> bool wait(F ready, std::chrono::milliseconds longest = std::chrono::seconds(8))
    {
        const auto until = std::chrono::steady_clock::now() + longest;
        while (! ready() && std::chrono::steady_clock::now() < until)
        {
            frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ready();
    }

    void press(Control c) { host.control({Kind::Press, c, 100}, ++now); }
    void release(Control c) { host.control({Kind::Release, c}, ++now); }
    void hit(Control c) { press(c), release(c); }
    void turn(int n, Control c = Control::Selector) { host.control({Kind::Turn, c, static_cast<std::int16_t>(n)}, ++now); }
    void push() { hit(Control::SelectorPush); }
    void back() { hit(Control::Back); }
    void tap(float x, float y)
    {
        const auto px = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto py = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        host.control({Kind::Touch, Control::Screen, gui::touch::kDown, 0, 0, px, py}, now += 500);
        host.control({Kind::Touch, Control::Screen, gui::touch::kUp, 0, 0, px, py}, now += 40);
    }
    enum Tool { Cut, Split, Merge, Mark, Zero, Listen, Stop, ToPad, Edit };
    void tool(Tool n) { tap(90 + 137.5f * static_cast<float>(n), 590); }

    // What the open popup alone says, in the order it draws it: the title first.
    struct Word
    {
        float x, y;
        std::string text;
        bool operator== (const Word&) const = default;
    };
    std::vector<Word> popup()
    {
        frame();
        std::vector<Word> out;
        gui::DrawList dl;
        gui::FocusState focus;
        const gui::TextMeasure measure = letters <= 0 ? gui::TextMeasure {} : [this](gui::TextStyleId, std::string_view text) {
            return letters * static_cast<float>(text.size());
        };
        const gui::UiContext ctx {gui::theme::palette(), measure, now, focus};
        if (auto* top = shell.topPopup())
            top->build(dl, ctx);
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text)
                out.push_back({cmd.rect.x, cmd.rect.y, std::string(dl.textOf(cmd))});
        return out;
    }
    float letters = 0; // how wide the popup takes a letter to be, 0 = it cannot tell
    std::string title()
    {
        const auto words = popup();
        return words.empty() ? "" : words.front().text;
    }
    bool shows(std::string_view part)
    {
        return std::ranges::any_of(popup(), [&](const auto& w) { return w.text.find(part) != std::string::npos; });
    }
    enum class Page { None, Other, Question, Settings, Slices, Slice, Waveform };
    Page page()
    {
        auto* top = shell.topPopup();
        if (top == nullptr)
            return Page::None;
        if (dynamic_cast<gui::SettingPopup*>(top) != nullptr)
            return Page::Settings;
        if (top->kind() == gui::PopupSpec::Kind::Message)
            return Page::Question;
        if (shows("SLICE ") && shows("PADS "))
            return Page::Waveform;
        const auto name = title();
        return name.find("EDIT SLICES") != std::string::npos  ? Page::Slices
               : name.find("EDIT SLICE") != std::string::npos ? Page::Slice
                                                              : Page::Other;
    }
    // The row under the selector, its label and what it shows on the right, as one line.
    std::string row()
    {
        auto* top = shell.topPopup();
        if (top == nullptr)
            return {};
        int at = -1;
        if (const auto* list = dynamic_cast<gui::ListPopup*>(top))
            at = list->focusedItem() - list->firstVisibleRow();
        else if (const auto* setting = dynamic_cast<gui::SettingPopup*>(top))
            at = setting->focusedRow();
        if (at < 0)
            return {};
        const float y = top->bounds().y + 48 + 44 * static_cast<float>(at);
        std::string out;
        for (const auto& w : popup())
            if (w.y >= y && w.y < y + 44)
                out += (out.empty() ? "" : " ") + w.text;
        for (auto gap = out.find("  "); gap != std::string::npos; gap = out.find("  "))
            out.erase(gap, 1);
        return out;
    }
    // Puts the selector on the first row that starts with `label`; its whole line, or "" when there is none.
    std::string find(std::string_view label)
    {
        turn(-9999);
        for (std::string last; row() != last; turn(1))
        {
            last = row();
            if (last.starts_with(label))
                return last;
        }
        return {};
    }
    void choose(std::string_view label)
    {
        CAPTURE(label);
        REQUIRE_FALSE(find(label).empty());
        push();
    }
    void type(std::string_view text)
    {
        REQUIRE(shell.typeText(text));
        REQUIRE(shell.textKey(gui::TextKey::Return));
    }
    void accept() { turn(1), push(); } // a question's second button

    model::Track& edited(int track) // a set-up change, outside the undo history
    {
        next = std::make_unique<model::Project>(document.bus().project());
        return next->scenes[0].tracks[static_cast<std::size_t>(track)];
    }
    std::unique_ptr<model::Project> next;
    void commit() { document.bus().replaceProject(std::move(next)); }
    const model::Track& track(int t) { return document.bus().project().scenes[0].tracks[static_cast<std::size_t>(t)]; }
    std::vector<std::int64_t> starts(int t)
    {
        const auto pts = sl::slicePoints(track(t).slices, track(t).playback.length);
        std::vector<std::int64_t> out;
        for (int i = 0; i < pts.count; ++i)
            out.push_back(pts.start(i));
        return out;
    }

    bool ready(int t = 0, int at = 0)
    {
        const base::SceneIndex s {at};
        const base::TrackIndex track {t};
        return wait([&] { return samples.tracks().current(s, track) != nullptr && ! samples.tracks().loading(s, track); });
    }
    // OPEN IN CHOP on SLICE, up to the editor or its question; then GO ON.
    void openSlices(int slice = 0, int t = 0)
    {
        REQUIRE(ready(t, scene));
        REQUIRE(shell.command({"slice.process", t, slice}));
        REQUIRE(wait([&] { return page() == Page::Slices || shows("START AGAIN"); }));
    }
    void goOn()
    {
        openSlices();
        REQUIRE(page() == Page::Question);
        push();
        REQUIRE(page() == Page::Slices);
    }
    std::string question() // its words in one line: they may be broken anywhere
    {
        std::string out;
        for (const auto& word : popup())
            out += word.text + " ";
        return out;
    }
    // CHOP IN PLACE or EXPORT ALL (AFTER EXPORT is LOAD TO TRACK), to the end.
    void place(std::string_view row = "CHOP IN PLACE")
    {
        const auto old = document.bus().history().state();
        choose(row);
        if (row == "EXPORT ALL")
            push();
        REQUIRE(page() == Page::Question);
        accept();
        REQUIRE(wait([&] { return document.bus().history().state() != old && ! shell.blocksNavigation(); }));
    }

    // The editor on the file with these cuts, as a track's slices open it.
    void open(app::AppContext::ChopCuts cuts = std::vector {0.0, 0.25, 0.5, 0.75})
    {
        REQUIRE(host.context().openChopAt(input, std::move(cuts)));
        REQUIRE(wait([&] { return page() == Page::Slices; }));
    }
    void loadOnTrack() // the file on track 1 in four slices
    {
        open();
        choose("CHOP IN PLACE");
        accept();
        REQUIRE(wait([&] { return samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0}) != nullptr; }));
        REQUIRE(wait([&] { return ! shell.blocksNavigation(); }));
        hit(Control::Home);
        REQUIRE(page() == Page::None);
    }
    void set(int slice, std::string_view label, std::string_view text = {})
    {
        choose("00" + std::to_string(slice) + " ");
        REQUIRE(page() == Page::Slice);
        choose(label);
        if (! text.empty())
            type(text);
        back();
        REQUIRE(page() == Page::Slices);
    }
    std::string on(int slice, std::string_view label) // a slice's row, the editor left on its list
    {
        choose("00" + std::to_string(slice) + " ");
        const auto line = find(label);
        back();
        return line;
    }
    fs::path chops(std::string_view file) const { return folder.dir() / "Samples" / "Take chops" / file; }
};
using Page = Bench::Page;

// Cancel through the real progress popup before FILES queues the export on its private worker.
// Holding SampleHost's decode workers cannot prevent the export from finishing first.
struct CancelExport final : gui::ScreenHost
{
    explicit CancelExport(gui::Shell& host) : shell(host) {}
    gui::Shell& shell;
    bool cancelled = false;
    gui::Progress* showProgress(gui::ProgressRequest request) override
    {
        auto* popup = shell.showProgress(std::move(request));
        REQUIRE(popup);
        popup->cancel();
        cancelled = popup->closed;
        return nullptr; // no live popup after cancellation
    }
    using gui::ScreenHost::showToast;
    bool open(std::string_view id) override { return shell.open(id); }
    void back() override { shell.back(); }
    void home() override { shell.home(); }
    void selectTrack(int n) override { shell.selectTrack(n); }
    void bindStrip(const gui::StripSpec* strip) override { shell.bindStrip(strip); }
    void showToast(std::string_view text) override { shell.showToast(text); }
    void dragColumn(int n) override { shell.dragColumn(n); }
    bool command(const gui::UiCommand& cmd) override { return shell.command(cmd); }
    const void* view(std::string_view name) const override { return shell.view(name); }
    gui::UiState& state() override { return shell.state(); }
    const gui::EngineFeeds& feeds() const override { return shell.feeds(); }
    gui::ParamSource& values() override { return shell.values(); }
    const gui::ScreenSpec& current() const override { return shell.current(); }
};
} // namespace

TEST_CASE("CHOP keeps the slice edits when a dialog is cancelled or the slices are refused", "[chop][editor]")
{
    Bench b;
    b.open();
    b.set(1, "REVERSE");
    const auto step = GENERATE(as<std::string> {}, "refused", "name", "auto", "in place", "load");
    CAPTURE(step);
    if (step == "refused") // a slice of the file itself has no silence trimmed
    {
        b.set(1, "TRIM SILENCE");
        b.choose("CHOP IN PLACE");
        CHECK(b.says("Edits need an export: set AFTER EXPORT to LOAD TO TRACK"));
        b.choose("AFTER EXPORT");
        b.choose("CHOP IN PLACE"); // it is set: the export is what is missing
        CHECK(b.says("Edits need an export: use EXPORT ALL"));
    }
    else if (step == "name")
    {
        b.choose("EXPORT ALL");
        REQUIRE(b.title() == "EXPORT CHOPS");
        b.back();
    }
    else if (step == "auto")
    {
        b.choose("AUTO SLICE");
        REQUIRE(b.page() == Page::Question);
        b.push(); // CANCEL is the default
    }
    else if (step == "in place")
    {
        b.choose("CHOP IN PLACE");
        REQUIRE(b.page() == Page::Question);
        b.push();
    }
    else
    {
        // Edited slices reach the track as a new file, from here too.
        b.choose("AFTER EXPORT");
        CHECK(b.row().find("LOAD TO TRACK") != std::string::npos);
        b.choose("EXPORT ALL");
        b.push(); // the name as it is
        REQUIRE(b.page() == Page::Question);
        b.push();
    }
    REQUIRE(b.page() == Page::Slices);
    CHECK(b.on(1, "REVERSE") == "REVERSE ON");
    CHECK(b.on(2, "REVERSE") == "REVERSE OFF");
}

TEST_CASE("CHOP keeps the slice edits when an export fails or is cancelled", "[chop][editor]")
{
    Bench b;
    b.open();
    b.set(1, "REVERSE");
    const auto when = GENERATE(as<std::string> {}, "missing source", "before export", "after publication");
    CAPTURE(when);
    if (when == "missing source")
        fs::remove(b.input);
    b.choose("EXPORT ALL");
    CancelExport cancel(b.shell);
    if (when == "before export")
        b.host.context().host = &cancel;
    b.push();
    b.host.context().host = &b.shell;
    REQUIRE(b.document.fileEditInProgress());
    REQUIRE(cancel.cancelled == (when == "before export"));
    if (when == "after publication")
    {
        // Leave the completion queued until BACK so the progress popup still owns the input.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (! fs::exists(b.chops("Take 004.wav")) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(fs::exists(b.chops("Take 004.wav")));
        REQUIRE(b.shell.blocksNavigation());
        b.back();
    }
    REQUIRE(b.wait([&] { return ! b.document.fileEditInProgress() && ! b.shell.blocksNavigation(); }));
    REQUIRE(b.page() == Page::Slices);
    CHECK(b.on(1, "REVERSE") == "REVERSE ON");
    if (when == "after publication")
    {
        for (const auto* file : {"Take 001.wav", "Take 002.wav", "Take 003.wav", "Take 004.wav"})
        {
            const auto info = services::library::probeAudioFile(b.chops(file));
            REQUIRE(info);
            CHECK(info->frames == kQuarter);
        }
    }
    else
        CHECK_FALSE(fs::exists(b.chops("")));
}

TEST_CASE("CHOP asks before BACK discards slice edits, and a touch beside a list keeps them", "[chop][editor]")
{
    Bench b;
    b.open();
    SECTION("nothing done: BACK leaves at once")
    {
        b.back();
        CHECK(b.page() == Page::None);
    }
    SECTION("an edit: BACK asks, CANCEL keeps it")
    {
        b.set(1, "REVERSE");
        b.back();
        REQUIRE(b.page() == Page::Question);
        b.push();
        REQUIRE(b.page() == Page::Slices);
        CHECK(b.on(1, "REVERSE") == "REVERSE ON");
        b.back();
        b.accept();
        CHECK(b.page() == Page::None);
    }
    SECTION("the last slice's end")
    {
        b.set(4, "END FRAME", "44000");
        b.back();
        CHECK(b.page() == Page::Question);
    }
    SECTION("a touch beside the list")
    {
        b.set(1, "REVERSE");
        b.tap(1200, 700);
        REQUIRE(b.page() == Page::Slices);
        b.choose("001 ");
        b.tap(1200, 700);
        REQUIRE(b.page() == Page::Slice);
        CHECK(b.find("REVERSE") == "REVERSE ON");
    }
}

TEST_CASE("CHOP opened from BROWSE or FILES sends a slice to a pad and goes back to its settings", "[chop][editor]")
{
    Bench b;
    REQUIRE(b.host.context().openChop(b.input));
    b.choose("EQUAL PARTS");
    b.turn(-12); // of 16
    b.push();
    b.choose("ZERO SNAP");
    b.turn(-1);
    b.push();
    b.choose("EDIT SLICES");
    REQUIRE(b.wait([&] { return b.page() == Page::Slices; }));
    b.choose("WAVEFORM");
    REQUIRE(b.page() == Page::Waveform);
    b.tool(Bench::ToPad);
    REQUIRE(b.title() == "SLICE 1 TO PAD");
    b.hit(Control::Pad7);
    REQUIRE(b.wait([&] { return ! b.track(6).playback.sample.empty(); }));
    CHECK(b.track(6).playback.length == kQuarter);
    REQUIRE(b.wait([&] { return b.page() == Page::Waveform; }));
    b.back();
    REQUIRE(b.page() == Page::Slices);
    b.choose("AFTER EXPORT");
    b.back();
    REQUIRE(b.page() == Page::Settings);
    CHECK(b.row().starts_with("EDIT SLICES"));
    CHECK(b.find("AFTER EXPORT").starts_with("AFTER EXPORT LOAD TO TRACK")); // as it was set in the editor
    CHECK(b.find("EQUAL PARTS").starts_with("EQUAL PARTS 4"));
}

TEST_CASE("CHOP's export on the boot stick opens as a folder that can be changed", "[chop][files-ui]")
{
    Bench b {true};
    REQUIRE(b.host.context().openChop(b.input));
    b.choose("EXPORT TO SAMPLES");
    b.push(); // the name as it is
    REQUIRE(b.wait([&] { return b.shows("PARENT FOLDER"); }));
    const auto chops = b.stick / "PIONEER DJ SAMPLER" / "Samples" / "Take chops";
    REQUIRE(fs::exists(chops / "Take 001.wav"));
    b.choose("NEW FOLDER");
    b.type("Kept");
    CHECK(b.wait([&] { return fs::is_directory(chops / "Kept"); }));
    CHECK_FALSE(b.says("protected"));
}

TEST_CASE("CHOP starts from the tempo the track plays its sample at, so TIME STRETCH can follow the project", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.edited(0).playback.sourceBpm = 60.0;
    b.commit();
    REQUIRE(b.document.bus().project().settings.tempo == 120.0);
    b.open();
    b.set(1, "TIME STRETCH");
    CHECK(b.on(1, "TIME STRETCH").ends_with("ON"));
    b.choose("EXPORT ALL");
    b.push();
    REQUIRE(b.wait([&] { return fs::exists(b.chops("Take 004.wav")); }));
    CHECK(services::library::probeAudioFile(b.chops("Take 001.wav"))->frames == (kQuarter + 1) / 2); // 60 to 120 BPM
    CHECK(services::library::probeAudioFile(b.chops("Take 002.wav"))->frames == kQuarter);
}

TEST_CASE("CHOP cuts at the times that were typed, whatever CUT MODE was", "[chop][editor]")
{
    Bench b;
    REQUIRE(b.host.context().openChop(b.input));
    b.choose("ZERO SNAP");
    b.turn(-1);
    b.push();
    b.choose("MANUAL CUT TIMES");
    b.type("0.1,0.3");
    CHECK(b.find("CUT MODE").starts_with("CUT MODE MANUAL"));
    b.choose("EDIT SLICES");
    REQUIRE(b.wait([&] { return b.page() == Page::Slices; }));
    CHECK(b.find("002").starts_with("002 0.100 - 0.300 s"));
    CHECK(b.find("004").empty());
}

namespace
{
double sliceStep(Bench& b, int step)
{
    for (const auto& lock : b.document.bus().project().scenes[0].patterns[0].locks)
        if (lock.track == 0 && lock.step == step && lock.slot == model::LockSlot::Slice)
            return lock.value;
    return -1;
}
void setSliceStep(Bench& b, int step, double slice)
{
    const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, step};
    REQUIRE(b.document.bus().execute(
        std::make_unique<edit::SetStepLock>(at, model::LockSlot::Slice, edit::SetStepLock::Lock {slice})));
}
} // namespace

TEST_CASE("CHOP IN PLACE on the track that plays the file keeps its steps, colors and tempo on their cuts", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    auto& t = b.edited(0);
    t.playback.sourceBpm = 97.0;
    t.playback.stretch = model::StretchMode::MasterTempo;
    t.playback.loopStart = 100;
    t.slices.colours = {-1, 3, -1, 5};
    b.commit();
    setSliceStep(b, 0, 3);
    setSliceStep(b, 1, 1);
    const auto playback = b.track(0).playback;
    b.open();
    b.choose("WAVEFORM");
    b.tool(Bench::Split); // slice 1 in two: the others are one number up
    b.back();
    b.choose("CHOP IN PLACE");
    b.accept();
    REQUIRE(b.wait([&] { return b.starts(0).size() == 5; }));
    CHECK(sliceStep(b, 0) == 4);
    CHECK(sliceStep(b, 1) == 2);
    CHECK(b.track(0).slices.colours == std::vector<std::int64_t> {-1, -1, 3, -1, 5});
    CHECK(b.track(0).playback == playback);
    REQUIRE(b.document.bus().undo()); // the cuts and what followed them in one step
    CHECK(b.starts(0).size() == 4);
    CHECK(sliceStep(b, 0) == 3);
    CHECK(b.track(0).slices.colours == std::vector<std::int64_t> {-1, 3, -1, 5});
}

TEST_CASE("CHOP IN PLACE gives the track's slices the REVERSE, PITCH and GAIN they have in the editor", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    const auto playback = b.track(0).playback;
    b.open();
    b.set(2, "REVERSE");
    b.set(2, "PITCH", "-1.25");
    b.set(3, "GAIN", "-6.5");
    const auto place = [&] {
        const auto old = b.document.bus().history().state();
        b.choose("CHOP IN PLACE");
        REQUIRE(b.page() == Page::Question);
        b.accept();
        REQUIRE(b.wait([&] { return b.document.bus().history().state() != old && ! b.shell.blocksNavigation(); }));
    };
    place();
    const std::vector<model::SliceSound> sounds {{}, {.reverse = true, .pitchCents = -125}, {.levelTenths = -65}};
    CHECK(b.track(0).slices.sounds == sounds);
    CHECK(b.track(0).playback == playback); // the file itself still: nothing was rendered
    CHECK(b.on(2, "REVERSE") == "REVERSE ON");
    b.set(2, "REVERSE"); // what is turned off here goes from the track too
    b.set(2, "PITCH", "0");
    place();
    CHECK(b.track(0).slices.sounds == std::vector<model::SliceSound> {{}, {}, {.levelTenths = -65}});
    b.back();
    CHECK(b.page() == Page::None); // all of it is on the track: nothing to ask about
    REQUIRE(b.document.bus().undo());
    CHECK(b.track(0).slices.sounds == sounds);
}

TEST_CASE("CHOP IN PLACE refuses only what a slice cannot have of its own", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.open();
    const auto [row, text, refused] = GENERATE(table<const char*, const char*, bool>({
        {"GAIN", "12", false}, {"GAIN", "12.1", true}, {"GAIN", "-60", false}, {"PITCH", "24", false},
        {"PITCH", "-24", false}, {"FADE IN", "5", true}, {"FADE OUT", "5", true}, {"CHANNELS", "", true}}));
    CAPTURE(row, text);
    b.set(1, row, text);
    b.choose("CHOP IN PLACE");
    CHECK(b.says("Edits need an export") == refused);
    CHECK((b.page() == Page::Question) != refused);
}

TEST_CASE("CHOP IN PLACE says when the track's TIME STRETCH plays a slice's own sound another way", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    using enum model::StretchMode;
    const auto [stretch, row, text, note] = GENERATE(table<model::StretchMode, const char*, const char*, std::string>({
        {Off, "PITCH", "3", "PITCH changes a slice's speed too"}, {MasterTempo, "PITCH", "3", ""}, {MasterTempo, "PITCH", "12", ""},
        {MasterTempo, "PITCH", "12.5", "goes no further than 12 semitones"}, {TwoBand, "PITCH", "-24", "goes no further than 12 semitones"},
        {Grain, "PITCH", "3", "PITCH changes a slice's speed too"}, {Grain, "REVERSE", "", ""},
        {Resample, "PITCH", "3", "PITCH has no effect"}, {Off, "REVERSE", "", ""}, {Resample, "REVERSE", "", ""},
        {Wave, "REVERSE", "", "REVERSE has no effect"}, {Wave, "PITCH", "3", ""}, {Resample, "GAIN", "-6", ""}}));
    CAPTURE(static_cast<int>(stretch), row);
    b.edited(0).playback.stretch = stretch;
    b.commit();
    b.open();
    b.set(2, row, text);
    b.choose("CHOP IN PLACE");
    REQUIRE(b.page() == Page::Question);
    std::string question; // its lines may be broken anywhere
    for (const auto& word : b.popup())
        question += word.text + " ";
    CAPTURE(question);
    CHECK((question.find("TIME STRETCH") != std::string::npos) == ! note.empty());
    CHECK(question.find(note) != std::string::npos);
}

TEST_CASE("A slice's own sound on the track is in the editor, in its export, and never played twice", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    auto& t = b.edited(0);
    t.slices.sounds = {{}, {.reverse = true}, {.pitchCents = 300}, {.levelTenths = -60}};
    const auto sounds = t.slices.sounds;
    b.commit();
    app::AppContext::ChopCuts cuts {{0.0, 0.25, 0.5, 0.75}};
    cuts.sounds = sounds;
    const auto load = [&](std::string_view row) {
        const auto old = b.document.bus().history().state();
        if (row == "EXPORT ALL")
        {
            b.choose(row);
            b.push();
        }
        else
            b.choose(row);
        b.accept();
        REQUIRE(b.wait([&] { return b.document.bus().history().state() != old && ! b.shell.blocksNavigation(); }));
    };
    SECTION("LOAD TO TRACK has them in the audio")
    {
        b.open(cuts);
        b.choose("AFTER EXPORT");
        load("EXPORT ALL");
        CHECK(b.starts(0).size() == 4);
        CHECK(b.track(0).slices.sounds.empty());
        load("CHOP IN PLACE"); // the file again, whose slices play them themselves
        CHECK(b.track(0).slices.sounds == sounds);
    }
    SECTION("turned off in the editor, they are off on the track")
    {
        b.open(cuts);
        b.set(2, "REVERSE");
        load("CHOP IN PLACE");
        CHECK(b.track(0).slices.sounds == std::vector<model::SliceSound> {{}, {}, {.pitchCents = 300}, {.levelTenths = -60}});
    }
    SECTION("cut in two, both halves have it")
    {
        cuts.selected = 1;
        b.open(cuts);
        b.choose("WAVEFORM");
        b.tool(Bench::Split);
        b.back();
        load("CHOP IN PLACE");
        CHECK(b.track(0).slices.sounds == std::vector<model::SliceSound> {
            {}, {.reverse = true}, {.reverse = true}, {.pitchCents = 300}, {.levelTenths = -60}});
    }
    SECTION("changed on SLICE while the editor was closed: an untouched slice keeps the newer one")
    {
        b.open(cuts);
        b.set(4, "GAIN", "-3");
        b.hit(Control::Home);
        auto slices = b.track(0).slices;
        slices.sounds[0].pitchCents = -700;
        REQUIRE(b.document.bus().execute(edit::makeSetValue("SLICES", domain::sliceValue(0, 0), std::move(slices))));
        REQUIRE(b.host.context().openChopAt(b.input, cuts));
        b.push(); // GO ON
        REQUIRE(b.wait([&] { return b.page() == Page::Slices; }));
        load("CHOP IN PLACE");
        CHECK(b.track(0).slices.sounds == std::vector<model::SliceSound> {
            {.pitchCents = -700}, {.reverse = true}, {.pitchCents = 300}, {.levelTenths = -30}});
        CHECK(b.on(1, "PITCH") == "PITCH (semitones) -7"); // and the editor shows it from here on
    }
}

using Sounds = std::vector<model::SliceSound>;

TEST_CASE("CHOP opened on SLICE changes nothing on the track that was not changed in it", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    auto& slices = b.edited(0).slices;
    slices = {};
    slices.gridCount = 16; // GRID SLICE, no cut moved
    slices.colours = {-1, 3};
    slices.sounds = {{}, {.reverse = true, .pitchCents = 312, .levelTenths = -65}};
    slices.sounds[1].unknown.fields.push_back({99, {std::byte {1}}}); // from a later version
    const auto was = slices;
    b.commit();
    b.openSlices();
    const auto state = b.document.bus().history().state();
    b.choose("CHOP IN PLACE");
    CHECK(b.page() == Page::Slices); // nothing to ask
    CHECK(b.says("Track 1 has these slices already"));
    CHECK(b.document.bus().history().state() == state);
    CHECK(b.track(0).slices == was);

    b.set(3, "GAIN", "-3"); // the grid is still an even one, and slice 2 has all it had
    b.place();
    auto now = was;
    now.sounds.push_back({.levelTenths = -30});
    CHECK(b.track(0).slices == now);
    REQUIRE(b.document.bus().undo());
    CHECK(b.track(0).slices == was);
}

TEST_CASE("CHOP leaves the track's cuts on their frames whatever the file's rate is", "[chop][editor]")
{
    const int rate = GENERATE(48000, 96000, 32000);
    CAPTURE(rate);
    Bench b;
    b.input = b.folder / "Other.wav";
    b.write(rate);
    b.open();
    b.choose("CHOP IN PLACE");
    b.accept();
    REQUIRE(b.ready());
    REQUIRE(b.wait([&] { return ! b.shell.blocksNavigation(); }));
    b.hit(Control::Home);
    auto& slices = b.edited(0).slices;
    slices = {};
    slices.gridCount = 8;
    slices.grids = {1, 5000, 2, 10003, 3, 15001, 4, 20002, 5, 25007, 6, 30011, 7, 35013};
    b.commit();
    const auto starts = b.starts(0);
    for (const char* gain : {"-1", "-2", "-3"}) // each is a round trip that writes
    {
        b.openSlices();
        b.set(4, "GAIN", gain);
        b.place();
        b.hit(Control::Home);
        CHECK(b.starts(0) == starts);
    }
    b.openSlices(1);
    b.choose("WAVEFORM");
    b.tool(Bench::Split);
    b.back();
    b.place();
    auto now = b.starts(0);
    REQUIRE(now.size() == 9);
    now.erase(now.begin() + 2); // the new one
    CHECK(now == starts);
}

TEST_CASE("CHOP goes on with what SLICE or UNDO made of the slices it did not change", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    auto& bus = b.document.bus();
    b.edited(0).slices.sounds = {{}, {.reverse = true}, {.pitchCents = 300}};
    b.commit();
    b.openSlices();
    const bool exported = GENERATE(false, true); // the audio has them, then the slices have none
    CAPTURE(exported);
    if (exported)
        b.choose("AFTER EXPORT");
    const auto place = [&] { b.place(exported ? "EXPORT ALL" : "CHOP IN PLACE"); };
    const auto expect = [&](const Sounds& sounds) { CHECK(b.track(0).slices.sounds == (exported ? Sounds {} : sounds)); };
    SECTION("turned off here, it stays off whatever else changed there")
    {
        b.set(2, "REVERSE");
        b.hit(Control::Home);
        const bool cut = GENERATE(false, true);
        CAPTURE(cut);
        REQUIRE((cut ? sl::movePoint(bus, 0, 0, 3, 33000, kFrames) : sl::setSliceLevel(bus, 0, 0, 3, -30, kFrames)));
        b.openSlices();
        b.push(); // GO ON
        CHECK(b.on(2, "REVERSE") == "REVERSE OFF");
        CHECK(b.on(4, "GAIN") == (cut ? "GAIN (dB) 0" : "GAIN (dB) -3"));
        place();
        expect(cut ? Sounds {{}, {}, {.pitchCents = 300}} : Sounds {{}, {}, {.pitchCents = 300}, {.levelTenths = -30}});
    }
    SECTION("not touched here, it is what SLICE made of it")
    {
        b.set(4, "GAIN", "-3");
        b.hit(Control::Home);
        REQUIRE(sl::setSliceReverse(bus, 0, 0, 1, false, kFrames));
        REQUIRE(sl::setSlicePitch(bus, 0, 0, 2, 700, kFrames));
        b.openSlices();
        b.push();
        CHECK(b.on(2, "REVERSE") == "REVERSE OFF");
        CHECK(b.on(3, "PITCH") == "PITCH (semitones) +7");
        CHECK(b.on(4, "GAIN") == "GAIN (dB) -3");
        place();
        expect({{}, {}, {.pitchCents = 700}, {.levelTenths = -30}});
    }
    SECTION("each half of a slice cut in two here")
    {
        b.hit(Control::Home);
        b.openSlices(1);
        b.choose("WAVEFORM");
        b.tool(Bench::Split);
        b.hit(Control::Home);
        REQUIRE(sl::setSliceReverse(bus, 0, 0, 1, false, kFrames));
        REQUIRE(sl::setSliceLevel(bus, 0, 0, 1, -60, kFrames));
        b.openSlices();
        b.push();
        if (exported)
            b.choose("AFTER EXPORT");
        place();
        expect({{}, {.levelTenths = -60}, {.levelTenths = -60}, {.pitchCents = 300}});
    }
    SECTION("UNDO of what was placed shows in the editor before it is placed again")
    {
        if (exported)
            return;
        b.set(2, "REVERSE");
        b.set(1, "PITCH", "5");
        place();
        CHECK(b.track(0).slices.sounds == Sounds {{.pitchCents = 500}, {}, {.pitchCents = 300}});
        b.set(4, "GAIN", "-1");
        b.hit(Control::Home);
        REQUIRE(bus.undo());
        b.openSlices();
        b.push();
        CHECK(b.on(1, "PITCH") == "PITCH (semitones) 0");
        CHECK(b.on(2, "REVERSE") == "REVERSE ON");
        place();
        CHECK(b.track(0).slices.sounds == Sounds {{}, {.reverse = true}, {.pitchCents = 300}, {.levelTenths = -10}});
    }
    SECTION("nothing is left to ask about when only the track changed")
    {
        b.set(4, "GAIN", "-3");
        place();
        REQUIRE((exported || sl::setSlicePitch(bus, 0, 0, 2, 700, kFrames)));
        b.set(1, "LISTEN");
        b.back();
        CHECK(b.page() == Page::None);
    }
}

TEST_CASE("CHOP leaves steps, colors, sounds and cuts as SLICE or UNDO made them while it was closed", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    auto& bus = b.document.bus();
    b.edited(0).slices.sounds = {{}, {}, {.reverse = true}, {.levelTenths = -60}};
    b.commit();
    for (int i = 0; i < 4; ++i)
    {
        setSliceStep(b, i, i + 1);
        REQUIRE(sl::setSliceColour(bus, 0, 0, i, i + 3, kFrames));
    }
    b.openSlices();
    const auto how = GENERATE(as<std::string> {}, "moved later", "moved earlier", "moved a little", "joined", "added",
                              "placed and undone");
    CAPTURE(how);
    if (how == "placed and undone")
    {
        b.hit(Control::Home);
        b.openSlices(2);
        b.choose("WAVEFORM");
        b.tool(Bench::Split);
        b.back();
        b.place();
    }
    b.set(1, "GAIN", "-3");
    b.hit(Control::Home);
    REQUIRE((how == "moved later"     ? sl::movePoint(bus, 0, 0, 3, 3 * kQuarter + 500, kFrames)
             : how == "moved earlier" ? sl::movePoint(bus, 0, 0, 3, 3 * kQuarter - 4000, kFrames)
             : how == "moved a little" ? sl::movePoint(bus, 0, 0, 3, 3 * kQuarter + 30, kFrames)
             : how == "joined"        ? sl::deletePoint(bus, 0, 0, 1, kFrames)
             : how == "added"         ? sl::addPoint(bus, 0, 0, 5000, kFrames)
                                      : bus.undo()));
    const auto starts = b.starts(0);
    const auto before = b.track(0).slices;
    std::vector<double> steps;
    for (int i = 0; i < 4; ++i)
        steps.push_back(sliceStep(b, i));
    b.goOn();
    CHECK(b.on(1, "GAIN") == "GAIN (dB) -3");
    b.place();
    CHECK(b.starts(0) == starts);
    for (int i = 0; i < static_cast<int>(starts.size()); ++i)
    {
        CAPTURE(i);
        CHECK(sl::sliceColour(b.track(0).slices, i) == sl::sliceColour(before, i));
        auto sound = sl::sliceSound(before, i);
        if (i == 0)
            sound.levelTenths = -30;
        CHECK(sl::sliceSound(b.track(0).slices, i) == sound);
    }
    for (int i = 0; i < 4; ++i)
        CHECK(sliceStep(b, i) == steps[static_cast<std::size_t>(i)]);
}

namespace
{
// Four slices with a color and a step each, two with a sound, in the editor on slice `at` of them.
void openColored(Bench& b, int at = 0)
{
    b.loadOnTrack();
    auto& slices = b.edited(0).slices;
    slices.colours = {1, 2, 3, 4};
    slices.sounds = {{}, {}, {.reverse = true}, {.levelTenths = -60}};
    b.commit();
    for (int i = 0; i < 4; ++i)
        setSliceStep(b, i, i);
    b.openSlices(at);
}
// What the track plays: each slice's start, color and sound, and the slice of each of the four steps.
struct Played
{
    std::vector<std::int64_t> starts;
    std::vector<int> colors;
    Sounds sounds;
    std::vector<double> steps;
    bool operator== (const Played&) const = default;
};
Played played(Bench& b)
{
    Played p {b.starts(0), {}, {}, {}};
    for (int i = 0; i < static_cast<int>(p.starts.size()); ++i)
    {
        p.colors.push_back(sl::sliceColour(b.track(0).slices, i));
        p.sounds.push_back(sl::sliceSound(b.track(0).slices, i));
    }
    for (int i = 0; i < 4; ++i)
        p.steps.push_back(sliceStep(b, i));
    return p;
}
} // namespace

TEST_CASE("CHOP still asks about an edit after SLICE changed something else", "[chop][editor]")
{
    Bench b;
    openColored(b, 1);
    auto& bus = b.document.bus();
    const auto what = GENERATE(as<std::string> {}, "joined", "shortened", "an old value again", "nothing");
    CAPTURE(what);
    if (what == "joined")
    {
        b.choose("WAVEFORM");
        b.tool(Bench::Merge);
        b.back();
    }
    else if (what == "shortened")
        b.set(4, "END FRAME", "40000");
    else
        b.set(1, "GAIN", "-3");
    b.hit(Control::Home);
    REQUIRE((what == "an old value again" ? sl::setSliceReverse(bus, 0, 0, 2, false, kFrames)
                                          : sl::setSliceLevel(bus, 0, 0, 2, -120, kFrames)));
    b.goOn();
    if (what == "an old value again")
        b.set(3, "REVERSE"); // as it was before SLICE
    if (what == "an old value again" || what == "nothing")
        b.set(1, "GAIN", "0");
    b.back();
    CHECK(b.page() == (what == "nothing" ? Page::None : Page::Question));
}

TEST_CASE("CHOP leaves what follows the last slice's end as SLICE made it", "[chop][editor]")
{
    Bench b;
    openColored(b);
    b.set(4, "END FRAME", "40000");
    b.place();
    REQUIRE(b.starts(0).size() == 5);
    CHECK_FALSE(b.find("005 ").empty()); // the list has it from now on
    b.set(1, "GAIN", "-3");
    b.hit(Control::Home);
    setSliceStep(b, 3, 4);
    auto& bus = b.document.bus();
    REQUIRE(sl::setSliceColour(bus, 0, 0, 4, 7, kFrames));
    const auto how = GENERATE(as<std::string> {}, "a sound", "moved earlier", "moved later", "joined", "added");
    CAPTURE(how);
    REQUIRE((how == "a sound"         ? sl::setSliceLevel(bus, 0, 0, 4, -120, kFrames)
             : how == "moved earlier" ? sl::movePoint(bus, 0, 0, 4, 38000, kFrames)
             : how == "moved later"   ? sl::movePoint(bus, 0, 0, 4, 42000, kFrames)
             : how == "joined"        ? sl::deletePoint(bus, 0, 0, 4, kFrames)
                                      : sl::addPoint(bus, 0, 0, 42000, kFrames)));
    auto expected = played(b);
    expected.sounds[0].levelTenths = -30;
    b.goOn();
    b.place();
    CHECK(played(b) == expected);
}

TEST_CASE("CHOP keeps every cut that was added on SLICE", "[chop][editor]")
{
    Bench b;
    openColored(b);
    auto& bus = b.document.bus();
    b.hit(Control::Home);
    REQUIRE(sl::movePoint(bus, 0, 0, 0, 4000, kFrames));
    b.openSlices();
    b.set(4, "GAIN", "-3");
    b.hit(Control::Home);
    REQUIRE(sl::addPoint(bus, 0, 0, GENERATE(1000, 2 * kQuarter + 300), kFrames)); // before the first, close to the third
    auto expected = played(b);
    expected.sounds.back().levelTenths = -30;
    b.goOn();
    CHECK(b.says("have changed"));
    b.place();
    CHECK(played(b) == expected);
}

TEST_CASE("CHOP says that the track has new cuts after the end it was given here", "[chop][editor]")
{
    Bench b;
    openColored(b);
    b.set(4, "END FRAME", "40000");
    b.hit(Control::Home);
    REQUIRE(sl::addPoint(b.document.bus(), 0, 0, 42000, kFrames));
    b.goOn();
    CHECK(b.says("have changed"));
    b.place(); // seen: the end is where CHOP has it
    CHECK(b.starts(0) == std::vector<std::int64_t> {0, kQuarter, 2 * kQuarter, 3 * kQuarter, 40000});
}

TEST_CASE("CHOP's cuts stay as the waveform showed them when it closes before ZERO SNAP has looked", "[chop][editor]")
{
    Bench b;
    openColored(b, 2);
    b.choose("WAVEFORM");
    b.tool(Bench::Merge); // slices 2 and 3 in one
    b.back();
    b.set(2, "START FRAME", "10600");
    b.choose("002 ");
    b.back();
    b.choose("WAVEFORM");
    b.tool(Bench::Split); // at 21837, close to the crossing at 22050
    const bool waits = GENERATE(true, false);
    CAPTURE(waits);
    const auto idle = [&] { b.wait([] { return false; }, std::chrono::milliseconds(200)); };
    if (waits)
        idle();
    b.back();
    CHECK_FALSE(b.find(waits ? "003 0.500 " : "003 0.495 ").empty());
    idle();
    b.place();
    CHECK(b.starts(0) == std::vector<std::int64_t> {0, 10600, waits ? 2 * kQuarter : 21837, 3 * kQuarter});
}

TEST_CASE("CHOP's slices stay who they are through an export and its UNDO", "[chop][editor]")
{
    const auto how = GENERATE(as<std::string> {}, "moved", "joined", "split", "moved and split", "joined and moved");
    CAPTURE(how);
    const auto after = [&](bool exported) {
        Bench b;
        openColored(b, how.starts_with("joined") ? 1 : 2);
        if (how.find("moved") != std::string::npos)
        {
            b.set(3, "START FRAME", "25000");
            b.choose(how == "joined and moved" ? "002 " : "003 ");
            b.back();
        }
        if (how != "moved")
        {
            b.choose("WAVEFORM");
            b.tool(how.starts_with("joined") ? Bench::Merge : Bench::Split);
            b.back();
        }
        if (exported)
        {
            b.choose("AFTER EXPORT");
            b.place("EXPORT ALL");
            REQUIRE(b.ready());
        }
        b.set(1, "GAIN", "-3");
        if (exported)
        {
            b.hit(Control::Home);
            REQUIRE(b.document.bus().undo());
            REQUIRE(b.ready());
            b.goOn();
        }
        b.place();
        return played(b);
    };
    CHECK(after(true) == after(false));
}

TEST_CASE("CHOP exports again what SLICE cut anew in its joined slices", "[chop][editor]")
{
    Bench b;
    openColored(b);
    b.choose("AFTER EXPORT");
    b.place("EXPORT ALL");
    REQUIRE(b.ready());
    b.set(1, "GAIN", "-3");
    const auto how = GENERATE(as<std::string> {}, "joined", "moved", "added");
    CAPTURE(how);
    auto& bus = b.document.bus();
    const auto frames = b.track(0).playback.length;
    REQUIRE((how == "joined"  ? sl::deletePoint(bus, 0, 0, 1, frames)
             : how == "moved" ? sl::movePoint(bus, 0, 0, 3, 36000, frames)
                              : sl::addPoint(bus, 0, 0, 5000, frames)));
    b.place("EXPORT ALL"); // the slices of the editor, as it shows them
    REQUIRE(b.ready());
    const auto now = played(b);
    CHECK(now.starts == std::vector<std::int64_t> {0, kQuarter, 2 * kQuarter, 3 * kQuarter});
    const int second = how == "joined" ? sl::sliceColour({}, 1) : 2; // joined, slice 2's own color was gone
    CHECK(now.colors == std::vector<int> {1, second, 3, 4});
    CHECK(now.steps == std::vector<double> {0, how == "joined" ? 0.0 : 1.0, 2, 3});
}

TEST_CASE("CHOP goes on with a project that was saved and opened again", "[chop][editor]")
{
    Bench b;
    REQUIRE(b.document.saveAs(b.document.projectsDir() / "Song.sixteen"));
    openColored(b);
    b.set(3, "REVERSE"); // off
    b.hit(Control::Home);
    REQUIRE(sl::setSliceLevel(b.document.bus(), 0, 0, 1, -120, kFrames));
    b.edited(0);
    b.commit(); // opened again, with what SLICE changed
    b.goOn();
    CHECK(b.on(2, "GAIN") == "GAIN (dB) -12");
    b.place();
    CHECK(b.track(0).slices.sounds == Sounds {{}, {.levelTenths = -120}, {}, {.levelTenths = -60}});
}

TEST_CASE("CHOP's selected slice stays the same one when SLICE moves its cut", "[chop][editor]")
{
    Bench b;
    openColored(b);
    b.hit(Control::Home);
    REQUIRE(sl::movePoint(b.document.bus(), 0, 0, 3, 23050, kFrames));
    b.openSlices();
    b.set(3, "GAIN", "-9");
    REQUIRE(b.row().starts_with("003 "));
    REQUIRE(sl::movePoint(b.document.bus(), 0, 0, 2, 12000, kFrames)); // slice 4 starts nearer to where it was
    b.choose("CHOP IN PLACE");
    CHECK(b.says("have changed"));
    CHECK(b.row().starts_with("003 "));
    CHECK(b.row().find("-9 dB") != std::string::npos);
}

TEST_CASE("CHOP shows its slices again when the track's changed under its open pages", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.openSlices();
    b.set(1, "GAIN", "-3");
    REQUIRE(sl::deletePoint(b.document.bus(), 0, 0, 1, kFrames));
    b.choose(GENERATE(as<std::string> {}, "CHOP IN PLACE", "EXPORT ALL"));
    CHECK(b.page() == Page::Slices);
    CHECK(b.says("have changed"));
    CHECK(b.find("004 ").empty());
    b.place(); // now it has been seen
    CHECK(b.starts(0) == std::vector<std::int64_t> {0, 2 * kQuarter, 3 * kQuarter});
}

TEST_CASE("CHOP knows its track again when UNDO takes its export back or the project is opened again", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.edited(0).slices.sounds = {{}, {}, {.reverse = true}};
    b.next->scenes[1].tracks[0] = b.next->scenes[0].tracks[0];
    b.commit();
    setSliceStep(b, 0, 3);
    b.openSlices();
    b.set(3, "REVERSE"); // off
    const bool exported = GENERATE(true, false);
    CAPTURE(exported);
    if (exported)
    {
        b.choose("AFTER EXPORT");
        b.place("EXPORT ALL");
        CHECK(b.track(0).slices.sounds.empty());
        b.set(1, "GAIN", "-3");
        b.hit(Control::Home);
        REQUIRE(b.document.bus().undo());
    }
    else
    {
        b.hit(Control::Home);
        b.edited(0);
        b.commit();
    }
    REQUIRE(b.ready());
    REQUIRE(b.ready(0, 1));
    const auto second = b.document.bus().project().scenes[1].tracks[0].slices;
    b.scene = 1; // the song has gone on
    b.openSlices();
    CHECK(b.shows("scene 1"));
    b.push();
    CHECK(b.on(3, "REVERSE") == "REVERSE OFF");
    SECTION("CHOP IN PLACE")
    {
        b.place();
        CHECK(b.track(0).slices.sounds == (exported ? Sounds {{.levelTenths = -30}} : Sounds {}));
    }
    SECTION("LOAD TO TRACK")
    {
        if (! exported)
            b.choose("AFTER EXPORT");
        b.place("EXPORT ALL");
        CHECK(b.track(0).slices.sounds.empty());
        if (exported)
        {
            REQUIRE(b.document.bus().undo()); // and once more
            REQUIRE(b.ready());
            b.place();
            CHECK(b.track(0).slices.sounds == Sounds {{.levelTenths = -30}});
        }
    }
    CHECK(sliceStep(b, 0) == 3);
    CHECK(b.document.bus().project().scenes[1].tracks[0].slices == second);
}

TEST_CASE("CHOP leaves a cut on its frame when only a sound changed on the track", "[chop][editor]")
{
    Bench b;
    b.input = b.folder / "Other.wav";
    b.write(96000); // two frames and more of the file are one of the track
    b.open();
    b.set(2, "END FRAME", "50001");
    b.place();
    REQUIRE(b.ready());
    REQUIRE(sl::setSliceReverse(b.document.bus(), 0, 0, 0, true, b.track(0).playback.length));
    const auto starts = b.starts(0);
    b.set(4, "GAIN", "-3");
    b.place(); // no "have changed"
    CHECK(b.on(2, "END FRAME").ends_with(" 50001"));
    CHECK(b.on(1, "REVERSE") == "REVERSE ON");
    CHECK(b.starts(0) == starts);
}

TEST_CASE("CHOP keeps a sound that SLICE gave the joined slices", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.openSlices();
    b.set(1, "REVERSE");
    b.choose("AFTER EXPORT");
    b.place("EXPORT ALL");
    CHECK(b.track(0).slices.sounds.empty());
    b.set(3, "GAIN", "-3");
    REQUIRE(b.ready());
    for (const int slice : {0, 1})
        REQUIRE(sl::setSliceLevel(b.document.bus(), 0, 0, slice, -60, kFrames));
    const bool again = GENERATE(true, false);
    CAPTURE(again);
    b.place(again ? "EXPORT ALL" : "CHOP IN PLACE");
    if (again) // slice 1 is reversed in the audio, slice 3 has its GAIN there
    {
        CHECK(b.track(0).slices.sounds == Sounds {{.levelTenths = -60}, {.levelTenths = -60}});
        b.set(4, "GAIN", "-1");
        REQUIRE(b.ready());
        b.place("EXPORT ALL"); // and once more
        CHECK(b.track(0).slices.sounds == Sounds {{.levelTenths = -60}, {.levelTenths = -60}});
    }
    else
        CHECK(b.track(0).slices.sounds == Sounds {{.reverse = true, .levelTenths = -60}, {.levelTenths = -60}, {.levelTenths = -30}});
}

TEST_CASE("CHOP stays with the scene its slices came from when the song goes on to another", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.edited(0).slices.sounds = {{.reverse = true}};
    auto& scenes = b.next->scenes;
    scenes[1].tracks[0] = scenes[0].tracks[0]; // the same file in other slices
    auto& other = scenes[1].tracks[0].slices;
    other = {};
    other.gridCount = 2;
    other.sounds = {{}, {.pitchCents = 700}};
    b.commit();
    REQUIRE((b.ready(0, 0) && b.ready(0, 1)));
    const auto second = [&] { return b.document.bus().project().scenes[1]; };
    const auto was = second();
    const auto when = GENERATE(as<std::string> {}, "question", "reading", "open", "placing");
    CAPTURE(when);
    b.openSlices();
    if (when == "question" || when == "reading")
    {
        b.set(3, "GAIN", "-6");
        b.hit(Control::Home);
        b.openSlices();
        REQUIRE(b.page() == Page::Question);
        if (when == "question")
            b.scene = 1, b.frame();
        b.turn(-1), b.push(); // START AGAIN
        b.scene = 1;
        REQUIRE(b.wait([&] { return b.page() == Page::Slices; }));
    }
    CHECK(b.on(1, "REVERSE") == "REVERSE ON");
    CHECK_FALSE(b.find("004 ").empty());
    b.set(2, "GAIN", "-3");
    if (when == "open")
        b.scene = 1, b.frame();
    b.choose("CHOP IN PLACE");
    CHECK(b.question().find("Scene 1 ") != std::string::npos);
    b.scene = 1;
    const auto old = b.document.bus().history().state();
    b.accept();
    REQUIRE(b.wait([&] { return b.document.bus().history().state() != old && ! b.shell.blocksNavigation(); }));
    CHECK(b.track(0).slices.sounds == Sounds {{.reverse = true}, {.levelTenths = -30}});
    CHECK(second() == was);

    // Another track's edits of the file say whose they are.
    b.set(2, "GAIN", "-4");
    b.hit(Control::Home);
    b.openSlices();
    REQUIRE(b.page() == Page::Question);
    CHECK(b.question().find("for track 1 in scene 1") != std::string::npos);
}

TEST_CASE("CHOP does not take another project's track for the one its slices came from", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.openSlices();
    b.set(2, "GAIN", "-3");
    b.hit(Control::Home);
    b.edited(0).slices.sounds = {{.pitchCents = 500}, {}, {.reverse = true}};
    b.commit(); // another one, with the same file on the track
    b.openSlices();
    b.push(); // GO ON
    CHECK(b.on(3, "REVERSE") == "REVERSE OFF"); // not read into the edits of the first …
    b.place();                                  // … and not lost: the editor never showed them
    CHECK(b.track(0).slices.sounds == Sounds {{.pitchCents = 500}, {.levelTenths = -30}, {.reverse = true}});
}

TEST_CASE("CHOP's TIME STRETCH TO PROJECT BPM goes along with the project's tempo", "[chop][editor]")
{
    Bench b;
    const auto tempo = [&](double bpm) {
        REQUIRE(b.document.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), bpm)));
        b.frame();
    };
    tempo(125);
    b.loadOnTrack();
    b.edited(0).playback.sourceBpm = 100;
    b.commit();
    b.openSlices();
    b.set(1, "TIME STRETCH");
    CHECK(b.find("001").ends_with("TIME x0.8"));
    b.hit(Control::Home);
    for (const auto& [bpm, edits] : {std::pair {80.0, "TIME x1.25"}, {100.0, "s"}, {50.0, "TIME x2"}}) // 100: as the file is
    {
        CAPTURE(bpm);
        tempo(bpm);
        b.openSlices();
        b.push(); // GO ON
        CHECK(b.on(1, "TIME STRETCH").ends_with("ON"));
        CHECK(b.find("001").ends_with(edits));
        b.hit(Control::Home);
    }
    b.openSlices();
    b.push();
    b.choose("AFTER EXPORT");
    b.place("EXPORT ALL");
    CHECK(std::abs(b.track(0).playback.length - (kFrames + kQuarter)) < 8); // slice 1 at 50 BPM is twice as long
}

TEST_CASE("CHOP says when LOAD TO TRACK plays its slices as the track does not", "[chop][editor]")
{
    using enum model::StretchMode;
    const auto [stretch, note] = GENERATE(table<model::StretchMode, std::string>({
        {Off, "TIME STRETCH is OFF"}, {Resample, "TIME STRETCH is RESAMPLE"}, {Grain, "TIME STRETCH is GRAIN"}, {MasterTempo, ""}}));
    CAPTURE(note);
    Bench b;
    b.loadOnTrack();
    b.edited(0).playback.stretch = stretch;
    b.next->scenes[0].tracks[0].slices.sounds = {{}, {.pitchCents = 1200}};
    const bool here = GENERATE(false, true); // the track's slices have no PITCH to play another way
    if (here)
        b.next->scenes[0].tracks[0].slices.sounds.clear();
    b.commit();
    b.openSlices();
    if (here)
        b.set(2, "PITCH", "12");
    b.choose("AFTER EXPORT");
    b.choose("EXPORT ALL");
    b.push();
    REQUIRE(b.page() == Page::Question);
    const auto question = b.question();
    CAPTURE(question);
    if (here)
    {
        CHECK(question.find("TIME STRETCH") == std::string::npos);
        return;
    }
    CHECK((question.find("as you hear it in CHOP") != std::string::npos) == ! note.empty());
    CHECK(question.find(note) != std::string::npos);
}

TEST_CASE("CHOP opened from BROWSE keeps the sounds of the track's slices that it never showed", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.edited(0).slices.sounds = {{}, {.reverse = true}, {.pitchCents = 300}};
    b.commit();
    b.open(); // the cuts alone, as from a file
    b.set(3, "PITCH", "5"); // the editor's own goes first
    const bool joined = GENERATE(false, true);
    CAPTURE(joined);
    if (joined)
        b.choose("AFTER EXPORT");
    for (int round = 0; round < 2; ++round)
    {
        CAPTURE(round);
        const auto old = b.track(0).playback.sample;
        const auto state = b.document.bus().history().state();
        b.choose(joined ? "EXPORT ALL" : "CHOP IN PLACE");
        if (joined)
            b.push();
        b.accept();
        REQUIRE(b.wait([&] {
            return (joined ? b.track(0).playback.sample != old : round == 1 || b.document.bus().history().state() != state) &&
                   ! b.shell.blocksNavigation();
        }));
        const std::vector<model::SliceSound> rendered {{}, {.reverse = true}}, own {{}, {.reverse = true}, {.pitchCents = 500}};
        CHECK(b.track(0).slices.sounds == (joined ? rendered : own));
    }
}

TEST_CASE("CHOP's joined slices keep the tempo, steps, colors and AREA of the track they came from", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    auto& t = b.edited(0);
    t.playback.sourceBpm = 97.0;
    t.playback.stretch = model::StretchMode::MasterTempo;
    t.playback.loopStart = 100;
    t.slices.colours = {-1, 3, -1, 5};
    b.commit();
    setSliceStep(b, 0, 3);
    const auto old = b.track(0).playback;
    b.open();
    b.set(1, "REVERSE");
    b.choose("WAVEFORM");
    b.tool(Bench::Split);
    b.back();
    b.choose("AFTER EXPORT");
    b.choose("EXPORT ALL");
    b.push();
    b.accept();
    REQUIRE(b.wait([&] { return b.track(0).playback.sample != old.sample; }));
    const auto& now = b.track(0);
    CHECK(b.starts(0) == std::vector<std::int64_t> {0, 5512, 11025, 22050, 33075});
    CHECK(now.playback.sourceBpm == 97.0);
    CHECK(now.playback.loopStart == 100);
    CHECK(now.slices.colours == std::vector<std::int64_t> {-1, -1, 3, -1, 5});
    CHECK(sliceStep(b, 0) == 4);
    // Any other track that loads the joined file finds its tempo beside it.
    const auto bytes = base::os::readFile(b.chops("Take_chain.wav.dat").string(), 4096);
    REQUIRE(bytes);
    CHECK(services::interop::sp16::parseWavDat(bytes.value()).value().bpm == 97.0);
}

TEST_CASE("CHOP's joined slices keep the track's tempo when their length changes too", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    auto& t = b.edited(0);
    t.playback.sourceBpm = 97.0;
    t.playback.stretch = model::StretchMode::MasterTempo;
    b.commit();
    b.open();
    b.set(1, "TRIM SILENCE");
    b.choose("AFTER EXPORT");
    b.choose("EXPORT ALL");
    b.push();
    b.accept();
    REQUIRE(b.wait([&] { return b.track(0).playback.length < kFrames; }));
    CHECK(b.track(0).playback.sourceBpm == 97.0);
    CHECK(b.track(0).playback.stretch == model::StretchMode::MasterTempo);
}

TEST_CASE("CHOP tells a joined file no tempo that is only a guess", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack(); // a second long: 120 BPM, if it is two beats
    const bool stretched = GENERATE(false, true); // … and this is how the track plays it
    b.edited(0).playback.stretch = stretched ? model::StretchMode::MasterTempo : model::StretchMode::Off;
    b.commit();
    const auto old = b.track(0).playback.sample;
    b.open();
    b.choose("AFTER EXPORT");
    b.choose("EXPORT ALL");
    b.push();
    b.accept();
    REQUIRE(b.wait([&] { return b.track(0).playback.sample != old; }));
    CHECK(fs::exists(b.chops("Take_chain.wav.dat")) == stretched);
}

TEST_CASE("CHOP's TO PAD refuses the pad whose sample is being cut", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.open();
    if (GENERATE(false, true)) // … and when it plays the slices as the editor joined them
    {
        const auto file = b.track(0).playback.sample;
        b.set(1, "REVERSE");
        b.choose("AFTER EXPORT");
        b.choose("EXPORT ALL");
        b.push();
        b.accept();
        REQUIRE(b.wait([&] { return b.track(0).playback.sample != file && ! b.shell.blocksNavigation(); }));
    }
    const auto old = b.track(0).playback;
    b.choose("WAVEFORM");
    b.tool(Bench::ToPad);
    REQUIRE(b.title() == "SLICE 1 TO PAD");
    b.hit(Control::Pad1);
    CHECK(b.says("already plays this sample"));
    CHECK(b.title() == "SLICE 1 TO PAD");
    b.wait([&] { return b.track(0).playback != old; });
    CHECK(b.track(0).playback == old);
}

TEST_CASE("CHOP goes back from a slice to the page it was opened on, with the same slice and zoom", "[chop][editor]")
{
    Bench b;
    b.open();
    b.choose("WAVEFORM");
    b.turn(2, Control::Knob1);
    b.turn(3); // zoom in
    const auto before = b.popup(); // the lines' numbers stand where the zoom puts them
    REQUIRE(b.shows("SLICE 3 / 4"));
    b.tool(Bench::Edit);
    REQUIRE(b.page() == Page::Slice);
    CHECK(b.find("START FRAME") == "START FRAME 22050");
    b.back();
    REQUIRE(b.page() == Page::Waveform);
    CHECK(b.popup() == before);
    b.back();
    REQUIRE(b.page() == Page::Slices);
    CHECK(b.row().starts_with("003 "));
    b.push();
    b.back();
    CHECK(b.page() == Page::Slices);
    CHECK(b.row().starts_with("003 "));
}

TEST_CASE("CHOP shows a slice's edits in the list and on the waveform, and stays on the row that was changed", "[chop][editor]")
{
    Bench b;
    b.open();
    b.choose("001 ");
    b.choose("REVERSE");
    CHECK(b.row() == "REVERSE ON");
    b.choose("PITCH");
    b.type("+12"); // a sign is a number too
    CHECK(b.row().ends_with("+12"));
    b.choose("GAIN");
    b.type("-6");
    b.back();
    CHECK(b.row() == "001 0.000 - 0.250 s REV +12 -6 dB");
    CHECK(b.find("002") == "002 0.250 - 0.500 s");
    b.choose("WAVEFORM");
    CHECK(b.shows("PADS 1-4     REV +12 -6 dB"));
    b.turn(1, Control::Knob1);
    CHECK(b.shows("SLICE 2 / 4     0.250 - 0.500 s     PADS 1-4"));
    CHECK_FALSE(b.shows("REV")); // too narrow here for more than a dot (no text can be measured)
    b.letters = 8;
    CHECK(std::ranges::count(b.popup(), "REV +12 -6 dB", &Bench::Word::text) == 1); // beside slice 1's number
}

TEST_CASE("CHOP stays open after an export and says what it wrote", "[chop][editor]")
{
    Bench b;
    b.open();
    b.set(1, "REVERSE");
    b.choose("001 ");
    b.choose("EXPORT THIS SLICE");
    b.push();
    REQUIRE(b.wait([&] { return b.says("exported"); }));
    CHECK(b.says("1 slice exported"));
    REQUIRE(b.page() == Page::Slice);
    CHECK(b.find("REVERSE") == "REVERSE ON");
    b.back();
    b.back(); // the only edited slice is in a file: nothing to ask about
    CHECK(b.page() == Page::None);
}

TEST_CASE("CHOP opens on the slice it is given, as that slice sounds on the track", "[chop][editor]")
{
    Bench b;
    app::AppContext::ChopCuts cuts {{0.0, 0.25, 0.25, 0.5, 0.75}}; // the third is no slice of its own
    cuts.selected = 3;
    cuts.sounds.resize(5);
    cuts.sounds[3] = {.reverse = true, .pitchCents = -150, .levelTenths = -65};
    b.open(cuts);
    CHECK(b.row() == "003 0.500 - 0.750 s REV -1.5 -6.5 dB");
    CHECK(b.find("004") == "004 0.750 - 1.000 s");
    b.back(); // nothing was edited here
    CHECK(b.page() == Page::None);
    b.open(); // none given: at the top of the list
    CHECK(b.row().starts_with("WAVEFORM"));
}

TEST_CASE("CHOP's pads play and select slices on every page, edits included", "[chop][editor]")
{
    Bench b;
    std::vector<double> cuts(20);
    for (std::size_t i = 0; i < cuts.size(); ++i)
        cuts[i] = static_cast<double>(i) / 20.0;
    b.open(cuts);
    const auto pad = [&](Control c) {
        const int before = b.previews;
        b.hit(c);
        return b.wait([&] { return b.previews > before; });
    };
    REQUIRE(pad(Control::Pad3));
    CHECK(b.row().starts_with("003 "));
    CHECK(b.heard.size() == kFrames / 20);
    CHECK(b.page() == Page::Slices);
    b.push(); // slice 3's page
    b.choose("REVERSE");
    REQUIRE(b.wait([&] { return b.previews == 2; })); // the change is heard at once
    CHECK(b.heard.front() > b.heard.back());
    REQUIRE(pad(Control::Pad2)); // the page turns to that slice, on the same row
    CHECK(b.title().ends_with("EDIT SLICE 2"));
    CHECK(b.row() == "REVERSE OFF");
    CHECK(b.heard.front() < b.heard.back());
    REQUIRE(pad(Control::Pad3));
    CHECK(b.row() == "REVERSE ON");
    CHECK(b.heard.front() > b.heard.back());
    b.back();
    CHECK(b.row().starts_with("003 "));
    b.turn(9999); // slice 20: the pads play 17 to 20
    REQUIRE(pad(Control::Pad1));
    CHECK(b.row().starts_with("017 "));
    const int previews = b.previews;
    b.hit(Control::Pad5); // no slice 21
    CHECK_FALSE(b.wait([&] { return b.previews > previews || ! b.row().starts_with("017 "); }));
    CHECK(b.shell.state().selectedTrack == 1);
}

TEST_CASE("CHOP leaves a playing pattern alone while a slice is changed", "[chop][editor]")
{
    Bench b;
    b.open();
    b.choose("001 ");
    b.playing = true;
    b.frame();
    b.choose("REVERSE");
    CHECK(b.row() == "REVERSE ON");
    CHECK_FALSE(b.wait([&] { return b.previews > 0; }));
    b.choose("LISTEN"); // asked for
    CHECK(b.wait([&] { return b.previews > 0; }));
}

TEST_CASE("CHOP's SOURCE BPM can be typed, and stretched slices keep to the project", "[chop][editor]")
{
    Bench b;
    b.open();
    b.set(1, "TIME STRETCH"); // the source is taken to be at the project's tempo until it is said
    CHECK(b.says("is the project tempo"));
    CHECK(b.on(1, "TIME STRETCH").ends_with("OFF"));
    b.set(1, "SOURCE BPM", "90");
    b.set(1, "TIME STRETCH");
    b.set(2, "SOURCE BPM", "60");
    CHECK(b.on(1, "TIME STRETCH").ends_with("ON"));
    CHECK(b.on(2, "SOURCE BPM") == "SOURCE BPM 60");
    CHECK(b.find("001").ends_with("TIME x0.5")); // 60 to 120
    CHECK(b.find("002") == "002 0.250 - 0.500 s");
}

TEST_CASE("CHOP's settings take the tempo the track plays, else the one written beside the file", "[chop][editor]")
{
    Bench b;
    const bool corrected = GENERATE(false, true);
    if (corrected)
    {
        b.loadOnTrack();
        b.edited(0).playback.sourceBpm = 88.0;
        b.commit();
    }
    const auto tag = services::interop::sp16::encodeWavDat({0, 97.0, kFrames});
    std::ofstream(b.folder / "Take.wav.dat", std::ios::binary)
        .write(reinterpret_cast<const char*>(tag.data()), static_cast<std::streamsize>(tag.size()));
    REQUIRE(b.host.context().openChop(b.input));
    b.wait([&] { return b.find("SOURCE / GRID BPM").find("97") != std::string::npos; });
    CHECK(b.find("SOURCE / GRID BPM").starts_with(corrected ? "SOURCE / GRID BPM 88 " : "SOURCE / GRID BPM 97 "));
}

TEST_CASE("CHOP asks again about a slice that was edited after its export", "[chop][editor]")
{
    Bench b;
    b.open();
    b.set(1, "REVERSE");
    b.set(2, "REVERSE");
    b.choose("001 ");
    b.choose("EXPORT THIS SLICE");
    b.push();
    REQUIRE(b.wait([&] { return b.says("exported"); }));
    b.back();
    b.back(); // slice 2 is in no file
    REQUIRE(b.page() == Page::Question);
    b.push();
    b.set(2, "REVERSE");
    b.back(); // nor is there anything left to lose
    CHECK(b.page() == Page::None);
}

TEST_CASE("CHOP follows the track's slices through a second LOAD TO TRACK, and keeps AREA", "[chop][editor]")
{
    Bench b;
    b.open({{0.0, 0.05, 0.1, 0.15, 0.2, 0.25, 0.3, 0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65, 0.7, 0.75, 0.8, 0.85, 0.9, 0.95}});
    b.choose("AFTER EXPORT");
    const auto load = [&] {
        const auto old = b.track(0).playback.sample;
        b.choose("EXPORT ALL");
        b.push();
        b.accept();
        REQUIRE(b.wait([&] { return b.track(0).playback.sample != old && ! b.shell.blocksNavigation(); }));
        REQUIRE(b.page() == Page::Slices);
    };
    load();
    REQUIRE(b.starts(0).size() == 20);
    setSliceStep(b, 0, 9); // slice 10, from 0.45 s
    const auto edit = [&](auto change) { // as the SLICE screen edits them
        auto slices = b.track(0).slices;
        change(slices);
        REQUIRE(b.document.bus().execute(edit::makeSetValue("SLICES", domain::sliceValue(0, 0), std::move(slices))));
    };
    edit([](auto& s) { s.windowOffset = 1; });
    // The joined file is another file with other lengths: only the editor knows which slice is which.
    b.set(1, "TRIM SILENCE");
    b.choose("003 ");
    b.choose("MERGE");
    load();
    CHECK(b.starts(0).size() == 19);
    CHECK(sliceStep(b, 0) == 8);
    CHECK(b.track(0).slices.windowOffset == 1);
}

TEST_CASE("CHOP's page fades out as it was, though its slice is gone", "[chop][editor]")
{
    Bench b;
    b.open();
    b.set(4, "CHANNELS");
    b.choose("004 ");
    b.shell.state().reduceMotion = false;
    b.find("MERGE");
    b.press(Control::SelectorPush); // its release would end the fade
    b.frame();
    CHECK(b.title().ends_with("EDIT SLICES"));
    CHECK(std::ranges::count(b.screen, "MONO") == 1); // slice 4's, on the page that closes
    CHECK_FALSE(b.shows("MONO"));                     // slice 3, which it joined, keeps its own sound
}

TEST_CASE("CHOP's waveform closes on its cross, not on a touch beside it", "[chop][editor]")
{
    Bench b;
    b.open();
    b.choose("WAVEFORM");
    auto r = b.shell.topPopup()->bounds();
    b.tap(r.x + r.w / 2, r.y - 10);
    CHECK(b.page() == Page::Waveform);
    b.tap(r.right() - 28, r.y + 24);
    CHECK(b.page() == Page::Slices);
    r = b.shell.topPopup()->bounds();
    b.choose("001 ");
    b.tap(r.right() - 28, r.y + 24); // the list pages' too
    CHECK(b.page() == Page::Slices);
}

TEST_CASE("CHOP says why it does not open while a file operation runs", "[chop][editor]")
{
    Bench b;
    REQUIRE(b.host.context().openChopAt(b.input, std::vector {0.0, 0.5})); // PREPARE SLICES runs
    CHECK_FALSE(b.host.context().openChopAt(b.input, std::vector {0.0, 0.5}));
    CHECK(b.says("still in progress"));
}

TEST_CASE("CHOP keeps slice edits that HOME or a screen key closed, for the next time its file is opened", "[chop][editor]")
{
    Bench b;
    const auto route = GENERATE(as<std::string> {}, "track", "browse", "files");
    CAPTURE(route);
    const auto open = [&] {
        if (route == "track")
            REQUIRE(b.host.context().openChopAt(b.input, std::vector {0.0, 0.25, 0.5, 0.75}));
        else if (route == "browse")
            REQUIRE(b.host.context().openChop(b.input));
        else
        {
            REQUIRE(b.shell.command({"system.files"}));
            b.choose("LIBRARY");
            REQUIRE(b.wait([&] { return ! b.shell.blocksNavigation(); }));
            b.choose("Take.wav");
            b.choose("OPEN IN CHOP");
        }
    };
    const auto start = [&] { // the editor on slices nobody changed
        if (route != "track")
        {
            REQUIRE(b.page() == Page::Settings);
            b.choose("EDIT SLICES");
        }
        REQUIRE(b.wait([&] { return b.page() == Page::Slices; }));
        CHECK(b.on(1, "REVERSE") == "REVERSE OFF");
    };
    open();
    start();
    b.set(1, "REVERSE");
    const auto step = GENERATE(as<std::string> {}, "home", "screen", "slice", "waveform", "name", "discard");
    CAPTURE(step);
    if (step == "slice" || step == "name")
        b.choose(step == "slice" ? "002 " : "EXPORT ALL");
    else if (step == "waveform")
        b.choose("WAVEFORM");
    else if (step == "discard")
        b.back();
    b.hit(step == "screen" ? Control::ExtBrowse : Control::Home);
    REQUIRE(b.page() == Page::None);

    open();
    REQUIRE(b.page() == Page::Question);
    CHECK(b.shows("Take.wav"));
    b.back(); // no answer: nothing opens and nothing is lost
    REQUIRE(b.page() == Page::None);
    open();
    REQUIRE(b.page() == Page::Question);
    b.push(); // GO ON
    REQUIRE(b.page() == Page::Slices);
    CHECK(b.on(1, "REVERSE") == "REVERSE ON");
    b.back(); // still not exported
    REQUIRE(b.page() == Page::Question);
    b.accept();
    REQUIRE(b.page() == (route == "track" ? Page::None : Page::Settings));
    b.hit(Control::Home);

    open(); // they were given up
    start();
    b.set(1, "REVERSE");
    b.hit(Control::Home);
    open();
    REQUIRE(b.page() == Page::Question);
    b.turn(-1), b.push(); // START AGAIN
    start();
    b.hit(Control::Home);
    open(); // nothing to go on with
    start();
}

TEST_CASE("CHOP keeps the edits of each file apart, and none of a file that is another by now", "[chop][editor]")
{
    Bench b;
    const auto other = b.folder / "Other.wav";
    fs::copy_file(b.input, other);
    fs::last_write_time(other, fs::last_write_time(b.input)); // only the name tells them apart
    const auto edit = [&](const fs::path& file) {
        REQUIRE(b.host.context().openChopAt(file, std::vector {0.0, 0.5}));
        REQUIRE(b.wait([&] { return b.page() == Page::Slices; })); // no question
        b.set(1, "REVERSE");
        b.hit(Control::Home);
    };
    edit(b.input);
    edit(other);
    std::ofstream(other, std::ios::binary | std::ios::app) << "more";
    fs::last_write_time(other, fs::last_write_time(other) + std::chrono::seconds(4));
    REQUIRE(b.host.context().openChopAt(b.input, std::vector {0.0, 0.5}));
    REQUIRE(b.page() == Page::Question);
    b.push();
    CHECK(b.on(1, "REVERSE") == "REVERSE ON");
    b.hit(Control::Home);
    REQUIRE(b.host.context().openChopAt(other, std::vector {0.0, 0.5}));
    REQUIRE(b.wait([&] { return b.page() == Page::Slices; }));
    CHECK(b.on(1, "REVERSE") == "REVERSE OFF");
}

TEST_CASE("CHOP plays the slice whose values it shows while the marked slices are the target", "[chop][editor]")
{
    Bench b;
    b.open();
    b.set(2, "MARK SLICE");
    b.choose("003 ");
    b.choose("PROCESS TARGET");
    REQUIRE(b.row() == "PROCESS TARGET MARKED");
    const auto plays = [&](int n) { return b.wait([&] { return b.previews == n; }); };
    b.choose("REVERSE");
    CHECK(b.row() == "REVERSE ON");
    REQUIRE(plays(1));
    CHECK(b.heard.front() > b.heard.back()); // slice 2, which was reversed
    b.choose("LISTEN");
    REQUIRE(plays(2));
    CHECK(b.heard.front() > b.heard.back());
    b.choose("END FRAME"); // a cut is the open slice's own
    b.type("30000");
    REQUIRE(plays(3));
    CHECK(b.heard.size() == 30000 - 2 * kQuarter);
    CHECK(b.heard.front() < b.heard.back());
    b.hit(Control::Pad3); // so is its pad
    REQUIRE(plays(4));
    CHECK(b.heard.size() == 30000 - 2 * kQuarter);
}

TEST_CASE("CHOP's pages end the preview when they close, and a pad plays through a page turn", "[chop][editor]")
{
    Bench b;
    b.open();
    const auto how = GENERATE(as<std::string> {}, "list, HOME", "list, BACK", "slice, HOME", "slice, BACK", "waveform, HOME",
                              "waveform, EDIT", "slow render, HOME");
    CAPTURE(how);
    if (how.starts_with("slice") || how.starts_with("slow"))
        b.choose("001 ");
    else if (how.starts_with("waveform"))
        b.choose("WAVEFORM");
    if (how.starts_with("slow"))
        b.choose("PAUL STRETCH"); // it has not played yet when the page goes
    else
    {
        b.hit(Control::Pad2); // on slice 1's page, this turns it
        REQUIRE(b.wait([&] { return b.sounding; }));
        CHECK_FALSE(b.wait([&] { return ! b.sounding; }, std::chrono::milliseconds(50)));
    }
    if (how.ends_with("EDIT"))
        b.tool(Bench::Edit);
    else
        b.hit(how.ends_with("BACK") ? Control::Back : Control::Home);
    CHECK_FALSE(b.wait([&] { return b.sounding; }, std::chrono::milliseconds(how.starts_with("slow") ? 2000 : 50)));
}

TEST_CASE("CHOP shows the sound of a slice first", "[chop][editor]")
{
    Bench b;
    b.open();
    b.choose("003 ");
    for (const auto* label : {"LISTEN", "PROCESS TARGET", "REVERSE", "PITCH", "TIME STRETCH", "SOURCE BPM", "PAUL", "GAIN"})
    {
        CAPTURE(label);
        CHECK(b.shows(label)); // without a turn of the selector
    }
    b.choose("PAUL STRETCH"); // the rows it brings show at once
    CHECK(b.shows("8 x"));
    CHECK(b.shows("WINDOW"));
}

TEST_CASE("CHOP says when an export leaves its track with only a part of its slices", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    b.open();
    const auto ask = [&](std::string_view what) {
        b.choose(what);
        b.push(); // the name as it is
        REQUIRE(b.page() == Page::Question);
    };
    const auto slice3 = [&] {
        b.choose("003 ");
        ask("EXPORT THIS SLICE");
    };
    const auto no = [&] { // back to the list
        b.push();
        if (b.page() == Page::Slice)
            b.back();
        REQUIRE(b.page() == Page::Slices);
    };
    b.choose("AFTER EXPORT"); // LOAD TO TRACK
    slice3();
    CHECK(b.shows("Replace the sample on track 1 with slice 3?"));
    CHECK(b.shows("Its other slices are removed. EXPORT ALL keeps them."));
    no();
    b.set(2, "MARK SLICE");
    ask("EXPORT MARKED");
    CHECK(b.shows("Its other slices are removed. EXPORT ALL keeps them."));
    no();
    ask("EXPORT ALL");
    CHECK_FALSE(b.shows("removed"));
    const auto old = b.track(0).playback.sample;
    b.accept(); // the track plays the joined file from here on: the same slices
    REQUIRE(b.wait([&] { return b.track(0).playback.sample != old && ! b.shell.blocksNavigation(); }));
    slice3();
    CHECK(b.shows("Its other slices are removed. EXPORT ALL keeps them."));
    no();
    b.choose("AFTER EXPORT"); // MAKE KIT: slice 3 alone goes to track 1, and EXPORT ALL would make a kit
    slice3();
    CHECK(b.shows("Replace the sample on track 1 with slice 3?"));
    CHECK(b.shows("Its other slices are removed."));
    CHECK_FALSE(b.shows("EXPORT ALL"));
    no();
    b.edited(0).playback.sample.clear(); // the track plays none of them now
    b.commit();
    slice3();
    CHECK_FALSE(b.shows("removed"));
}

TEST_CASE("CHOP's joined slices keep the track's tempo when a few of them have another one or none", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    auto& t = b.edited(0);
    t.playback.sourceBpm = 97.0;
    t.playback.stretch = model::StretchMode::MasterTempo;
    b.commit();
    const auto old = b.track(0).playback.sample;
    b.open();
    b.set(1, GENERATE(as<std::string> {}, "PAUL STRETCH", "TIME STRETCH"));
    b.choose("AFTER EXPORT");
    b.choose("EXPORT ALL");
    b.push();
    b.accept();
    REQUIRE(b.wait([&] { return b.track(0).playback.sample != old; }));
    CHECK(b.track(0).playback.length != kFrames);
    CHECK(b.track(0).playback.sourceBpm == 97.0);
    CHECK(b.track(0).playback.stretch == model::StretchMode::MasterTempo);
}

TEST_CASE("CHOP follows the track's slices through CHOP IN PLACE and then LOAD TO TRACK", "[chop][editor]")
{
    Bench b;
    b.loadOnTrack();
    setSliceStep(b, 0, 3);
    setSliceStep(b, 1, 1);
    b.open();
    b.choose("WAVEFORM");
    b.tool(Bench::Split); // slice 1 in two
    b.back();
    b.choose("CHOP IN PLACE");
    b.accept();
    REQUIRE(b.wait([&] { return b.starts(0).size() == 5 && ! b.shell.blocksNavigation(); }));
    REQUIRE(sliceStep(b, 0) == 4);
    REQUIRE(sliceStep(b, 1) == 2);
    b.choose("002 ");
    b.choose("MERGE"); // and in one again
    b.set(1, "REVERSE");
    b.choose("AFTER EXPORT");
    b.choose("EXPORT ALL");
    b.push();
    b.accept();
    REQUIRE(b.wait([&] { return b.starts(0).size() == 4; }));
    CHECK(sliceStep(b, 0) == 3);
    CHECK(sliceStep(b, 1) == 1);
}
