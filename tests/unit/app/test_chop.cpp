#include "app/Document.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "app/views/system/Chop.h"
#include "app/views/system/ChopWaveform.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "domain/SliceEdits.h"
#include "dsp/SampleBuffer.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/library/AudioFile.h"
#include "services/library/Decoder.h"
#include "services/library/Workers.h"

#include "services/store/AtomicWriter.h"
#include "../services/CompressedFixtures.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace
{
// `count` frames of channel c from `from` (all of them by default) as floats, whatever the buffer's storage.
std::vector<float> floatsOf(const dsp::SampleBuffer& b, int c, std::int64_t count = -1, std::int64_t from = 0)
{
    std::vector<float> out(static_cast<std::size_t>(count < 0 ? b.frames : count));
    dsp::readFrames(b, c, from, static_cast<int>(out.size()), out.data());
    return out;
}

struct Recording
{
    fs::path directory = fs::path(APP_ARTIFACT_DIR) / "chop-fixture";
    fs::path input = directory / "Take.wav";
    Recording()
    {
        fs::remove_all(directory);
        fs::create_directories(directory);
        platform::shared::WavWriter wav;
        REQUIRE(wav.open(input.string(), 8000, 1, platform::shared::WavSampleFormat::Float32));
        std::array<float, 8000> samples;
        samples.fill(0.25f);
        REQUIRE(wav.write(samples));
        REQUIRE(wav.close());
    }
    ~Recording() { fs::remove_all(directory); }
};
} // namespace

TEST_CASE("CHOP exports bounded file ranges and reserves a fresh destination", "[chop]")
{
    Recording recording;
    const auto samples = recording.directory / "Samples";
    app::chop::Options options;
    options.firstSeconds = 0.25;
    options.parts = 3;
    options.normalize = true;
    app::chop::Progress progress;
    auto result = app::chop::exportSlices(recording.input, samples, options, progress);
    REQUIRE(result);
    CHECK(result->files == 3);
    CHECK(progress.fraction.load() == 1.0f);
    for (int i = 1; i <= 3; ++i)
    {
        const auto path = result->folder / ("Take 00" + std::to_string(i) + ".wav");
        const auto info = services::library::probeAudioFile(path);
        REQUIRE(info);
        CHECK(info->frames == 2000);
        CHECK(info->channels == 1);
        CHECK(info->sampleRate == 8000);
    }
    const auto source = services::library::probeAudioFile(recording.input);
    REQUIRE(source);
    CHECK(source->frames == 8000);
    options.mode = app::chop::Mode::Manual;
    options.firstSeconds = 0.0;
    const auto times = app::chop::parseCuts("0.75, 0.25, 0.25");
    REQUIRE(times);
    options.cutsSeconds = times.value();
    const auto manual = app::chop::exportSlices(recording.input, samples, options, progress);
    REQUIRE(manual);
    CHECK(manual->files == 3);
    CHECK(manual->folder != result->folder);
    CHECK_FALSE(app::chop::parseCuts("0.5,"));
    CHECK_FALSE(app::chop::parseCuts("1,no"));
    options.cutsSeconds.clear();
    CHECK_FALSE(app::chop::exportSlices(recording.input, samples, options, progress));
    options.mode = app::chop::Mode::Equal;
    options.firstSeconds = 1.1;
    CHECK_FALSE(app::chop::exportSlices(recording.input, samples, options, progress));
}

TEST_CASE("CHOP cancellation publishes no output folder", "[chop]")
{
    Recording recording;
    app::chop::Progress progress;
    progress.cancelled.store(true);
    const auto directory = recording.directory / "Samples";
    const auto result = app::chop::exportSlices(recording.input, directory, {}, progress);
    CHECK_FALSE(result);
    if (fs::exists(directory))
        CHECK(fs::is_empty(directory));
}

TEST_CASE("CHOP publishes alongside user folders with recovery-like names", "[chop]")
{
    Recording recording;
    const auto samples = recording.directory / "Samples";
    const auto backup = samples / "Take chops.bak";
    fs::create_directories(backup);
    std::ofstream(backup / "original.txt") << "keep";
    app::chop::Progress progress;
    REQUIRE(app::chop::exportSlices(recording.input, samples, {}, progress));
    CHECK(fs::is_regular_file(backup / "original.txt"));
}

TEST_CASE("FILES normalizes a stereo copy to minus 0.1 dB and preserves neighbors", "[chop]")
{
    Recording recording;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 44100, 2, platform::shared::WavSampleFormat::Pcm24));
    constexpr std::array<float, 6> audio {0.125f, -0.5f, 0.0f, 0.0f, 0.25f, -0.125f};
    REQUIRE(wav.write(audio));
    REQUIRE(wav.close());
    const auto neighbor = recording.directory / "Take NORM.wav";
    std::ofstream(neighbor) << "keep";
    app::chop::Progress progress;
    const auto copy = app::chop::normalizeCopy(recording.input, progress);
    REQUIRE(copy);
    CHECK(copy.value() != neighbor);
    CHECK(fs::file_size(neighbor) == 4);
    CHECK(progress.fraction.load() == 1.0f);
    services::library::DecodeReport report;
    const auto decoded = services::library::Decoder::decode(copy.value(), 44100, report);
    REQUIRE(decoded);
    CHECK(report.source.bitsPerSample == 24);
    CHECK(report.source.frames == 3);
    CHECK(report.source.channels == 2);
    const auto& result = *decoded->buffer;
    CHECK(dsp::sampleAt(result, 1, 0) == Catch::Approx(-0.988553).margin(1e-6));
    CHECK(dsp::sampleAt(result, 0, 2) == Catch::Approx(0.494277).margin(1e-6));
    const auto original = services::library::Decoder::decode(recording.input, 44100, report);
    REQUIRE(original);
    CHECK(dsp::sampleAt(*original->buffer, 1, 0) == -0.5f);
    progress.cancelled = true;
    CHECK_FALSE(app::chop::normalizeCopy(recording.input, progress));
    CHECK_FALSE(fs::exists(recording.directory / "Take NORM 3.wav"));
}

TEST_CASE("CHOP keeps 16 and 24 bit PCM and pads odd sized WAV data", "[chop]")
{
    using Format = platform::shared::WavSampleFormat;
    Recording recording;
    const auto format = GENERATE(Format::Pcm16, Format::Pcm24);
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 8000, 1, format));
    constexpr std::array<float, 3> audio {-1.0f, 0.25f, 0.0f};
    REQUIRE(wav.write(audio));
    REQUIRE(wav.close());
    app::chop::Options options;
    options.parts = 1;
    app::chop::Progress progress;
    const auto output = app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress);
    REQUIRE(output);
    const auto path = output->folder / "Take 001.wav";
    services::library::DecodeReport report;
    auto copy = services::library::Decoder::decode(path, 8000, report);
    REQUIRE(copy);
    CHECK(report.source.bitsPerSample == (format == Format::Pcm24 ? 24 : 16));
    CHECK(report.source.frames == 3);
    CHECK(dsp::sampleAt(*copy->buffer, 0, 0) == -1.0f);
    CHECK(dsp::sampleAt(*copy->buffer, 0, 1) == 0.25f);
    CHECK(fs::file_size(path) == (format == Format::Pcm24 ? 54 : 50));
}

TEST_CASE("New audio file publication preserves a destination created during the job", "[chop]")
{
    Recording recording;
    const auto destination = recording.directory / "result.wav";
    services::store::AtomicWriter writer(destination);
    REQUIRE(writer.writeFile("staged.wav", "new audio"));
    std::ofstream(destination) << "existing";
    CHECK_FALSE(writer.commitNewFile("staged.wav"));
    std::string content;
    std::ifstream(destination) >> content;
    CHECK(content == "existing");
}

