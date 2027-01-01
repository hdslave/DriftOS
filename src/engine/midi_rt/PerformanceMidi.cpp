#include "engine/Engine.h"
#include "engine/midi_rt/MidiStage.h"

#include <bit>

namespace engine::midi_rt
{
void MidiStage::setXyMidi(int index, int value) noexcept
{
    if (index >= 0 && index < 5)
        xyMidi_.map[static_cast<unsigned>(index)] =
            index == 0 ? std::clamp(value, 0, base::kMidiChannels) : index == 4 ? std::clamp(value, 0, 3) : std::clamp(value, -1, 119);
}

void MidiStage::setPluginMidi(int source, int route, int capture) noexcept
{
    if (source < 0 || source >= base::kTracks)
        return;
    const auto i = static_cast<unsigned>(source);
    pluginRoutes_.legacyThru[i] = std::clamp(route, 0, base::kTracks + base::kMidiChannels);
    pluginRoutes_.legacyCapture[i] = std::clamp(capture, 0, base::kTracks + 1);
}

// Read the previous render, independent of track order or which worker ran a plug-in.
// Thru plays one block later. Recording subtracts that block, preserving the source's frame.
void MidiStage::collectPluginNotes(const BlockContext& ctx) noexcept
{
    auto& r = pluginRoutes_;
    r.pluginMask = r.partMask = r.loaded = 0;
    const int scene = engine_->router().scene();
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto i = static_cast<unsigned>(t);
        const auto& tx = track(scene, t);
        const auto type = engine_->router().settings(scene, t).type;
        r.parts[i] = 0;
        r.thru[i] = 0;
        if (type == notes::TrackType::Plugin && engine_->sources().type(t) == notes::TrackType::Plugin)
        {
            r.pluginMask |= 1u << t;
            if (engine_->sources().instrument(t))
                r.loaded |= 1u << t;
            r.thru[i] = std::clamp(tx.pluginThru == -1 ? r.legacyThru[i] : tx.pluginThru,
                                   0, base::kTracks + base::kMidiChannels);
        }
        else if (model::isExternalMidi(type) && tx.notesTo != 0)
        {
            r.partMask |= 1u << t;
            r.parts[i] = tx.notesTo;
            r.thru[i] = base::partTrack(tx.notesTo);
        }
        r.capture[i] = std::clamp(tx.captureTo == -1 ? r.legacyCapture[i] : tx.captureTo, 0, base::kSplitParts);
        if (r.windows[i].scene != scene || !(r.loaded & (1u << t)))
            r.windows[i] = {};
    }
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto i = static_cast<unsigned>(t);
        if (!((r.pluginMask & (1u << t)) && (r.thru[i] || r.windows[i].mode)) &&
            !r.generated_[i].route && !r.generated_[i].capture)
            continue;
        const auto* inst = engine_->sources().instrument(t);
        const auto* list = inst && (pluginRoutes_.pluginMask & (1u << t))
                               ? inst->generatedNotes() : nullptr;
        pluginRoutes_.collect(t, inst, list, ctx, engine_->router(), engine_->sequencer());
    }
}

