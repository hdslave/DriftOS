#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "app/views/system/ChopStretch.h"
#include "app/views/track/SampleRender.h"
#include "edit/CommandBus.h"
#include "gui/core/UiState.h"
#include "gui/popups/SampleName.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/library/Locations.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>

namespace
{
namespace fs = std::filesystem;
using Frame = std::int64_t;
using dsp::stretch::PaulSettings;

double rms(std::span<const float> audio)
{
    double energy = 0;
    for (float x : audio)
        energy += static_cast<double>(x) * static_cast<double>(x);
    return std::sqrt(energy / static_cast<double>(audio.size()));
}

TEST_CASE("Paul Stretch keeps both channels locked, has no holes and repeats the same prefix", "[paulstretch]")
{
    std::vector<float> input(44101);
    std::mt19937 rng(421);
    for (auto& x : input)
        x = static_cast<float>(rng()) / static_cast<float>(rng.max()) - 0.5f;
    dsp::stretch::PaulStretcher engine;
    app::chop::Progress progress;
    const auto render = [&](PaulSettings settings, Frame length, Frame out)
    {
        Frame cursor = 0;
        std::vector<float> audio;
        const auto result = app::chop::renderPaulStretch(
            engine, settings, 2, length, out,
            [&](int count, float* const* dst) -> base::Result<void>
            {
                REQUIRE(count <= 4096);
                REQUIRE(cursor + count <= length);
                for (int i = 0; i < count; ++i)
                {
                    dst[0][i] = input[static_cast<std::size_t>(cursor++)];
                    dst[1][i] = -0.5f * dst[0][i];
                }
                return {};
            },
            [&](Frame at, int count, const float* l, const float* r)
            {
                REQUIRE(at == static_cast<Frame>(audio.size()));
                REQUIRE(count <= 4096);
                for (int i = 0; i < count; ++i)
                    if (! std::isfinite(l[i]) || ! std::isfinite(r[i]) || std::abs(r[i] + 0.5f * l[i]) > 0.000002f)
                        return false;
                audio.insert(audio.end(), l, l + count);
                return true;
            },
            progress);
        REQUIRE(result);
        REQUIRE(static_cast<Frame>(audio.size()) == out);
        return audio;
    };
    for (double ratio : {1.0, 1.5, 2.0, 3.0, 8.0, 16.0})
    {
        CAPTURE(ratio);
        const PaulSettings settings{ratio, 8192};
        const auto frames = settings.frames(44101);
        REQUIRE(frames == std::llround(44101 * ratio));
        const auto audio = render(settings, 44101, frames);
        const auto prefix = render(settings, 44101, 9789);
        CHECK(std::equal(prefix.begin(), prefix.end(), audio.begin()));
        // The zero-padded half-window at each edge stretches along with the source.
        const auto edge = static_cast<std::size_t>(4096 * ratio);
        const auto steady = std::span(audio).subspan(edge, audio.size() - 2 * edge);
        const double level = rms(steady);
        REQUIRE(level > 0.08);
        // Even inside those edge regions there must be no silent hop.
        for (std::size_t at = 0; at + 2048 <= audio.size(); at += 2048)
            CHECK(rms(std::span(audio).subspan(at, 2048)) > level * 0.4);
        for (std::size_t at = 0; at + 4410 <= steady.size(); at += 4410)
            CHECK(std::abs(20 * std::log10(rms(steady.subspan(at, 4410)) / level)) < 1.0);
    }
    for (const int size : {4096, 8192, 16384})
        CHECK(rms(render({8, size}, 128, 1024)) > 0.001);
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = static_cast<float>(std::sin(static_cast<double>(i) * 0.11));
    const auto sine = render({3, 8192}, 44101, 132303);
    const auto db = 20 * std::log10(rms(sine) / rms(input));
    CHECK(db > -8);
    CHECK(db < -4);
    std::fill(input.begin(), input.end(), 1.0f);
    const auto dc = render({2, 4096}, 44101, 88202);
    double mean = 0;
    for (float v : dc)
        mean += static_cast<double>(v);
    mean /= static_cast<double>(dc.size());
    CHECK(mean > 0.4);
    CHECK(mean < 0.75);
    CHECK(PaulSettings{0.5, 4096}.frames(100) == 0);
    CHECK(PaulSettings{17, 4096}.frames(100) == 0);
    CHECK(PaulSettings{2, 512}.frames(100) == 0);
}

TEST_CASE("Paul Stretch stops after cancellation and never reads the rest of the source", "[paulstretch]")
{
    dsp::stretch::PaulStretcher engine;
    app::chop::Progress progress;
    int calls = 0, read = 0;
    const auto result = app::chop::renderPaulStretch(
        engine, {}, 1, 1000000, 8000000,
        [&](int n, float* const* dst) -> base::Result<void>
        {
            read += n;
            std::fill_n(dst[0], n, 0.2f);
            return {};
        },
        [&](Frame, int, const float*, const float*)
        {
            progress.cancelled = ++calls == 3;
            return true;
        },
        progress);
    CHECK_FALSE(result);
    CHECK(read < 8192);
    CHECK(calls == 3);
}

TEST_CASE("Paul Stretch preserves the WAV format and a quiet selection survives a single quantization", "[paulstretch]")
{
    using Format = platform::shared::WavSampleFormat;
    const auto format = GENERATE(Format::Pcm16, Format::Pcm24, Format::Float32);
    const auto root = fs::path(APP_ARTIFACT_DIR) / "paul-formats";
    fs::remove_all(root);
    fs::create_directories(root);
    const auto path = root / "Quiet.wav";
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(path.string(), 44100, 1, format));
    std::vector<float> input(9000);
    input[8500] = 1.0f / 32768.0f; // one 16-bit step, spread below that step by the render
    REQUIRE(wav.write(input));
    REQUIRE(wav.close());
    services::library::DecodeReport report;
    auto source = services::library::Decoder::decode(path, 44100, report);
    REQUIRE(source);
    app::track::SampleRender edit{app::track::Edit::Paul, services::library::SampleHandle::retain(source->buffer.get()),
                                 0, 8000, {1.5, 4096}};
    app::chop::Progress progress;
    CHECK_FALSE(edit.write(root, "Silent", progress));
    CHECK_FALSE(fs::exists(root / "Silent.wav"));
    edit.length = 9000;
    const auto result = edit.write(root, "Quiet", progress);
    REQUIRE(result);
    CHECK(result->filename() == "Quiet 2.wav");
    auto output = services::library::Decoder::decode(result.value(), 44100, report);
    REQUIRE(output);
    CHECK(output->buffer->format == source->buffer->format);
    CHECK(output->buffer->frames == 13500);
    float peak = 0;
    for (Frame i = 0; i < output->buffer->frames; ++i)
        peak = std::max(peak, std::abs(dsp::sampleAt(*output->buffer, 0, i)));
    CHECK(peak == Catch::Approx(0.988553).margin(0.00002));
    edit.normalize = false;
    std::ofstream(root / "Quiet 3.wav.dat") << "reserved";
    std::ofstream(root / "QUIET 4.WAV.DAT") << "stock";
    const auto quiet = edit.write(root, "Quiet", progress);
    REQUIRE(quiet);
    CHECK(quiet->filename() == "Quiet 5.wav");
    CHECK(fs::file_size(root / "Quiet 3.wav.dat") == 8);
    auto raw = services::library::Decoder::decode(quiet.value(), 44100, report);
    REQUIRE(raw);
    float unscaled = 0;
    for (Frame i = 0; i < raw->buffer->frames; ++i)
        unscaled = std::max(unscaled, std::abs(dsp::sampleAt(*raw->buffer, 0, i)));
    CHECK(unscaled < 0.00001f);
}