TEST_CASE("FILES normalizes beyond the former 64 MiB decoded limit through the last frame", "[chop]")
{
    Recording recording;
    // A sparse float WAV: just the final sample is the loudest, beyond the former decode limit.
    constexpr std::uint32_t frames = (64u << 20) / sizeof(float) + 1;
    constexpr std::uint32_t dataBytes = frames * sizeof(float);
    std::fstream source(recording.input, std::ios::in | std::ios::out | std::ios::binary);
    const auto u32 = [&](std::streamoff offset, std::uint32_t value) {
        source.seekp(offset);
        for (int i = 0; i < 4; ++i)
            source.put(static_cast<char>(value >> (i * 8)));
    };
    u32(4, 38u + dataBytes);
    u32(42, dataBytes);
    u32(46 + dataBytes - 4, 0xbf000000u); // -0.5f
    source.close();
    REQUIRE(source);
    app::chop::Progress progress;
    const auto copy = app::chop::normalizeCopy(recording.input, progress);
    REQUIRE(copy);
    auto file = services::library::FileSource::open(copy.value());
    REQUIRE(file);
    const auto info = services::library::probeAudio(*file.value());
    REQUIRE(info);
    REQUIRE(info->frames == frames);
    std::array<unsigned char, 3> pcm;
    REQUIRE(file.value()->read(info->dataOffset + info->dataBytes - 3, pcm.data(), pcm.size()) == pcm.size());
    float last = 0;
    float* channels[] = {&last};
    services::library::convertPcm(pcm.data(), info->encoding, false, 1, 1, channels, 1);
    CHECK(last == Catch::Approx(-0.988553).margin(1e-6));
}

TEST_CASE("CHOP edits frame boundaries, exports processed marked slices and detects a replaced source", "[chop]")
{
    Recording recording;
    app::chop::Options options;
    options.parts = 2;
    app::chop::Progress progress;
    auto prepared = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(prepared);
    auto plan = std::make_shared<app::chop::SlicePlan>(std::move(prepared.value()));
    CHECK_FALSE(plan->split(0, 4000));
    REQUIRE(plan->split(0, 2000));
    REQUIRE(plan->move(1, 1900));
    CHECK_FALSE(plan->move(2, 1900));
    REQUIRE(plan->move(3, 7999));
    CHECK_FALSE(plan->mergePrevious(0));
    REQUIRE(plan->mergePrevious(2));
    CHECK(plan->slices.size() == 2);
    options.edited = plan;
    options.markedOnly = true;
    auto dest = recording.directory / "Samples";
    CHECK_FALSE(app::chop::exportSlices(recording.input, dest, options, progress));
    CHECK_FALSE(fs::exists(dest));
    auto& slice = plan->slices[1];
    slice.marked = true;
    slice.gainDb = 6;
    slice.fadeInMs = 1;
    slice.fadeOutMs = 2;
    auto written = app::chop::exportSlices(recording.input, dest, options, progress);
    REQUIRE(written);
    CHECK(written->files == 1);
    CHECK_FALSE(fs::exists(written->folder / "Take 001.wav"));
    services::library::DecodeReport report;
    auto audio = services::library::Decoder::decode(written->folder / "Take 002.wav", 8000, report);
    REQUIRE(audio);
    REQUIRE(report.source.frames == 6099);
    const auto samples = floatsOf(*audio->buffer, 0);
    CHECK(samples[0] == 0);
    CHECK(samples[8] == Catch::Approx(0.4988156).margin(0.00001));
    CHECK(samples[4] == Catch::Approx(samples[8] * 0.5f));
    CHECK(samples[6098 - 8] == Catch::Approx(samples[8] * 0.5f));
    CHECK(samples[6098] == 0);
    auto preview = app::chop::auditionSlice(*plan, 1, false, progress);
    REQUIRE(preview);
    REQUIRE(preview.value()->frames == report.source.frames);
    for (auto frame : {0, 4, 8, 4030, 6090, 6098})
        CHECK(dsp::sampleAt(*preview.value(), 0, frame) == samples[frame]);
    options.markedOnly = false;
    options.onlySlice = 0;
    auto single = app::chop::exportSlices(recording.input, dest, options, progress);
    REQUIRE(single);
    CHECK(single->files == 1);
    CHECK(fs::exists(single->folder / "Take 001.wav"));
    fs::last_write_time(recording.input, plan->modified - std::chrono::seconds(1));
    CHECK_FALSE(app::chop::exportSlices(recording.input, dest, options, progress));
}

namespace
{
// The waveform editor over a plan, driven by touch in canvas lpx (the plot: x 32 … 1248, its middle at y 270).
struct Editor
{
    std::shared_ptr<app::chop::SlicePlan> plan;
    std::unique_ptr<gui::PopupWidget> view;
    gui::UiState ui;
    gui::FocusState focus;
    gui::TextMeasure measure;
    double now = 0;

    Editor(const fs::path& file, int parts, app::chop::WaveformActions actions)
    {
        app::chop::Options options;
        options.parts = parts;
        app::chop::Progress progress;
        auto generated = app::chop::planSlices(file, options, progress, true);
        REQUIRE(generated);
        plan = std::make_shared<app::chop::SlicePlan>(std::move(generated.value()));
        if (! actions.back)
            actions.back = [] {};
        view = app::chop::waveformPopup(plan, std::move(actions));
        view->state = &ui;
        draw();
    }
    gui::UiContext context() { return {gui::theme::palette(), measure, now, focus}; }
    void draw()
    {
        gui::DrawList list;
        auto ctx = context();
        view->build(list, ctx);
    }
    void touch(std::int16_t phase, float x, float y = 270)
    {
        auto ctx = context();
        REQUIRE(view->handle({hal::ControlEvent::Kind::Touch, hal::Control::Screen, phase, 0, 0,
                              static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas)),
                              static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas))}, ctx));
    }
    void tap(float x, float y = 270)
    {
        touch(gui::touch::kDown, x, y);
        now += 50;
        touch(gui::touch::kUp, x, y);
        now += 1000; // never a double tap
    }
    void tool(int n) { tap(90 + 137.5f * static_cast<float>(n), 590); }
    void turn(hal::Control knob, int detents)
    {
        auto ctx = context();
        REQUIRE(view->handle({hal::ControlEvent::Kind::Turn, knob, static_cast<std::int16_t>(detents)}, ctx));
    }
    float xOf(std::int64_t frame) const
    {
        return 32.0f + static_cast<float>(static_cast<double>(frame) / static_cast<double>(plan->frames)) * 1216.0f;
    }
};
enum EditorTool { kCut, kSplit, kMerge, kMark, kZero, kListen, kStop, kToPad, kEdit };
} // namespace

TEST_CASE("CHOP waveform touch selects, cuts, marks, merges and drags the boundaries used for export", "[chop]")
{
    Recording recording; // 8000 frames
    int details = -1;
    std::vector<std::size_t> heard, snapped;
    app::chop::WaveformActions actions;
    actions.edit = [&](std::size_t i) { details = static_cast<int>(i); };
    actions.audition = [&](std::size_t i) { heard.push_back(i); };
    Editor e(recording.input, 2, std::move(actions));
    REQUIRE(e.plan->high.size() == 4000);
    CHECK(e.plan->low.front() == 0.25f);
    CHECK(e.plan->high.back() == 0.25f);
    e.tap(e.xOf(6000)); // the second half
    CHECK(heard == std::vector<std::size_t> {1});
    e.tool(kCut);
    e.tap(e.xOf(6000));
    REQUIRE(e.plan->slices.size() == 3);
    CHECK(std::abs(e.plan->boundary(2) - 6000) <= 10);
    e.tap(e.xOf(2000)); // CUT stays lit: each tap cuts the slice under it
    REQUIRE(e.plan->slices.size() == 4);
    CHECK(std::abs(e.plan->boundary(1) - 2000) <= 10);
    e.tool(kCut);
    e.tool(kMark); // the new slice, right of the cut
    CHECK(e.plan->slices[1].marked);
    e.tool(kMerge);
    REQUIRE(e.plan->slices.size() == 3);
    CHECK(e.plan->boundary(1) == 4000);

    // A tap on a line, drifting as the panel does, moves nothing; a drag moves the line with the finger.
    e.touch(gui::touch::kDown, e.xOf(4000) + 8);
    e.now += 30;
    e.touch(gui::touch::kDrag, e.xOf(4000) + 30);
    e.now += 30;
    e.touch(gui::touch::kUp, e.xOf(4000) + 30);
    CHECK(e.plan->boundary(1) == 4000);
    e.now += 1000;
    e.touch(gui::touch::kDown, e.xOf(4000));
    e.touch(gui::touch::kDrag, e.xOf(4500));
    e.touch(gui::touch::kUp, e.xOf(4500));
    CHECK(std::abs(e.plan->boundary(1) - 4500) <= 15);
    e.touch(gui::touch::kDown, e.xOf(8000)); // the end is a line too
    e.touch(gui::touch::kDrag, e.xOf(7000));
    e.touch(gui::touch::kUp, e.xOf(7000));
    CHECK(std::abs(e.plan->end - 7000) <= 15);
    e.tap(e.xOf(5000));
    e.tool(kEdit);
    CHECK(e.view->closed);
    CHECK(details == 1);
}