void PluginRouting::collect(int t, const void* inst, const notes::PluginNotes* list, const BlockContext& ctx,
                            notes::NoteRouter& router, seq::Sequencer& seq) noexcept
{
    const auto release = [&](Recorded& r, int frame) {
        notes::NoteEvent e {};
        e.noteId = r.note;
        e.kind = notes::NoteKind::Off;
        e.source = notes::NoteSource::Midi;
        e.recordFrames = -ctx.frames;
        e.frame = static_cast<std::uint8_t>(frame);
        seq.onLiveRelease(e);
        r = {};
    };
    const auto i = static_cast<unsigned>(t);
    auto& state = generated_[i];
    const int target = (pluginMask & (1u << t)) ? route(t) : 0;
    auto& take = windows[i];
    if (take.scene != router.scene() || (take.running && state.instrument != inst))
        take = {};
    else if (ctx.stoppedThisBlock || ctx.hardStopThisBlock ||
             (take.running && (!seq.armed() || !ctx.playing || ctx.locatedThisBlock)))
    {
        // Continuous stays selected across transport passes. A partial timed pass ends here.
        if (take.mode == 1)
            take.running = false;
        else if (take.running || ctx.hardStopThisBlock)
            take = {};
    }
    const int recording = take.mode ? (capture[i] ? capture[i] : t + 1) : 0;
    if (!target && !recording && !state.instrument && !state.route && !state.capture)
        return;
    const bool skip = ctx.stoppedThisBlock || ctx.hardStopThisBlock || !list || list->reset ||
                      list->block + 1 != ctx.blockIndex || (state.scene >= 0 && state.scene != router.scene());
    const auto port = static_cast<std::uint8_t>(notes::kPluginPort + t);
    const bool reset = (skip && state.instrument) || (!skip && state.instrument != inst);
    if (reset || state.route != target)
    {
        if (state.route > 0 && state.route <= base::kTracks)
            router.releaseMidi(state.route - 1, port);
        if (state.route > base::kTracks)
            state.release = true;
    }
    const auto finish = [&](int frame) {
        for (auto& r : recorded_)
            if (r.source == t)
                release(r, frame);
    };
    if (reset || state.capture != recording || (state.capture && !take.running))
        finish(0);
    state.scene = router.scene();
    state.instrument = skip || (!target && !recording) ? nullptr : inst;
    state.route = target;
    state.capture = recording;
    if (!state.instrument)
        return;
    // The list belongs to the preceding block. Use the same origin as Sequencer::onLiveHit.
    const double ppqPerFrame = (ctx.ppqEnd - ctx.ppqStart) / ctx.frames;
    const double origin = ctx.ppqStart - ppqPerFrame * ctx.frames;
    const auto expire = [&](int frame) {
        if (take.end < 0.0 || ppqPerFrame <= 0.0 || origin + ppqPerFrame * frame < take.end - 1e-10)
            return;
        const int at = static_cast<int>(std::lround((take.end - origin) / ppqPerFrame));
        finish(std::clamp(at, 0, ctx.frames - 1));
        take = {};
        state.capture = 0;
    };
    for (unsigned j = 0; j < list->count; ++j)
    {
        const auto& n = list->events[j];
        const int frame = static_cast<int>(std::min(n.frame, static_cast<unsigned>(ctx.frames - 1)));
        if (target > 0 && target <= base::kTracks)
        {
            if (n.velocity)
                router.pushMidi(target - 1, frame, n.key, n.channel, port, n.velocity, n.key - 60);
            else
                router.midiOff(frame, n.key, n.channel, port, 0);
        }
        expire(frame);
        if (!take.mode)
            continue;
        if (!n.velocity)
        {
            for (auto& r : recorded_)
                if (r.source == t && r.key == n.key && r.channel == n.channel && (n.id == -1 || r.id == n.id))
                {
                    release(r, frame);
                    break;
                }
        }
        else if (ctx.playing && seq.armed() && n.record)
        {
            // Retriggering an unpaired MIDI key ends its previous gate. Distinct CLAP IDs can overlap.
            for (auto& r : recorded_)
                if (r.source == t && r.key == n.key && r.channel == n.channel && r.id == n.id)
                    release(r, frame);
            for (auto& r : recorded_)
                if (r.source < 0)
                {
                    notes::NoteEvent e {};
                    e.kind = notes::NoteKind::On;
                    e.source = notes::NoteSource::Midi;
                    e.noteId = router.newNoteId();
                    take.begin(std::max(0.0, origin + ppqPerFrame * frame));
                    e.track = static_cast<std::uint8_t>(capture[i] ? destination(t, n.channel) : t);
                    e.key = n.key;
                    e.velocity = n.velocity;
                    e.semitones = static_cast<std::int8_t>(n.key - 60);
                    e.frame = static_cast<std::uint8_t>(frame);
                    e.recordFrames = -ctx.frames;
                    r = {t, n.key, n.channel, n.id, e.noteId};
                    seq.onLiveHit(e, true);
                    break;
                }
        }
    }
    expire(ctx.frames); // a silent tail still completes the take
}