TEST_CASE("SAMPLING Paul Stretch confirms, names, streams and assigns only to the original track", "[paulstretch]")
{
    const auto root = fs::path(APP_ARTIFACT_DIR) / "paul-edit";
    fs::remove_all(root);
    fs::create_directories(root / "Samples");
    const auto source = root / "Samples" / "tone.wav";
    platform::shared::WavWriter writer;
    REQUIRE(writer.open(source.string(), 44100, 1, platform::shared::WavSampleFormat::Pcm16));
    std::vector<float> tone(24000);
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = static_cast<float>(0.25 * std::sin(static_cast<double>(i) * 0.05));
    std::fill(tone.begin() + 1000, tone.begin() + 1200, 0.0f);
    std::fill(tone.begin() + 8800, tone.begin() + 9001, 0.0f);
    REQUIRE(writer.write(tone));
    REQUIRE(writer.close());
    edit::CommandBus bus;
    auto& project = const_cast<model::Project&>(bus.project());
    project.samples.push_back({"original", "$Lib/Samples/tone.wav", "tone", {}});
    auto& pb = project.scenes[0].tracks[0].playback;
    pb.sample = "original";
    pb.start = 400;
    pb.length = 12000;
    pb.sourceBpm = 120.0;
    pb.loopStart = 1200;
    pb.stretch = model::StretchMode::MasterTempo;
    const auto before = pb;
    app::SampleHost samples({}, root, [] { return fs::path{}; });
    const base::SceneIndex scene{0};
    const base::TrackIndex track{0};
    samples.tracks().sync(project, scene, track, 44100);
    samples.workers().drain();
    const auto* buffer = samples.tracks().current(scene, track);
    REQUIRE(buffer);
    app::track::SampleRender estimate{app::track::Edit::Paul, services::library::SampleHandle::retain(buffer), 1000,
                                      8001};
    CHECK_FALSE(estimate.fits(4096));
    CHECK(estimate.fits(256000));
    app::AppContext context;
    context.samples = &samples;
    app::GuiHost host(bus, nullptr, "", {}, context);
    auto& shell = host.shell();
    shell.state().reduceMotion = true;
    double now = 0;
    const auto turn = [&](int steps) {
        shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(steps)},
                       ++now);
    };
    const auto push = [&] { shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now); };
    const auto back = [&] { shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++now); };
    const auto visible = [&](std::string_view label)
    {
        gui::DrawList draw;
        host.router().frame(++now);
        shell.frame(draw, now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd)
                                   { return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label; });
    };
    auto begin = [&]
    {
        REQUIRE(host.router().command({"sampling.paulStretch", 0, 0}));
        REQUIRE(visible("PAUL STRETCH"));
        REQUIRE(visible("WINDOW"));
        turn(3);
        push();
        REQUIRE(visible("NEXT"));
        push();
        REQUIRE(visible("SAVE SAMPLE"));
    };
    REQUIRE(shell.open("sampling.edit"));
    REQUIRE(visible("EDIT")); // build the screen before setting its local selection
    REQUIRE(host.router().command({"sampling.select", 0, 1000, 9001}));
    REQUIRE(shell.open("sampling.editList"));
    turn(3);
    push();
    REQUIRE(visible("SCAN"));
    turn(1);
    push();
    samples.edits().drain();
    REQUIRE(visible("TRIM"));
    push();
    REQUIRE(visible("SAVE SAMPLE"));
    back(); // cancel the name after the scan and range confirmation
    REQUIRE(shell.popupDepth() == 0);
    REQUIRE(shell.open("sampling.editList"));
    turn(11);
    push();
    REQUIRE(visible("PAUL STRETCH"));
    push();
    turn(-13); // 8.0 to 1.5
    push();
    turn(1);
    push();
    turn(-1);
    push(); // 4096
    REQUIRE(visible("4096 (93 ms)"));
    turn(2);
    push();
    REQUIRE(visible("0.18 s to 0.27 s  (1.50 x)"));
    push();
    REQUIRE(visible("SAVE SAMPLE"));
    back();
    REQUIRE(shell.popupDepth() == 0);
    CHECK((! fs::exists(root / "Recordings") || fs::is_empty(root / "Recordings")));
    begin();
    REQUIRE(shell.typeText("Cloud"));
    push();
    CHECK_FALSE(host.router().command({"sampling.reverse", 0, 0}));
    const auto dest = root / "Recordings" / "Cloud.wav";
    SECTION("cancel before completion")
    {
        back();
        samples.edits().drain();
        CHECK_FALSE(fs::exists(dest));
        CHECK((! fs::exists(dest.parent_path()) || fs::is_empty(dest.parent_path())));
        CHECK(pb == before);
        begin();
        back();
    }
    SECTION("a change to the selection while rendering leaves just a saved file")
    {
        REQUIRE(host.router().command({"sampling.select", 0, 500, 9001}));
        samples.edits().drain();
        samples.workers().drain();
        CHECK(fs::exists(dest));
        CHECK(pb.sample == before.sample);
        CHECK(pb == before);
        begin();
        back();
    }
    SECTION("a project replacement cannot assign to a new track or leave editing stuck")
    {
        auto replacement = model::newProject();
        replacement->samples = project.samples;
        replacement->scenes[0].tracks[0].playback = before;
        auto old = bus.replaceProject(std::move(replacement));
        bus.flush();
        samples.edits().drain();
        samples.workers().drain();
        CHECK(fs::exists(dest));
        CHECK(bus.project().scenes[0].tracks[0].playback == before);
        begin();
        back();
    }
    SECTION("an identical render already in the project cannot steal the new name or tempo")
    {
        samples.edits().drain();
        REQUIRE(fs::exists(dest));
        app::chop::Progress progress;
        const auto previous = estimate.write(root / "Samples", "Previous", progress);
        REQUIRE(previous);
        const auto id = services::library::contentIdOfFile(previous.value());
        const auto currentId = services::library::contentIdOfFile(dest);
        REQUIRE(id);
        REQUIRE(currentId);
        REQUIRE(id.value() == currentId.value());
        project.samples.push_back({id.value(), "$Lib/Samples/Previous.wav", "Previous", {}});
        project.scenes[0].tracks[1].playback.sample = id.value();
        samples.workers().drain();
        REQUIRE(project.sample(pb.sample));
        CHECK(project.sample(pb.sample)->path == "$Lib/Recordings/Cloud.wav");
        REQUIRE(project.sample(id.value()));
        CHECK(project.sample(id.value())->path == "$Lib/Samples/Previous.wav");
        CHECK(samples.tracks().tempo(scene, track).bpm == Catch::Approx(15.0));
        REQUIRE(bus.undo());
        CHECK(pb == before);
        REQUIRE(project.sample(id.value()));
    }
    SECTION("replace and undo")
    {
        project.scenes[0].tracks[1].playback.start = 50;
        samples.edits().drain();
        samples.workers().drain();
        REQUIRE(fs::exists(dest));
        REQUIRE(fs::exists(source));
        CHECK(pb.sample != before.sample);
        REQUIRE(project.sample(pb.sample));
        CHECK(project.sample(pb.sample)->name == "Cloud");
        CHECK(pb.start == 0);
        CHECK(pb.length == 64008);
        CHECK(pb.loopStart == 1600);
        CHECK(pb.stretch == model::StretchMode::Off);
        CHECK(pb.sourceBpm == 0.0);
        CHECK(samples.tracks().tempo(scene, track).bpm == Catch::Approx(15.0));
        const auto* rendered = samples.tracks().current(scene, track);
        REQUIRE(rendered);
        REQUIRE(rendered->frames == pb.length);
        float peak = 0;
        for (Frame i = 0; i < rendered->frames; ++i)
            peak = std::max(peak, std::abs(dsp::sampleAt(*rendered, 0, i)));
        CHECK(peak == Catch::Approx(0.988553).margin(0.00002));
        REQUIRE(bus.undo());
        CHECK(pb == before);
    }
}

TEST_CASE("Sample save proposals validate and reserve space for the collision suffix", "[paulstretch]")
{
    std::string longName;
    for (int i = 0; i < 100; ++i)
        longName += "雪";
    auto request = gui::popups::sampleName("SAVE", longName + " /END");
    CHECK(request.text.size() == 180);
    CHECK(request.validate(request.text).empty());
    CHECK_FALSE(request.validate("one/two").empty());
    CHECK_FALSE(request.validate(".hidden").empty());
    CHECK_FALSE(request.validate("bad?").empty());
    CHECK(gui::popups::sampleName("SAVE", "rain? NORM").text == "rain_ NORM");
    CHECK(gui::popups::sampleName("SAVE", " ... ").text == "SAMPLE");
}
} // namespace