TEST_CASE("CHOP mono normalization measures the stereo fold-down", "[chop]")
{
    Recording recording;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 8000, 2, platform::shared::WavSampleFormat::Pcm24));
    constexpr std::array<float, 6> audio {0.5f, -0.5f, 0.25f, 0.0f, -0.25f, 0.0f};
    REQUIRE(wav.write(audio));
    REQUIRE(wav.close());
    app::chop::Options options;
    options.parts = 1;
    options.normalize = true;
    app::chop::Progress progress;
    auto generated = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(generated);
    auto plan = std::make_shared<app::chop::SlicePlan>(std::move(generated.value()));
    plan->slices[0].mono = true;
    options.edited = plan;
    auto output = app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress);
    REQUIRE(output);
    services::library::DecodeReport report;
    auto mono = services::library::Decoder::decode(output->folder / "Take 001.wav", 8000, report);
    REQUIRE(mono);
    CHECK(report.source.channels == 1);
    CHECK(dsp::sampleAt(*mono->buffer, 0, 0) == 0.0f);
    CHECK(dsp::sampleAt(*mono->buffer, 0, 1) == Catch::Approx(0.988553).margin(1e-6));
    CHECK(dsp::sampleAt(*mono->buffer, 0, 2) == Catch::Approx(-0.988553).margin(1e-6));
    auto preview = app::chop::auditionSlice(*plan, 0, true, progress);
    REQUIRE(preview);
    CHECK(preview.value()->channels == 1);
    CHECK(dsp::sampleAt(*preview.value(), 0, 1) == Catch::Approx(dsp::sampleAt(*mono->buffer, 0, 1)).margin(1e-6));
    progress.cancelled = true;
    CHECK_FALSE(app::chop::auditionSlice(*plan, 0, true, progress));
}

TEST_CASE("CHOP opens the waveform from the browser and exports the marked slice to the library", "[chop]")
{
    Recording recording;
    app::Document document({.dataDir = recording.directory, .resume = false, .autosave = false});
    app::AppContext context;
    context.document = &document;
    app::SampleHost samples(base::threads::ThreadMap {}, recording.directory, [] { return fs::path {}; });
    context.samples = &samples;
    int auditions = 0;
    std::int64_t heardFrames = 0;
    samples.preview().onPlay = [&](const dsp::SampleBuffer* buffer) {
        if (buffer != nullptr)
            ++auditions;
        heardFrames = buffer != nullptr ? buffer->frames : 0;
        return true;
    };
    app::GuiHost host(document.bus(), nullptr, "", {}, context);
    auto& shell = host.shell();
    shell.state().reduceMotion = true;
    double now = 0;
    auto displayed = [&](std::string_view label) {
        gui::DrawList draw;
        host.router().frame(++now);
        shell.frame(draw, now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label;
        });
    };
    auto wait = [&](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (! ready() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };
    REQUIRE(host.context().openChop(recording.input));
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 10}, ++now);
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now);
    REQUIRE(wait([&] { return displayed("WAVEFORM"); }));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    REQUIRE(displayed("CHOP WAVEFORM"));
    const auto audition = [&] { // LISTEN
        shell.dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown, 0, 0, 486, 369}, ++now);
    };
    audition();
    REQUIRE(wait([&] { host.router().frame(++now); return auditions == 1; }));
    CHECK(heardFrames == 500);
    shell.dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown, 0, 0, 572, 369}, ++now); // STOP
    CHECK(heardFrames == 0);
    const int originalTrack = shell.state().selectedTrack;
    host.control({hal::ControlEvent::Kind::Press, hal::Control::Pad2, 100}, ++now);
    REQUIRE(wait([&] { host.router().frame(++now); return auditions == 2; }));
    host.control({hal::ControlEvent::Kind::Release, hal::Control::Pad2}, ++now);
    host.control({hal::ControlEvent::Kind::Press, hal::Control::Shift}, ++now);
    host.control({hal::ControlEvent::Kind::Press, hal::Control::Pad2, 100}, ++now);
    host.control({hal::ControlEvent::Kind::Release, hal::Control::Shift}, ++now);
    audition(); // leaving before completion must not start a stale preview
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++now);
    host.control({hal::ControlEvent::Kind::Pressure, hal::Control::Pad2, 90}, ++now);
    host.control({hal::ControlEvent::Kind::Release, hal::Control::Pad2}, ++now);
    CHECK(shell.state().selectedTrack == originalTrack);
    REQUIRE(displayed("EXPORT MARKED"));
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 3}, ++now);
    REQUIRE(shell.textKey(gui::TextKey::Return));
    REQUIRE(shell.textKey(gui::TextKey::Return)); // accept the folder name
    const auto dir = document.projectsDir().parent_path() / "Samples" / "Take chops";
    // The WAV can already be published while the UI still owns the cancellable progress popup.
    REQUIRE(wait([&] { return fs::exists(dir / "Take 002.wav"); }));
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++now);
    REQUIRE(wait([&] { host.router().frame(++now); return static_cast<bool>(document.prepareStandby()); }));
    CHECK_FALSE(displayed("FILES"));
    CHECK_FALSE(fs::exists(dir / "Take 001.wav"));
    CHECK(auditions == 2);
    host.router().frame(++now);
}


TEST_CASE("CHOP and track AUTO SLICE assign only audible windows to pads", "[chop][auto-slice]")
{
    Recording recording;
    const bool silent = GENERATE(false, true);
    std::vector<float> audio(2 * 8000, 0.0001f);
    if (! silent)
    {
        audio[2 * 1234 + 1] = 0.8f; // right-only, after a silent lead
        audio[2 * 4201] = -0.9f;    // a single-frame attack and a long silent tail
    }
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 8000, 2, platform::shared::WavSampleFormat::Float32));
    REQUIRE(wav.write(audio));
    REQUIRE(wav.close());
    services::library::DecodeReport report;
    auto decoded = services::library::Decoder::decode(recording.input, 8000, report);
    REQUIRE(decoded);
    const auto& sample = *decoded->buffer;
    const auto cuts = app::chop::transientStarts(sample, 0, 50, 16);
    app::chop::Options options;
    options.mode = app::chop::Mode::Transient;
    options.zeroSnap = true;
    app::chop::Progress progress;
    auto plan = app::chop::planSlices(recording.input, options, progress);
    if (silent)
    {
        CHECK(cuts.empty());
        CHECK_FALSE(plan);
        return;
    }
    CHECK(cuts == std::vector<std::int64_t> {1234, 4201});
    CHECK(app::chop::transientStarts(sample, 0, 50, 1) == std::vector<std::int64_t> {1234});
    CHECK(app::chop::transientStarts(sample, 2000, 50, 8) == std::vector<std::int64_t> {4201});
    CHECK(app::chop::transientStarts(sample, 4202, 50, 8).empty());
    REQUIRE(plan);
    REQUIRE(plan->slices.size() == 2);
    CHECK(plan->slices[0].start == 1234);
    CHECK(plan->slices[1].start == 4201);
    options.endFrame = 1235; // last partial window still has an attack
    auto one = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(one);
    REQUIRE(one->slices.size() == 1);
    CHECK(one->slices[0].start == 1234);
}

TEST_CASE("CHOP exports transient cuts with zero snap and normalization on the library worker", "[chop]")
{
    Recording recording;
    services::library::Workers workers(1);
    REQUIRE(workers.threads() == 1);
    app::chop::Options options;
    options.mode = app::chop::Mode::Transient;
    options.zeroSnap = true;
    options.normalize = true;
    app::chop::Progress progress;
    std::optional<base::Result<app::chop::Output>> output;
    workers.run([&] {
        output.emplace(app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress));
    });
    workers.drain();
    REQUIRE(output.has_value());
    REQUIRE(output->ok());
    CHECK(output->value().files >= 1);
    CHECK(fs::is_regular_file(output->value().folder / "Take 001.wav"));
}

