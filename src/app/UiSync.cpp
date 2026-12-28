#include "app/UiSync.h"

#include "domain/MuteMemory.h"
#include "dsp/GainLaw.h"
#include "gui/core/PluginLabel.h"
#include "gui/core/Feeds.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "model/MusicTime.h"
#include "model/Project.h"
#include "plugin/scan/Scanner.h"

#include <cmath>

namespace app
{
namespace
{
constexpr std::string_view kTypes[] = {"SMPL", "THRU", "MIDI", "MIDI", "PLUG", "DECK"}; // model::TrackType order
constexpr std::string_view kStretch[] = {"OFF", "RSMPL", "M.TMP", "GRAIN", "WAVE", "2BAND"};
constexpr std::string_view kLoop = "\xE2\x9F\xB2", kOneShot = "\xE2\x86\x92"; // ⟲ →

std::string_view fileName(std::string_view path) noexcept
{
    if (const auto slash = path.find_last_of('/'); slash != std::string_view::npos)
        path.remove_prefix(slash + 1);
    return path;
}
} // namespace

void fillUiState(gui::UiState& st, const model::Project& p, const engine::UiFeed* feed,
                 const gui::popups::InputSourcesView* inputs, const plugin::scan::Scanner* scanner) noexcept
{
    const int current = feed != nullptr ? feed->scene : (p.settings.currentScene & (base::kScenes - 1));
    st.scene = current + 1;
    st.pattern = (feed != nullptr ? feed->pattern : (p.settings.currentPattern & (base::kPatterns - 1))) + 1;
    const auto& scene = p.scenes[static_cast<std::size_t>(current)];
    // A track's mute and solo as the engine plays them: its own or the playing pattern's (MUTE / SOLO MEMORY).
    const bool anySolo = domain::mutes::anySolo(p, current, st.pattern - 1);
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& x = scene.tracks[static_cast<std::size_t>(t)];
        auto& s = st.tracks[static_cast<std::size_t>(t)];
        s.typeBadge = kTypes[static_cast<std::size_t>(x.type) % std::size(kTypes)];
        const bool solo = domain::mutes::on(p, domain::mutes::Flag::Solo, current, st.pattern - 1, t);
        s.muted = domain::mutes::on(p, domain::mutes::Flag::Mute, current, st.pattern - 1, t) || (anySolo && ! solo);
        s.soloed = solo;
        s.missing = false;
        if (x.type == model::TrackType::Thru) // its SOURCE: the LINE IN / USB channel(s) it passes through
            s.missing = ! gui::popups::sourcePresent(inputs, x.inputSource);
        s.pluginName = {};
        if (x.type == model::TrackType::Plugin && ! x.plugin.id.empty())
        {
            s.pluginName = x.plugin.name;
            if (s.pluginName.empty() && scanner != nullptr)
                if (const auto* found = scanner->plugin(x.plugin.id))
                    s.pluginName = found->info.name;
            s.pluginName = gui::pluginName(x.plugin.id, s.pluginName);
        }
        s.ownName = x.name; // TRACK NAME (freesp16): shown instead of the sample's
        s.motion = 0; // MOTION RECORD's M badge: ON when a lane of the current pattern plays, OFF when all are off
        for (const auto& lane : x.motion)
            if (lane.pattern == st.pattern - 1 && ! lane.points.empty())
                s.motion = lane.enabled ? 1 : (s.motion == 0 ? 2 : s.motion);
        if (x.type != model::TrackType::Sample)
        {
            s.hasContent = true;
            s.name = x.name;
            s.sampleName = {};
            s.stretchBadge = {};
            s.loopGlyph = {};
            if (x.type == model::TrackType::Deck) // named after its song, as a SAMPLE track after its sample
            {
                const auto* song = x.deck.song.empty() ? nullptr : p.sample(x.deck.song);
                s.hasContent = song != nullptr;
                if (song != nullptr)
                    s.sampleName = song->name.empty() ? fileName(song->path) : std::string_view(song->name);
                s.name = x.name.empty() ? s.sampleName : std::string_view(x.name);
            }
            continue;
        }
        const auto* ref = x.playback.sample.empty() ? nullptr : p.sample(x.playback.sample);
        s.hasContent = ref != nullptr || s.loading >= 0;
        std::string_view name;
        if (ref != nullptr)
            name = ref->name.empty() ? fileName(ref->path) : std::string_view(ref->name);
        s.sampleName = name;
        s.name = x.name.empty() ? name : std::string_view(x.name);
        s.stretchBadge = kStretch[static_cast<std::size_t>(x.playback.stretch) % std::size(kStretch)];
        s.loopGlyph = x.playback.loop ? kLoop : kOneShot;
    }
    double bpm = feed != nullptr && feed->bpm > 0 ? static_cast<double>(feed->bpm) : p.settings.tempo;
    // The followed source (midi_rt::SyncSource order): its badge, lost state and tempo (UID-630).
    static constexpr std::string_view kSyncBadges[] = {{}, "LINK", "MIDI", "MIDI", "AUDIO", "ABLETON LINK"};
    const auto source = feed != nullptr ? static_cast<std::size_t>(feed->syncSource) : 0;
    st.syncBadge = source < std::size(kSyncBadges) ? kSyncBadges[source] : std::string_view {};
    st.syncLost = ! st.syncBadge.empty() && feed->syncLost;
    if (! st.syncBadge.empty() && feed->syncBpm > 0)
        bpm = static_cast<double>(feed->syncBpm);
    st.bpm.format("%.1f", bpm);
    st.playing = feed != nullptr && feed->playing;
    if (feed != nullptr)
    {
        const auto pos = model::musictime::toPosition(feed->patternStep * model::musictime::kQuartersPerStep);
        st.position.format("%03d:%02d:%02d", pos.bar, pos.beat, pos.step);
    }
    st.masterGain = dsp::GainLaw::gain(p.masterVolumeForScene(current));
}