// Play resolved keys once. This runs before render workers start, after the source track's
// locks, strum and MIDI FX. The destination must not expand each key into a second chord.
void MidiStage::internalOut(const BlockContext& ctx) noexcept
{
    auto& pending = partNotes_;
    const auto& routes = pluginRoutes_;
    if (!routes.partMask && !pending.count)
        return;
    using Voice = PartNotes::Voice;
    using Kind = notes::NoteKind;
    using Source = notes::NoteSource;
    auto& router = engine_->router();
    auto& sources = engine_->sources();
    const auto& fx = engine_->midiFx();
    const int scene = router.scene();
    const auto audible = routes.partMask & engine_->mixer().audibleMask();
    const auto send = [&](const Voice& v, int frame, int velocity) {
        const int dest = base::partTrack(v.part) - 1;
        if (dest < 0 || sources.instrument(dest) != v.instrument || sources.type(dest) != notes::TrackType::Plugin)
            return;
        notes::NoteEvent event {};
        event.kind = velocity ? Kind::On : Kind::Off;
        event.track = static_cast<std::uint8_t>(dest);
        event.channel = static_cast<std::uint8_t>(base::partChannel(v.part) - 1);
        event.source = Source::Midi;
        event.key = v.key;
        event.semitones = static_cast<std::int8_t>(v.key - 60);
        event.frame = static_cast<std::uint8_t>(std::clamp(frame, 0, ctx.frames - 1));
        event.velocity = static_cast<std::uint8_t>(std::clamp(velocity, 0, 127));
        event.noteId = v.id;
        sources.pushGenerated(event);
    };
    std::array<int, base::kTracks> active {};
    if (!loadingPrograms_)
        for (auto mask = audible; mask; mask &= mask - 1)
        {
            const int t = std::countr_zero(mask);
            const int dest = routes.partDestination(t);
            if (dest >= 0 && (engine_->mixer().audibleMask() & (1u << dest)))
                active[static_cast<unsigned>(t)] = routes.parts[static_cast<unsigned>(t)];
        }
    const bool stop = ctx.stoppedThisBlock || ctx.hardStopThisBlock || engine_->transport().transport().restartedThisBlock();
    pending.finish(0, [&](const Voice& v) {
        return stop || v.scene != scene || active[v.source] != v.part ||
               sources.instrument(base::partTrack(v.part) - 1) != v.instrument ||
               (v.fx && v.end == INT64_MAX && !fx.routes(v.source));
    }, send);
    if (stop)
        pending.previews = {};
    const auto play = [&](std::uint8_t t, int frame, int key, int velocity, std::int64_t length, std::uint32_t owner,
                          std::int32_t audition, bool chain, bool strip) {
        const int part = active[t];
        if (!part || key < 0 || key > 127 || velocity <= 0 || pending.count >= pending.voices.size() ||
            (audition && pending.previews[t] != audition) || engine_->midiSceneAt(frame) != scene)
            return;
        auto& v = pending.voices[pending.count++];
        v = {sources.instrument(base::partTrack(part) - 1), length < 0 ? INT64_MAX : blockStart_ + frame + length,
             owner, audition, router.newNoteId(), scene, part, t, static_cast<std::uint8_t>(key), strip, chain};
        send(v, frame, velocity);
    };
    for (const auto& e : router.performanceEvents())
    {
        const auto t = e.track;
        if (!active[t] || e.stripKey)
            continue;
        const bool preview = e.source == Source::Preview;
        const bool key = e.source == Source::Midi;
        const auto id = static_cast<std::uint32_t>(e.noteId);
        if (e.kind == Kind::AllOff || e.kind == Kind::Choke)
        {
            pending.finish(e.frame, [&](const Voice& v) { return v.source == t; }, send);
            pending.previews[t] = 0;
            continue;
        }
        if (e.kind == Kind::Off)
        {
            if (preview && pending.previews[t] == e.noteId)
                pending.previews[t] = 0;
            if (preview || key)
                pending.finish(e.frame, [&](const Voice& v) {
                    return v.source == t && (preview ? v.audition == e.noteId :
                        v.owner == id && v.end == INT64_MAX && (!v.fx || !fx.routes(t)));
                }, send);
            continue;
        }
        if (e.kind != Kind::On && e.kind != Kind::Half)
            continue;
        if (preview && !e.chordMember)
            pending.previews[t] = e.noteId;
        if (fx.routes(t) && !e.dry)
            continue;
        if (key)
        {
            play(t, e.frame, e.absoluteNote >= 0 ? e.absoluteNote : track(scene, t).notes[0] + e.semitones,
                 e.velocity, -1, id, 0, false, false);
            continue;
        }
        const auto chord = notePlay(e, scene, ctx.bpm);
        for (std::size_t j = 0; j < chord.keys.size(); ++j)
            if (chord.keys[j] >= 0)
                play(t, e.frame, chord.keys[j], chord.own.velocity(j, chord.velocity),
                     chord.own.length(j, chord.length), id, preview ? e.noteId : 0, false, false);
    }
    for (const auto& e : fx.outputs())
    {
        if (!active[e.track])
            continue;
        if (e.kind == notes::mfx::Off)
            pending.finish(e.off, [&](const Voice& v) { return v.fx && v.source == e.track && v.owner == e.id; }, send);
        else
            play(e.track, e.off, e.key, e.vel, e.len, e.id, e.audition, true, false);
    }
    const auto& arp = engine_->touchArp();
    if (arp.cut() || arp.fired())
        pending.finish(arp.cut() ? 0 : arp.hit().off, [](const Voice& v) { return v.strip; }, send);
    if (arp.fired() && !arp.plugin())
    {
        const auto& hit = arp.hit();
        play(hit.track, hit.off, hit.key, hit.vel, hit.len, 0, 0, false, true);
    }
    pending.due(blockStart_, ctx.frames - 1, send);
}