TEST_CASE("CHOP reverse reads both compressed channels backwards across block boundaries", "[chop]")
{
    Recording recording;
    const bool flac = GENERATE(true, false);
    const auto path = recording.directory / (flac ? "slice.flac" : "slice.mp3");
    const auto bytes = flac ? std::span(compressed_test::flac, sizeof compressed_test::flac)
                            : std::span(compressed_test::mp3, sizeof compressed_test::mp3);
    const bool tagged = GENERATE(false, true);
    {
        std::ofstream out(path, std::ios::binary);
        if (tagged)
            out.write("ID3\x04\0\0\0\0\0\0ID3\x04\0\0\0\0\0\0", 20);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    app::chop::Options opts;
    opts.parts = 1;
    app::chop::Progress progress;
    auto plan = app::chop::planSlices(path, opts, progress);
    REQUIRE(plan);
    REQUIRE(plan->move(0, 17));
    REQUIRE(plan->move(1, plan->end - 23));
    auto forward = app::chop::auditionSlice(plan.value(), 0, false, progress);
    REQUIRE(forward);
    plan->slices[0].reverse = true;
    auto reverse = app::chop::auditionSlice(plan.value(), 0, false, progress);
    INFO(reverse.error().message);
    REQUIRE(reverse);
    for (int ch = 0; ch < 2; ++ch)
    {
        const auto a = floatsOf(*forward.value(), ch);
        const auto b = floatsOf(*reverse.value(), ch);
        float difference = 0;
        for (std::int64_t j = 0; j < reverse.value()->frames; ++j)
            difference = std::max(difference, std::abs(b[j] - a[reverse.value()->frames - 1 - j]));
        CHECK(difference < 0.00001f);
    }
}

TEST_CASE("CHOP measures the heard end of a long reversed audition", "[chop]")
{
    Recording recording;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 8000, 1, platform::shared::WavSampleFormat::Float32));
    std::vector<float> samples(31 * 8000, 0.25f);
    samples.front() = 1.0f;
    REQUIRE(wav.write(samples));
    REQUIRE(wav.close());
    app::chop::Options opts;
    opts.parts = 1;
    app::chop::Progress progress;
    auto plan = app::chop::planSlices(recording.input, opts, progress);
    REQUIRE(plan);
    plan->slices[0].reverse = true;
    auto preview = app::chop::auditionSlice(plan.value(), 0, true, progress);
    REQUIRE(preview);
    CHECK(preview.value()->frames == 30 * 8000);
    CHECK(std::abs(dsp::sampleAt(*preview.value(), 0, 0) - 0.9885531f) < 0.00001f);
}

TEST_CASE("CHOP pitch and tempo have independent measured frequency and duration", "[chop]")
{
    Recording recording;
    constexpr int rate = 44100;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), rate, 2, platform::shared::WavSampleFormat::Float32));
    std::vector<float> tone(2 * rate);
    for (int n = 0; n < rate; ++n)
    {
        tone[2 * n] = static_cast<float>(0.4 * std::sin(2 * std::numbers::pi * 220 * n / rate));
        tone[2 * n + 1] = -0.5f * tone[2 * n];
    }
    REQUIRE(wav.write(tone));
    REQUIRE(wav.close());
    app::chop::Options options;
    options.parts = 1;
    app::chop::Progress progress;
    auto plan = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(plan);
    const auto [pitch, duration] = GENERATE(table<int, double>({{12, 1.0}, {0, 1.5}, {-12, 0.75}, {24, 1.25}, {-24, 5.0}}));
    plan->slices.front().semitones = pitch;
    plan->slices.front().durationRatio = duration;
    plan->slices.front().reverse = true;
    auto preview = app::chop::auditionSlice(plan.value(), 0, true, progress);
    REQUIRE(preview);
    const auto& clip = *preview.value();
    REQUIRE(clip.frames == std::llround(rate * duration));
    float peak = 0;
    int crossings = 0;
    const auto lo = clip.frames / 4, hi = clip.frames * 3 / 4;
    for (std::int64_t i = 0; i < clip.frames; ++i)
    {
        peak = std::max(peak, std::abs(dsp::sampleAt(clip, 0, i)));
        if (i >= lo && i < hi && dsp::sampleAt(clip, 0, i - 1) < 0 && dsp::sampleAt(clip, 0, i) >= 0)
            ++crossings;
    }
    CHECK(peak == Catch::Approx(0.988553).margin(0.0001));
    CHECK(static_cast<double>(crossings * rate) / static_cast<double>(hi - lo) ==
          Catch::Approx(220 * std::exp2(pitch / 12.0)).margin(3));
    options.normalize = true;
    options.edited = std::make_shared<app::chop::SlicePlan>(plan.value());
    auto result = app::chop::exportSlices(recording.input, recording.directory / "out", options, progress);
    REQUIRE(result);
    services::library::DecodeReport report;
    auto saved = services::library::Decoder::decode(result->folder / "Take 001.wav", rate, report);
    REQUIRE(saved);
    REQUIRE(saved->buffer->frames == clip.frames);
    for (int ch = 0; ch < 2; ++ch)
        CHECK(floatsOf(clip, ch) == floatsOf(*saved->buffer, ch));
}

TEST_CASE("CHOP pad area reaches the last window and cannot address a slice past the end", "[chop]")
{
    auto plan = std::make_shared<app::chop::SlicePlan>();
    plan->frames = plan->end = 21;
    plan->rate = 44100;
    for (int i = 0; i < 21; ++i)
        plan->slices.push_back({i});
    std::vector<std::size_t> heard;
    app::chop::WaveformActions actions;
    actions.audition = [&](std::size_t n) { heard.push_back(n); };
    auto view = app::chop::waveformPopup(plan, actions);
    gui::FocusState focus;
    gui::TextMeasure measure;
    gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
    REQUIRE(view->handle({hal::ControlEvent::Kind::Turn, hal::Control::Knob5, 99}, ctx));
    REQUIRE(view->handle({hal::ControlEvent::Kind::Press, hal::Control::Pad16, 90}, ctx));
    REQUIRE(view->handle({hal::ControlEvent::Kind::Press, hal::Control::Pad1, 95}, ctx));
    CHECK(heard == std::vector<std::size_t> {20, 5});
    plan->slices.resize(2);
    auto shortView = app::chop::waveformPopup(plan, actions);
    CHECK(shortView->handle({hal::ControlEvent::Kind::Press, hal::Control::Pad3, 95}, ctx));
    CHECK(heard.size() == 2);
}