int heardPatternStep(const engine::UiFeed& feed, int length, float* fraction) noexcept
{
    if (fraction != nullptr)
        *fraction = 0;
    if (length <= 0 || feed.ppq < 0.0 || feed.heardPpq < feed.runStartPpq)
        return -1;
    // The rendered pass may have wrapped while the interface is still playing its predecessor.
    const double position = (feed.heardPpq - feed.patternStartPpq) / model::musictime::kQuartersPerStep;
    const double whole = std::floor(position);
    if (fraction != nullptr)
        *fraction = static_cast<float>(position - whole);
    const int step = static_cast<int>(static_cast<long long>(whole) % length);
    return step < 0 ? step + length : step;
}

int heardTrackStep(const engine::UiFeed& feed, int length, const model::TrackLoops& loops, int track,
                   float* fraction) noexcept
{
    const int step = heardPatternStep(feed, length, fraction);
    if (step < 0 || track < 0 || track >= base::kTracks)
        return step;
    const auto i = static_cast<std::size_t>(track);
    const auto grid = loops.grid(length, i);
    if (! grid.independent)
        return step;
    // Output latency can put the audible point just before the rendered pass.
    double pass = feed.patternStartPpq;
    if (loops.reset == model::PhaseReset::Pattern && feed.heardPpq < pass)
        pass -= std::ceil((pass - feed.heardPpq) / grid.period) * grid.period;
    double position = 0;
    const int cell = model::trackloop::stepAt(grid, loops.reset, feed.heardPpq, feed.phaseOriginPpq, pass, &position);
    if (fraction != nullptr)
        *fraction = static_cast<float>(position);
    return cell;
}

void supplyFeeds(gui::EngineFeeds& feeds, const engine::UiFeed& feed) noexcept
{
    gui::MeterSnapshot m;
    m.xyOutput = feed.xyOutput;
    m.xyOutputs = feed.xyOutputs;
    m.xyActive = feed.xyActive;
    m.xyPeak = feed.xyPeak;
    m.phonesPeak = feed.phonesPeak;
    m.phones = feed.phones;
    m.midi = feed.midiActivity;
    m.playing = feed.playing;
    for (int t = 0; t < base::kTracks; ++t)
        for (int c = 0; c < 2; ++c)
        {
            m.trackPeak[static_cast<std::size_t>(t)][static_cast<std::size_t>(c)] = feed.peak[t][c];
            m.trackHold[static_cast<std::size_t>(t)][static_cast<std::size_t>(c)] = feed.peakHold[t][c];
        }
    for (int c = 0; c < 2; ++c)
    {
        m.sendPeak[static_cast<std::size_t>(c)] = feed.peak[base::kTracks][c];
        m.masterPeak[static_cast<std::size_t>(c)] = feed.peak[base::kTracks + 1][c];
        m.sendHold[static_cast<std::size_t>(c)] = feed.peakHold[base::kTracks][c];
        m.masterHold[static_cast<std::size_t>(c)] = feed.peakHold[base::kTracks + 1][c];
    }
    gui::PlayheadSnapshot ph;
    ph.trackPosition = feed.position;
    ph.auditionFrame = feed.auditionFrame;
    static_assert(gui::GrainMarks::kGrains == engine::voice::ResynthMarks::kGrains);
    for (std::size_t t = 0; t < ph.grains.size(); ++t)
    {
        const auto& from = feed.resynth[t];
        auto& to = ph.grains[t];
        to.head = from.head;
        to.count = from.count;
        to.pos = from.pos;
        to.level = from.level;
        to.band0 = from.band0;
        to.band1 = from.band1;
    }
    feeds.supply(m, ph);
}
} // namespace app
