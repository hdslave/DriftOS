#include "domain/Render.h"

#include "base/FxSlot.h"

#include "base/Log.h"
#include "base/rt/RealtimeContract.h"
#include "domain/Arrangement.h"
#include "domain/EngineSync.h"
#include "domain/FxEdits.h"
#include "domain/SliceEdits.h"
#include "domain/WaveSource.h"
#include "dsp/SampleBuffer.h"
#include "edit/ChangeSet.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxModel.h"
#include "engine/voice/wave/WaveTable.h"
#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "plugin/host/OfflinePlugins.h"
#include "plugin/host/PluginRef.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <system_error>
#include <utility>

namespace domain::render
{
namespace
{
using engine::Engine;
namespace eb = engine::bridge;

std::size_t at(int i) noexcept { return static_cast<std::size_t>(i); }
bool isPrint(const Job& job) noexcept { return job.instrumentOnly && job.source == Source::Track; }

constexpr std::array kMixPorts {engine::OutPort::Main, engine::OutPort::Out34, engine::OutPort::Out56,
                                engine::OutPort::Out78};
static_assert(kMixPorts.size() == static_cast<std::size_t>(Output::Count));

constexpr float kSilence = 3.1622776e-5f; // −90 dBFS
constexpr double kNormalizeTarget = 0.8912509381337456; // −1 dBFS (REN-011)
constexpr int kSettleBlocks = 16; // the project's messages (≤ 512 a block) and sample swaps are in before PLAY

double tempoOf(const model::Project& p, int scene) noexcept
{
    const auto& s = p.scenes[at(scene & (base::kScenes - 1))];
    return s.bpm && *s.bpm >= arrangement::kMinBpm ? *s.bpm : p.settings.tempo;
}

std::int64_t framesOf(double sixteenths, double bpm, double rate) noexcept
{
    return static_cast<std::int64_t>(std::llround(sixteenths * 15.0 / std::max(bpm, 1.0) * rate)); // 1/16 = 15/bpm s
}

void clearBuses(model::Scene& scene) noexcept
{
    scene.sendFx.type = scene.masterFx.type = model::EffectType::Off;
    for (auto& fx : scene.sendFxExtra)
        fx.type = model::EffectType::Off;
    for (auto& fx : scene.masterFxExtra)
        fx.type = model::EffectType::Off;
}

// Leaves only the stem's track to hear, through its inserts. The other tracks lose their sound (their samples and
// plug-ins are not installed either) and keep their notes: in a song they choke it, duck it and make room for it as in
// the mix, and every mute and solo is the song's. A pattern's stem plays even when its track is muted. There the others
// are muted, at the pattern too: a step's MUTE lock does not lift that one.
void isolate(model::Scene& scene, const Job& job)
{
    const int keep = job.track & (base::kTracks - 1);
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& tr = scene.tracks[at(t)];
        if (t == keep)
        {
            tr.send.amount = 0;
            tr.output = model::OutputAssign::Master; // 8CH would play a mono output on one side only
        }
        else
            for (auto& fx : tr.insertFx)
                fx.type = model::EffectType::Off;
        if (job.source == Source::Track)
        {
            tr.solo = false;
            tr.mute = t != keep;
        }
    }
    if (job.source == Source::Track)
        for (auto& pat : scene.patterns)
        {
            pat.trackSolos.fill(false);
            pat.trackMutes.fill(true);
            pat.trackMutes[at(keep)] = false;
        }
    clearBuses(scene);
}

// A print captures its instrument dry. The other tracks stay as they are: they still send their programmed chokes.
void isolatePrint(model::Scene& scene, int keep)
{
    const auto on = [](bool solo) { return solo; };
    auto& tr = scene.tracks[at(keep)];
    tr.solo = std::any_of(scene.tracks.begin(), scene.tracks.end(), [](const auto& peer) { return peer.solo; });
    tr.mute = false;
    tr.send.amount = 0;
    for (auto& pat : scene.patterns)
    {
        pat.trackSolos[at(keep)] = std::any_of(pat.trackSolos.begin(), pat.trackSolos.end(), on);
        pat.trackMutes[at(keep)] = false;
    }
    clearBuses(scene);
}

// The project as the job hears it.
std::unique_ptr<model::Project> prepared(const model::Project& source, const Job& job)
{
    auto p = std::make_unique<model::Project>(source);
    model::capLengths(*p, job.maxSteps); // as BAR MODE plays them
    if (job.ignoreSceneBpm)
        for (auto& scene : p->scenes)
            scene.bpm.reset();
    const int s = job.scene & (base::kScenes - 1);
    p->settings.currentScene = s;
    p->settings.currentPattern = job.pattern & (base::kPatterns - 1);
    p->settings.playArrangement = playsSong(job.source);
    if (isPrint(job))
        p->settings.tempo = printTempo(source, s, job.ignoreSceneBpm);
    else if (! playsSong(job.source))
        p->settings.tempo = tempoOf(*p, s); // the scene's BPM from the first block on
    if (isPrint(job)) // a print plays one pattern and stays in it
    {
        auto& scene = p->scenes[at(s)];
        isolatePrint(scene, job.track & (base::kTracks - 1));
        scene.follow = {}; // no FOLLOW ACTIONS move on from it
        for (auto& pat : scene.patterns)
            pat.follow = {};
    }
    else if (isStem(job.source))
        for (auto& scene : p->scenes) // a song, or a FOLLOW ACTION, may play any
            isolate(scene, job);
    return p;
}

void put16(std::vector<std::byte>& b, std::uint32_t v)
{
    b.push_back(static_cast<std::byte>(v & 0xFFu));
    b.push_back(static_cast<std::byte>((v >> 8) & 0xFFu));
}
void put32(std::vector<std::byte>& b, std::uint32_t v)
{
    put16(b, v & 0xFFFFu);
    put16(b, v >> 16);
}
void tag(std::vector<std::byte>& b, const char (&t)[5])
{
    for (int i = 0; i < 4; ++i) // lint-ok: a RIFF tag has four characters
        b.push_back(static_cast<std::byte>(t[i]));
}

int wavSampleBytes(int bitDepth) noexcept
{
    return bitDepth >= 32 ? 4 : bitDepth == 16 ? 2 : 3; // lint-ok: bytes per sample of the bit depths
}

constexpr std::int64_t kWavHeader = 44;     // lint-ok: the canonical WAV header size
constexpr std::int64_t kFloatFrame = 8;     // lint-ok: bytes of a stereo frame of 32-bit float
constexpr std::int64_t kScalePiece = 16384; // frames WavStream::settle() scales a call

} // namespace