TEST_CASE("CHOP applies reverse, pitch and project tempo to all slices from the file editor", "[chop]")
{
    Recording recording;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 8000, 1, platform::shared::WavSampleFormat::Float32));
    std::vector<float> input(8000);
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = static_cast<float>(std::sin(0.17 * static_cast<double>(i)) * static_cast<double>(i) / 16000.0);
    REQUIRE(wav.write(input));
    REQUIRE(wav.close());
    app::Document document({.dataDir = recording.directory, .resume = false, .autosave = false});
    app::AppContext context;
    context.document = &document;
    app::GuiHost host(document.bus(), nullptr, "", {}, context);
    auto& shell = host.shell();
    shell.state().reduceMotion = true;
    const double bpm = document.bus().project().settings.tempo;
    double now = 0;
    auto turn = [&](int n) {
        shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(n)}, ++now);
    };
    auto push = [&] { shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now); };
    auto back = [&] { shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++now); };
    auto visible = [&](std::string_view label) {
        gui::DrawList draw;
        host.router().frame(++now);
        shell.frame(draw, now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label;
        });
    };
    auto wait = [&](auto ready) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (! ready() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };
    REQUIRE(host.context().openChop(recording.input));
    turn(1); push(); turn(-14); push(); // two equal slices
    turn(1); push(); turn(-30); push(); // source is 30 BPM slower than the project
    turn(8); push();
    REQUIRE(wait([&] { return visible("WAVEFORM"); }));
    turn(4); push(); // first slice (after WAVEFORM, CHOP IN PLACE, EXPORT ALL, AUTO SLICE)
    REQUIRE(visible("EDIT SLICE"));
    turn(4); push(); // PROCESS TARGET: THIS SLICE -> ALL (nothing marked)
    turn(6); push(); // REVERSE
    REQUIRE(visible("REVERSE   ON"));
    turn(7); push(); // PITCH
    REQUIRE(shell.typeText("12"));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    turn(8); push(); // TIME STRETCH
    turn(13); push(); // PAUL STRETCH for the same targets
    turn(6);
    REQUIRE(visible("STRETCH   8 x"));
    push();
    REQUIRE(shell.typeText("1.5"));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    turn(6);
    REQUIRE(visible("STRETCH   1.5 x"));
    turn(6); push(); // turn PAUL STRETCH off and restore the original processing
    turn(6);
    REQUIRE(visible("REVERSE   ON"));
    turn(6); push(); // TRIM SILENCE for both slices
    turn(12); // the refreshed editor opens at its first row
    REQUIRE(visible("TRIM SILENCE   ON"));
    back();
    turn(2); push(); // EXPORT ALL
    REQUIRE(shell.textKey(gui::TextKey::Return)); // accept the folder name
    const auto dir = document.projectsDir().parent_path() / "Samples" / "Take chops";
    REQUIRE(wait([&] { host.router().frame(++now); return fs::exists(dir / "Take 002.wav"); }));
    app::chop::Options options;
    options.parts = 2;
    options.zeroSnap = true; // ZERO SNAP starts ON
    app::chop::Progress progress;
    auto plan = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(plan);
    for (std::size_t i = 0; i < 2; ++i)
    {
        auto& edit = plan->slices[i];
        edit.reverse = true;
        edit.semitones = 12;
        edit.durationRatio = (bpm - 30) / bpm;
        edit.trimSilence = true;
        auto expected = app::chop::auditionSlice(plan.value(), i, false, progress);
        REQUIRE(expected);
        services::library::DecodeReport report;
        auto saved = services::library::Decoder::decode(dir / (i == 0 ? "Take 001.wav" : "Take 002.wav"), 8000, report);
        REQUIRE(saved);
        REQUIRE(expected.value()->frames == saved->buffer->frames);
        CHECK(floatsOf(*expected.value(), 0) == floatsOf(*saved->buffer, 0));
    }
}

TEST_CASE("CHOP audition matches boosted samples in the exported bit depth", "[chop]")
{
    Recording recording;
    using Format = platform::shared::WavSampleFormat;
    const auto format = GENERATE(Format::Pcm16, Format::Pcm24, Format::Float32);
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 8000, 1, format));
    const std::array<float, 4> signal {-0.9f, -0.101f, 0.235f, 0.9f};
    REQUIRE(wav.write(signal));
    REQUIRE(wav.close());
    app::chop::Options options;
    options.parts = 1;
    app::chop::Progress progress;
    auto plan = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(plan);
    plan->slices[0].gainDb = 6;
    options.edited = std::make_shared<app::chop::SlicePlan>(plan.value());
    auto output = app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress);
    REQUIRE(output);
    auto preview = app::chop::auditionSlice(plan.value(), 0, false, progress);
    REQUIRE(preview);
    services::library::DecodeReport report;
    auto saved = services::library::Decoder::decode(output->folder / "Take 001.wav", 8000, report);
    REQUIRE(saved);
    REQUIRE(saved->buffer->frames == 4);
    CHECK(floatsOf(*saved->buffer, 0) == floatsOf(*preview.value(), 0, 4));
}

TEST_CASE("Trim silence uses both channels and joins the edited marked slices exactly", "[chop]")
{
    Recording recording;
    constexpr int rate = 48000, frames = 18000;
    std::vector<float> audio(2 * frames, 0.001f); // exactly at the threshold is quiet
    audio[2 * 4000 + 1] = -0.5f;
    audio[2 * 5000] = 0.3f;
    audio[2 * 5000 + 1] = -0.3f;
    audio[2 * 12345] = audio[2 * 12345 + 1] = 0.75f;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), rate, 2, platform::shared::WavSampleFormat::Float32));
    REQUIRE(wav.write(audio));
    REQUIRE(wav.close());
    app::chop::Options options;
    options.parts = 3;
    options.normalize = options.markedOnly = true;
    options.after = app::chop::AfterExport::LoadTrack;
    app::chop::Progress progress;
    auto plan = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(plan);
    for (auto& slice : plan->slices)
        slice.trimSilence = true;
    plan->slices[0].marked = plan->slices[2].marked = true;
    plan->slices[0].reverse = true;
    plan->slices[2].mono = true;
    options.edited = std::make_shared<app::chop::SlicePlan>(plan.value());
    auto exported = app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress);
    REQUIRE(exported);
    CHECK(exported->files == 2);
    REQUIRE(exported->trackFiles.size() == 1);
    CHECK(exported->chainStarts == std::vector<std::int64_t>{0, 1001});
    services::library::DecodeReport report;
    auto chain = services::library::Decoder::decode(exported->trackFiles[0].path, rate, report);
    REQUIRE(chain);
    REQUIRE(chain->buffer->frames == 1002);
    REQUIRE(chain->buffer->channels == 2);
    for (std::size_t i : {0u, 2u})
    {
        auto heard = app::chop::auditionSlice(plan.value(), i, true, progress);
        REQUIRE(heard);
        const auto& part = *heard.value();
        REQUIRE(part.frames == (i == 0 ? 1001 : 1));
        for (int ch = 0; ch < 2; ++ch)
            CHECK(floatsOf(part, std::min(ch, part.channels - 1)) ==
                  floatsOf(*chain->buffer, ch, part.frames, i == 0 ? 0 : 1001));
    }
    auto quiet = app::chop::auditionSlice(plan.value(), 1, true, progress);
    REQUIRE(quiet);
    CHECK(quiet.value()->frames == 1);
    CHECK(dsp::sampleAt(*quiet.value(), 0, 0) == 0);
    plan->slices[0].mono = true; // the opposite-polarity tail cancels after mixdown
    auto mono = app::chop::auditionSlice(plan.value(), 0, false, progress);
    REQUIRE(mono);
    CHECK(mono.value()->frames == 1);
    CHECK(dsp::sampleAt(*mono.value(), 0, 0) == Catch::Approx(-0.2495));
}

TEST_CASE("CHOP retains the WAV exports when a chain exceeds its playback grid", "[chop]")
{
    Recording recording;
    app::chop::Options options;
    options.parts = model::slice::kTableSlices + 1;
    options.after = app::chop::AfterExport::LoadTrack;
    app::chop::Progress progress;
    auto result = app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress);
    REQUIRE(result);
    CHECK(result->files == options.parts);
    CHECK(result->trackFiles.empty());
    CHECK_FALSE(result->notice.empty());
    CHECK(fs::exists(result->folder / "Take 065.wav"));
    CHECK_FALSE(fs::exists(result->folder / "Take_chain.wav"));
}

TEST_CASE("CHOP keeps kit track numbers across overlong slices and caps the kit at sixteen", "[chop]")
{
    Recording recording;
    constexpr int rate = 8000;
    std::vector<float> signal(rate * 65 + 32, 0.25f);
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), rate, 1, platform::shared::WavSampleFormat::Pcm16));
    REQUIRE(wav.write(signal));
    REQUIRE(wav.close());
    app::chop::Options options;
    options.mode = app::chop::Mode::Manual;
    for (int i = 0; i < base::kTracks; ++i)
        options.cutsSeconds.push_back(65.0 + static_cast<double>(i) / rate);
    app::chop::Progress progress;
    options.after = app::chop::AfterExport::LoadTrack;
    const auto folder = recording.directory / "Samples";
    auto chain = app::chop::exportSlices(recording.input, folder, options, progress);
    REQUIRE(chain);
    CHECK(chain->trackFiles.empty());
    CHECK_FALSE(chain->notice.empty());
    options.after = app::chop::AfterExport::MakeKit;
    auto kit = app::chop::exportSlices(recording.input, folder, options, progress);
    REQUIRE(kit);
    CHECK(kit->files == base::kTracks + 1);
    CHECK(kit->over64Seconds == 1);
    REQUIRE(kit->trackFiles.size() == base::kTracks - 1);
    CHECK(kit->trackFiles.front().offset == 1);
    CHECK(kit->trackFiles.front().path.filename() == "Take 002.wav");
    CHECK(kit->trackFiles.back().offset == base::kTracks - 1);
    CHECK(fs::exists(kit->folder / "Take 017.wav"));
}

