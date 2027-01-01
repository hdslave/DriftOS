// The Track area's small views (playback/SampleView.h, popups/MidiChannelsView.h): view "samples" — per track of the
// current scene the buffer it plays with the pool's overview pyramid (PLAYBACK, SLICE, the thumbnails), its
// length, rate and name, and for one track asked by samples.channels (a = track + 1, 0 = none: LIVE SAMPLING's
// waveform) a stereo sample's channels apart (SamplePool::channelOverview, built on a worker) — and SELECT CH: view
// "midi.outChannels" with the command midi.outChannel (a = track 0–15, b = channel 1–16) over the model's MIDI OUT
// channel mapping (one undo step). Also the per-track session values the screens bind that have no catalogue row:
// PLAYBACK's GRID SNAP ("playback.gridSnap", v1 kept it unsaved too).
// The wave screens share ZERO SNAP ("wave.zeroSnap", ON at start, unsaved).
#include "app/EngineHost.h"
#include "app/SampleHost.h"
#include "app/views/track/TrackShared.h"

#include "domain/ModelSlots.h"
#include "domain/SceneOps.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "engine/voice/stretch/StretchMode.h"
#include "gui/popups/MidiChannelsView.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/trackmenu/TrackNameView.h"
#include "model/PlaybackGrid.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace app::track
{
namespace
{
int formatOffOn(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", v >= 0.5f ? "ON" : "OFF");
}

// Session-only track values (scope = UiState::trackScope: scene << 4 | track).
class TrackUiKeys final : public gui::ParamSource
{
public:
    TrackUiKeys()
    {
        gridSnap_.label = "GRID SNAP";
        gridSnap_.kind = gui::ColumnSpec::Kind::Bool;
        gridSnap_.format = &formatOffOn;
        gridSnap_.defaultValue = 0;
        zeroSnap_ = gridSnap_;
        zeroSnap_.label = "ZERO SNAP";
        zeroSnap_.defaultValue = 1;
    }
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        return key == "playback.gridSnap" ? &gridSnap_ : key == kZeroSnap ? &zeroSnap_ : nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (key == kZeroSnap)
            return zero_ ? 1.0f : 0.0f;
        return key == "playback.gridSnap" && (snap_[scope >> 4 & (base::kScenes - 1)] >> (scope & (base::kTracks - 1)) & 1u)
                   ? 1.0f
                   : 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        if (key == kZeroSnap)
            zero_ = value >= 0.5f;
        if (key != "playback.gridSnap")
            return;
        auto& bits = snap_[scope >> 4 & (base::kScenes - 1)];
        const auto bit = static_cast<std::uint16_t>(1u << (scope & (base::kTracks - 1)));
        bits = static_cast<std::uint16_t>(value >= 0.5f ? bits | bit : bits & ~bit);
    }

private:
    static constexpr std::string_view kZeroSnap = "wave.zeroSnap";
    gui::ColumnSpec gridSnap_, zeroSnap_;
    bool zero_ = true;
    std::array<std::uint16_t, base::kScenes> snap_ {};
};

struct MiscPart
{
    explicit MiscPart(Shared& s) : sh(s) {}
    Shared& sh;
    gui::screens::SampleViews samples;
    std::array<gui::WaveOverview, base::kTracks> overviews {};
    std::array<std::vector<gui::WaveOverview::Level>, base::kTracks> levels {};
    int channelsTrack = -1; // samples.channels
    std::array<gui::WaveOverview, 2> channelViews {};
    std::array<std::vector<gui::WaveOverview::Level>, 2> channelLevels {};
    std::array<std::string, base::kTracks> names {};
    gui::popups::MidiChannelsView channels;
    gui::screens::TrackNameView trackName;
    TrackUiKeys keys;
    std::array<std::uint8_t, base::kTracks> captureModes {};

    // MIDI XY is independent of the shared audio FX pad. Re-read mappings while held, including undo.
    int padScope = -1, padX = 0, padY = 0;
    void updatePad()
    {
        if (padScope < 0 || sh.ctx.engine == nullptr)
            return;
        const auto* state = sh.ctx.state();
        const auto t = static_cast<std::size_t>(sh.track());
        if (!state || state->trackScope() != padScope || !sh.ctx.host ||
            sh.ctx.host->current().id != "track.midiXy" ||
            !model::isExternalMidi(sh.project().scenes[static_cast<std::size_t>(sh.scene())].tracks[t].type))
        {
            padScope = -1;
            sh.ctx.engine->bridge().trackPad({});
            return;
        }
        const auto& out = sh.project().midi.output;
        const auto cc = [](int n) { return static_cast<std::int8_t>(std::clamp(n, -1, 119)); };
        sh.ctx.engine->bridge().trackPad({static_cast<std::uint8_t>(t + 1), static_cast<std::uint8_t>(padX),
            static_cast<std::uint8_t>(padY), cc(out.padX[t]), cc(out.padY[t]), cc(out.padTouch[t]),
            static_cast<std::uint8_t>(out.padInvert[t] & 3), static_cast<std::uint8_t>(sh.scene())});
    }
    // A key or a scale pad on the glass, on the selected track: velocity 0 lets go.
    bool playAudition(const gui::UiCommand& c)
    {
        sh.touchNote.release();
        if (c.c == 0)
            return true;
        const auto* state = sh.ctx.state();
        if (state == nullptr || c.a != state->trackScope() || c.c < 1 || c.c > 127)
            return false;
        const auto& track = sh.project().scenes[static_cast<std::size_t>(sh.scene())]
                                          .tracks[static_cast<std::size_t>(sh.track())];
        const bool sample = track.type == model::TrackType::Sample;
        if (! sample && (c.b < 0 || c.b > 127))
            return false;
        return sh.touchNote.press({.velocity = static_cast<std::uint8_t>(c.c),
                                   .key = static_cast<std::uint8_t>(sample ? 60 : c.b),
                                   .auditionSemitones = static_cast<std::int8_t>(sample ? std::clamp(c.b, -127, 127) : 0)});
    }

    const gui::screens::SampleViews* fillSamples()
    {
        const auto& scene = sh.project().scenes[static_cast<std::size_t>(sh.scene())];
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto i = static_cast<std::size_t>(t);
            auto& v = samples.tracks[i];
            v = {};
            const auto* b = sh.buffer(t);
            if (b == nullptr || b->frames <= 0 || sh.ctx.samples == nullptr)
                continue;
            auto& pool = sh.ctx.samples->pool();
            adapt(pool.overview(b), *b, -1, levels[i], overviews[i]);
            v.overview = &overviews[i];
            if (t == channelsTrack && b->channels == 2)
                for (int c = 0; c < 2; ++c)
                    if (const auto* o = pool.channelOverview(b, c))
                    {
                        const auto k = static_cast<std::size_t>(c);
                        adapt(*o, *b, c, channelLevels[k], channelViews[k]);
                        v.channels[k] = &channelViews[k];
                    }
            v.frames = b->frames;
            v.sampleRate = b->sampleRate;
            const auto& playback = scene.tracks[i].playback;
            if (sh.project().settings.mode2000 && playback.stretch == model::StretchMode::Resample && b->sampleRate > 0)
            {
                namespace stretch = engine::voice::stretch;
                const double bpm = sh.project().settings.tempo;
                double source = playback.sourceBpm;
                if (source <= 0)
                {
                    const auto sceneIndex = base::SceneIndex {sh.scene()};
                    source = static_cast<double>(sh.ctx.samples->sourceBpm(sceneIndex, base::TrackIndex {t}));
                }
                auto frames = b->frames;
                if (source <= 0.0 && playback.loop)
                {
                    using namespace model::playback;
                    const auto length = playback.length > 0 ? playback.length : kWholeSample;
                    frames = loopPeriod({playback.start, playback.loopStart, length}, frames);
                }
                const auto tempo = stretch::sampleTempo(source, 0.0, static_cast<double>(frames) / b->sampleRate, bpm);
                v.resampleRate = stretch::planFor(playback.stretch, bpm, tempo.bpm, 0).rate;
            }
            names[i].clear();
            if (const auto* ref = sh.project().sample(scene.tracks[i].playback.sample))
                names[i] = ! ref->name.empty() ? ref->name : std::filesystem::path(ref->path).filename().string();
            v.name = names[i];
        }
        const bool same = sh.auditionTrack >= 0 && sh.buffer(sh.auditionTrack) == sh.auditionBuffer;
        samples.auditionTrack = same ? sh.auditionTrack + 1 : 0;
        samples.auditionLoop = sh.auditionLoop;
        return &samples;
    }
    // The widgets' view of a pyramid of b (channel c alone, −1 = every channel).
    static void adapt(const services::library::Overview& o, const dsp::SampleBuffer& b, int c,
                      std::vector<gui::WaveOverview::Level>& lv, gui::WaveOverview& w)
    {
        lv.clear();
        for (const auto& l : o.levels)
        {
            const auto bins = std::min(l.min.size(), l.max.size());
            lv.push_back({l.min.data(), l.max.data(), static_cast<std::int64_t>(bins),
                          static_cast<double>(l.framesPerBin), l.power.size() >= bins ? l.power.data() : nullptr});
        }
        w.levels = lv;
        w.frames = b.frames;
        w.data = c >= 0 ? b.data + c : b.data;
        w.int16 = dsp::valueFormat(b.format) == dsp::SampleFormat::Int16;
        w.int24 = dsp::valueFormat(b.format) == dsp::SampleFormat::Int24;
        w.onDrive = b.streamed();
        w.step = b.streamed() ? b.channels : 1;
        w.channels = c >= 0 ? 1 : b.channels;
    }
};
} // namespace

