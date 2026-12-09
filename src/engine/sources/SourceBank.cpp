#include "engine/sources/SourceBank.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace engine::sources
{
SourceBank::SourceBank() noexcept = default;
SourceBank::~SourceBank() = default;

void SourceBank::prepare(double sampleRate, int maxBlock)
{
    envelopes_.prepare(sampleRate);
    numPluginNotes_ = 0;
    pluginNotesOf_.fill(0);
    for (int t = 0; t < kTracks; ++t)
    {
        heldPrints_[idx(t)] = {};
        auto& s = sample_[idx(t)];
        s.attach(&envelopes_, t);
        s.prepare(sampleRate, maxBlock);
        thru_[idx(t)].setActive(types_[idx(t)] == notes::TrackType::Thru);
        thru_[idx(t)].prepare(sampleRate);
    }
}

void SourceBank::HeldPrint::erase(int i) noexcept
{
    keysHeld -= keys[static_cast<std::size_t>(i)];
    for (int k = i + 1; k < count; ++k)
    {
        notes[static_cast<std::size_t>(k - 1)] = notes[static_cast<std::size_t>(k)];
        plays[static_cast<std::size_t>(k - 1)] = plays[static_cast<std::size_t>(k)];
        keys[static_cast<std::size_t>(k - 1)] = keys[static_cast<std::size_t>(k)];
    }
    --count;
}

const notes::PluginPlay* SourceBank::HeldPrint::observe(const notes::NoteEvent& e, const SourceBank& bank) noexcept
{
    using notes::NoteKind;
    if (e.kind == NoteKind::AllOff || (e.kind == NoteKind::Choke && e.noteId == notes::kNoNote))
        clear();
    else if (e.kind == NoteKind::Off || e.kind == NoteKind::Choke)
    {
        for (int i = 0; i < count; ++i)
            if (notes[static_cast<std::size_t>(i)].noteId == e.noteId)
            {
                erase(i);
                break;
            }
    }
    else if ((e.kind == NoteKind::On || e.kind == NoteKind::Half) && ! e.stepSuppressed &&
             e.noteId != notes::kNoNote &&
             (e.source == notes::NoteSource::Sequencer || e.source == notes::NoteSource::Retrigger))
    {
        // A frozen track plays as a SAMPLE track, so the router left its step's PITCH lock out of the note: a PLUGIN
        // track's step adds it (NoteRouter), and so does the key the thaw will play. The keys are resolved while the
        // trigger's locks are still valid.
        auto step = e;
        float pitch = 0.0f;
        if (printed && e.locks != nullptr && e.locks->values != nullptr && e.locks->get(notes::kLockSlotPitch, pitch))
        {
            const int semitones = e.semitones + static_cast<int>(std::lround(pitch));
            step.semitones = static_cast<std::int8_t>(std::clamp(semitones, -127, 127));
        }
        const auto play = bank.resolvePlugin(step);
        const auto n =
            static_cast<int>(std::count_if(play.keys.begin(), play.keys.end(), [](int k) { return k >= 0; }));
        if (n == 0)
            return nullptr; // nothing in range: playPlugin plays nothing
        // As playPlugin makes room on a live track: its oldest triggers end first.
        while (count > 0 && (keysHeld + n > kPluginNotesPerTrack || count == static_cast<int>(notes.size())))
            erase(0);
        auto& kept = plays[static_cast<std::size_t>(count)];
        kept = play;
        keys[static_cast<std::size_t>(count)] = static_cast<std::uint8_t>(n);
        keysHeld += n;
        auto& on = notes[static_cast<std::size_t>(count++)];
        on = e;
        on.frame = 0;
        on.locks = nullptr;
        return &kept;
    }
    return nullptr;
}

void SourceBank::freezeState(int scene, int track, bool printed, bool plugin, std::uint64_t pluginKey) noexcept
{
    auto& h = heldPrints_[idx(track)];
    // Going on live (UNFREEZE) onto the plug-in the frozen track holds, the notes held for it play on (chaseThaws).
    // Onto another (a live track pasted over the frozen one), none does, as a live track given another plug-in starts
    // it on none (setInstrument).
    const bool thaw = scene == h.scene && plugin && ! printed && (h.printed || h.thawing);
    if (scene != h.scene || (! printed && ! plugin) || (thaw && pluginKey != h.pluginKey))
        h.clear();
    h.thawing = thaw && pluginKey == h.pluginKey;
    h.printed = printed;
    h.scene = scene;
    h.pluginKey = pluginKey;
}

void SourceBank::chaseThaws(bool playing) noexcept
{
    for (int t = 0; t < kTracks; ++t)
    {
        auto& h = heldPrints_[idx(t)];
        if (! playing)
            h.clear();
        if (h.thawing && types_[idx(t)] == notes::TrackType::Plugin && instruments_[idx(t)])
        {
            // As the track's own triggers, oldest first: each note remembered (playPlugin), so the trigger's Off ends
            // it. On the lane the track has now (exchangeTracks moves the record, not the notes in it). Through MIDI FX
            // only a pattern's dry steps reach the plug-in (push): the others are the chain's, which plays nothing
            // held across the thaw, and their Offs go to it. A chain's own notes are never held (deliver).
            if (((divert_ >> t) & 1u) != 0)
            {
                for (int i = 0; i < h.count;)
                {
                    if (h.notes[static_cast<std::size_t>(i)].dry)
                        ++i;
                    else
                        h.erase(i);
                }
            }
            for (int i = 0; i < h.count; ++i)
            {
                auto on = h.notes[static_cast<std::size_t>(i)];
                on.track = static_cast<std::uint8_t>(t);
                playPlugin(on, *instruments_[idx(t)], &h.plays[static_cast<std::size_t>(i)]);
            }
            h.thawing = false;
        }
    }
}

void SourceBank::push(const notes::NoteEvent& e) noexcept
{
    const bool note = e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half || e.kind == notes::NoteKind::Off;
    if (note && ! e.dry && ((divert_ >> e.track) & 1u) != 0)
        return; // the MIDI FX stage plays it (Engine::stepMidiFx)
    deliver(e, true);
}

void SourceBank::deliver(const notes::NoteEvent& e, bool resolve) noexcept
{
    const int t = e.track;
    auto& h = heldPrints_[idx(t)];
    const auto* play = resolve && (h.printed || types_[idx(t)] == notes::TrackType::Plugin)
                           ? h.observe(e, *this)
                           : nullptr;
    switch (types_[idx(t)])
    {
        case notes::TrackType::Sample: sample_[idx(t)].push(e); return;
        case notes::TrackType::Thru: return; // no notes: the input plays
        case notes::TrackType::Midi:
        case notes::TrackType::As1:
        case notes::TrackType::Plugin:
            if (auto* inst = instruments_[idx(t)]; inst != nullptr)
            {
                if (resolve && types_[idx(t)] == notes::TrackType::Plugin)
                    playPlugin(e, *inst, play);
                else
                    inst->push(e);
                return;
            }
            if (auto* sink = noteSinks_[idx(t)]; sink != nullptr)
                sink->push(e);
            return;
    }
}

notes::PluginPlay SourceBank::resolvePlugin(const notes::NoteEvent& e) const noexcept
{
    if (pluginPlay_ != nullptr)
        return pluginPlay_->pluginPlay(e);
    notes::PluginPlay play;
    play.keys[0] = std::clamp(60 + e.semitones, 0, 127);
    play.velocity = e.velocity;
    return play;
}

// A PLUGIN track's full and half triggers play the track's notes (PluginPlaySource): NOTE with the event's
// own noteId, NOTE2–4 with ids of their own, each remembered with its pitch. The trigger's Off (or the choke of that
// one note) then ends every note it started, each on the key it sounds: the Off itself names only the trigger. A
// track-wide AllOff / Choke forgets the track's notes. The other kinds pass as they are.
void SourceBank::playPlugin(const notes::NoteEvent& e, InstrumentSource& inst, const notes::PluginPlay* resolved) noexcept
{
    using notes::NoteKind;
    const bool one = e.noteId != notes::kNoNote;
    if ((e.kind == NoteKind::On || e.kind == NoteKind::Half) && one)
    {
        const auto play = resolved ? *resolved : resolvePlugin(e);
        const auto count =
            static_cast<int>(std::count_if(play.keys.begin(), play.keys.end(), [](int k) { return k >= 0; }));
        if (count == 0)
            return; // nothing in range
        // No room on the track: its oldest trigger ends first (one that nothing else would end, or a very long note).
        auto& held = pluginNotesOf_[idx(e.track)];
        while (held + count > kPluginNotesPerTrack)
        {
            const PluginNote* oldest = nullptr;
            for (int i = 0; i < numPluginNotes_; ++i)
                if (const auto& n = pluginNotes_[static_cast<std::size_t>(i)];
                    n.track == e.track && (oldest == nullptr || static_cast<std::int32_t>(n.order - oldest->order) < 0))
                    oldest = &n;
            if (oldest == nullptr)
                break;
            notes::NoteEvent off = e;
            off.kind = NoteKind::Off;
            off.velocity = 0;
            endPluginNotes(e.track, oldest->owner, off, inst);
        }
        const auto order = pluginOrder_++;
        bool first = true;
        for (const int key : play.keys)
        {
            if (key < 0)
                continue;
            notes::NoteEvent on = e;
            on.kind = NoteKind::On;
            on.semitones = static_cast<std::int8_t>(key - 60);
            on.velocity = static_cast<std::uint8_t>(std::clamp(play.velocity, 1, 127)); // lint-ok: MIDI velocity range
            if (! first)
                on.noteId = static_cast<std::int32_t>(0x60000000u | (pluginNoteSeq_++ & 0x1FFFFFFFu));
            first = false;
            auto& note = pluginNotes_[static_cast<std::size_t>(numPluginNotes_++)];
            note = {e.noteId, on.noteId, order, on.semitones, e.track, e.channel};
            ++held;
            inst.push(on);
        }
        return;
    }
    if ((e.kind == NoteKind::Off || e.kind == NoteKind::Choke) && one)
    {
        // Drop the lift of a note already ended or one from before the track hosted this plug-in.
        endPluginNotes(e.track, e.noteId, e, inst);
        return;
    }
    if (e.kind == NoteKind::AllOff || e.kind == NoteKind::Choke)
        forgetPluginNotes(e.track);
    inst.push(e);
}

bool SourceBank::endPluginNotes(int track, std::int32_t owner, notes::NoteEvent end, InstrumentSource& inst) noexcept
{
    bool found = false;
    for (int i = 0; i < numPluginNotes_;)
    {
        const PluginNote n = pluginNotes_[static_cast<std::size_t>(i)];
        if (n.track != track || (owner != notes::kNoNote && n.owner != owner))
        {
            ++i;
            continue;
        }
        pluginNotes_[static_cast<std::size_t>(i)] = pluginNotes_[static_cast<std::size_t>(--numPluginNotes_)];
        --pluginNotesOf_[idx(track)];
        end.track = n.track;
        end.channel = n.channel;
        end.noteId = n.id;
        end.semitones = n.semitones;
        inst.push(end);
        found = true;
    }
    return found;
}

void SourceBank::forgetPluginNotes(int track) noexcept
{
    for (int i = 0; i < numPluginNotes_;)
        if (pluginNotes_[static_cast<std::size_t>(i)].track == track)
            pluginNotes_[static_cast<std::size_t>(i)] = pluginNotes_[static_cast<std::size_t>(--numPluginNotes_)];
        else
            ++i;
    pluginNotesOf_[idx(track)] = 0;
}

void SourceBank::setNoteDivert(std::uint16_t tracks) noexcept
{
    for (unsigned added = tracks & ~static_cast<unsigned>(divert_); added != 0; added &= added - 1)
    {
        const int t = std::countr_zero(added);
        if (auto* inst = instruments_[idx(t)]; inst != nullptr && pluginNotesOf_[idx(t)] > 0)
        {
            notes::NoteEvent off {};
            off.kind = notes::NoteKind::Off;
            endPluginNotes(t, notes::kNoNote, off, *inst);
        }
        forgetPluginNotes(t);
        if (auto& h = heldPrints_[idx(t)]; ! h.thawing)
            h.clear(); // ended: nothing for UNFREEZE to play on (a thawing track joins its chain now: chaseThaws)
    }
    divert_ = tracks;
}

void SourceBank::setType(int track, notes::TrackType type) noexcept
{
    auto& current = types_[idx(track)];
    if (type == current)
        return;
    if (current == notes::TrackType::Sample)
        sample_[idx(track)].stop();
    else if (current == notes::TrackType::Plugin && instruments_[idx(track)] != nullptr)
    {
        instruments_[idx(track)]->allNotesOff(0); // its release tail still renders (render: sounding)
        forgetPluginNotes(track);
    }
    else if (notes::isNoteTrack(current))
        if (auto* sink = noteSinks_[idx(track)]; sink != nullptr)
            sink->allNotesOff(0);
    current = type;
    thru_[idx(track)].setActive(type == notes::TrackType::Thru);
}

void SourceBank::setInput(int track, int inputCode) noexcept { thru_[idx(track)].setInput(inputCode); }

void SourceBank::setInstrument(int track, InstrumentSource* inst, bool fade) noexcept
{
    auto& cur = instruments_[idx(track)];
    if (cur == inst)
        return;
    forget(inst); // an instrument coming back while it fades takes over from where it is
    forgetPluginNotes(track); // the one leaving ends its notes itself (allNotesOff, or it is dropped)
    if (cur != nullptr && fade)
    {
        cur->allNotesOff(0);
        auto& f = fading_[idx(track)];
        if (auto* oldest = f[kFading - 1].source; oldest != nullptr && ctx_ != nullptr)
            oldest->drop(*ctx_);              // it is never rendered again: it lets go now, not when it is torn down
        for (int i = kFading - 1; i > 0; --i) // the oldest fade is dropped
            f[static_cast<std::size_t>(i)] = f[static_cast<std::size_t>(i - 1)];
        f[0] = {cur, ctx_ != nullptr ? ctx_->ppqStart : 0.0};
    }
    cur = inst;
}

void SourceBank::exchangeTracks(int a, int b) noexcept
{
    const auto i = idx(a), j = idx(b);
    if (i == j)
        return;
    sample_[i].exchange(sample_[j]);
    envelopes_.exchangeLanes(static_cast<int>(i), static_cast<int>(j));
    std::swap(thru_[i], thru_[j]);
    std::swap(types_[i], types_[j]);
    std::swap(instruments_[i], instruments_[j]);
    std::swap(fading_[i], fading_[j]);
    for (int k = 0; k < numPluginNotes_; ++k) // a sounding note stays with its instrument
        if (auto& n = pluginNotes_[static_cast<std::size_t>(k)]; n.track == i)
            n.track = static_cast<std::uint8_t>(j);
        else if (n.track == j)
            n.track = static_cast<std::uint8_t>(i);
    std::swap(pluginNotesOf_[i], pluginNotesOf_[j]);
    std::swap(heldPrints_[i], heldPrints_[j]);
}

void SourceBank::forget(const InstrumentSource* inst) noexcept
{
    if (inst == nullptr)
        return;
    for (auto& f : fading_)
        for (auto& p : f)
            if (p.source == inst)
                p = {};
}

int SourceBank::fadingInstruments(int track) const noexcept
{
    int n = 0;
    for (const auto& p : fading_[idx(track)])
        n += p.source != nullptr ? 1 : 0;
    return n;
}

bool SourceBank::sounding(int track) const noexcept
{
    const auto t = idx(track);
    if (sample_[t].sounding() || thru_[t].sounding())
        return true;
    if (instruments_[t] != nullptr && instruments_[t]->sounding())
        return true;
    return fadingInstruments(track) > 0;
}

namespace
{
// Renders `inst` and writes (wrote = false) or adds its block into l/r. True = something was written.
bool renderInstrument(InstrumentSource& inst, const BlockContext& ctx, float* l, float* r, bool wrote) noexcept
{
    if (! wrote)
        return inst.render(ctx, l, r);
    alignas(16) float il[kBlockFrames];
    alignas(16) float ir[kBlockFrames];
    if (! inst.render(ctx, il, ir))
        return false;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        l[i] += il[i];
        r[i] += ir[i];
    }
    return true;
}
} // namespace

bool SourceBank::render(int track, const float* const* in, int numIn, float* l, float* r) noexcept
{
    const auto t = idx(track);
    bool wrote = sample_[t].render(l, r); // a SAMPLE note keeps fading after a type change
    if (thru_[t].render(in, numIn, l, r, wrote))
        wrote = true;
    static const BlockContext kIdle {};
    const BlockContext& ctx = ctx_ != nullptr ? *ctx_ : kIdle;
    if (auto* inst = instruments_[t];
        inst != nullptr && (types_[t] == notes::TrackType::Plugin || inst->sounding()))
        wrote = renderInstrument(*inst, ctx, l, r, wrote) || wrote;
    for (auto& f : fading_[t])
    {
        if (f.source == nullptr)
            continue;
        // Let the old scene's voices ring, with its sequencer stopped at the handoff.
        auto tail = ctx;
        tail.playing = tail.startedThisBlock = tail.stoppedThisBlock = false;
        tail.ppqStart = tail.ppqEnd = f.stopPpq;
        wrote = renderInstrument(*f.source, tail, l, r, wrote) || wrote;
        if (! f.source->sounding())
            f = {};
    }
    return wrote;
}
} // namespace engine::sources