TEST_CASE("CHOP confirms track replacement and loads a persistent chain or kit in one undo", "[chop]")
{
    enum class Trial { Chain, Kit, CancelLoading, ProjectChanged, MissingKitFile };
    const auto trial = GENERATE(Trial::Chain, Trial::Kit, Trial::CancelLoading, Trial::ProjectChanged, Trial::MissingKitFile);
    const bool kit = trial != Trial::Chain;
    Recording recording;
    app::Document document({.dataDir = recording.directory, .resume = false, .autosave = false});
    auto initial = std::make_unique<model::Project>(document.bus().project());
    initial->scenes[1].tracks[1].type = model::TrackType::Midi;
    document.bus().replaceProject(std::move(initial));
    app::SampleHost samples(base::threads::ThreadMap {}, recording.directory, [&] { return document.bundle(); });
    app::AppContext context;
    context.document = &document;
    context.samples = &samples;
    app::GuiHost host(document.bus(), nullptr, "", {}, context);
    auto& shell = host.shell();
    shell.state().reduceMotion = true;
    shell.state().scene = 2;
    shell.state().selectedTrack = 4;
    double now = 0;
    auto turn = [&](std::int16_t v) { shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, v}, ++now); };
    auto push = [&] { shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now); };
    auto visible = [&](std::string_view text) {
        gui::DrawList draw;
        shell.frame(draw, ++now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == text;
        });
    };
    const auto open = [&] {
        REQUIRE(host.context().openChop(recording.input));
        turn(1); push(); turn(-13); push(); // three slices
        turn(10); push(); turn(kit ? 2 : 1); push(); // AFTER EXPORT
        turn(-2); push(); // EXPORT TO SAMPLES
        REQUIRE(visible("EXPORT CHOPS"));
        push(); // accept the folder name
        REQUIRE(visible(kit ? "MAKE KIT" : "LOAD TO TRACK"));
    };
    open();
    push(); // default button cancels
    CHECK_FALSE(fs::exists(recording.directory / "Samples" / "Take chops"));
    CHECK(document.bus().project().samples.empty());
    // Cancelling leaves the original CHOP settings focused on EXPORT TO SAMPLES.
    REQUIRE(shell.popupDepth() == 1);
    push();
    REQUIRE(visible("EXPORT CHOPS"));
    push();
    REQUIRE(visible(kit ? "MAKE KIT" : "LOAD TO TRACK"));
    turn(1); push();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    if (trial == Trial::CancelLoading || trial == Trial::ProjectChanged || trial == Trial::MissingKitFile)
    {
        while (samples.pool().pendingCount() == 0 && std::chrono::steady_clock::now() < deadline)
        {
            host.router().frame(++now);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(samples.pool().pendingCount() == 1);
        if (trial == Trial::CancelLoading)
            shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++now);
        else if (trial == Trial::ProjectChanged)
            document.bus().replaceProject(std::make_unique<model::Project>());
        else
            REQUIRE(fs::remove(recording.directory / "Samples" / "Take chops" / "Take 003.wav"));
        do
        {
            samples.frame();
            host.router().frame(++now);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        while (samples.pool().pendingCount() && std::chrono::steady_clock::now() < deadline);
        CHECK(samples.pool().pendingCount() == 0);
        CHECK(document.bus().project().samples.empty());
        CHECK_FALSE(document.bus().canUndo());
        CHECK(fs::exists(recording.directory / "Samples" / "Take chops" / "Take 001.wav"));
        return;
    }
    while (document.bus().project().samples.empty() && std::chrono::steady_clock::now() < deadline)
    {
        host.router().frame(++now);
        samples.frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto& project = document.bus().project();
    REQUIRE_FALSE(project.samples.empty());
    const auto& scene = project.scenes[1];
    const auto& track = scene.tracks[kit ? 0 : 3];
    REQUIRE_FALSE(track.playback.sample.empty());
    const auto* ref = project.sample(track.playback.sample);
    REQUIRE(ref);
    CHECK(ref->path.starts_with("$Lib/Samples/Take chops/"));
    CHECK(scene.tracks[1].type == model::TrackType::Midi);
    CHECK(scene.tracks[1].playback.sample.empty());
    CHECK(project.scenes[0].tracks[0].playback.sample.empty());
    if (kit)
    {
        CHECK_FALSE(scene.tracks[2].playback.sample.empty());
        CHECK(scene.tracks[3].playback.sample.empty());
    }
    else
    {
        CHECK(track.playback.length == 44100);
        auto grid = domain::slice::slicePoints(track.slices, track.playback.length);
        REQUIRE(grid.count == 3);
        app::chop::Progress progress;
        app::chop::Options options;
        options.parts = 3;
        auto result = app::chop::planSlices(recording.input, options, progress);
        REQUIRE(result);
        for (int i = 0; i < 3; ++i)
            CHECK(grid.start(i) == static_cast<std::int64_t>(std::ceil(static_cast<double>(result->boundary(static_cast<std::size_t>(i))) * 44100 / 8000)));
    }
    const auto playback = track.playback;
    const auto slices = track.slices;
    REQUIRE(document.bus().undo());
    CHECK(document.bus().project().samples.empty());
    CHECK(document.bus().project().scenes[1].tracks[kit ? 0 : 3].playback.sample.empty());
    REQUIRE(document.bus().redo());
    auto bundle = document.projectsDir() / "CHOP project.sp16proj";
    REQUIRE(document.saveAs(bundle));
    REQUIRE(document.open(bundle));
    CHECK(document.bus().project().scenes[1].tracks[kit ? 0 : 3].playback == playback);
    CHECK(document.bus().project().scenes[1].tracks[kit ? 0 : 3].slices == slices);
}

TEST_CASE("CHOP loads a 48 kHz chain whose trimmed silent slices are shorter than an engine frame", "[chop]")
{
    // 47999 and 48000 source frames both round up to engine frame 44100, and the last start rounds up to the end.
    Recording recording;
    constexpr int rate = 48000, part = 47999;
    {
        std::vector<float> audio(4 * part, 0.25f);
        std::fill(audio.begin() + part, audio.begin() + 2 * part, 0.0f);
        std::fill(audio.begin() + 3 * part, audio.end(), 0.0f);
        platform::shared::WavWriter wav;
        REQUIRE(wav.open(recording.input.string(), rate, 1, platform::shared::WavSampleFormat::Float32));
        REQUIRE(wav.write(audio));
        REQUIRE(wav.close());
    }
    app::Document document({.dataDir = recording.directory, .resume = false, .autosave = false});
    app::SampleHost samples(base::threads::ThreadMap {}, recording.directory, [&] { return document.bundle(); });
    app::AppContext context;
    context.document = &document;
    context.samples = &samples;
    app::GuiHost host(document.bus(), nullptr, "", {}, context);
    auto& shell = host.shell();
    shell.state().reduceMotion = true;
    shell.state().selectedTrack = 4;
    double now = 0;
    auto turn = [&](int n) {
        shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(n)}, ++now);
    };
    auto push = [&] { shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now); };
    auto back = [&] { shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++now); };
    auto visible = [&](std::string_view label) {
        gui::DrawList draw;
        host.router().frame(++now);
        shell.frame(draw, now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label;
        });
    };
    auto wait = [&](auto ready) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (! ready() && std::chrono::steady_clock::now() < until)
        {
            samples.frame();
            host.router().frame(++now);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ready();
    };
    REQUIRE(host.context().openChop(recording.input));
    turn(1); push(); turn(-12); push(); // four equal slices
    turn(10); push(); turn(1); push();  // AFTER EXPORT: LOAD TO TRACK
    turn(-1); push();                   // EDIT SLICES
    REQUIRE(wait([&] { return visible("WAVEFORM"); }));
    turn(4); push();                    // first slice (after WAVEFORM, CHOP IN PLACE, EXPORT ALL, AUTO SLICE)
    REQUIRE(visible("EDIT SLICE"));
    turn(4); push();                    // PROCESS TARGET: ALL
    turn(12); push();                   // TRIM SILENCE for every slice
    turn(12);
    REQUIRE(visible("TRIM SILENCE   ON"));
    back();
    turn(2); push();                    // EXPORT ALL
    push(); // accept the folder name
    REQUIRE(visible("LOAD TO TRACK"));
    turn(1); push();                    // confirm
    REQUIRE(wait([&] { return ! document.bus().project().samples.empty(); }));
    const auto& track = document.bus().project().scenes[0].tracks[3];
    REQUIRE_FALSE(track.playback.sample.empty());
    const auto grid = domain::slice::slicePoints(track.slices, track.playback.length);
    REQUIRE(grid.count == 4);
    CHECK(grid.start(0) == 0);
    CHECK(grid.start(1) == 44100); // exact: the first slice keeps all of its audio
    CHECK(grid.start(2) == 44101); // one frame after the silent slice's rounded start
    REQUIRE(track.playback.length == 88200); // 96000 joined frames at 48 kHz
    CHECK(grid.start(3) == 88199); // rounded up to the end, then kept on the last frame
    REQUIRE(document.bus().undo());
    CHECK(document.bus().project().scenes[0].tracks[3].playback.sample.empty());
}