void MidiStage::performanceOut(const BlockContext& ctx, std::uint32_t ports) noexcept
{
    if (loadingPrograms_ || !out_[static_cast<unsigned>(Enable::NoteCc)])
        ports = 0;
    const auto& xy = engine_->xyFx();
    const auto send = [this](auto mask, int channel, int cc, int value) {
        sendCc(mask, channel, cc, value, blockStart_);
    };
    const int interval = static_cast<int>(ctx.sampleRate / 100.0);
    xyMidi_.process(ports, xy.held() || xy.engaged(), xy.x(), xy.y(), ctx.frames, interval, send);
    const int track = trackPad_.track - 1;
    const int scene = engine_->router().scene();
    const bool valid = track >= 0 && track < base::kTracks && scene == trackPad_.scene &&
                       model::isExternalMidi(engine_->router().settings(scene, track).type);
    trackPad_.process(padMidi_, ports, valid ? outChannel(track) : 0, ctx.frames, interval, send);
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& state = pluginRoutes_.generated_[static_cast<unsigned>(t)];
        if (state.release || (state.route > base::kTracks && !ports))
            outSched_.trackNotesOff(t);
        state.release = false;
        if (!ports || !state.instrument || state.route <= base::kTracks)
            continue;
        const auto* inst = engine_->sources().instrument(t);
        if (inst != state.instrument)
            continue;
        const auto* list = inst->generatedNotes();
        if (!list)
            continue;
        const int channel = state.route - base::kTracks - 1;
        for (unsigned j = 0; j < list->count; ++j)
        {
            const auto& n = list->events[j];
            const auto at = blockStart_ + std::min(n.frame, static_cast<unsigned>(ctx.frames - 1));
            for (auto mask = ports; mask; mask &= mask - 1)
            {
                const int p = std::countr_zero(mask);
                if (n.velocity)
                    outSched_.note(p, channel, n.key, n.velocity, at, std::int64_t{1} << 40, t);
                else
                    outSched_.noteOff(p, channel, n.key, at);
            }
        }
    }
}
} // namespace engine::midi_rt