std::vector<std::byte> wavHeader(std::size_t n, unsigned channels, double sampleRate, int bitDepth)
{
    const bool isFloat = bitDepth >= 32; // lint-ok: bit depths
    const int bytes = wavSampleBytes(bitDepth);
    const auto dataBytes = static_cast<std::uint32_t>(n * channels * static_cast<std::size_t>(bytes));
    std::vector<std::byte> b;
    tag(b, "RIFF");
    put32(b, 36 + dataBytes); // lint-ok: header bytes after the RIFF size
    tag(b, "WAVE");
    tag(b, "fmt ");
    put32(b, 16);                  // lint-ok: the fmt chunk's size
    put16(b, isFloat ? 3u : 1u);   // IEEE float / PCM
    put16(b, channels);
    const auto rate = static_cast<std::uint32_t>(std::lround(sampleRate));
    put32(b, rate);
    put32(b, rate * channels * static_cast<std::uint32_t>(bytes));
    put16(b, channels * static_cast<std::uint32_t>(bytes));
    put16(b, static_cast<std::uint32_t>(isFloat ? 32 : bitDepth)); // lint-ok: bits per sample
    tag(b, "data");
    put32(b, dataBytes);
    return b;
}

namespace
{
// The samples as a file of this depth has them, left and right in turn (no right: mono), after what `b` holds.
void appendSamples(std::vector<std::byte>& b, std::span<const float> left, std::span<const float> right, double gain,
                   int bitDepth)
{
    const bool isFloat = bitDepth >= 32; // lint-ok: bit depths
    const int bytes = wavSampleBytes(bitDepth);
    const auto sample = [&](float v) {
        const double x = static_cast<double>(v) * gain;
        if (isFloat)
        {
            const float f = static_cast<float>(x);
            std::uint32_t u = 0;
            std::memcpy(&u, &f, sizeof u);
            put32(b, u);
            return;
        }
        const double full = bytes == 2 ? 32768.0 : 8388608.0; // as the readers divide: a sample at unity comes back
        const auto q = static_cast<std::int32_t>(std::min(std::round(std::clamp(x, -1.0, 1.0) * full), full - 1));
        const auto u = static_cast<std::uint32_t>(q);
        b.push_back(static_cast<std::byte>(u & 0xFFu));
        b.push_back(static_cast<std::byte>((u >> 8) & 0xFFu));
        if (bytes == 3)
            b.push_back(static_cast<std::byte>((u >> 16) & 0xFFu)); // lint-ok: the third byte
    };
    const auto n = right.empty() ? left.size() : std::min(left.size(), right.size());
    for (std::size_t i = 0; i < n; ++i)
    {
        sample(left[i]);
        if (! right.empty())
            sample(right[i]);
    }
}

double normalizeGain(float peak) noexcept { return peak > 0 ? kNormalizeTarget / static_cast<double>(peak) : 1.0; }

double decibels(double peak) noexcept { return peak > 0 ? 20.0 * std::log10(peak) : -120.0; }

// The scenes the job plays (bit s): its own, or the arrangement's rows'.
std::uint32_t scenesOf(const model::Project& p, const Job& job) noexcept
{
    if (! playsSong(job.source))
        return 1u << (job.scene & (base::kScenes - 1));
    std::uint32_t m = 0;
    for (const auto& row : p.arrangement.sections)
        m |= 1u << (row.scene & (base::kScenes - 1));
    return m;
}

// scenesOf, and every scene for a pattern that repeats under a FOLLOW ACTION: from the second pass on it may play any.
std::uint32_t reachedScenesOf(const model::Project& p, const Job& job) noexcept
{
    const bool follows = ! playsSong(job.source) && job.repeats > 1 &&
                         p.scenes[at(job.scene & (base::kScenes - 1))].follow.on();
    return follows ? UINT32_MAX : scenesOf(p, job);
}

// Every effect the job's scenes have, made before the first block: it plays as with one of every type in every slot, in a
// fraction of the memory. The scene the engine starts in counts too, a song's first row may leave it.
void holdEffects(Engine& engine, const model::Project& p, const Job& job)
{
    auto& bank = engine.fx();
    const auto scenes = reachedScenesOf(p, job) | 1u << (job.scene & (base::kScenes - 1));
    for (int s = 0; s < base::kScenes; ++s)
    {
        if (((scenes >> s) & 1u) == 0)
            continue;
        const auto state = engine::fxbank::sceneState(p, s, bank, 0);
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
        {
            const auto& slot = bank.slot(e);
            if (const int type = state.slot[at(e)].type; type >= 0 && ! slot.hasInstance(type))
                std::unique_ptr<fx::EffectBase>(bank.adopt(e, type, slot.makeInstance(type).release())).reset();
        }
    }
}

// The song's length in frames, as far as a render goes. A row without a tempo of its own keeps the one before it, as
// the arranger does.
std::int64_t songFrames(const model::Project& p, double rate) noexcept
{
    std::int64_t total = 0;
    double tempo = p.settings.tempo;
    for (const auto& row : p.arrangement.sections)
    {
        tempo = row.bpm.value_or(tempo);
        total += framesOf(static_cast<double>(arrangement::length16(p, row)), tempo, rate);
    }
    return std::min(total, static_cast<std::int64_t>(OfflineRender::kMaxSeconds * rate));
}

double patternSixteenths(const model::Project& p, const Job& job) noexcept
{
    const auto& scene = p.scenes[at(job.scene & (base::kScenes - 1))];
    const auto& pattern = scene.patterns[at(job.pattern & (base::kPatterns - 1))];
    return static_cast<double>(std::max(job.repeats, 1)) * model::playedSteps(pattern.length, job.maxSteps);
}

bool hasSteps(const model::Pattern& pattern, int track) noexcept
{
    const auto& cells = pattern.cells[at(track)];
    return std::any_of(cells.begin(), cells.begin() + std::clamp(pattern.length, 0, base::kStepsPerPattern),
                       [](const auto& cell) { return cell.trig == model::Trig::Full || cell.trig == model::Trig::Half; });
}

// Whether a step of the track plays in the job: in its pattern, in the rows of a song, or in any that may follow.
bool heardIn(const model::Project& p, const Job& job, int scene, int track) noexcept
{
    const auto& patterns = p.scenes[at(scene)].patterns;
    if (playsSong(job.source))
        return std::any_of(p.arrangement.sections.begin(), p.arrangement.sections.end(), [&](const auto& row) {
            return row.scene == scene && hasSteps(patterns[at(row.pattern & (base::kPatterns - 1))], track);
        });
    if (job.repeats > 1 && p.scenes[at(job.scene & (base::kScenes - 1))].follow.on())
        return std::any_of(patterns.begin(), patterns.end(), [&](const auto& pattern) { return hasSteps(pattern, track); });
    return hasSteps(patterns[at(job.pattern & (base::kPatterns - 1))], track);
}

// Where a plug-in sits, as the render's report names it (1-based).
std::string placeOf(int scene, int track, int fxSlot)
{
    std::string w = "scene " + std::to_string(scene + 1);
    const auto slot = static_cast<base::FxSlot>(fxSlot);
    if (fxSlot < 0 || base::insertFxUnit(slot) >= 0)
        w += " track " + std::to_string(track + 1);
    if (fxSlot >= 0)
        w += std::string(" ") + std::string(base::effectSlotTab(slot));
    return w;
}
} // namespace