TEST_CASE("CHOP waveform knobs move slice 1's start, which the export keeps", "[chop]")
{
    Recording recording; // 8000 frames at 8000 Hz
    Editor e(recording.input, 4, {});
    auto& plan = *e.plan;
    REQUIRE(plan.boundary(1) == 2000);
    // Knob 3 START / 4 END move the selected slice's lines: a detent is the visible span / 128 (8000 / 128 = 62
    // frames at 1x), SHIFT one frame, and a line stops at the file start or a frame short of its neighbour.
    e.turn(hal::Control::Knob3, 2);
    CHECK(plan.boundary(0) == 124);
    e.ui.shift = true;
    e.turn(hal::Control::Knob3, -7);
    CHECK(plan.boundary(0) == 117);
    e.ui.shift = false;
    e.turn(hal::Control::Knob3, -9);
    CHECK(plan.boundary(0) == 0);
    e.turn(hal::Control::Knob3, 99);
    CHECK(plan.boundary(0) == 1999);
    e.turn(hal::Control::Knob3, -99);
    CHECK(plan.boundary(0) == 0);
    e.turn(hal::Control::Knob4, -3);
    CHECK(plan.boundary(1) == 2000 - 3 * 62);
    e.turn(hal::Control::Knob1, 1); // the second slice
    e.turn(hal::Control::Knob3, 1);
    CHECK(plan.boundary(1) == 2000 - 2 * 62);
    // The frames before a moved slice 1 start are in no slice: slice 1 exports from it.
    e.turn(hal::Control::Knob1, -1);
    e.ui.shift = true;
    e.turn(hal::Control::Knob3, 300);
    e.ui.shift = false;
    REQUIRE(plan.boundary(0) == 300);
    app::chop::Options options;
    app::chop::Progress progress;
    options.edited = e.plan;
    options.onlySlice = 0;
    auto written = app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress);
    REQUIRE(written);
    services::library::DecodeReport report;
    REQUIRE(services::library::Decoder::decode(written->folder / "Take 001.wav", 8000, report));
    CHECK(report.source.frames == plan.boundary(1) - 300);
}

TEST_CASE("CHOP finds the zero crossing beside a line in the file, for PCM and compressed audio", "[chop][zero]")
{
    Recording recording;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 8000, 2, platform::shared::WavSampleFormat::Pcm24));
    std::vector<float> input(16000);
    for (std::size_t i = 0; i < 8000; ++i)
        input[2 * i] = input[2 * i + 1] = i / 50 % 2 == 0 ? 0.4f : -0.4f; // a crossing at every multiple of 50
    REQUIRE(wav.write(input));
    REQUIRE(wav.close());
    app::chop::Options options;
    options.parts = 2;
    app::chop::Progress progress;
    auto plan = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(plan);
    const auto source = plan->sourceOnly();
    CHECK(source.slices.empty());
    const auto at = [&](std::int64_t frame, std::int64_t lo, std::int64_t hi, int direction = 0) {
        auto found = app::chop::zeroFrame(source, frame, direction, lo, hi, progress);
        REQUIRE(found);
        return found.value();
    };
    CHECK(at(1010, 0, 8000) == 1000);
    CHECK(at(1040, 0, 8000) == 1050);
    CHECK(at(1050, 0, 8000) == 1050);
    CHECK(at(1040, 0, 1045) == 1000); // between its neighbours
    CHECK(at(1040, 1010, 1045) == 1040);
    CHECK(at(8000, 1, 8000) == 8000); // the file's end stays
    CHECK(at(1010, 0, 8000, 1) == 1050); // a turn goes on, not back
    CHECK(at(1040, 0, 8000, -1) == 1000);
    CHECK(at(1010, 0, 1040, 1) == 1010); // none before the neighbour
    std::ofstream(recording.input, std::ios::binary | std::ios::app) << "more";
    CHECK_FALSE(app::chop::zeroFrame(source, 1040, 0, 0, 8000, progress)); // another file by now
}

TEST_CASE("CHOP in place, ZERO SNAP and TO PAD put a file's cuts on tracks without leaving the editor", "[chop][place]")
{
    Recording recording;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 44100, 1, platform::shared::WavSampleFormat::Pcm16));
    std::vector<float> input(44100);
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = i / 100 % 2 == 0 ? 0.4f : -0.4f; // a crossing at every multiple of 100
    REQUIRE(wav.write(input));
    REQUIRE(wav.close());
    app::Document document({.dataDir = recording.directory, .resume = false, .autosave = false});
    app::SampleHost samples(base::threads::ThreadMap {}, recording.directory, [&] { return document.bundle(); });
    app::AppContext context;
    context.document = &document;
    context.samples = &samples;
    app::GuiHost host(document.bus(), nullptr, "", {}, context);
    auto& shell = host.shell();
    shell.state().reduceMotion = true;
    shell.state().selectedTrack = 3;
    double now = 0;
    const auto turn = [&](int n) {
        shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(n)}, ++now);
    };
    const auto push = [&] { shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now); };
    const auto visible = [&](std::string_view label) {
        gui::DrawList draw;
        host.router().frame(++now);
        samples.frame();
        shell.frame(draw, now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label;
        });
    };
    const auto wait = [&](auto ready) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (! ready() && std::chrono::steady_clock::now() < until)
        {
            host.router().frame(++now);
            samples.frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ready();
    };
    const auto& tracks = document.bus().project().scenes[0].tracks;
    REQUIRE(host.context().openChopAt(recording.input, {0.0, 0.25, 0.5}));
    REQUIRE(wait([&] { return visible("WAVEFORM"); }));
    push();
    REQUIRE(visible("CHOP WAVEFORM"));
    // Knob 1 to slice 2 (11025 frames in), knob 3 one coarse detent up: 344 frames on, then the crossing beside it.
    host.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob1, 1}, ++now);
    host.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 1}, ++now);
    REQUIRE(wait([&] { return visible("SLICE 2 / 3     0.259 - 0.500 s     PADS 1-3"); })); // 11400 / 44100
    // Zoomed in, a detent is finer than the crossings are apart (100 frames): every one still moves on to the next.
    const auto label = [](std::int64_t start) {
        char text[96];
        std::snprintf(text, sizeof text, "SLICE 2 / 3     %.3f - 0.500 s     PADS 1-3", static_cast<double>(start) / 44100.0);
        return std::string(text);
    };
    for (int i = 0; i < 6; ++i)
        shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, ++now); // × 8: 43 frames a detent
    for (int i = 1; i <= 3; ++i)
    {
        host.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 1}, ++now);
        REQUIRE(wait([&] { return visible(label(11400 + 100 * i)); }));
    }
    host.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, -1}, ++now);
    REQUIRE(wait([&] { return visible(label(11600)); }));
    for (int i = 0; i < 2; ++i)
    {
        host.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, -1}, ++now);
        REQUIRE(wait([&] { return visible(label(11500 - 100 * i)); }));
    }
    // TO PAD, then hit pad 7: the slice is a file of its own there, the editor still open.
    shell.dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown, 0, 0, 658, 369}, ++now);
    REQUIRE(visible("SLICE 2 TO PAD"));
    host.control({hal::ControlEvent::Kind::Press, hal::Control::Pad7, 100}, ++now);
    REQUIRE(wait([&] { return ! tracks[6].playback.sample.empty(); }));
    CHECK(tracks[6].playback.length == 22050 - 11400);
    CHECK(visible("CHOP WAVEFORM"));
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++now);
    REQUIRE(visible("CHOP IN PLACE ON TRACK 3"));
    turn(1); push();
    turn(1); push(); // confirm
    REQUIRE(wait([&] { return ! tracks[2].playback.sample.empty(); }));
    CHECK(tracks[2].playback.length == 44100); // the file itself, no chain
    const auto* ref = document.bus().project().sample(tracks[2].playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(ref->path.ends_with("Take.wav"));
    const auto grid = domain::slice::slicePoints(tracks[2].slices, 44100);
    REQUIRE(grid.count == 3);
    CHECK(grid.start(0) == 0);
    CHECK(grid.start(1) == 11400);
    CHECK(grid.start(2) == 22050);
    REQUIRE(document.bus().undo());
    CHECK(tracks[2].playback.sample.empty());
    CHECK_FALSE(tracks[6].playback.sample.empty());
}

