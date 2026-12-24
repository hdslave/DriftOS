// The app as the slice tests need it: the engine, the shell and the panel over one project whose track 1 plays a
// one-second tone in 16 slices.
#pragma once

#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"

#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Shell.h"
#include "gui/screens/setslice/SliceView.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace slice_test
{
namespace fs = std::filesystem;
inline constexpr int kLength = 44100; // frames, one second

struct Rig
{
    explicit Rig(const char* name, hal::Platform* platform = nullptr)
        : samples(base::threads::ThreadMap {}, folder(name), [] { return fs::path {}; }), engine(2, 0, 44100)
    {
        samples.attach(engine);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        auto project = std::make_unique<model::Project>(bus.project());
        project->samples.push_back({"tone", "$Lib/Samples/tone.wav", "Tone", {}});
        project->samples.push_back({"plain", "$Lib/Samples/plain.wav", "", {}});
        project->scenes[0].tracks[0].playback.sample = "tone";
        bus.replaceProject(std::move(project));
        for (int i = 0; i < 2000 && samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0}) == nullptr; ++i)
        {
            samples.workers().drain();
            block();
        }
        REQUIRE(samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0}) != nullptr);
        app::AppContext context;
        context.samples = &samples;
        context.platform = platform;
        gui = std::make_unique<app::GuiHost>(bus, &engine, "", fs::path {}, context);
        blocks(8);
    }
    ~Rig()
    {
        gui.reset();
        bus.setApplyHook({});
        samples.detach();
    }
    static fs::path folder(const char* name)
    {
        const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / name;
        fs::remove_all(lib);
        fs::create_directories(lib / "Samples");
        std::vector<float> tone(kLength);
        for (int i = 0; i < kLength; ++i)
            tone[static_cast<std::size_t>(i)] = 0.5f * std::sin(0.03f * static_cast<float>(i));
        platform::shared::WavWriter wav;
        REQUIRE(wav.open((lib / "Samples" / "tone.wav").string(), kLength, 1, platform::shared::WavSampleFormat::Float32));
        REQUIRE(wav.write(std::span<const float>(tone)));
        REQUIRE(wav.close());
        return lib;
    }
    // One engine block, then the UI frame's work: returns its peak.
    float block()
    {
        std::array<float, 64> l {}, r {};
        float* outs[] = {l.data(), r.data()};
        hal::AudioIO io;
        io.outputs = std::span<float* const>(outs, 2);
        io.frames = 64;
        engine.process(io);
        engine.collect();
        samples.frame();
        if (gui)
            gui->router().frame(now += 2);
        float peak = 0;
        for (const float v : l)
            peak = std::max(peak, std::abs(v));
        return peak;
    }
    float blocks(int n)
    {
        float last = 0;
        for (int i = 0; i < n; ++i)
            last = block();
        return last;
    }
    // The next event of `kind` on track 1 within a few blocks.
    std::optional<engine::notes::NoteEvent> next(engine::notes::NoteKind kind)
    {
        for (int i = 0; i < 4; ++i)
        {
            block();
            for (const auto& e : engine.engine().router().blockEvents())
                if (e.track == 0 && e.kind == kind)
                    return e;
        }
        return {};
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return gui->router().command({id, a, b, c}); }
    const gui::screens::SliceView& slices()
    {
        return *static_cast<const gui::screens::SliceView*>(gui->router().view("slices"));
    }
    void set(params::ParamId id, int value) // on track 1
    {
        const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
        REQUIRE(bus.execute(std::make_unique<edit::SetParam>(id, scope, value)));
    }
    model::Track& track(int t = 0) { return const_cast<model::Project&>(bus.project()).scenes[0].tracks[static_cast<std::size_t>(t)]; }
    void press(hal::Control c)
    {
        gui->control({.kind = hal::ControlEvent::Kind::Press, .control = c, .value = 100}, now += 5);
        blocks(4);
        gui->control({.kind = hal::ControlEvent::Kind::Release, .control = c}, now += 5);
        blocks(4);
    }
    // The toast the shell shows, "" = none.
    std::string toast(std::string_view start)
    {
        gui::DrawList draw;
        gui->shell().frame(draw, now += 5);
        for (const auto& c : draw.commands())
            if (c.op == gui::DrawCmd::Op::Text && draw.textOf(c).starts_with(start))
                return std::string(draw.textOf(c));
        return {};
    }

    app::SampleHost samples; // before the engine: the pool outlives the engine's references
    app::EngineHost engine;
    edit::CommandBus bus;
    std::unique_ptr<app::GuiHost> gui;
    double now = 1000.0;
};
} // namespace slice_test