std::vector<SampleTrack> sampleTracksOf(const model::Project& p, const Job& job)
{
    std::vector<SampleTrack> out;
    const auto scenes = reachedScenesOf(p, job);
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (((scenes >> s) & 1u) == 0 ||
                (isStem(job.source) && t != (job.track & (base::kTracks - 1))))
                continue;
            const auto& track = p.scenes[at(s)].tracks[at(t)];
            if (track.isFrozen() || (track.type == model::TrackType::Sample && ! track.playback.sample.empty()))
                out.push_back({s, t, track.isFrozen() || heardIn(p, job, s, t)});
        }
    return out;
}

std::int64_t nominalFrames(const model::Project& project, const Job& job)
{
    const auto p = prepared(project, job);
    return playsSong(job.source) ? songFrames(*p, base::kEngineRate)
                                 : framesOf(patternSixteenths(*p, job), p->settings.tempo, base::kEngineRate);
}

std::uint16_t songTracks(const model::Project& p) noexcept
{
    Job song;
    song.source = Source::Arrangement;
    std::uint16_t tracks = 0;
    for (auto scenes = scenesOf(p, song); scenes != 0; scenes &= scenes - 1)
    {
        const auto& scene = p.scenes[at(std::countr_zero(scenes))];
        for (int t = 0; t < base::kTracks; ++t)
            if (const auto& track = scene.tracks[at(t)];
                track.type != model::TrackType::Deck // (a render plays no songs from files: a stem would be silent)
                && (track.type != model::TrackType::Sample || p.sample(track.playback.sample) != nullptr))
                tracks = static_cast<std::uint16_t>(tracks | 1u << t);
    }
    return tracks;
}

double printTempo(const model::Project& project, int scene, bool ignoreSceneBpm) noexcept
{
    return model::musictime::clampBpm(ignoreSceneBpm ? project.settings.tempo : tempoOf(project, scene));
}

struct OfflineRender::Rig
{
    struct Wave
    {
        wave::Source source;
        std::vector<std::pair<int, int>> tracks; // the scenes and tracks that share the table
    };

    plugin::host::PrintCapture instrument{};
    std::unique_ptr<Engine> engine;
    std::unique_ptr<eb::EngineBridge> bridge;
    std::unique_ptr<EngineSync> sync;
    std::unique_ptr<plugin::host::OfflinePlugins> plugins; // the job's CLAP instances (null = none hosted)
    std::unique_ptr<model::Project> project;
    std::vector<Wave> waves; // TIME STRETCH WAVE's tables still to build
    std::vector<std::vector<float>> bufs;
    std::array<float*, engine::kDirectFirst> out{};
    std::array<const float*, Engine::kInputs> in {};
    std::vector<float> silence;
    engine::AudioIO io;
    bool dryPrint = false;
    std::uint64_t blocks = 0;

    ~Rig()
    {
        sync.reset();
        bridge.reset();  // the engine is not running: frees what it holds (its plug-in references too)
        plugins.reset(); // the last references: each instance is stopped (if processing), deactivated, destroyed here
        engine.reset();
    }

    void install(const Wave& w, const std::shared_ptr<const engine::voice::wave::WaveTable>& table)
    {
        using engine::voice::wave::WaveTableRef;
        for (const auto& [s, t] : w.tracks)
            bridge->install(eb::InstallKind::WaveTable, s, t, std::make_unique<WaveTableRef>(WaveTableRef {table}));
    }

    void block()
    {
        {
            base::rt::ScopedRealtimeThread rt; // the plug-ins' audio thread for this block (offline: they may allocate)
            if (dryPrint)
                engine->processInstrumentBlock();
            else
                engine->process(io);
        }
        ++blocks;
        if (plugins) // between blocks: their main-thread work, on the render's clock
            plugins->idle(static_cast<std::uint32_t>(static_cast<double>(blocks * engine::kBlockFrames) * 1000.0 /
                                                     engine->sampleRate()));
    }
};