TEST_CASE("CHOP AUTO SLICE cuts only between a kept first start and end", "[chop]")
{
    Recording recording; // 8000 frames of one level at 8000 Hz
    app::chop::Progress progress;
    const auto bounds = [&](const app::chop::Options& options) {
        auto plan = app::chop::planSlices(recording.input, options, progress);
        REQUIRE(plan);
        std::vector<std::int64_t> out;
        for (const auto& slice : plan->slices)
            out.push_back(slice.start);
        out.push_back(plan->end);
        return out;
    };
    using Bounds = std::vector<std::int64_t>;
    app::chop::Options options;
    options.parts = 4;
    CHECK(bounds(options) == Bounds {0, 2000, 4000, 6000, 8000});
    options.firstFrame = 1000;
    options.endFrame = 7000;
    CHECK(bounds(options) == Bounds {1000, 2500, 4000, 5500, 7000});
    options.zeroSnap = true; // snapping never moves the kept start or end
    CHECK(bounds(options) == Bounds {1000, 2500, 4000, 5500, 7000});
    options.zeroSnap = false;
    options.mode = app::chop::Mode::BeatGrid; // 120 BPM, a beat: 4000 frames from the kept start
    CHECK(bounds(options) == Bounds {1000, 5000, 7000});
    options.mode = app::chop::Mode::Manual; // cuts outside the kept part are left out
    options.cutsSeconds = {0.05, 0.5, 0.9};
    CHECK(bounds(options) == Bounds {1000, 4000, 7000});
    options.mode = app::chop::Mode::Transient; // one level: no onset after the kept start
    CHECK(bounds(options) == Bounds {1000, 7000});
}

TEST_CASE("CHOP AUTO SLICE in the slice editor keeps a moved slice 1 start", "[chop]")
{
    Recording recording; // 8000 frames at 8000 Hz
    app::Document document({.dataDir = recording.directory, .resume = false, .autosave = false});
    app::AppContext context;
    context.document = &document;
    app::GuiHost host(document.bus(), nullptr, "", {}, context);
    auto& shell = host.shell();
    shell.state().reduceMotion = true;
    double now = 0;
    auto turn = [&](int n) {
        shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(n)}, ++now);
    };
    auto push = [&] { shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now); };
    auto visible = [&](std::string_view label) {
        gui::DrawList draw;
        host.router().frame(++now);
        shell.frame(draw, now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label;
        });
    };
    auto wait = [&](auto ready) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (! ready() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };
    const auto first = [](std::int64_t start, std::int64_t end) {
        char label[96];
        std::snprintf(label, sizeof(label), "001   %.3f - %.3f s", static_cast<double>(start) / 8000.0,
                      static_cast<double>(end) / 8000.0);
        return std::string(label);
    };
    REQUIRE(host.context().openChop(recording.input));
    turn(1); push(); turn(-12); push(); // four equal slices
    turn(9); push(); // EDIT SLICES
    REQUIRE(wait([&] { return visible("WAVEFORM"); }));
    push(); // WAVEFORM
    REQUIRE(visible("CHOP WAVEFORM"));
    host.control({hal::ControlEvent::Kind::Press, hal::Control::Shift}, ++now);
    host.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 37}, ++now); // slice 1 starts 37 frames in
    host.control({hal::ControlEvent::Kind::Release, hal::Control::Shift}, ++now);
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++now);
    REQUIRE(visible(first(37, 2000)));
    turn(3); push(); // AUTO SLICE (after WAVEFORM, CHOP IN PLACE, EXPORT ALL)
    REQUIRE(visible("AUTO SLICE"));
    turn(1); push(); // confirm
    // EQUAL 4 again over [37, 8000): 7963 frames, the first cut at 37 + 1990.
    REQUIRE(wait([&] { return visible(first(37, 2027)); }));
}

TEST_CASE("CHOP Paul Stretch keeps cancelling stereo silent in normalized mono", "[chop][paulstretch]")
{
    Recording recording;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 8000, 2, platform::shared::WavSampleFormat::Float32));
    std::vector<float> audio(16000);
    for (std::size_t i = 0; i < audio.size(); i += 2)
    {
        audio[i] = static_cast<float>(0.25 * std::sin(0.13 * static_cast<double>(i)));
        audio[i + 1] = -audio[i];
    }
    REQUIRE(wav.write(audio));
    REQUIRE(wav.close());
    app::chop::Options options;
    options.parts = 1;
    options.normalize = true;
    app::chop::Progress progress;
    auto generated = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(generated);
    auto plan = std::make_shared<app::chop::SlicePlan>(std::move(generated.value()));
    auto& slice = plan->slices.front();
    slice.paulStretch = slice.mono = true;
    slice.paul = {1.5, 16384};
    options.edited = plan;
    const std::vector<float> silence(12000, 0.0f);
    auto preview = app::chop::auditionSlice(*plan, 0, true, progress);
    REQUIRE(preview);
    CHECK(preview.value()->channels == 1);
    CHECK(floatsOf(*preview.value(), 0) == silence);
    auto result = app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress);
    REQUIRE(result);
    services::library::DecodeReport report;
    auto output = services::library::Decoder::decode(result->folder / "Take 001.wav", 8000, report);
    REQUIRE(output);
    CHECK(output->buffer->channels == 1);
    CHECK(floatsOf(*output->buffer, 0) == silence);
}

TEST_CASE("CHOP Paul Stretch matches its normalized audition, marked exports and chain boundaries", "[chop][paulstretch]")
{
    Recording recording;
    app::chop::Options options;
    options.parts = 3;
    options.normalize = true;
    options.after = app::chop::AfterExport::LoadTrack;
    options.folderStem = "Atmosphere";
    options.markedOnly = true;
    app::chop::Progress progress;
    auto generated = app::chop::planSlices(recording.input, options, progress);
    REQUIRE(generated);
    auto plan = std::make_shared<app::chop::SlicePlan>(std::move(generated.value()));
    options.edited = plan;
    auto& first = plan->slices[0];
    CHECK_FALSE(plan->processed());
    first.marked = first.paulStretch = true;
    CHECK(plan->processed()); // CHOP IN PLACE must never drop the stretch
    first.paul = {1.5, 4096};
    first.reverse = true;
    first.durationRatio = 2.0;
    first.semitones = 12;
    plan->slices[2].marked = true;
    const auto expected = first.paul.frames(plan->boundary(1));
    auto audition = app::chop::auditionSlice(*plan, 0, true, progress);
    REQUIRE(audition);
    CHECK(audition.value()->frames == expected);
    auto result = app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress);
    REQUIRE(result);
    REQUIRE(result->chainStarts == std::vector<std::int64_t>{0, expected});
    CHECK(result->files == 2);
    CHECK(result->folder.filename() == "Atmosphere chops");
    services::library::DecodeReport report;
    auto chain = services::library::Decoder::decode(result->folder / "Take_chain.wav", 8000, report);
    REQUIRE(chain);
    REQUIRE(chain->buffer->frames == expected + plan->end - plan->boundary(2));
    const auto rendered = floatsOf(*chain->buffer, 0, expected);
    CHECK(rendered == floatsOf(*audition.value(), 0));
    float peak = 0;
    for (float v : rendered)
        peak = std::max(peak, std::abs(v));
    CHECK(peak == Catch::Approx(0.988553).margin(1e-5));
    CHECK_FALSE(fs::exists(result->folder / "Take 002.wav"));
    CHECK(fs::exists(result->folder / "Take 003.wav"));
    options.folderStem = "../invalid";
    CHECK_FALSE(app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress));
}