void registerTrackMisc(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<MiscPart>(sh);
    r.addValues(&part->keys);
    r.addCommand("note.audition", [part](const gui::UiCommand& c) { return part->playAudition(c); });
    r.addView("plugin.captureModes", [part] {
        if (part->sh.ctx.engine)
            part->captureModes = part->sh.ctx.engine->feed().captureModes;
        return static_cast<const void*>(&part->captureModes);
    });
    r.addCommand("plugin.captureMode", [part](const gui::UiCommand& c) {
        const auto* state = part->sh.ctx.state();
        return state && part->sh.ctx.engine && state->trackScope() == c.a &&
               part->sh.ctx.engine->bridge().control(engine::bridge::ControlId::PluginCaptureMode,
                    static_cast<float>(c.b), false, c.a % base::kTracks, c.a / base::kTracks);
    });
    r.addCommand("midi.xy", [part](const gui::UiCommand& c) {
        if (!part->sh.ctx.engine)
            return false;
        part->padScope = c.a;
        part->padX = std::clamp(c.b, 0, 127);
        part->padY = std::clamp(c.c, 0, 127);
        if (c.a < 0)
            part->sh.ctx.engine->bridge().trackPad({});
        else
            part->updatePad();
        return true;
    });
    r.addFrame([part](double) {
        part->sh.touchNote.update();
        part->updatePad();
    });
    r.addView("samples", [part] { return static_cast<const void*>(part->fillSamples()); });
    r.addCommand("samples.channels", [part](const gui::UiCommand& c) {
        part->channelsTrack = c.a > 0 ? (c.a - 1) & (base::kTracks - 1) : -1;
        return true;
    });
    // TRACK NAME (freesp16): TRACK MENU's name row.
    part->trackName.setName = [p = part.get()](int scene, int track, std::string_view name) {
        if (auto c = domain::scenes::renameTrack(p->sh.project(), scene, track, name))
            p->sh.bus().execute(std::move(c));
    };
    r.addView(gui::screens::kTrackNameView, [part] { return static_cast<const void*>(&part->trackName); });
    r.addView("midi.outChannels", [part] {
        part->channels.out = part->sh.project().midi.output.channels;
        return static_cast<const void*>(&part->channels);
    });
    r.addCommand("midi.outChannel", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        if (c.b < 1 || c.b > base::kMidiChannels)
            return false;
        auto next = part->sh.project().midi.output;
        if (next.channels[static_cast<std::size_t>(t)] == c.b)
            return false;
        next.channels[static_cast<std::size_t>(t)] = c.b;
        part->sh.bus().execute(edit::makeSetValue("MIDI CHANNEL", domain::midiOutValue(), std::move(next),
                                                  edit::Coalesce::No));
        return true;
    });
}
} // namespace app::track