OfflineRender::OfflineRender(const model::Project& project, const Job& job, const SampleLookup& samples,
                             const Plugins& plugins, const WaveLookup& waves, Sink sink)
    : rig_(std::make_unique<Rig>()), sink_(std::move(sink)), job_(job)
{
    auto& r = *rig_;
    const bool printing = isPrint(job);
    if (playsSong(job.source) && job.remainder == Remainder::Wrap)
        job_.remainder = Remainder::Leave;
    r.dryPrint = printing && ! samples;
    if (! r.dryPrint)
        r.project = prepared(project, job);
    r.engine = std::make_unique<Engine>();
    if (r.dryPrint)
        r.engine->prepareInstrumentPrint();
    else
    {
        engine::EngineConfig config;
        config.fxInstances = printing ? fx::Instances::OnDemand // the capture precedes the inserts
                                      : fx::Instances::Held;
        if (! isStem(job.source))
            for (const auto port : kMixPorts)
                config.topology.outputs |= engine::bit(port);
        r.engine->stretchBank().select(job.stretchBackend);
        r.engine->stretchBank().setOffline();
        r.engine->prepare(config);
        // A song ends with a transport stop. Tail renders must end loops but let the final one-shots
        // and effects decay, independently of the live STOP button's sample policy.
        if (job_.remainder != Remainder::Cut)
            r.engine->setStopSamples(Engine::StopSamples::Loops);
        if (! printing)
            holdEffects(*r.engine, *r.project, job);
    }
    r.bridge = std::make_unique<eb::EngineBridge>(*r.engine);
    r.sync = std::make_unique<EngineSync>(*r.bridge, r.engine->fx());
    if (! r.dryPrint)
    {
        r.bufs.assign(engine::kDirectFirst, std::vector<float>(engine::kBlockFrames, 0.0f));
        for (int c = 0; c < engine::kDirectFirst; ++c)
            r.out[at(c)] = r.bufs[at(c)].data();
        r.silence.assign(engine::kBlockFrames, 0.0f);
        for (auto& i : r.in)
            i = r.silence.data();
        r.io.in = r.in.data();
        r.io.numIn = Engine::kInputs;
        r.io.out = r.out.data();
        r.io.numOut = engine::kDirectFirst;
        r.io.frames = engine::kBlockFrames;
    }
    if (samples)
    {
        const int only = isStem(job.source) && ! printing ? job.track & (base::kTracks - 1) : -1;
        r.sync->setSampleHook([&r, samples, only](const model::Project& from, int s, int t) {
            if (only >= 0 && t != only)
                return; // a stem hears its own track only
            const auto sample = samples(s, t);
            r.bridge->installSample(s, t, sample.buffer, false, sample.bpm);
            if (sample.buffer == nullptr)
                return;
            // Without its own table a track plays 16 equal slices, whatever the pads play.
            const auto& slices = from.scenes[at(s)].tracks[at(t)].slices;
            r.bridge->install(eb::InstallKind::SliceMap, s, t, std::make_unique<model::slice::SliceTable>(
                                                                   slice::buildTable(slices, sample.buffer->frames)));
        });
    }
    // A dry print only reads its source during construction. No second project snapshot per pattern.
    const auto& p = r.dryPrint ? project : *r.project;
    const int scene = job.scene & (base::kScenes - 1);
    const int pattern = job.pattern & (base::kPatterns - 1);
    const double bpm = r.dryPrint ? printTempo(p, scene, job.ignoreSceneBpm) : p.settings.tempo;
    if (r.dryPrint)
    {
        r.sync->startMaxPatternSteps(job.maxSteps);
        r.sync->installPrintScene(p, scene, pattern, job.track & (base::kTracks - 1), bpm);
    }
    else
        r.sync->installProject(p);
    if (samples)
        listWaves(p, samples, waves);
    hostPlugins(p, plugins);
    if (printing && (r.sync->stats().failed || ! out_.missing.empty()))
    {
        if (out_.missing.empty())
            out_.missing.emplace_back("Could not prepare the scene for freezing");
        rig_.reset();
        done_ = true;
        return;
    }

    out_.sampleRate = r.engine->sampleRate();
    if (playsSong(job.source))
    {
        eb::SwitchMsg m;
        m.op = eb::SwitchOp::ArrangerStart;
        m.value = 0;
        r.bridge->post(m);
        for (const auto& row : p.arrangement.sections)
            out_.sixteenths += static_cast<double>(arrangement::length16(p, row));
        if (! sink_)
        {
            // At once: a vector that grows holds minutes of audio twice while it moves.
            const double tail = job_.remainder == Remainder::Cut ? 0.0 : kMaxTailSeconds;
            const auto frames = static_cast<std::size_t>(songFrames(p, out_.sampleRate)) +
                                static_cast<std::size_t>(tail * out_.sampleRate) + 4 * engine::kBlockFrames;
            out_.left.reserve(frames);
            out_.right.reserve(frames);
        }
    }
    else
    {
        eb::SwitchMsg m;
        m.op = eb::SwitchOp::Request;
        m.scene = static_cast<std::uint8_t>(scene);
        m.pattern = static_cast<std::uint8_t>(pattern);
        r.bridge->post(m);
        out_.sixteenths = patternSixteenths(p, job);
        nominal_ = framesOf(out_.sixteenths, bpm, out_.sampleRate);
    }
    if (printing)
        r.project.reset(); // the scene, patterns and plug-in state now belong to the private engine
    if (! printing || job.remainder != Remainder::Leave)
        job_.printWindow.reset();
    if (auto& window = job_.printWindow)
    {
        window->first = std::clamp<std::int64_t>(window->first, 0, nominal_);
        window->end = std::clamp(window->end, window->first, nominal_);
        const auto frames = static_cast<std::size_t>(window->end - window->first);
        out_.left.reserve(frames);
        out_.right.reserve(frames);
    }
}

OfflineRender::~OfflineRender() = default;

