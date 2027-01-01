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
    pluginRoutes_.thru[i] = std::clamp(route, 0, base::kTracks + base::kMidiChannels);
    pluginRoutes_.capture[i] = std::clamp(capture, 0, base::kTracks + 1);
}

// Read the previous render, independent of track order or which worker ran a plug-in.
// Thru plays one block later. Recording subtracts that block, preserving the source's frame.
void MidiStage::collectPluginNotes(const BlockContext& ctx) noexcept
{
    pluginRoutes_.pluginMask = 0;
    for (int t = 0; t < base::kTracks; ++t)
        if (engine_->sources().type(t) == notes::TrackType::Plugin)
            pluginRoutes_.pluginMask |= 1u << t;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto i = static_cast<unsigned>(t);
        if (!pluginRoutes_.thru[i] && !pluginRoutes_.capture[i] && !pluginRoutes_.generated_[i].route &&
            !pluginRoutes_.generated_[i].capture)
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
    const int target = this->route(t);
    const int recording = this->capture[i];
    if (!target && !recording && !state.instrument && !state.route && !state.capture)
        return;
    const bool skip = ctx.stoppedThisBlock || ctx.hardStopThisBlock || !list || list->reset ||
                      list->block + 1 != ctx.blockIndex || (state.scene >= 0 && state.scene != router.scene());
    const auto port = static_cast<std::uint8_t>(notes::kPluginPort + t);
    if ((skip && state.instrument) || state.route != target || state.capture != recording || (!skip && state.instrument != inst))
    {
        if (state.route > 0 && state.route <= base::kTracks)
            router.releaseMidi(state.route - 1, port);
        if (state.route > base::kTracks)
            state.release = true;
        for (auto& r : recorded_)
            if (r.source == t)
                release(r, 0);
    }
    state.scene = router.scene();
    state.instrument = skip || (!target && !recording) ? nullptr : inst;
    state.route = target;
    state.capture = recording;
    if (!state.instrument)
        return;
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
        if (!recording)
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
            for (auto& r : recorded_)
                if (r.source < 0)
                {
                    notes::NoteEvent e {};
                    e.kind = notes::NoteKind::On;
                    e.source = notes::NoteSource::Midi;
                    e.noteId = router.newNoteId();
                    e.track = static_cast<std::uint8_t>(destination(t, n.channel));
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