void OfflineRender::listWaves(const model::Project& p, const SampleLookup& samples, const WaveLookup& live)
{
    auto& waves = rig_->waves;
    const auto scenes = reachedScenesOf(p, job_);
    for (int s = 0; s < base::kScenes; ++s)
    {
        if (((scenes >> s) & 1u) == 0)
            continue;
        const auto& scene = p.scenes[at(s)];
        unsigned tracks = wave::tracksOf(scene);
        if (isStem(job_.source))
            tracks &= 1u << (job_.track & (base::kTracks - 1));
        for (; tracks != 0; tracks &= tracks - 1)
        {
            const int t = std::countr_zero(tracks);
            const auto source = wave::sourceOf(scene.tracks[at(t)].playback, samples(s, t).buffer);
            if (source.buffer == nullptr)
                continue;
            auto it = std::find_if(waves.begin(), waves.end(), [&](const auto& w) { return w.source == source; });
            if (it == waves.end())
                it = waves.insert(it, {source, {}});
            it->tracks.emplace_back(s, t);
        }
    }
    if (! live)
        return;
    std::erase_if(waves, [&](const Rig::Wave& w) {
        const auto table = live(w.source);
        if (table != nullptr)
            rig_->install(w, table);
        return table != nullptr;
    });
}

void OfflineRender::buildWave()
{
    auto& r = *rig_;
    const auto next = std::move(r.waves.back());
    r.waves.pop_back();
    const auto& from = next.source; // the engine holds a reference to its buffer
    r.install(next, engine::voice::wave::build(from.buffer, from.start, from.length, from.size));
}

void OfflineRender::hostPlugins(const model::Project& p, const Plugins& with)
{
    auto& r = *rig_;
    if (with.registry != nullptr)
        r.plugins = std::make_unique<plugin::host::OfflinePlugins>(*with.registry, *r.bridge, r.engine->sampleRate());
    const int keep = isStem(job_.source) ? (job_.track & (base::kTracks - 1)) : -1; // a stem: its track only
    // A mix can fall back to defaults like the live host. A print would permanently record the wrong patch.
    using State = base::Result<std::vector<std::byte>>;
    const auto stateOf = [&](const plugin::host::PluginRef& ref, const std::string& where) -> State {
        if (ref.stateFile.empty())
            return std::vector<std::byte>{};
        auto st = with.state ? with.state(ref.stateFile) : State::failure("The plug-in state is missing");
        if (st || job_.instrumentOnly)
            return st;
        APP_LOG_WARN("render", "%s %s: %s (%s): defaults", where.c_str(), ref.pluginId.c_str(),
                     st.error().message.c_str(), ref.stateFile.c_str());
        return std::vector<std::byte>{};
    };
    // One slot: its binary, its state, then `add`; one that cannot be hosted is reported.
    const auto host = [&](const plugin::host::PluginRef& ref, const std::string& where, const auto& add) {
        base::Result<void> added = base::Result<void>::failure("Plug-ins are not available here");
        if (r.plugins != nullptr)
        {
            auto path = with.binary ? with.binary(ref)
                                    : base::Result<std::string>::failure("The plug-in is not installed", ref.pluginId);
            if (path)
            {
                auto state = stateOf(ref, where);
                added = state ? add(path.value(), state.value()) : base::Result<void>(state.error());
            }
            else
                added = path.error();
        }
        if (added)
            return;
        out_.missing.push_back(where + " " + ref.pluginId + ": " + added.error().message);
        APP_LOG_WARN("render", "%s: rendered as missing", out_.missing.back().c_str());
    };
    const std::uint32_t scenes = scenesOf(p, job_);
    for (int s = 0; s < base::kScenes; ++s)
    {
        if (((scenes >> s) & 1u) == 0)
            continue;
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& tr = p.scenes[at(s)].tracks[at(t)];
            if (tr.type != model::TrackType::Plugin || tr.isFrozen() || tr.plugin.id.empty() ||
                (keep >= 0 && t != keep))
                continue;
            plugin::host::PluginRef ref;
            ref.pluginId = tr.plugin.id;
            ref.stateFile = tr.plugin.state;
            ref.presetRef = tr.plugin.preset;
            ref.bypass = tr.plugin.bypass;
            host(ref, placeOf(s, t, -1),
                 [&](const std::string& path, const std::vector<std::byte>& state)
                 {
                     return r.plugins->addInstrument(s, t, path, ref.pluginId, state, ref.bypass, ref.presetRef,
                                                     job_.instrumentOnly ? &r.instrument : nullptr);
                 });
        }
        if (job_.instrumentOnly)
            continue;
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
        {
            int slot = 0, track = 0;
            fxSlotOfEngine(e, slot, track);
            const auto& fx = fxSlotOf(p, slot, s, track);
            if (fx.type != model::EffectType::Plugin || fx.plugin.id.empty() ||
                (keep >= 0 && (base::insertFxUnit(static_cast<base::FxSlot>(slot)) < 0 || track != keep))) // a stem: its inserts (its SEND and MASTER are off)
                continue;
            plugin::host::PluginRef ref;
            ref.pluginId = fx.plugin.id;
            ref.pathHint = fx.plugin.path;
            ref.stateFile = fx.plugin.state;
            ref.presetRef = fx.plugin.preset;
            host(ref, placeOf(s, track, slot), [&](const std::string& path, const std::vector<std::byte>& state) {
                return r.plugins->addEffect(s, e, path, ref.pluginId, state, ref.presetRef);
            });
        }
    }
}

bool OfflineRender::step(int blocks)
{
    if (done_ || ! rig_)
        return false;
    auto& r = *rig_;
    if (! r.waves.empty() && ! cancelled_)
    {
        buildWave(); // one a call, before the first block: a table can take longer than a UI frame
        return true;
    }
    for (int k = 0; k < blocks && ! done_; ++k)
    {
        if (cancelled_)
        {
            out_.cancelled = true;
            done_ = true;
            break;
        }
        const bool settling = settle_ < kSettleBlocks;
        if (! settling && ! tail_ && nominal_ > 0 && frames_ + engine::kBlockFrames > nominal_ && job_.remainder != Remainder::Cut)
        {
            r.bridge->transport(engine::TransportCmd::Pause); // nothing new starts in the block holding the end
            tail_ = true;
        }
        if (job_.instrumentOnly)
            r.instrument.audio.clear(); // a block the instrument does not render is silence
        r.block();
        if (r.instrument.failed)
        {
            out_.missing.emplace_back("Instrument failed during offline rendering");
            done_ = true;
            break;
        }
        if (settling)
        {
            r.bridge->collect(); // stopped: the messages and sample swaps land, nothing is recorded
            if (++settle_ == kSettleBlocks)
                r.bridge->transport(engine::TransportCmd::Play);
            continue;
        }
        if ((frames_ / engine::kBlockFrames) % 16 == 0) // lint-ok: collect every 16 blocks, not a count
            r.bridge->collect();
        const int output = isStem(job_.source) ? 0 :
            std::min(static_cast<int>(job_.output), static_cast<int>(Output::Count) - 1);
        const auto channel = static_cast<std::size_t>(kMixPorts[at(output)]) * 2;
        const auto* left = job_.instrumentOnly ? r.instrument.audio.l : r.bufs[channel].data();
        const auto* right = job_.instrumentOnly ? r.instrument.audio.r : r.bufs[channel + 1].data();
        std::int64_t first = 0, end = engine::kBlockFrames;
        if (const auto& window = job_.printWindow)
        {
            first = std::max(first, window->first - frames_);
            end = std::min(end, window->end - frames_);
        }
        if (first < end)
        {
            out_.left.insert(out_.left.end(), left + first, left + end);
            out_.right.insert(out_.right.end(), right + first, right + end);
        }
        frames_ += engine::kBlockFrames;
        started_ = true;

        if (playsSong(job_.source) && nominal_ == 0)
        {
            const bool stopped = ! r.engine->transport().playing();
            if (stopped || static_cast<double>(frames_) >= kMaxSeconds * out_.sampleRate)
            {
                nominal_ = frames_;
                if (job_.remainder == Remainder::Cut)
                    finish();
                else
                    tail_ = true;
            }
            continue;
        }
        if (nominal_ > 0 && frames_ >= nominal_)
        {
            if (job_.remainder == Remainder::Cut)
            {
                finish();
                continue;
            }
            // Track the last audible frame in this block. The release need not be stored to measure it.
            const auto elapsed = frames_ - nominal_;
            for (int back = 0; back < engine::kBlockFrames && back < elapsed; ++back)
            {
                const int i = engine::kBlockFrames - 1 - back;
                if (std::fabs(left[i]) < kSilence && std::fabs(right[i]) < kSilence)
                    continue;
                out_.tailFrames = elapsed - back;
                break;
            }
            const auto quietFrames = static_cast<std::int64_t>(0.05 * out_.sampleRate);
            if (elapsed - out_.tailFrames >= quietFrames || static_cast<double>(elapsed) >= kMaxTailSeconds * out_.sampleRate)
                finish();
        }
    }
    if (sink_ && ! deliver())
        out_.cancelled = done_ = true;
    if (done_)
        rig_.reset(); // the job ended (or was cancelled): the engine and its plug-ins go now
    return ! done_;
}

// Gives sink_ the frames that nothing later changes: CUT ends at the nominal length, LEAVE at the last audible frame so
// far, and WRAP puts its tail on the start.
bool OfflineRender::deliver()
{
    auto held = static_cast<std::int64_t>(out_.left.size());
    if (! done_)
    {
        const bool ended = nominal_ > 0 && frames_ >= nominal_;
        if (job_.remainder == Remainder::Wrap || job_.printWindow)
            held = 0;
        else if (ended)
            held = nominal_ + (job_.remainder == Remainder::Leave ? out_.tailFrames : 0) - sent_;
    }
    if (held <= 0 || out_.cancelled)
        return true;
    const auto n = static_cast<std::size_t>(held);
    const auto part = [n](std::vector<float>& from) { // all of it changes hands: WRAP's is a whole pattern
        if (n == from.size())
            return std::exchange(from, {});
        const auto end = from.begin() + static_cast<std::ptrdiff_t>(n);
        std::vector<float> out(from.begin(), end);
        from.erase(from.begin(), end);
        return out;
    };
    sent_ += held;
    return sink_(part(out_.left), part(out_.right));
}

void OfflineRender::finish()
{
    done_ = true;
    const auto rest = nominal_ - sent_; // what sink_ has not had of the nominal length; below 0 in a tail it has begun
    out_.nominalFrames = nominal_;
    const double seconds = static_cast<double>(nominal_) / out_.sampleRate;
    out_.bpm = seconds > 0 ? 240.0 * (out_.sixteenths / 16.0) / seconds : 0.0; // lint-ok: sixteenths per bar
    auto& L = out_.left;
    auto& R = out_.right;
    if (job_.printWindow)
        return; // the two channels already hold exactly the requested frames
    const auto n = static_cast<std::size_t>(std::max<std::int64_t>(rest, 0));
    if (job_.remainder == Remainder::Cut || static_cast<std::int64_t>(L.size()) <= rest)
    {
        L.resize(n, 0.0f);
        R.resize(n, 0.0f);
    }
    else if (job_.remainder == Remainder::Wrap && n > 0)
    {
        for (std::size_t i = n; i < L.size(); ++i)
        {
            L[(i - n) % n] += L[i];
            R[(i - n) % n] += R[i];
        }
        L.resize(n);
        R.resize(n);
    }
    else // LEAVE: up to the last sample above −90 dBFS
    {
        const auto end = static_cast<std::size_t>(rest + out_.tailFrames);
        L.resize(end);
        R.resize(end);
    }
}

int OfflineRender::waveTables() const noexcept
{
    return rig_ ? static_cast<int>(rig_->waves.size()) : 0;
}

float OfflineRender::fraction() const noexcept
{
    if (done_)
        return 1.0f;
    double total = static_cast<double>(nominal_);
    if (playsSong(job_.source) && nominal_ == 0 && rig_)
        total = static_cast<double>(songFrames(*rig_->project, out_.sampleRate));
    if (total <= 0)
        return 0.0f;
    return static_cast<float>(std::min(0.99, static_cast<double>(frames_) / total));
}

Rendered OfflineRender::take()
{
    return std::move(out_);
}

std::vector<std::byte> encodeWav(std::span<const float> left, std::span<const float> right, double sampleRate,
                                 int bitDepth, bool normalize, double& peakDb)
{
    const std::size_t n = right.empty() ? left.size() : std::min(left.size(), right.size());
    const unsigned channels = right.empty() ? 1u : 2u;
    float peak = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        peak = std::max(peak, std::fabs(left[i]));
        if (! right.empty())
            peak = std::max(peak, std::fabs(right[i]));
    }
    const double gain = normalize ? normalizeGain(peak) : 1.0;
    peakDb = decibels(static_cast<double>(peak) * gain);
    auto b = wavHeader(n, channels, sampleRate, bitDepth);
    b.reserve(b.size() + n * channels * static_cast<std::size_t>(wavSampleBytes(bitDepth)));
    appendSamples(b, left, right, gain, bitDepth);
    return b;
}

std::vector<std::byte> encodeWav(const Rendered& r, int bitDepth, bool normalize, double& peakDb)
{
    return encodeWav(r.left, r.right, r.sampleRate, bitDepth, normalize, peakDb);
}

base::Result<std::vector<std::byte>> encodePrintWav(std::vector<Rendered> passes)
{
    using Result = base::Result<std::vector<std::byte>>;
    constexpr std::size_t stereoBytes = 2 * sizeof(float);
    constexpr std::size_t maxFrames = (UINT32_MAX - 44u) / stereoBytes; // lint-ok: RIFF header and stereo payload
    std::size_t frames = 0;
    for (const auto& pass : passes)
    {
        if (pass.left.size() <= kPrintSeamFrames || pass.right.size() != pass.left.size())
            return Result::failure("Incomplete freeze recording");
        const auto count = pass.left.size() - kPrintSeamFrames;
        if (count > maxFrames - frames)
            return Result::failure("Freeze recording too long");
        frames += count;
    }
    if (! frames)
        return Result::failure("Empty freeze recording");

    // Join each pass to the millisecond before its own downbeat, then interleave straight into the WAV.
    auto wav = wavHeader(frames, 2, base::kEngineRate, 32); // lint-ok: 32-bit float
    const auto header = wav.size();
    wav.resize(header + frames * stereoBytes);
    auto* out = wav.data() + header;
    const auto put = [&](float v)
    {
        std::memcpy(out, &v, sizeof v);
        if constexpr (std::endian::native == std::endian::big)
            std::reverse(out, out + sizeof v);
        out += sizeof v;
    };
    for (auto& pass : passes)
    {
        const auto fade = std::min(kPrintSeamFrames, pass.left.size() - kPrintSeamFrames);
        for (auto* channel : {&pass.left, &pass.right})
            for (std::size_t i = 0; i < fade; ++i)
            {
                auto& last = (*channel)[channel->size() - fade + i];
                last = std::lerp(last, (*channel)[kPrintSeamFrames - fade + i],
                                 static_cast<float>(i + 1) / static_cast<float>(fade));
            }
        for (std::size_t i = kPrintSeamFrames; i < pass.left.size(); ++i)
        {
            put(pass.left[i]);
            put(pass.right[i]);
        }
    }
    return wav;
}

WavStream::WavStream(const std::filesystem::path& file, int bitDepth, bool normalize)
    : bitDepth_(bitDepth), normalize_(normalize)
{
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    auto staged = services::store::StagedFile::create(file);
    if (staged)
        staged_.emplace(std::move(staged.value()));
    else
        error_ = staged.error();
}

std::uint64_t WavStream::bytesFor(std::int64_t frames, int bitDepth) noexcept
{
    return static_cast<std::uint64_t>(kWavHeader + frames * 2 * wavSampleBytes(bitDepth));
}

std::uint64_t WavStream::roomFor(std::int64_t frames, int bitDepth, bool normalize) noexcept
{
    return bytesFor(frames, normalize ? 32 : bitDepth); // lint-ok: 32-bit float until it is scaled
}

bool WavStream::check(const base::Result<void>& r)
{
    if (! r && ! error_)
        error_ = r.error();
    return r.ok();
}

double WavStream::gain() const noexcept { return normalize_ ? normalizeGain(peak_) : 1.0; }

bool WavStream::add(std::span<const float> left, std::span<const float> right)
{
    if (error_)
        return false;
    constexpr std::size_t kPiece = 4096; // frames a write: a job whose tail WRAPs comes in one call
    const int depth = normalize_ ? 32 : bitDepth_; // lint-ok: 32-bit float until it is scaled
    while (! left.empty())
    {
        const auto n = std::min(left.size(), kPiece);
        for (const auto side : {left.first(n), right.first(n)})
            for (const float v : side)
                peak_ = std::max(peak_, std::fabs(v));
        bytes_.clear();
        appendSamples(bytes_, left.first(n), right.first(n), 1.0, depth);
        if (! check(staged_->file().write(static_cast<std::int64_t>(bytesFor(frames_, depth)), bytes_)))
            return false;
        frames_ += static_cast<std::int64_t>(n);
        if (! check(staged_->file().writeAlong(static_cast<std::int64_t>(bytesFor(frames_, depth)))))
            return false;
        left = left.subspan(n);
        right = right.subspan(n);
    }
    return true;
}

bool WavStream::settle()
{
    if (! normalize_ || error_ || scaled_ >= frames_)
        return false;
    const auto n = static_cast<std::size_t>(std::min(frames_ - scaled_, kScalePiece));
    bytes_.resize(n * static_cast<std::size_t>(kFloatFrame));
    if (! check(staged_->file().read(kWavHeader + scaled_ * kFloatFrame, bytes_)))
        return false;
    std::vector<float> left(n), right(n);
    for (std::size_t i = 0; i < n; ++i)
    {
        std::memcpy(&left[i], bytes_.data() + i * 2 * sizeof(float), sizeof(float));
        std::memcpy(&right[i], bytes_.data() + (i * 2 + 1) * sizeof(float), sizeof(float));
    }
    bytes_.clear();
    appendSamples(bytes_, left, right, gain(), bitDepth_);
    // A scaled frame is no longer than a float one, so this never reaches a frame that is still to be read.
    if (! check(staged_->file().write(static_cast<std::int64_t>(bytesFor(scaled_, bitDepth_)), bytes_)))
        return false;
    scaled_ += static_cast<std::int64_t>(n);
    if (! check(staged_->file().writeAlong(static_cast<std::int64_t>(bytesFor(scaled_, bitDepth_)))))
        return false;
    if (scaled_ < frames_)
        return true;
    (void) check(staged_->file().truncate(static_cast<std::int64_t>(bytesFor(frames_, bitDepth_))));
    return false;
}

float WavStream::settled() const noexcept
{
    return normalize_ && frames_ > 0 ? static_cast<float>(static_cast<double>(scaled_) / static_cast<double>(frames_)) : 1.0f;
}

base::Result<void> WavStream::seal(double sampleRate)
{
    while (settle())
        ;
    if (error_ || ! check(staged_->file().write(0, wavHeader(static_cast<std::size_t>(frames_), 2, sampleRate, bitDepth_))) ||
        ! check(staged_->file().sync()))
        return *error_;
    sealed_ = true;
    return {};
}

base::Result<void> WavStream::commit(const std::filesystem::path& file, double sampleRate, double& peakDb)
{
    if (! sealed_)
        if (const auto sealed = seal(sampleRate); ! sealed)
            return sealed;
    if (! check(staged_->commit(file)))
        return *error_;
    peakDb = decibels(static_cast<double>(peak_) * gain());
    staged_.reset();
    return {};
}

std::filesystem::path fileFor(const std::filesystem::path& dir, std::string_view project, const Job& job)
{
    std::string stem = services::library::safeFileName(project.empty() ? std::string_view("Untitled") : project);
    char buf[48];
    if (job.source == Source::Arrangement)
        std::snprintf(buf, sizeof buf, "_ARR");
    else if (job.source == Source::SongTrack)
        std::snprintf(buf, sizeof buf, "_ARR_T%02d", job.track + 1);
    else if (job.source == Source::Track)
        std::snprintf(buf, sizeof buf, "_%02d_%02d_T%02d", job.scene + 1, job.pattern + 1, job.track + 1);
    else
        std::snprintf(buf, sizeof buf, "_%02d_%02d", job.scene + 1, job.pattern + 1);
    stem += buf;
    if (! isStem(job.source) && job.output != Output::Main)
    {
        constexpr std::array<std::string_view, kMixPorts.size()> suffixes {"", "_OUT3-4", "_OUT5-6", "_OUT7-8"};
        if (const auto pair = at(static_cast<int>(job.output)); pair < suffixes.size())
            stem += suffixes[pair];
    }
    std::error_code ec;
    for (int n = 1;; ++n)
    {
        auto f = dir / (stem + "_" + std::to_string(n) + ".wav");
        if (! std::filesystem::exists(f, ec))
            return f;
    }
}

namespace
{
// The sample pool, replaced whole (its own inverse holds the pool before): a project-wide sample change.
class SetPool final : public edit::Command
{
public:
    explicit SetPool(std::vector<model::SampleRef> pool) : Command(edit::CommandKind::Other), pool_(std::move(pool)) {}
    std::string_view label() const override { return "SAMPLE POOL"; }
    void apply(model::Project& p) override { p.samples = pool_; }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetPool>(before.samples);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Sample, base::Scope::project(), {}});
    }
    std::size_t sizeBytes() const override
    {
        std::size_t n = sizeof(*this);
        for (const auto& r : pool_)
            n += sizeof(r) + r.id.capacity() + r.path.capacity() + r.name.capacity();
        return n;
    }

private:
    std::vector<model::SampleRef> pool_;
};
} // namespace

std::vector<int> freeTracks(const model::Project& p, int scene)
{
    std::vector<int> out;
    if (scene < 0 || scene >= base::kScenes)
        return out;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& tr = p.scenes[at(scene)].tracks[at(t)];
        const auto& patterns = p.scenes[at(scene)].patterns;
        if (tr.type == model::TrackType::Sample && tr.playback.sample.empty() &&
            ! (tr.seq.gen.enabled && tr.seq.gen.route != model::GenRoute::Gate) &&
            std::none_of(patterns.begin(), patterns.end(), [&](const auto& pattern) { return hasSteps(pattern, t); }))
            out.push_back(t);
    }
    return out;
}

std::unique_ptr<edit::Command> placeOnTracks(const model::Project& p, int scene, const std::vector<model::SampleRef>& refs)
{
    const auto free = freeTracks(p, scene);
    if (refs.empty() || free.size() < refs.size())
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("RENDER TO TRACK");
    auto pool = p.samples;
    for (const auto& r : refs)
        if (p.sample(r.id) == nullptr && std::none_of(pool.begin(), pool.end(), [&](const auto& x) { return x.id == r.id; }))
            pool.push_back(r);
    if (pool != p.samples)
        g->add(std::make_unique<SetPool>(std::move(pool)));
    for (std::size_t i = 0; i < refs.size(); ++i)
    {
        const int t = free[i];
        auto next = std::make_unique<model::Track>(p.scenes[at(scene)].tracks[at(t)]);
        // The file as it was rendered: START, LENGTH, PITCH, REVERSE, slices and the like of a sample unloaded from here
        // would play only a part of it, or another sound.
        next->playback = {.sample = refs[i].id, .unknown = std::move(next->playback.unknown)};
        next->slices = {};
        g->add(edit::makeExchange("RENDER TO TRACK", edit::trackSlot(base::SceneIndex {scene}, base::TrackIndex {t}),
                                  std::move(next)));
    }
    return g;
}
} // namespace domain::render
